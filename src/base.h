// base.h: bytes, numbers, checksums, SHA-1, files, threads.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __x86_64__
#include <immintrin.h>
#include <sys/platform/x86.h>  // what the processor can do, as the C library found out at the start: asking again is slow in a virtual machine
#endif

namespace dva {
using std::string;
using std::string_view;
using std::vector;
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t i64;
typedef std::array<u8, 20> Sha;

struct Error : std::runtime_error {
  using runtime_error::runtime_error;
};
inline void need(bool ok, const char *what) {
  if (!ok) throw Error(what);
}

// ---- numbers: LEB128 (7 bits per byte, low bits first); zz maps signed to unsigned
inline void putv(string &s, u64 v) {
  while (v > 127) {
    s += char(v | 128);
    v >>= 7;
  }
  s += char(v);
}
inline u64 zz(i64 v) { return u64(v) << 1 ^ u64(v >> 63); }
inline i64 unzz(u64 v) { return i64(v >> 1) ^ -i64(v & 1); }
struct In {  // bounded reader
  const u8 *p = nullptr, *e = nullptr;
  In() {}
  In(string_view s) : p((const u8 *)s.data()), e(p + s.size()) {}
  u8 byte() {
    need(p < e, "data ends early");
    return *p++;
  }
  u64 v() {
    if (p < e && *p < 128) return *p++;
    u64 r = 0;
    for (int s = 0;; s += 7) {
      u8 b = byte();
      need(s < 63, "bad number");
      r |= u64(b & 127) << s;
      if (b < 128) return r;
    }
  }
  u32 v32() {
    u64 x = v();
    need(x < 1u << 31, "number too large");
    return x;
  }
  string_view take(u64 n) {
    need(n <= u64(e - p), "data ends early");
    string_view s((const char *)p, n);
    p += n;
    return s;
  }
  string_view until(char c) {
    auto q = (const u8 *)memchr(p, c, e - p);
    need(q, "data ends early");
    string_view s((const char *)p, q - p);
    p = q + 1;
    return s;
  }
};
inline void put_le(string &s, u64 v, int n) {
  while (n--) {
    s += char(v);
    v >>= 8;
  }
}
inline u64 get_le(const char *p, int n) {
  u64 r = 0;
  for (int i = n; i--;) r = r << 8 | u8(p[i]);
  return r;
}

// the CRC-32 of zip and zlib
inline u32 crc_plain(u32 c, const u8 *p, size_t n) {
  static const auto T = [] {
    std::array<u32, 256> t;
    for (u32 i = 0; i < 256; i++) {
      u32 c = i;
      for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  while (n--) c = T[(c ^ *p++) & 255] ^ c >> 8;
  return c;
}
#ifdef __x86_64__
// 64 bytes at a time by carry-less multiplication (Gopal and others, Intel, 2009); n: a multiple of 16, at least 64
__attribute__((target("pclmul,sse4.1"))) inline u32 crc_fold(u32 c, const u8 *p, size_t n) {
  auto get = [](const u8 *q) { return _mm_loadu_si128((const __m128i *)q); };
  auto fold = [](__m128i x, __m128i k, __m128i y) __attribute__((target("pclmul,sse4.1"))) {
    return _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x, k, 0x00), _mm_clmulepi64_si128(x, k, 0x11)), y);
  };
  __m128i x[4];
  for (int i = 0; i < 4; i++) x[i] = get(p + 16 * i);
  x[0] = _mm_xor_si128(x[0], _mm_cvtsi32_si128(c));
  p += 64;
  n -= 64;
  const __m128i k12 = _mm_set_epi64x(0x01c6e41596, 0x0154442bd4), k34 = _mm_set_epi64x(0x00ccaa009e, 0x01751997d0);
  for (; n >= 64; p += 64, n -= 64)
    for (int i = 0; i < 4; i++) x[i] = fold(x[i], k12, get(p + 16 * i));
  __m128i r = x[0];
  for (int i = 1; i < 4; i++) r = fold(r, k34, x[i]);
  for (; n >= 16; p += 16, n -= 16) r = fold(r, k34, get(p));
  const __m128i low = _mm_setr_epi32(~0, 0, ~0, 0);
  r = _mm_xor_si128(_mm_srli_si128(r, 8), _mm_clmulepi64_si128(r, k34, 0x10));
  r = _mm_xor_si128(_mm_srli_si128(r, 4), _mm_clmulepi64_si128(_mm_and_si128(r, low), _mm_set_epi64x(0, 0x0163cd6124), 0x00));
  const __m128i pm = _mm_set_epi64x(0x01f7011641, 0x01db710641);
  __m128i t = _mm_clmulepi64_si128(_mm_and_si128(r, low), pm, 0x10);
  t = _mm_clmulepi64_si128(_mm_and_si128(t, low), pm, 0x00);
  return _mm_extract_epi32(_mm_xor_si128(r, t), 1);
}
#endif
inline u32 crc32(string_view s) {
  const u8 *p = (const u8 *)s.data();
  size_t n = s.size();
  u32 c = ~0u;
#ifdef __x86_64__
  static const bool can = CPU_FEATURE_ACTIVE(PCLMULQDQ) && CPU_FEATURE_ACTIVE(SSE4_1) && !getenv("DVA_PLAIN_SHA");
  if (can && n >= 64) {
    c = crc_fold(c, p, n & ~size_t(15));
    p += n & ~size_t(15);
    n &= 15;
  }
#endif
  return ~crc_plain(c, p, n);
}

