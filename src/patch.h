// patch.h: binary files (programs, libraries). A version is stored as what differs from a similar earlier one, which is found by content (FORMAT.md, part 5).
// Lines are of no use there, and a program built again differs a little everywhere: its versions must be compared byte by byte, and must see each other.
#pragma once
#include "delta.h"
#include <numeric>

namespace dva {
inline string zip_on(string_view base, string_view s, int level) {  // one zstd frame; the base stands before the text as if it had just been packed
  static thread_local std::unique_ptr<ZSTD_CCtx, size_t (*)(ZSTD_CCtx *)> own(ZSTD_createCCtx(), ZSTD_freeCCtx);
  ZSTD_CCtx *c = own.get();
  int w = 10;
  while (w < 30 && (1ull << w) < base.size() + s.size()) w++;
  ZSTD_CCtx_reset(c, ZSTD_reset_session_and_parameters);
  ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, level);
  ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 1);
  ZSTD_CCtx_setParameter(c, ZSTD_c_windowLog, w);
  ZSTD_CCtx_setParameter(c, ZSTD_c_enableLongDistanceMatching, 1);
  if (base.size()) need(!ZSTD_isError(ZSTD_CCtx_refPrefix(c, base.data(), base.size())), "zstd failed");
  string r(ZSTD_compressBound(s.size()), 0);
  size_t k = ZSTD_compress2(c, &r[0], r.size(), s.data(), s.size());
  need(!ZSTD_isError(k), "zstd failed");
  r.resize(k);
  return r;
}
// a binary file on its base (FORMAT.md, part 5). A large one goes in parts, each with the stretch of the base around the same place: they are packed and unpacked side by side.
// If the parts do not find what they need there, the whole base serves the whole file
inline string patch(string_view base, string_view s, int level) {
  const size_t part = 512 << 10, pad = 128 << 10;
  if (base.empty() || s.size() < 2 * part) return zip_on(base, s, level);
  size_t n = (s.size() + part / 2) / part;
  struct P {
    size_t at, n, from, len;
    string z;
  };
  vector<P> p(n);
  auto all = [&](int l) {
    parallel(n, [&](size_t i) { p[i].z = zip_on(base.substr(p[i].from, p[i].len), s.substr(p[i].at, p[i].n), l); });
    size_t z = 0;
    for (auto &q : p) z += q.z.size();
    return z;
  };
  for (size_t i = 0; i < n; i++) {
    size_t a = s.size() * i / n, e = s.size() * (i + 1) / n, from = std::min(base.size(), a > pad ? a - pad : 0);
    p[i] = {a, e - a, from, std::min(base.size(), e + pad) - from, ""};
  }
  if (all(3) > zip_on(base, s, 3).size() * 1.03) return zip_on(base, s, level);
  all(level);
  string r(1, 0);
  putv(r, n);
  for (auto &q : p) putv(r, q.z.size()), putv(r, q.n), putv(r, q.from), putv(r, q.len);
  for (auto &q : p) r += q.z;
  return r;
}
inline bool is_binary(string_view s) { return s.size() >= 4096 && memchr(s.data(), 0, std::min<size_t>(s.size(), 8000)); }

