// frame.h: what lies inside one frame after zstd (FORMAT.md, parts 5, 6, 7). Reading only.
#pragma once
#include "base.h"
#define ZSTD_STATIC_LINKING_ONLY
#define ZSTD_DISABLE_DEPRECATE_WARNINGS
#include "zstd.h"

namespace dva {
enum Kind { COMMIT, TREE, BLOB, TAG, KINDS, TEXT = KINDS, SPACES };  // TEXT: the text space of the first packing, "numbers" are places in it
static const char *const KNAME[KINDS] = {"commit", "tree", "blob", "tag"};
enum { LC = 6, TC = 4, CC = 7 };  // number of columns: texts, trees, commits
enum { L_HEAD, L_KEEP, L_DEL, L_INS, L_TRIM, L_TEXT };
enum { T_HEAD, T_OP, T_REF, T_NAME };
enum { C_HEAD, C_TREE, C_PARENT, C_WHO, C_TIME, C_PEOPLE, C_TEXT };
inline int columns(int kind) { return kind == TREE ? TC : kind == COMMIT ? CC : LC; }

struct Line {
  const char *p;
  u32 n;
};
struct Entry {
  const char *s;
  u32 n;
  u32 ref;
  int to;
};                                            // s, n: "mode name"; to: TREE, BLOB or -1 (SHA follows the name's zero byte)
inline int target(const char *s, size_t n) {  // what a tree entry points to, by its octal mode
  u32 m = 0;
  size_t i = 0;
  while (i < n && s[i] >= '0' && s[i] <= '7' && i < 8) m = m * 8 + (s[i++] - '0');
  need(i && i < n && s[i] == ' ', "bad tree entry");
  return m == 040000 ? TREE : m == 0160000 ? -1 : BLOB;
}
struct Person {
  string_view name;
  i64 time = 0, zone = 0;
};
struct Commit {
  bool raw = false;
  u32 tree = 0;
  vector<u32> parents;
  Person author, committer;
  string_view text;
};
inline string zone_text(i64 z) {
  char b[24];
  snprintf(b, sizeof b, "%c%04lld", z < 0 ? '-' : '+', (long long)(z < 0 ? -z : z));
  return b;
}

// memory that is not cleared first
struct Mem {
  vector<std::unique_ptr<char[]>> keep;
  char *p = nullptr, *e = nullptr;
  char *get(size_t k) {
    k = (k + 15) & ~size_t(15);
    if (size_t(e - p) < k) {
      size_t z = std::max<size_t>(k, 16384);
      keep.emplace_back(new char[z]);
      p = keep.back().get();
      e = p + z;
    }
    char *r = p;
    p += k;
    return r;
  }
};
// room for large texts. From 1 MiB on in large pages where the system has them: they are quicker to get than many small ones
struct Room {
  struct Piece {
    void *p;
    size_t n;
  };
  vector<Piece> l;
  vector<std::unique_ptr<char[]>> small;
  Room() {}
  Room(Room &&o) { swap(o); }
  Room &operator=(Room &&o) {
    swap(o);
    return *this;
  }
  void swap(Room &o) { l.swap(o.l), small.swap(o.small); }
  ~Room() {
    for (auto &x : l) munmap(x.p, x.n);
  }
  void drop(char *q) {  // gives the last piece back
    if (small.size() && small.back().get() == q) return small.pop_back();
    munmap(l.back().p, l.back().n);
    l.pop_back();
  }
  char *get(size_t n) {
    const size_t big = 2 << 20;
    if (n < big / 2) {
      small.emplace_back(new char[n]);
      return small.back().get();
    }
    size_t z = (n + big - 1) / big * big + big;
    void *p = mmap(nullptr, z, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    need(p != MAP_FAILED, "out of memory");
    l.push_back({p, z});
    char *q = (char *)((size_t(p) + big - 1) / big * big);
    madvise(q, z - big, MADV_HUGEPAGE);
    return q;
  }
};
inline u64 full_size(string_view z) {
  u64 n = ZSTD_getFrameContentSize(z.data(), z.size());
  need(n < 1ull << 32 && n <= z.size() * 40000ull + 1024, "bad frame");
  return n;
}
inline ZSTD_DCtx *unzipper() {
  static thread_local std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx *)> c(ZSTD_createDCtx(), ZSTD_freeDCtx);
  return c.get();
}
inline void unzip_to(string_view z, char *r, u64 n) {
  size_t k = ZSTD_decompressDCtx(unzipper(), r, n, z.data(), z.size());
  need(!ZSTD_isError(k) && k == n, "frame damaged");
}
// only as many blocks of the frame as it takes to have the first want bytes; returns how many there are. The checksum is behind the last block
inline u64 unzip_part(string_view z, char *r, u64 n, u64 want) {
  if (want >= n) {
    unzip_to(z, r, n);
    return n;
  }
  ZSTD_DCtx *c = unzipper();
  need(!ZSTD_isError(ZSTD_decompressBegin(c)), "zstd failed");
  u64 got = 0;
  size_t p = 0;
  while (got < want) {
    size_t k = ZSTD_nextSrcSizeToDecompress(c);
    need(k && k <= z.size() - p, "frame damaged");
    size_t w = ZSTD_decompressContinue(c, r + got, n - got, z.data() + p, k);
    need(!ZSTD_isError(w), "frame damaged");
    got += w;
    p += k;
  }
  return got;
}
inline string_view unzip(string_view z, Mem &m) {
  u64 n = full_size(z);
  char *r = m.get(n);
  unzip_to(z, r, n);
  return {r, n};
}
// starts of all lines of s, then its size; returns the number of lines
inline u32 line_starts(string_view s, u32 *v) {
  const char *p = s.data();
  size_t n = s.size(), i = 0;
  u32 *o = v;
  *o++ = 0;
#ifdef __x86_64__
  const __m128i q = _mm_set1_epi8('\n');
  for (; i + 64 <= n; i += 64) {
    u64 m = 0;
    for (int k = 0; k < 4; k++)
      m |= u64(u32(_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + i + 16 * k)), q)))) << 16 * k;
    while (m) {
      *o++ = i + __builtin_ctzll(m) + 1;
      m &= m - 1;
    }
  }