// ---- SHA-1
struct Sha1 {
  u32 h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  u8 b[64];
  u32 n = 0;
  u64 total = 0;
  static u32 rol(u32 x, int s) { return x << s | x >> (32 - s); }
  static void plain(u32 *h, const u8 *p, size_t blocks) {
    for (; blocks--; p += 64) {
      u32 w[80];
      for (int i = 0; i < 16; i++) w[i] = u32(p[4 * i]) << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
      for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
      u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
      for (int i = 0; i < 80; i++) {
        u32 f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
        static const u32 K[4] = {0x5A827999, 0x6ED9EBA1, 0x8F1BBCDC, 0xCA62C1D6};
        u32 t = rol(a, 5) + f + e + K[i / 20] + w[i];
        e = d;
        d = c;
        c = rol(b, 30);
        b = a;
        a = t;
      }
      h[0] += a;
      h[1] += b;
      h[2] += c;
      h[3] += d;
      h[4] += e;
    }
  }
#ifdef __x86_64__
  template <int F>
  __attribute__((target("sha,sse4.1,ssse3"))) static void five(__m128i &abcd, __m128i &e, __m128i *m,
                                                               int from) {  // five groups of four rounds
    for (int g = from; g < from + 5; g++) {
      if (g > 3) {
        __m128i x = _mm_sha1msg1_epu32(m[g & 3], m[(g + 1) & 3]);
        x = _mm_xor_si128(x, m[(g + 2) & 3]);
        m[g & 3] = _mm_sha1msg2_epu32(x, m[(g + 3) & 3]);
      }
      __m128i t = g ? _mm_sha1nexte_epu32(e, m[g & 3]) : _mm_add_epi32(e, m[0]);
      e = abcd;
      abcd = _mm_sha1rnds4_epu32(abcd, t, F);
    }
  }
  __attribute__((target("sha,sse4.1,ssse3"))) static void fast(u32 *h, const u8 *p, size_t blocks) {
    const __m128i sw = _mm_set_epi64x(0x0001020304050607ull, 0x08090a0b0c0d0e0full);
    __m128i abcd = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)h), 0x1B), e0 = _mm_set_epi32(h[4], 0, 0, 0);
    for (; blocks--; p += 64) {
      __m128i a = abcd, e = e0, m[4];
      for (int i = 0; i < 4; i++) m[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(p + 16 * i)), sw);
      five<0>(abcd, e, m, 0);
      five<1>(abcd, e, m, 5);
      five<2>(abcd, e, m, 10);
      five<3>(abcd, e, m, 15);
      e0 = _mm_sha1nexte_epu32(e, e0);
      abcd = _mm_add_epi32(abcd, a);
    }
    _mm_storeu_si128((__m128i *)h, _mm_shuffle_epi32(abcd, 0x1B));
    h[4] = _mm_extract_epi32(e0, 3);
  }
