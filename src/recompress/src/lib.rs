//! C interface to preflate-rs 0.7.6. A deflate stream becomes its plain text and "pieces": every piece has the length of its plain text and corrections.
//! The library looks at the first piece to find out how the stream was made. Mostly the whole stream is one piece; where that fails, a shorter first piece is tried.
use preflate_rs::{ExitCode, PreflateConfig, PreflateStreamProcessor, RecreateStreamProcessor};
use std::io::Cursor;
use std::panic::{catch_unwind, AssertUnwindSafe};

/// receives the results: what = 0 plain text of a piece, 1 its corrections, 2 recreated bytes
type Sink = unsafe extern "C" fn(ctx: *mut core::ffi::c_void, what: i32, data: *const u8, len: usize);
const LIMIT: usize = 1 << 30; // plain text of one stream

fn split(data: &[u8], first: usize) -> Option<(Vec<(Vec<u8>, Vec<u8>)>, usize)> {
    let mut p = PreflateStreamProcessor::new(&PreflateConfig { max_chain_length: 4096, plain_text_limit: LIMIT, verify_compression: false });
    let (mut at, mut step, mut out, mut total) = (0, first, Vec::new(), 0usize);
    while !p.is_done() {
        let end = data.len().min(at + step);
        match p.decompress(&data[at..end]) {
            Ok(r) => {
                if r.compressed_size == 0 && !p.is_done() {
                    return None;
                }
                at += r.compressed_size;
                total += p.plain_text().len();
                if total > LIMIT {
                    return None;
                }
                out.push((p.plain_text().text().to_vec(), r.corrections));
                p.shrink_to_dictionary();
                step = data.len();
            }
            // the first piece holds no whole block yet
            Err(e) if at == 0 && end < data.len() && e.exit_code() == ExitCode::ShortRead => step *= 2,
            Err(_) => return None,
        }
    }
    Some((out, at))
}
fn join(pieces: &[(&[u8], &[u8])]) -> Option<Vec<u8>> {
    let mut p = RecreateStreamProcessor::new();
    let mut out = Vec::new();
    for (plain, corr) in pieces {
        out.extend_from_slice(&p.recompress(&mut Cursor::new(plain), corr).ok()?.0);
    }
    Some(out)
}

/// Deflate stream at the start of data[..len] -> pieces, given to sink one after another (0, 1, 0, 1, ...). Returns the length of the stream, 0 if it cannot be taken apart.
/// Every answer has been put together again and compared.
/// # Safety
/// data must be readable for len bytes; sink must copy what it gets
#[no_mangle]
pub unsafe extern "C" fn rc_split(data: *const u8, len: usize, sink: Sink, ctx: *mut core::ffi::c_void) -> usize {
    let data = std::slice::from_raw_parts(data, len);
    let mut tries = vec![len, len / 2, len / 4];
    tries.extend([131072, 65536, 40000]);
    for (i, first) in tries.into_iter().enumerate() {
        if first == 0 || (i > 0 && first >= len) {
            continue;
        }
        let r = catch_unwind(AssertUnwindSafe(|| {
            let (v, used) = split(data, first)?;
            let l: Vec<(&[u8], &[u8])> = v.iter().map(|x| (&x.0[..], &x.1[..])).collect();
            (join(&l)?[..] == data[..used]).then_some((v, used))
        }));
        if let Ok(Some((v, used))) = r {
            for (plain, corr) in &v {
                sink(ctx, 0, plain.as_ptr(), plain.len());
                sink(ctx, 1, corr.as_ptr(), corr.len());
            }
            return used;
        }
    }
    0
}
#[repr(C)]
pub struct Piece {
    plain: *const u8,
    plain_len: usize,
    corr: *const u8,
    corr_len: usize,
}
/// pieces -> deflate stream, given to sink (2). Returns 1 if it went well.
/// # Safety
/// every pointer must be readable for its length; sink must copy what it gets
#[no_mangle]
pub unsafe extern "C" fn rc_join(pieces: *const Piece, n: usize, sink: Sink, ctx: *mut core::ffi::c_void) -> i32 {
    let l: Vec<(&[u8], &[u8])> =
        std::slice::from_raw_parts(pieces, n).iter().map(|p| (std::slice::from_raw_parts(p.plain, p.plain_len), std::slice::from_raw_parts(p.corr, p.corr_len))).collect();
    match catch_unwind(AssertUnwindSafe(|| join(&l))) {
        Ok(Some(v)) => {
            sink(ctx, 2, v.as_ptr(), v.len());
            1
        }
        _ => 0,
    }
}
/// The library may panic on bad input; that is caught, and nothing is printed.
#[no_mangle]
pub extern "C" fn rc_quiet() {
    std::panic::set_hook(Box::new(|_| {}));
}