struct Patcher {
  struct File {
    string_view s;
    const string *key;
    u32 seq;
    // answers
    i64 base = -1;
    bool in = false;  // stored this way
    u32 steps = 0;    // files that have to be unpacked before it
    // work
    vector<u64> mark;  // samples of its content
    vector<u32> like;
    u64 alone = 0;
  };
  vector<File> f;
  u32 depth;
  double price;  // of one step on the way to a file, as a part of the file's size: the time it takes to read
  Patcher(u32 d, double p) : depth(d), price(p) {}
  static vector<u64> marks(string_view s) {  // pieces of about 64 bytes, cut where the content says so; one of eight is kept
    static const auto G = [] {
      std::array<u64, 256> g;
      u64 x = 88172645463325252ull;
      for (auto &y : g) x ^= x << 13, x ^= x >> 7, x ^= x << 17, y = x;
      return g;
    }();
    vector<u64> r;
    u64 h = 0;
    size_t last = 0;
    for (size_t i = 0; i < s.size(); i++) {
      h = (h << 1) + G[u8(s[i])];
      if (i + 1 - last < 16 || h >> 58) continue;
      u64 k = Text::hash(s.data() + last, i + 1 - last);
      last = i + 1;
      if (!(k * 0x9E3779B97F4A7C15ull >> 61)) r.push_back(k);
    }
    std::sort(r.begin(), r.end());
    r.erase(std::unique(r.begin(), r.end()), r.end());
    return r;
  }
  // f must be in order of seq
  void run() {
    size_t n = f.size();
    if (n < 2) return;
    parallel(n, [&](size_t i) {
      f[i].mark = marks(f[i].s);
      f[i].alone = zip_on("", f[i].s, 3).size();
    });
    vector<u32> to(n);
    for (u32 i = 0; i < n; i++) to[i] = i;
    std::function<u32(u32)> top = [&](u32 x) {
      while (to[x] != x) x = to[x] = to[to[x]];
      return x;
    };
    std::unordered_map<u64, vector<u32>> has;
    std::unordered_map<string, u32> path;
    std::unordered_map<u32, u32> both;
    for (u32 i = 0; i < n; i++) {
      auto p = path.emplace(*f[i].key, i);
      if (!p.second) to[top(i)] = top(p.first->second), p.first->second = i;
      both.clear();
      for (u64 k : f[i].mark) {
        auto &l = has[k];
        for (u32 j : l) both[j]++;
        if (l.size() >= 16) l.erase(l.begin());
        l.push_back(i);
      }
      vector<std::pair<u32, u32>> l;
      for (auto &b : both)
        if (b.second >= 4 && b.second * 20ull >= std::min(f[i].mark.size(), f[b.first].mark.size())) l.push_back({b.second, b.first});
      std::sort(l.rbegin(), l.rend());
      for (size_t q = 0; q < l.size(); q++) {
        to[top(i)] = top(l[q].second);
        if (q < 4) f[i].like.push_back(l[q].second);
      }
    }
    std::map<u32, vector<u32>> kin;
    for (u32 i = 0; i < n; i++) kin[top(i)].push_back(i);
    for (auto &k : kin)
      if (k.second.size() > 1) tree(k.second);
  }
  // Every file of l gets a base among the ones before it so that all together are smallest, and no way to a file is longer than depth.
  void tree(vector<u32> &l) {
    std::stable_sort(l.begin(), l.end(), [&](u32 a, u32 b) { return *f[a].key < *f[b].key; });
    const u32 W = 64;  // at most so many at once. The first one of the next lot is a file of the lot before, so that not every lot has to begin with a file that stands alone
    vector<u32> lot;
    for (size_t next = 0; next < l.size();) {
      if (next) {  // the one that serves the first new files best
        const size_t old = std::min<size_t>(12, lot.size()), few = std::min<size_t>(4, l.size() - next);
        vector<double> z(old * few);
        parallel(z.size(), [&](size_t q) {
          const File &b = f[lot[lot.size() - 1 - q / few]], &x = f[l[next + q % few]];
          z[q] = b.steps < depth ? std::min<double>(x.alone, zip_on(b.s, x.s, 3).size() + 24 + x.s.size() * price * (b.steps + 1)) : x.alone;
        });
        size_t best = 0;
        double bz = 1e30;
        for (size_t i = 0; i < old; i++)
          if (double y = std::accumulate(&z[i * few], &z[i * few] + few, 0.); y < bz) bz = y, best = i;
        lot = {lot[lot.size() - 1 - best]};
      }
      while (lot.size() < W && next < l.size()) lot.push_back(l[next++]);
      const u32 n = lot.size(), begin = f[lot[0]].steps;
      auto at = [&](u32 i) -> File & { return f[lot[i]]; };
      const double no = 1e30;
      vector<double> c(n * n, no);
      vector<std::pair<u32, u32>> job;
      for (u32 i = 0; i < n; i++)
        for (u32 j = 0; j < i; j++) {
          u32 d = i - j;
          auto alike = [&](File &x, u32 y) { return std::find(x.like.begin(), x.like.end(), y) != x.like.end(); };
          bool like = alike(at(i), lot[j]) || alike(at(j), lot[i]);
          if (!like && d > 8 && d != 12 && d != 16 && d != 24 && d != 32 && d != 48) continue;
          if (!like && d > 1 && at(i).alone > at(i).s.size() * .97) continue;  // packed already and nothing in common
          job.push_back({i, j});
        }
      parallel(job.size(), [&](size_t q) {
        auto [i, j] = job[q];
        c[i * n + j] = zip_on(at(j).s, at(i).s, 3).size() + 24;
      });
      // best[d][x][r]: x is at depth d and the files after it up to r hang below it, or stand alone behind it; the last branch begins at pick
      struct B {
        double z = 0;
        int pick = -1;
        bool alone = false;
      };
      auto dear = [&](u32 i, u32 d) { return at(i).s.size() * price * d; };  // a file at depth d
      vector<B> best((depth + 1) * n * (n + 1));
      auto B_ = [&](u32 d, u32 x, u32 r) -> B & { return best[(d * n + x) * (n + 1) + r]; };
      for (u32 len = 1; len < n; len++)
        for (u32 x = 0; x + len < n; x++)
          for (u32 d = 0; d <= depth; d++) {
            u32 r = x + len;
            B b;
            b.z = no;
            for (u32 m = x + 1; m <= r; m++) {
              double left = B_(d, x, m - 1).z, z = left + at(m).alone + B_(0, m, r).z;
              if (z < b.z) b = {z, int(m), true};
              if (d < depth && c[m * n + x] + dear(m, d + 1) < at(m).alone) {
                z = left + c[m * n + x] + dear(m, d + 1) + B_(d + 1, m, r).z;
                if (z < b.z) b = {z, int(m), false};
              }
            }
            B_(d, x, r) = b;
          }
      std::function<void(u32, u32, u32)> take = [&](u32 d, u32 x, u32 r) {
        if (r <= x) return;
        B b = B_(d, x, r);
        take(d, x, b.pick - 1);
        if (!b.alone) at(b.pick).base = lot[x], at(b.pick).in = at(x).in = true, at(b.pick).steps = d + 1;
        take(b.alone ? 0 : d + 1, b.pick, r);
      };
      take(begin, 0, n - 1);
    }
  }
};
}  // namespace dva