#endif
  void blocks(const u8 *p, size_t k) {
#ifdef __x86_64__
    static const bool ni = CPU_FEATURE_ACTIVE(SHA) && CPU_FEATURE_ACTIVE(SSE4_1) && !getenv("DVA_PLAIN_SHA");
    if (ni) return fast(h, p, k);
#endif
    plain(h, p, k);
  }
  void add(string_view s) {
    const u8 *p = (const u8 *)s.data();
    size_t l = s.size();
    total += l;
    if (n) {
      size_t k = std::min<size_t>(64 - n, l);
      memcpy(b + n, p, k);
      n += k;
      p += k;
      l -= k;
      if (n < 64) return;
      blocks(b, 1);
      n = 0;
    }
    blocks(p, l / 64);
    p += l / 64 * 64;
    l %= 64;
    memcpy(b, p, l);
    n = l;
  }
  Sha end() {
    u64 bits = total * 8;
    string t(1, char(0x80));
    while ((n + t.size()) % 64 != 56) t += '\0';
    for (int i = 56; i >= 0; i -= 8) t += char(bits >> i);
    add(t);
    Sha r;
    for (int i = 0; i < 20; i++) r[i] = h[i / 4] >> (24 - 8 * (i % 4));
    return r;
  }
};
struct ShaHash {
  size_t operator()(const Sha &s) const {
    size_t x;
    memcpy(&x, s.data(), 8);
    return x;
  }
};
inline string hex(const u8 *p, size_t n = 20) {
  string r;
  for (size_t i = 0; i < n; i++) {
    r += "0123456789abcdef"[p[i] >> 4];
    r += "0123456789abcdef"[p[i] & 15];
  }
  return r;
}
inline bool unhex(string_view s, Sha &r) {
  if (s.size() != 40) return false;
  for (int i = 0; i < 40; i++) {
    char c = s[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (d < 0) return false;
    r[i / 2] = i & 1 ? r[i / 2] | d : d << 4;
  }
  return true;
}

// ---- files. Every change of an archive goes through Io, so a test can watch or stop it
struct Io {
  virtual ~Io() {}
  virtual void write(int fd, string_view s, u64 off) {
    while (s.size()) {
      ssize_t k = pwrite(fd, s.data(), s.size(), off);
      if (k < 0 && errno == EINTR) continue;
      need(k > 0, "write failed");
      s.remove_prefix(k);
      off += k;
    }
  }
  virtual void flush(int fd) { need(!fdatasync(fd), "flush failed"); }
  virtual void cut(int fd, u64 size) { need(!ftruncate(fd, size), "truncate failed"); }
  virtual void name(const string &from, const string &to) { need(!::rename(from.c_str(), to.c_str()), "cannot give the file its name"); }  // takes the place of the file that has it, in one step
};
struct Fd {
  int fd = -1;
  ~Fd() {
    if (fd >= 0) ::close(fd);
  }
};

// ---- threads
inline int &threads() {
  static int n = [] {
    const char *s = getenv("DVA_THREADS");
    return s ? std::max(1, atoi(s)) : int(std::min(8u, std::max(1u, std::thread::hardware_concurrency())));
  }();
  return n;
}
template <class F> void parallel(size_t n, F f, u64 work = ~0ull) {  // f(i) for every i; work: bytes, a thread for every 256 KiB is enough
  int nt = std::min<u64>(std::min<size_t>(work < 1 << 18 ? 1 : threads(), n), work / (1 << 18) + 1);
  if (nt < 2) {
    for (size_t i = 0; i < n; i++) f(i);
    return;
  }
  std::atomic<size_t> next{0};
  std::exception_ptr ep;
  std::mutex mu;
  vector<std::thread> th;
  auto run = [&] {
    try {
      for (size_t i; (i = next++) < n;) f(i);
    } catch (...) {
      std::lock_guard<std::mutex> l(mu);
      ep = std::current_exception();
      next = n;
    }
  };
  for (int t = 1; t < nt; t++) th.emplace_back(run);
  run();
  for (auto &t : th) t.join();
  if (ep) std::rethrow_exception(ep);
}
struct Jobs {  // work that goes on beside the main thread
  std::mutex mu;
  std::condition_variable cv;
  std::deque<std::function<void()>> q;
  vector<std::thread> th;
  bool over = false;
  std::exception_ptr ep;
  void work(bool main) {
    std::unique_lock<std::mutex> l(mu);
    for (;;) {
      if (q.empty()) {
        if (over || main) return;
        cv.wait(l);
        continue;
      }
      auto f = std::move(q.front());
      q.pop_front();
      l.unlock();
      try {
        f();
      } catch (...) {
        std::lock_guard<std::mutex> g(mu);
        ep = std::current_exception();
      }
      l.lock();
    }
  }
  void add(std::function<void()> f) {
    std::lock_guard<std::mutex> l(mu);
    q.push_back(std::move(f));
    if (int(th.size()) < threads() - 1) th.emplace_back([this] { work(false); });
    cv.notify_one();
  }
  void wait() {
    work(true);
    {
      std::lock_guard<std::mutex> l(mu);
      over = true;
    }
    cv.notify_all();
    for (auto &t : th) t.join();
    th.clear();
    over = false;
    if (ep) std::rethrow_exception(ep);
  }
  ~Jobs() {
    {
      std::lock_guard<std::mutex> l(mu);
      q.clear();
      over = true;
    }
    cv.notify_all();
    for (auto &t : th) t.join();
  }
};
}  // namespace dva
