// sha256.h: SHA-256 (FIPS 180-4), with the processor's own instructions where there are any.
#pragma once
#include "base.h"

namespace dva {
typedef std::array<u8, 32> Sha256;
struct Sum256 {
  u32 h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  u8 b[64];
  u32 n = 0;
  u64 total = 0;
  static const u32 *K() {
    alignas(16) static const u32 k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    return k;
  }
  static u32 ror(u32 x, int s) { return x >> s | x << (32 - s); }
  static void plain(u32 *h, const u8 *p, size_t blocks) {
    for (; blocks--; p += 64) {
      u32 w[64], s[8];
      for (int i = 0; i < 16; i++) w[i] = u32(p[4 * i]) << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
      for (int i = 16; i < 64; i++) {
        u32 a = w[i - 15], c = w[i - 2];
        w[i] = w[i - 16] + (ror(a, 7) ^ ror(a, 18) ^ a >> 3) + w[i - 7] + (ror(c, 17) ^ ror(c, 19) ^ c >> 10);
      }
      memcpy(s, h, sizeof s);
      for (int i = 0; i < 64; i++) {
        u32 t = s[7] + (ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K()[i] + w[i];
        u32 u = (ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        for (int j = 7; j; j--) s[j] = s[j - 1];
        s[4] += t;
        s[0] = t + u;
      }
      for (int i = 0; i < 8; i++) h[i] += s[i];
    }
  }
#ifdef __x86_64__
  __attribute__((target("sha,sse4.1,ssse3"))) static void fast(u32 *h, const u8 *p, size_t blocks) {
    const __m128i sw = _mm_set_epi64x(0x0c0d0e0f08090a0bull, 0x0405060700010203ull);
    __m128i t = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)h), 0xB1), y = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)(h + 4)), 0x1B);
    __m128i a = _mm_alignr_epi8(t, y, 8), c = _mm_blend_epi16(y, t, 0xF0);
    for (; blocks--; p += 64) {
      __m128i a0 = a, c0 = c, m[4];
      for (int i = 0; i < 4; i++) m[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(p + 16 * i)), sw);
      for (int g = 0; g < 16; g++) {
        if (g > 3) {
          __m128i x = _mm_add_epi32(_mm_sha256msg1_epu32(m[g & 3], m[(g + 1) & 3]), _mm_alignr_epi8(m[(g + 3) & 3], m[(g + 2) & 3], 4));
          m[g & 3] = _mm_sha256msg2_epu32(x, m[(g + 3) & 3]);
        }
        __m128i q = _mm_add_epi32(m[g & 3], _mm_load_si128((const __m128i *)(K() + 4 * g)));
        c = _mm_sha256rnds2_epu32(c, a, q);
        a = _mm_sha256rnds2_epu32(a, c, _mm_shuffle_epi32(q, 0x0E));
      }
      a = _mm_add_epi32(a, a0);
      c = _mm_add_epi32(c, c0);
    }
    t = _mm_shuffle_epi32(a, 0x1B);
    y = _mm_shuffle_epi32(c, 0xB1);
    _mm_storeu_si128((__m128i *)h, _mm_blend_epi16(t, y, 0xF0));
    _mm_storeu_si128((__m128i *)(h + 4), _mm_alignr_epi8(y, t, 8));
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
    total += s.size();
    while (s.size()) {
      if (!n && s.size() >= 64) {
        size_t k = s.size() / 64;
        blocks((const u8 *)s.data(), k);
        s.remove_prefix(k * 64);
        continue;
      }
      size_t k = std::min<size_t>(64 - n, s.size());
      memcpy(b + n, s.data(), k);
      n += k;
      s.remove_prefix(k);
      if (n == 64) blocks(b, 1), n = 0;
    }
  }
  Sha256 end() {
    u64 bits = total * 8;
    string t(1, char(0x80));
    while ((n + t.size()) % 64 != 56) t += '\0';
    for (int i = 56; i >= 0; i -= 8) t += char(bits >> i);
    add(t);
    Sha256 r;
    for (int i = 0; i < 32; i++) r[i] = h[i / 4] >> (24 - 8 * (i % 4));
    return r;
  }
};
inline Sha256 sha256(string_view s) {
  Sum256 h;
  h.add(s);
  return h.end();
}
}  // namespace dva