#endif
  for (; i < n; i++)
    if (p[i] == '\n') *o++ = i + 1;
  return o - v - 1;
}

// An unpacked frame. Its numbers are read only as far as the wanted object: ready(i)
struct Frame {
  int kind;
  u32 first, n;
  Mem mem;
  string_view raw, col[8];
  In in[8];
  u32 have = 0;  // have: objects whose numbers are read
  // names of lines: below EXTRA the lines of the text column, from EXTRA on joined lines, from OUTER on lines of texts of other frames
  static const u32 EXTRA = 1u << 31, OUTER = 3u << 30;
  // of every object: distance to the base (0: none), flag (no newline at the end; raw tree), first hunk or operation (at[i + 1]: end), first text line
  std::unique_ptr<u32[]> dists, at, lits;
  u32 dist(u32 i) const { return dists[i] & ~EXTRA; }
  bool flag(u32 i) const { return dists[i] >> 31; }
  struct Hunk {
    u32 keep, del, ins, pre, suf;
  };
  struct Op {
    u32 v;
    int32_t d;
  };  // v = keep * 3 + what; what: 0 new reference (d: change), 1 delete, 2 insert (d: number of the insert)
  struct Join {
    u32 a, l, z, pre, suf, made;
  };  // a line made of the start of line a, literal line l and the end of line z; put together only when asked for
  struct Outer {
    u32 id, n;
    const char *p;
    const u32 *ls;
  };
  vector<Hunk> h;
  std::unique_ptr<Op[]> ops;
  u32 nops = 0;
  std::unique_ptr<u32[]> ls;
  u32 total = 0, lit = 0;
  vector<Join> extra;
  vector<Line> made;
  vector<Outer> outer;
  vector<Entry> ins;
  vector<Commit> cm;
  vector<string_view> who;
  i64 last[KINDS] = {}, tree = 0, time = 0;

