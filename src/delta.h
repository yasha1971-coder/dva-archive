// delta.h: how a new tree is written as edits of its base, how two texts are compared, and how a frame is put together (writing side of frame.h).
#pragma once
#include "read.h"

namespace dva {
struct Tune {                                                  // sizes in bytes before zstd
  u32 blob = 192 << 10, tree = 24 << 10, commit = 64 << 10;    // frames of a new archive
  u32 tchain = 300 << 10, hop = 24 << 10;                       // the way from a tree to its first base
  u32 wnum = 16 << 10, wtext = 1024 << 10, gleast = 4 << 10, gone = 8 << 10, gcold = 4 << 10, gwarm = 16 << 10, gain = 300, gsmall = 64 << 10, gpow = 10;  // first packing of files: numbers and text in a frame; grouping (layout.h)
  u32 atext = 1024 << 10;  // an addition: new text in a frame; the last frame is packed anew until it is full
  u32 aslow = 192 << 10;   // a frame that is not full yet: above this size
  u32 twin = 4 << 10;      // files of one release with so much new text are compared with each other
  int afast = 17;          // this level
  double astep = 1.08;     // an addition: the price of one step more on the way to a binary file
  int adepth = 12;         // and the most steps
  double gtwin = 6;        // first packing: two groups with text from the same release save this part of what they share by lying together, in percent
  u32 gmost = 3072 << 10;  // first packing: a group that would be larger than this is not put together (0: no limit)
  int look = 96, wjoin = 24, wlong = 80, wpiece = 8, kin = 30, kinmost = 16;
  u32 kinmin = 1000;
  int gap = 20000, sample = 1024;
  double pstep = .003;   // binary files: the price of one step, as a part of the size of the file
  int pdepth = 12;  // binary files: most steps to a file (patch.h)
  int ashort = 48;  // an addition: a stretch of equal bytes between two edits is worth it from this length on
  int level = 19;
  bool small = false;  // pack --small
  void smaller() { small = true, gain = 1000, wnum = 64 << 10; }
  Tune(bool s = false) {
    if (s) smaller();
    if (const char *e = getenv("DVA_TUNE")) {
      string s(e);
      size_t a = 0;
      while (a < s.size()) {
        size_t q = s.find('=', a), z = std::min(s.find(',', a), s.size());
        string k = s.substr(a, q - a);
        double v = atof(s.c_str() + q + 1);
        a = z + 1;
        if (k == "blob") blob = v * 1024;
        else if (k == "tree") tree = v * 1024;
        else if (k == "commit") commit = v * 1024;
        else if (k == "tchain") tchain = v * 1024;
        else if (k == "hop") hop = v * 1024;
        else if (k == "wnum") wnum = v * 1024;
        else if (k == "wtext") wtext = v * 1024;
        else if (k == "atext") atext = v * 1024;
        else if (k == "aslow") aslow = v * 1024;
        else if (k == "twin") twin = v * 1024;
        else if (k == "afast") afast = v;
        else if (k == "astep") astep = v;
        else if (k == "adepth") adepth = v;
        else if (k == "gleast") gleast = v * 1024;
        else if (k == "gcold") gcold = v * 1024;
        else if (k == "gwarm") gwarm = v * 1024;
        else if (k == "gone") gone = v * 1024;
        else if (k == "gtwin") gtwin = v;
        else if (k == "gmost") gmost = v * 1024;
        else if (k == "gain") gain = v;
        else if (k == "gsmall") gsmall = v * 1024;
        else if (k == "gpow") gpow = v;
        else if (k == "look") look = v;
        else if (k == "wjoin") wjoin = v;
        else if (k == "gap") gap = v;
        else if (k == "kin") kin = v;
        else if (k == "kinmin") kinmin = v;
        else if (k == "kinmost") kinmost = v;
        else if (k == "wlong") wlong = v;
        else if (k == "wpiece") wpiece = v;
        else if (k == "level") level = v;
        else if (k == "ashort") ashort = v;
        else if (k == "pstep") pstep = v;
        else if (k == "pdepth") pdepth = v;
        else throw Error("unknown setting");
      }
    }
  }
  void adding() { wlong = 256, wpiece = small ? 16 : 24, wjoin = small ? 24 : 64; }  // an addition compares texts more coarsely: it has less time
  u32 fresh(int k) const { return k == TREE ? tree : k == COMMIT ? commit : blob; }
};

// ---- texts
struct Text {  // a text cut into lines (layout.h)
  string_view s;
  vector<u32> at;
  vector<u64> h;
  // Equal numbers are taken for equal lines, so every step has to spread every bit: pieces of packed programs differ in a few letters only, always the same distance apart
  // (the hash of the version before gave one number to "=setTimeout)return setTimeout(e,0);if((T===D||!T)&&" and the same with (C===S||!C); such a pack ended with a failed self-check)
  static u64 hash(const char *p, size_t n) {
    auto mix = [](u64 x) {
      x = (x ^ x >> 32) * 0xD6E8FEB86659FD93ull;
      x = (x ^ x >> 32) * 0x9E3779B97F4A7C15ull;
      return x ^ x >> 32;
    };
    u64 x = mix(n), y;
    while (n >= 8) {
      memcpy(&y, p, 8);
      x = mix(x ^ y);
      p += 8;
      n -= 8;
    }
    y = 0;
    memcpy(&y, p, n);
    return mix(x ^ y);
  }
  u32 lines() const { return h.size(); }
  u32 span(u32 a, u32 b) const { return at[b] - at[a]; }
};
struct Match {
  u32 a, b, n;
};
// equal stretches of lines: ends first, then again and again the longest stretch (in bytes) through a line that is not too frequent
struct Differ {
  const Text *A, *B;
  vector<Match> *out;
  vector<u32> head, next, cnt;
  void run(u32 a0, u32 a1, u32 b0, u32 b1) {
    u32 k = 0;
    while (a0 + k < a1 && b0 + k < b1 && A->h[a0 + k] == B->h[b0 + k]) k++;
    if (k) out->push_back({a0, b0, k});
    a0 += k;
    b0 += k;
    k = 0;
    while (a0 + k < a1 && b0 + k < b1 && A->h[a1 - 1 - k] == B->h[b1 - 1 - k]) k++;
    Match t{a1 - k, b1 - k, k};
    a1 -= k;
    b1 -= k;
    if (a0 < a1 && b0 < b1) {
      u32 bits = 4;
      while ((1u << bits) < (a1 - a0) * 2) bits++;
      head.assign(1u << bits, 0);
      if (next.size() < A->lines() + 1) next.resize(A->lines() + 1), cnt.resize(A->lines() + 1);
      auto slot = [&](u64 h) { return u32(h * 0x9E3779B97F4A7C15ull >> (64 - bits)); };
      for (u32 i = a1; i-- > a0;) {
        u32 s = slot(A->h[i]);
        next[i] = head[s];
        cnt[i] = 1 + (next[i] ? cnt[next[i] - 1] : 0);
        head[s] = i + 1;
      }
      Match best{0, 0, 0};
      u32 bl = 0;
      for (u32 j = b0; j < b1;) {
        u32 to = j + 1, p = head[slot(B->h[j])];
        if (p && cnt[p - 1] <= 48)
          for (; p; p = next[p - 1]) {
            u32 a = p - 1, b = j;
            if (A->h[a] != B->h[b]) continue;
            u32 s = 0, e = 1;
            while (a - s > a0 && b - s > b0 && A->h[a - s - 1] == B->h[b - s - 1]) s++;
            while (a + e < a1 && b + e < b1 && A->h[a + e] == B->h[b + e]) e++;
            u32 l = A->span(a - s, a + e);
            if (l > bl) bl = l, best = {a - s, b - s, s + e};
            to = std::max(to, b + e);
          }
        j = to;
      }
      if (bl) {
        run(a0, best.a, b0, best.b);
        out->push_back(best);
        run(best.a + best.n, a1, best.b + best.n, b1);
      }
    }
    if (t.n) out->push_back(t);
  }
};
// ---- trees
struct TreeOp {
  u32 keep, what;
  i64 v;
  Entry e;
};
struct TreeDelta {
  u32 base = 0;
  bool some = false, raw = false;
  vector<TreeOp> ops;
  string text;
  u64 bytes = 0;
};
inline string_view entry_name(const Entry &e) {
  string_view s(e.s, e.n);
  return s.substr(s.find(' ') + 1);
}
inline bool before(const Entry &a, const Entry &b) {
  string_view x = entry_name(a), y = entry_name(b);
  size_t n = std::min(x.size(), y.size());
  int c = memcmp(x.data(), y.data(), n);
  if (c) return c < 0;
  u8 p = n < x.size() ? x[n] : a.to == TREE ? '/' : 0, q = n < y.size() ? y[n] : b.to == TREE ? '/' : 0;
  return p < q;
}
inline TreeDelta tree_diff(const vector<Entry> &A, const vector<Entry> &B) {
  TreeDelta d;
  size_t i = 0, j = 0;
  u32 keep = 0;
  auto op = [&](u32 what, i64 v, const Entry &e) {
    d.ops.push_back({keep, what, v, e});
    keep = 0;
    d.bytes += what == 2 ? 4 + e.n : 2;
  };
  while (i < A.size() || j < B.size()) {
    bool same = i < A.size() && j < B.size() && A[i].n == B[j].n && !memcmp(A[i].s, B[j].s, A[i].n);
    if (same && (A[i].to < 0 ? !memcmp(A[i].s + A[i].n + 1, B[j].s + B[j].n + 1, 20) : A[i].ref == B[j].ref)) keep++, i++, j++;
    else if (same && A[i].to >= 0) op(0, i64(B[j].ref) - A[i].ref, B[j]), i++, j++;
    else if (j == B.size() || (i < A.size() && !before(B[j], A[i]))) op(1, 0, A[i]), i++;
    else op(2, 0, B[j]), j++;
  }
  return d;
}

// ---- a frame being filled; can go on from a frame that is already in the archive
struct Cols {
  int kind;
  u32 n = 0;
  string c[8];
  i64 last[KINDS] = {}, tree = 0, time = 0;
  std::unordered_map<string, u32> who;
  Cols(int k) : kind(k) {}
  Cols(const Frame &f) : kind(f.kind), n(f.n), tree(f.tree), time(f.time) {
    for (int i = 0; i < columns(kind); i++) c[i] = f.col[i];
    memcpy(last, f.last, sizeof last);
    for (auto &w : f.who) who.emplace(string(w), who.size() + 1);
  }
  u64 size() const {
    u64 z = 0;
    for (auto &x : c) z += x.size();
    return z;
  }
  string raw() const {
    string s;
    for (int i = 0; i < columns(kind); i++) putv(s, c[i].size());
    for (int i = 0; i < columns(kind); i++) s += c[i];
    return s;
  }
  void add(const TreeDelta &d, bool late = false) {  // late: added to a finished archive, every reference is written against the one before it
    putv(c[T_HEAD], d.base);
    n++;
    if (d.raw) {
      putv(c[T_HEAD], d.text.size() * 2 + 1);
      c[T_NAME] += d.text;
      return;
    }
    putv(c[T_HEAD], d.ops.size() * 2);
    for (auto &o : d.ops) {
      putv(c[T_OP], late ? u64(o.keep) * 4 + (o.what == 0 && o.e.to == TREE ? 3 : o.what) : u64(o.keep) * 3 + o.what);
      if (o.what == 0) {
        if (late) putv(c[T_REF], zz(i64(o.e.ref) - last[o.e.to] - 1)), last[o.e.to] = o.e.ref;
        else putv(c[T_REF], zz(o.v));
      }
      if (o.what != 2) continue;
      c[T_NAME].append(o.e.s, o.e.n);
      c[T_NAME] += '\0';
      if (o.e.to < 0) c[T_NAME].append(o.e.s + o.e.n + 1, 20);
      else {
        putv(c[T_REF], zz(i64(o.e.ref) - last[o.e.to] - late));
        last[o.e.to] = o.e.ref;
      }
    }
  }
  void person(string_view s) {
    auto r = who.emplace(string(s), who.size() + 1);
    if (r.second) {
      putv(c[C_WHO], 0);
      c[C_PEOPLE] += s;
      c[C_PEOPLE] += '\n';
    } else putv(c[C_WHO], r.first->second);
  }
  void add(const Commit &m, u32 number) {
    n++;
    if (m.raw) {
      putv(c[C_HEAD], m.text.size() * 2 + 1);
      c[C_TEXT] += m.text;
      return;
    }
    const Person &a = m.author, &b = m.committer;
    bool same = a.name == b.name && a.time == b.time && a.zone == b.zone;
    putv(c[C_HEAD], m.parents.size() * 4 + same * 2);
    putv(c[C_TREE], zz(i64(m.tree) - tree));
    tree = m.tree;
    for (u32 p : m.parents) putv(c[C_PARENT], number - p);
    person(a.name);
    putv(c[C_TIME], zz(a.time - time));
    time = a.time;
    putv(c[C_TIME], zz(a.zone));
    if (!same) person(b.name), putv(c[C_TIME], zz(b.time - a.time)), putv(c[C_TIME], zz(b.zone));
    c[C_TEXT] += m.text;
    c[C_TEXT] += '\0';
  }
};
inline string zip(string_view s, int level) {
  static thread_local std::unique_ptr<ZSTD_CCtx, size_t (*)(ZSTD_CCtx *)> own(ZSTD_createCCtx(), ZSTD_freeCCtx);
  ZSTD_CCtx *c = own.get();
  ZSTD_CCtx_reset(c, ZSTD_reset_session_and_parameters);
  ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, level);
  ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 1);
  string r(ZSTD_compressBound(s.size()), 0);
  size_t k = ZSTD_compress2(c, &r[0], r.size(), s.data(), s.size());
  need(!ZSTD_isError(k), "zstd failed");
  r.resize(k);
  return r;
}
}  // namespace dva
