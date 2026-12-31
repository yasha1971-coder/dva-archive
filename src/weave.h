// weave.h: files of the first packing (FORMAT.md, parts 4a and 5a). A family = all versions of one file woven into one sequence of blocks; every block lies once in the text space.
#pragma once
#include "frame.h"

namespace dva {
enum { W_BASE, W_FAM, W_PART, W_SET, W_RUN, W_LEN, WC };
struct Weave {
  u32 first, n;
  Mem mem;
  string_view raw, col[WC];
  struct Fam {
    u32 obj, n, part, parts, sets, set, set_n, run, run_n, len, len_n;
  };  // first object, objects; first part, parts; number of sets; places and lengths of its bytes in the columns SET, RUN, LEN
  struct Part {
    u64 at, end;
  };  // the family's own stretch of the text space
  vector<Fam> fam;
  vector<Part> part;
  // what select() leaves behind
  struct Sel {
    u32 part;
    bool on;
  };

  Weave(u32 f, u32 cnt, string_view zipped) : first(f), n(cnt) {
    raw = unzip(zipped, mem);
    In r(raw);
    u64 z[WC];
    for (int i = 0; i < WC; i++) z[i] = r.v();
    for (int i = 0; i < WC; i++) col[i] = r.take(z[i]);
    need(r.p == r.e, "bad frame");
    vector<u64> base;
    In b(col[W_BASE]), h(col[W_FAM]), p(col[W_PART]);
    u64 at = 0;
    while (b.p < b.e) base.push_back(at += b.v());
    u32 obj = 0;
    u64 s = 0, q = 0, l = 0;
    while (h.p < h.e) {
      Fam m;
      m.obj = obj;
      m.n = h.v32();
      need(m.n && m.n <= n - obj, "bad family");
      obj += m.n;
      m.part = part.size();
      m.parts = h.v32();
      m.sets = h.v32();
      m.set = s, m.run = q, m.len = l;
      s += m.set_n = h.v32();
      q += m.run_n = h.v32();
      l += m.len_n = h.v32();
      need(s <= z[W_SET] && q <= z[W_RUN] && l <= z[W_LEN] && m.sets <= m.set_n, "bad family");
      u32 g = 0;
      for (u32 i = 0; i < m.parts; i++) {
        g += p.v32();
        need(g < base.size(), "bad part");
        u64 k = p.v();
        need(k < 1ull << 40, "bad part");
        part.push_back({base[g], base[g] + k});
        base[g] += k;
        g++;
      }
      fam.push_back(m);
    }
    need(obj == n && p.p == p.e && s == z[W_SET] && q == z[W_RUN] && l == z[W_LEN], "bad frame");
  }
  struct Hit {
    u64 at;
    u32 n, part;
  };  // place in the text space, bytes, part of the family
  struct Work {  // room, used again and again; every thread has its own
    vector<Sel> sel;
    vector<u64> cur;
    std::unique_ptr<Hit[]> hits;
    size_t room = 0;
  };
  const Fam &family(u32 x) const { return fam[std::upper_bound(fam.begin(), fam.end(), x, [](u32 a, const Fam &f) { return a < f.obj; }) - fam.begin() - 1]; }
  // blocks of object x, in order; returns their number and its family
  size_t blocks(u32 x, const Fam *&of, Work &work) const {
    auto &sel = work.sel;
    auto &cur = work.cur;
    auto &hits = work.hits;
    need(x < n, "bad reference");
    const Fam &m = family(x);
    of = &m;
    u32 t = x - m.obj;
    In s(col[W_SET].substr(m.set, m.set_n));
    sel.resize(m.sets);
    for (auto &y : sel) {
      y.part = s.v32();
      need(y.part < m.parts, "bad set");
      y.on = false;
      u64 a = s.v32();
      for (;;) {  // versions the set is in: from a on, k of them (0: up to the last one), then a gap (0: no more)
        u32 k = s.v32();
        if (!k) {
          y.on |= t >= a;
          break;
        }
        y.on |= t >= a && t < a + k;
        a += k;
        u32 g = s.v32();
        if (!g) break;
        a += g;
      }
    }
    need(s.p == s.e, "bad set");
    cur.resize(m.parts);
    for (u32 j = 0; j < m.parts; j++) cur[j] = part[m.part + j].at;
    if (work.room < m.run_n + 1ull) hits.reset(new Hit[work.room = m.run_n * 2ull + 1024]);
    Hit *o = hits.get(), *o0 = o;
    const u8 *r = (const u8 *)col[W_RUN].data() + m.run, *re = r + m.run_n, *l = (const u8 *)col[W_LEN].data() + m.len, *le = l + m.len_n;
    if (m.run_n) {
      need(m.len_n && re[-1] < 128 && le[-1] < 128, "bad block");  // so no number runs over the end
      auto num = [](const u8 *&p) {
        u32 v = *p++;
        if (v < 128) return v;
        v &= 127;
        for (int k = 7;; k += 7) {
          u32 b = *p++;
          need(k < 28 || b < 8, "number too large");
          v |= (b & 127) << k;
          if (b < 128) return v;
        }
      };
      const u32 sets = m.sets;
      while (r < re) {
        u32 k = num(r);
        need(k < sets && l < le, "bad block");
        u32 z = num(l);
        const Sel y = sel[k];
        u64 a = cur[y.part];
        cur[y.part] = a + z;
        *o = {a, z, y.part};
        o += y.on;
      }
    }
    need(l == le, "bad block");
    for (u32 j = 0; j < m.parts; j++) need(cur[j] == part[m.part + j].end, "bad part");
    return o - o0;
  }
};

// Files that were added to a finished archive (FORMAT.md, part 5b): each one is written as edits of an earlier file; new bytes lie in the text space one after another.
struct Edits {
  enum { HEAD, KEEP, DEL, INS, START, EC };
  struct Hunk {
    u32 keep, del, ins;
  };
  struct One {
    u32 base, hunk;  // number of its base (its own number: none), its first edit
    u64 text;        // place of its first new byte
  };
  u32 first, n;
  vector<Hunk> h;
  vector<One> one;  // n + 1 of them
  string col[EC];   // for the writer, who goes on filling the frame
  u64 end = 0;      // place behind the last new byte
  Edits(u32 f, u32 cnt, string_view zipped) : first(f), n(cnt) {
    Mem mem;
    In r(unzip(zipped, mem)), c[EC];
    u64 z[EC];
    for (u64 &x : z) x = r.v();
    for (int i = 0; i < EC; i++) c[i] = In(string_view(col[i] = string(r.take(z[i]))));
    need(r.p == r.e && n <= z[HEAD], "bad frame");
    end = c[START].v();
    need(end < 1ull << 60, "bad frame");
    for (u32 i = 0; i < n; i++) {
      u32 d = c[HEAD].v32(), k = c[HEAD].v32();
      need(d <= first + i, "bad base");
      one.push_back({first + i - d, u32(h.size()), end});
      while (k--) {
        Hunk y;
        y.keep = c[KEEP].v32();
        y.del = c[DEL].v32();
        y.ins = c[INS].v32();
        end += y.ins;
        h.push_back(y);
      }
    }
    one.push_back({0, u32(h.size()), end});
    for (auto &x : c) need(x.p == x.e, "bad frame");
  }
};
}  // namespace dva