  Frame(int k, u32 f, u32 cnt, string_view zipped) : kind(k), first(f), n(cnt) {
    raw = unzip(zipped, mem);
    In r(raw);
    int c = columns(kind);
    u64 z[8];
    for (int i = 0; i < c; i++) z[i] = r.v();
    for (int i = 0; i < c; i++) in[i] = In(col[i] = r.take(z[i]));
    need(r.p == r.e, "bad frame");
    if (kind == COMMIT) return;
    need(n <= col[0].size(), "bad frame");
    dists.reset(new u32[n]);
    at.reset(new u32[n + 1]);
    if (kind == TREE) ops.reset(new Op[col[T_OP].size() + n]);
    else {
      lits.reset(new u32[n]);
      need(col[L_TEXT].empty() || col[L_TEXT].back() == '\n', "bad text column");
      ls.reset(new u32[col[L_TEXT].size() + 1]);
      total = line_starts(col[L_TEXT], ls.get());
      h.reserve(col[L_KEEP].size());
    }
  }
  void ready(u32 i) {
    need(i < n, "bad reference");
    if (i < have) return;
    if (kind == TREE) trees(i + 1);
    else if (kind == COMMIT) commits(i + 1);
    else texts(i + 1);
  }

  u32 add_outer(char *m, u64 z, u32 lines_n) {  // a text of another frame, copied to m with room for its line starts behind it
    u32 *q = (u32 *)((size_t(m + z) + 3) & ~size_t(3));
    need(line_starts({m, z}, q) == lines_n, "bad line count");
    u32 id = outer.size() ? outer.back().id + outer.back().n : OUTER;
    need(lines_n < ~0u - id, "too many lines");
    outer.push_back({id, lines_n, m, q});
    return id;
  }
  Line lit_line(u32 i) const { return {col[L_TEXT].data() + ls[i], ls[i + 1] - ls[i]}; }
  const Outer &outer_of(u32 i) const {
    size_t k = outer.size() - 1;
    while (outer[k].id > i) k--;
    return outer[k];
  }
  Line line(u32 i) {  // text of a line
    if (i < EXTRA) return lit_line(i);
    if (i >= OUTER) {
      auto &q = outer_of(i);
      i -= q.id;
      return {q.p + q.ls[i], q.ls[i + 1] - q.ls[i]};
    }
    if (u32 m = extra[i - EXTRA].made) return made[m - 1];
    vector<u32> todo{i};
    while (todo.size()) {  // the lines it is made of may be joined lines too
      Join &j = extra[todo.back() - EXTRA];
      Line A{}, Z{}, L = lit_line(j.l);
      auto wait = [&](u32 x) { return x >= EXTRA && x < OUTER && !extra[x - EXTRA].made; };
      if (j.pre && wait(j.a)) {
        todo.push_back(j.a);
        continue;
      }
      if (j.suf && wait(j.z)) {
        todo.push_back(j.z);
        continue;
      }
      if (j.pre) A = line(j.a), need(j.pre < A.n, "bad trim");
      if (j.suf) Z = line(j.z), need(j.suf <= Z.n, "bad trim");
      u32 l = j.suf ? L.n - 1 : L.n;
      char *m = mem.get(j.pre + l + j.suf);
      if (j.pre) memcpy(m, A.p, j.pre);
      memcpy(m + j.pre, L.p, l);
      if (j.suf) memcpy(m + j.pre + l, Z.p + Z.n - j.suf, j.suf);
      made.push_back({m, j.pre + l + j.suf});
      j.made = made.size();
      todo.pop_back();
    }
    return made[extra[i - EXTRA].made - 1];
  }

