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

type Pieces = Vec<std::sync::Arc<(Vec<u8>, Vec<u8>)>>;
/// what comes later: does the library give the same stream back?
pub struct Verdict(std::sync::mpsc::Receiver<bool>);

/// The stream in several pieces. Every one goes to another thread, which puts it together again and compares while the next one is taken apart
fn split_pieces(data: &std::sync::Arc<Vec<u8>>) -> Option<(Pieces, usize, Verdict)> {
    let first = 262144;
    let (to, from) = std::sync::mpsc::channel::<(std::sync::Arc<(Vec<u8>, Vec<u8>)>, usize, usize)>();
    let (say, verdict) = std::sync::mpsc::channel();
    let d = data.clone();
    std::thread::spawn(move || {
        let r = catch_unwind(AssertUnwindSafe(|| {
            let mut p = RecreateStreamProcessor::new();
            from.into_iter().all(|(x, at, end)| p.recompress(&mut Cursor::new(&x.0), &x.1).is_ok_and(|r| r.0[..] == d[at..end]))
        }));
        let _ = say.send(r.unwrap_or(false));
    });
    let mut p = PreflateStreamProcessor::new(&PreflateConfig { max_chain_length: 4096, plain_text_limit: LIMIT, verify_compression: false });
    let (mut at, mut step, mut total, mut out) = (0, first, 0usize, Vec::new());
    while !p.is_done() {
        let end = data.len().min(at + step);
        match p.decompress(&data[at..end]) {
            Ok(r) if r.compressed_size > 0 || p.is_done() => {
                total += p.plain_text().len();
                if total > LIMIT {
                    return None;
                }
                let x = std::sync::Arc::new((p.plain_text().text().to_vec(), r.corrections));
                out.push(x.clone());
                let _ = to.send((x, at, at + r.compressed_size));
                at += r.compressed_size;
                p.shrink_to_dictionary();
                step = ((data.len() - at) / 5 * 2).max(120_000); // smaller and smaller, so that little is left to compare when the last one is apart
            }
            Err(e) if end < data.len() && e.exit_code() == ExitCode::ShortRead => step *= 2,
            _ => return None,
        }
    }
    Some((out, at, Verdict(verdict)))
}

/// Like rc_split, for those who are in a hurry. A large stream is tried in pieces and as a whole at the same time; the pieces are taken if the library manages them, whoever is first, so the answer is always the same.
/// It comes before anybody has compared: verdict is where to ask for that later (rc_verdict), null: compared already
/// # Safety
/// as rc_split; verdict must be writable
#[no_mangle]
pub unsafe extern "C" fn rc_split_soon(data: *const u8, len: usize, sink: Sink, ctx: *mut core::ffi::c_void, verdict: *mut *mut Verdict) -> usize {
    *verdict = std::ptr::null_mut();
    if len < 400_000 {
        return rc_split(data, len, sink, ctx);
    }
    let own = std::sync::Arc::new(std::slice::from_raw_parts(data, len).to_vec());
    let (d, (to, from), (say, later)) = (own.clone(), std::sync::mpsc::channel(), std::sync::mpsc::channel());
    std::thread::spawn(move || {
        let r = catch_unwind(AssertUnwindSafe(|| split(&d, d.len()))).ok().flatten().map(|(v, used)| (v.into_iter().map(std::sync::Arc::new).collect::<Pieces>(), used));
        if to.send(r.clone()).is_err() {
            return; // nobody waits: the pieces were taken
        }
        if let Some((v, used)) = r {
            let l: Vec<(&[u8], &[u8])> = v.iter().map(|x| (&x.0[..], &x.1[..])).collect();
            let same = catch_unwind(AssertUnwindSafe(|| join(&l).is_some_and(|x| x[..] == d[..used]))).unwrap_or(false);
            let _ = say.send(same);
        }
    });
    let r = catch_unwind(AssertUnwindSafe(|| split_pieces(&own))).ok().flatten().or_else(|| from.recv().ok().flatten().map(|(v, used)| (v, used, Verdict(later))));
    match r {
        Some((v, used, w)) => {
            for x in &v {
                sink(ctx, 0, x.0.as_ptr(), x.0.len());
                sink(ctx, 1, x.1.as_ptr(), x.1.len());
            }
            *verdict = Box::into_raw(Box::new(w));
            used
        }
        None => rc_split(data, len, sink, ctx),
    }
}
/// 1: the library gives back the same stream. Waits until that is known
/// # Safety
/// v comes from rc_split_soon and is used once
#[no_mangle]
pub unsafe extern "C" fn rc_verdict(v: *mut Verdict) -> i32 {
    Box::from_raw(v).0.recv().unwrap_or(false) as i32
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