  u32 head(In &H, bool &flag) {
    u32 d = H.v32();
    need(d <= first + have, "bad base");
    u32 c = H.v32();
    flag = c & 1;
    dists[have] = d | u32(flag) << 31;
    return c >> 1;
  }
  void texts(u32 upto) {
    In H = in[L_HEAD], K = in[L_KEEP], D = in[L_DEL], I = in[L_INS], T = in[L_TRIM];
    u64 l = lit;
    for (; have < upto; have++) {
      bool nonl;
      u32 c = head(H, nonl);
      at[have] = h.size();
      lits[have] = l;
      while (c--) {
        Hunk y;
        y.keep = K.v32();
        y.del = D.v32();
        y.ins = I.v32();
        y.pre = y.suf = 0;
        if (y.del && y.ins) y.pre = T.v32(), y.suf = T.v32();
        l += y.ins;
        h.push_back(y);
      }
    }
    at[have] = h.size();
    in[L_HEAD] = H;
    in[L_KEEP] = K;
    in[L_DEL] = D;
    in[L_INS] = I;
    in[L_TRIM] = T;
    need(have < n ? l <= total : l == total, "bad line count");
    lit = l;
  }
  void trees(u32 upto) {
    In H = in[T_HEAD], O = in[T_OP], R = in[T_REF], N = in[T_NAME];
    Op *w = ops.get() + nops;
    for (; have < upto; have++) {
      bool raw_;
      u32 c = head(H, raw_);
      at[have] = w - ops.get();
      if (raw_) {
        need(!dists[have] || dists[have] == EXTRA, "bad tree");
        string_view t = N.take(c);
        *w++ = {2, int32_t(ins.size())};
        ins.push_back({t.data(), u32(t.size()), 0, -1});
        continue;
      }
      while (c--) {
        u32 v = O.v32(), what = v % 3;
        int32_t d = 0;
        if (what == 0) {
          i64 x = unzz(R.v());
          d = x;
          need(d == x, "bad reference");
        } else if (what == 2) {
          string_view s = N.until(0);
          Entry e{s.data(), u32(s.size()), 0, target(s.data(), s.size())};
          if (e.to < 0) N.take(20);
          else {
            last[e.to] += unzz(R.v());
            need(last[e.to] >= 0 && last[e.to] < 1ll << 31, "bad reference");
            e.ref = last[e.to];
          }
          d = ins.size();
          ins.push_back(e);
        }
        *w++ = {v, d};
      }
    }
    nops = w - ops.get();
    at[have] = nops;
    in[T_HEAD] = H;
    in[T_OP] = O;
    in[T_REF] = R;
    in[T_NAME] = N;
  }
  void commits(u32 upto) {
    In &H = in[C_HEAD], &T = in[C_TREE], &P = in[C_PARENT], &W = in[C_WHO], &Z = in[C_TIME], &N = in[C_PEOPLE], &X = in[C_TEXT];
    cm.reserve(upto);
    auto person = [&] {
      u32 k = W.v32();
      if (!k) {
        who.push_back(N.until('\n'));
        return who.back();
      }
      need(k <= who.size(), "bad person");
      return who[k - 1];
    };
    for (; have < upto; have++) {
      Commit c;
      u32 f = H.v32();
      if (f & 1) {
        c.raw = true;
        c.text = X.take(f >> 1);
        cm.push_back(c);
        continue;
      }
      tree += unzz(T.v());
      need(tree >= 0 && tree < 1ll << 31, "bad reference");
      c.tree = tree;
      for (u32 k = f >> 2; k--;) {
        u32 d = P.v32();
        need(d && d <= first + have, "bad parent");
        c.parents.push_back(first + have - d);
      }
      c.author.name = person();
      time += unzz(Z.v());
      c.author.time = time;
      c.author.zone = unzz(Z.v());
      if (f & 2) c.committer = c.author;
      else {
        c.committer.name = person();
        c.committer.time = time + unzz(Z.v());
        c.committer.zone = unzz(Z.v());
      }
      c.text = X.until(0);
      cm.push_back(std::move(c));
    }
  }
};
}  // namespace dva
