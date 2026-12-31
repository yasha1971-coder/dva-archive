// layout.h: the first packing of files. All versions of a file are woven into one sequence of lines, neighbouring lines with the same life become blocks,
// and blocks that are needed by the same commits are laid side by side, so that a version unpacks little beside its own text.
#pragma once
#include "delta.h"
#include <cmath>

namespace dva {
typedef vector<u64> Bits;  // a set of commits
struct LifeSet {
  vector<std::pair<u32, u32>> in;  // versions of the family it is in: [from, to)
  Bits by;                         // commits that need it
  u32 cls = 0;
};
struct Block {
  u32 set, n, e0, e1;
};  // set, bytes, its lines in Family::e
struct Family {
  vector<u32> objs;
  vector<Block> blocks;
  vector<LifeSet> sets;
  vector<string_view> e;
};
// Lines of a text as they are, the last one with or without a newline; a long line is cut behind ; { } , and space into pieces of piece bytes or more.
inline Text exact(string_view s, u32 longer, u32 piece) {
  Text t;
  t.s = s;
  vector<u32> l(std::count(s.begin(), s.end(), '\n') + 2);
  u32 n = line_starts(s, l.data());
  if (s.size() && s.back() != '\n') l[++n] = s.size();
  t.at.reserve(n + 1);
  t.at.push_back(0);
  for (u32 i = 0; i < n; i++) {
    if (l[i + 1] - l[i] > longer)
      for (u32 p = l[i] + piece; p + piece < l[i + 1]; p++) {
        char c = s[p - 1];
        if (c == ';' || c == '{' || c == '}' || c == ',' || c == ' ') t.at.push_back(p), p += piece - 1;
      }
    t.at.push_back(l[i + 1]);
  }
  n = t.at.size() - 1;
  t.h.reserve(n);
  for (u32 i = 0; i < n; i++) t.h.push_back(Text::hash(s.data() + t.at[i], t.at[i + 1] - t.at[i]));
  return t;
}
struct Weaver {
  const Tune &T;
  struct Ent {
    const char *p;
    u32 n;
    u64 h;
    u32 set;
  };
  struct Set {
    u32 prev, t;
    Bits by;
  };
  vector<Ent> pool;
  vector<u32> ord;
  vector<Set> sets{{0, 0, {}}};  // number 0: nothing
  explicit Weaver(const Tune &t) : T(t) {}
  static void merge(Bits &a, const Bits &b) {
    if (a.size() < b.size()) a.resize(b.size());
    for (size_t i = 0; i < b.size(); i++) a[i] |= b[i];
  }
  vector<Match> matches(const Text &A, const Text &B, u32 b0, u32 b1) {
    vector<Match> m, g;
    Differ x;
    x.A = &A;
    x.B = &B;
    x.out = &m;
    x.run(0, A.lines(), b0, b1);
    for (auto &y : m)
      if (g.size() && g.back().a + g.back().n == y.a && g.back().b + g.back().n == y.b) g.back().n += y.n;
      else g.push_back(y);
    return g;
  }
  // d: texts; by: commits of every text; parent: its base in the family, -1 if none
  void run(const vector<string_view> &d, const vector<const Bits *> &by, const vector<int> &parent, Family &out) {
    u32 nv = d.size();
    vector<Text> x(nv);
    vector<vector<u32>> ln(nv);
    vector<u32> pos, got, ext, stamp;
    vector<u64> tab;
    for (u32 t = 0; t < nv; t++) {
      x[t] = exact(d[t], T.wlong, T.wpiece);
      const Text &B = x[t];
      u32 nb = B.lines();
      got.assign(nb, ~0u);
      if (t) {  // the most similar of the last versions is the base
        size_t z = 16;
        while (z < nb * 2) z *= 2;
        tab.assign(z, 0);
        for (u64 h : B.h) {
          size_t i = h & (z - 1);
          while (tab[i] && tab[i] != h) i = (i + 1) & (z - 1);
          tab[i] = h;
        }
        i64 best = -1, bs = -1;
        auto look = [&](i64 j) {
          if (j < 0 || j >= t || j == best) return;
          const Text &A = x[j];
          i64 s = 0;
          for (u32 k = 0; k < A.lines(); k++) {
            size_t i = A.h[k] & (z - 1);
            while (tab[i] && tab[i] != A.h[k]) i = (i + 1) & (z - 1);
            if (tab[i]) s += A.span(k, k + 1);
            else s -= A.span(k, k + 1) / 4;
          }
          if (s > bs) bs = s, best = j;
        };
        look(parent[t]);
        for (u32 j = t; j-- && t - j <= u32(T.look);) look(j);
        pos.resize(pool.size());
        for (u32 i = 0; i < ord.size(); i++) pos[ord[i]] = i;
        if (best >= 0) {
          auto m = matches(x[best], B, 0, nb);
          for (auto &y : m) {
            bool edge = (!y.a && !y.b) || (y.a + y.n == x[best].lines() && y.b + y.n == nb);
            if (!edge && int(B.span(y.b, y.b + y.n)) <= T.wjoin) continue;
            for (u32 i = 0; i < y.n; i++) got[y.b + i] = ln[best][y.a + i];
          }
        }
        // lines that are not in the base may have been there before: look among the dead ones at the same place
        for (u32 b0 = 0; b0 < nb;) {
          if (got[b0] != ~0u) {
            b0++;
            continue;
          }
          u32 b1 = b0;
          while (b1 < nb && got[b1] == ~0u) b1++;
          u32 lo = b0 ? pos[got[b0 - 1]] + 1 : 0, hi = b1 < nb ? pos[got[b1]] : ord.size();
          if (hi > lo && hi - lo <= u32(T.gap)) {
            Text A;
            A.at.push_back(0);
            for (u32 i = lo; i < hi; i++) A.h.push_back(pool[ord[i]].h), A.at.push_back(A.at.back() + pool[ord[i]].n);
            for (auto &y : matches(A, B, b0, b1)) {
              if (int(B.span(y.b, y.b + y.n)) <= T.wjoin) continue;
              for (u32 i = 0; i < y.n; i++) got[y.b + i] = ord[lo + y.a + i];
            }
          }
          b0 = b1;
        }
      }
      // sets: every line that is in this version goes from its set to the same one with t added
      ext.resize(sets.size());
      stamp.resize(sets.size(), 0);
      auto next = [&](u32 s) {
        if (s < ext.size() && stamp[s] == t + 1) return ext[s];
        u32 r = sets.size();
        Set y{s, t, sets[s].by};
        merge(y.by, *by[t]);
        sets.push_back(std::move(y));
        if (s < ext.size()) ext[s] = r, stamp[s] = t + 1;
        return r;
      };
      vector<u32> w;
      w.reserve(ord.size() + nb);
      u32 at = 0;
      for (u32 b = 0; b < nb; b++) {
        if (got[b] != ~0u) {
          u32 p = pos[got[b]];
          need(p >= at, "weave out of order");
          w.insert(w.end(), ord.begin() + at, ord.begin() + p + 1);
          at = p + 1;
          pool[got[b]].set = next(pool[got[b]].set);
        } else {
          got[b] = pool.size();
          pool.push_back({B.s.data() + B.at[b], B.span(b, b + 1), B.h[b], next(0)});
          w.push_back(got[b]);
        }
      }
      w.insert(w.end(), ord.begin() + at, ord.end());
      ord.swap(w);
      ln[t] = got;
    }
    vector<u32> name(sets.size(), ~0u);
    for (u32 q : ord) {
      const Ent &y = pool[q];
      if (name[y.set] == ~0u) {
        name[y.set] = out.sets.size();
        LifeSet l;
        l.by = std::move(sets[y.set].by);
        for (u32 s = y.set; s; s = sets[s].prev)
          if (l.in.size() && l.in.back().first == sets[s].t + 1) l.in.back().first--;
          else l.in.push_back({sets[s].t, sets[s].t + 1});
        std::reverse(l.in.begin(), l.in.end());
        out.sets.push_back(std::move(l));
      }
      u32 s = name[y.set];
      bool fresh = out.blocks.empty() || out.blocks.back().set != s;
      if (fresh) out.blocks.push_back({s, 0, u32(out.e.size()), 0});
      if (fresh || out.e.back().data() + out.e.back().size() != y.p) out.e.push_back({y.p, 0});
      out.e.back() = {out.e.back().data(), out.e.back().size() + y.n};
      Block &k = out.blocks.back();
      need(y.n < (1u << 31) - k.n, "text too long");
      k.n += y.n;
      k.e1 = out.e.size();
    }
  }
};

// Which blocks lie together. First a decision tree over "does commit c need it" makes many small parts; then parts are put together, the best pair
// first, as long as the archive bytes that a pair saves are worth the bytes that versions unpack for nothing.
struct Grouper {
  const Tune &T;
  u32 commits;
  struct Cls {
    Bits by;
    u64 z = 0;
    u32 group = 0;
  };
  vector<Cls> c;
  std::unordered_map<string, u32> known;
  u32 groups = 0;
  Grouper(const Tune &t, u32 n) : T(t), commits(n) {}
  u32 add(const Bits &b, u64 z) {
    auto i = known.emplace(string((const char *)b.data(), b.size() * 8), u32(c.size()));
    if (i.second) c.push_back({b, 0, 0});
    c[i.first->second].z += z;
    return i.first->second;
  }
  struct Node {
    vector<u32> l;
    std::unique_ptr<Node> a, b;
    double cost = 0;  // bytes unpacked by all commits together, every group with its price
  };
  vector<double> w;  // weight of a commit: what matters is the unpacked size against the size of the version itself. 1 on average
  void weigh() {
    vector<double> z(commits);
    double all = 0, k = 0;
    for (auto &x : c)
      for (u32 i = 0; i < commits; i++)
        if (x.by[i / 64] >> i % 64 & 1) z[i] += x.z;
    for (double y : z) all += y;
    all /= commits;
    w.resize(commits);
    for (u32 i = 0; i < commits; i++) k += w[i] = std::pow(1 / (z[i] + T.gsmall), T.gpow / 10.);
    for (double &y : w) y *= commits / k;
  }
  vector<std::array<double, 256>> wt;  // weights of eight commits at once
  double weight(const Bits &b) const {
    double r = 0;
    for (size_t i = 0; i < b.size() * 8; i++) r += wt[i][((const u8 *)b.data())[i]];
    return r;
  }
  double weight(const Bits &a, const Bits &b) const {
    double r = 0;
    for (size_t i = 0; i < a.size() * 8; i++) r += wt[i][((const u8 *)a.data())[i] | ((const u8 *)b.data())[i]];
    return r;
  }
  struct Part {
    vector<u32> l;
    Bits by;
    vector<std::pair<u32, double>> born;  // commit -> bytes that it is the first to need
    double z = 0, cost = 0;
    int to = -1;
    double win = 0;
  };  // classes; commits that need any of it; bytes; what it costs all versions together; best partner and what joining it wins
  vector<Part> parts;
  u64 least = 0;
  void grow(vector<u32> l) {
    Bits all(commits / 64 + 1);
    u64 z = 0;
    for (u32 i : l) Weaver::merge(all, c[i].by), z += c[i].z;
    if (l.size() > 1 && z >= 2 * least) {
      vector<u32> v;
      for (u32 i = 0; i < commits; i++)
        if (all[i / 64] >> i % 64 & 1) v.push_back(i);
      u32 k = std::min<size_t>(v.size(), 64);  // questions: up to 64 commits spread evenly
      vector<double> m(k * k);                 // m[a][b]: bytes that both a and b need
      vector<u32> q(k), bits;
      for (u32 i = 0; i < k; i++) q[i] = v[(2 * i + 1) * v.size() / (2 * k)];
      for (u32 i : l) {
        bits.clear();
        for (u32 j = 0; j < k; j++)
          if (c[i].by[q[j] / 64] >> q[j] % 64 & 1) bits.push_back(j);
        for (u32 x : bits)
          for (u32 y : bits) m[x * k + y] += c[i].z;
      }
      double best = 0;
      u32 ba = 0;
      for (u32 a = 0; a < k; a++) {
        double z1 = m[a * k + a], z0 = z - z1, g = 0;
        if (z1 <= 0 || z0 <= 0) continue;
        for (u32 y = 0; y < k; y++) {
          double t = m[y * k + y], t1 = m[a * k + y], t0 = t - t1;
          g += w[q[y]] * (t * (z - t) / z - t1 * (z1 - t1) / z1 - t0 * (z0 - t0) / z0);
        }
        if (g > best) best = g, ba = q[a];
      }
      if (best > 0) {
        vector<u32> x, y;
        for (u32 i : l) (c[i].by[ba / 64] >> ba % 64 & 1 ? x : y).push_back(i);
        grow(std::move(x));
        grow(std::move(y));
        return;
      }
    }
    Part p;
    std::map<u32, double> born;
    for (u32 i : l)
      for (u32 k = 0; k < c[i].by.size(); k++)
        if (c[i].by[k]) {
          born[k * 64 + __builtin_ctzll(c[i].by[k])] += c[i].z;
          break;
        }
    p.born.assign(born.begin(), born.end());
    p.l = std::move(l);
    p.by = std::move(all);
    p.z = z;
    p.cost = (p.z + T.gone) * weight(p.by);
    parts.push_back(std::move(p));
  }
  double win(const Part &a, const Part &b) const {  // in archive bytes
    if (T.gmost && a.z + b.z > T.gmost) return 0;
    double z = std::min(a.z, b.z), save = z >= T.wtext ? 0 : T.gcold * (1 - std::exp(-z / T.gwarm));
    if (T.gtwin > 0) {
      double both = 0;
      for (auto i = a.born.begin(), j = b.born.begin(); i != a.born.end() && j != b.born.end();)
        if (i->first == j->first) both += std::min(i++->second, j++->second);
        else i->first < j->first ? ++i : ++j;
      save += both * T.gtwin / 100;
    }
    return save - ((a.z + b.z + T.gone) * weight(a.by, b.by) - a.cost - b.cost) / commits / (T.gain / 10.);
  }
  void seek(size_t i) {
    Part &p = parts[i];
    p.to = -1;
    p.win = 0;
    for (size_t j = 0; j < parts.size(); j++)
      if (j != i && parts[j].l.size()) {
        double x = win(p, parts[j]);
        if (x > p.win) p.win = x, p.to = j;
      }
  }
  void join() {
    parallel(parts.size(), [&](size_t i) { seek(i); });
    for (;;) {
      int a = -1;
      for (size_t i = 0; i < parts.size(); i++)
        if (parts[i].l.size() && parts[i].to >= 0 && (a < 0 || parts[i].win > parts[a].win)) a = i;
      if (a < 0) return;
      int b = parts[a].to;
      if (b < a) std::swap(a, b);
      Part &p = parts[a], &q = parts[b];
      p.l.insert(p.l.end(), q.l.begin(), q.l.end());
      vector<u32>().swap(q.l);
      Weaver::merge(p.by, q.by);
      std::map<u32, double> born(p.born.begin(), p.born.end());
      for (auto &x : q.born) born[x.first] += x.second;
      p.born.assign(born.begin(), born.end());
      p.z += q.z;
      p.cost = (p.z + T.gone) * weight(p.by);
      vector<u32> again;
      for (size_t i = 0; i < parts.size(); i++) {
        Part &x = parts[i];
        if (x.l.empty() || int(i) == a) continue;
        if (x.to == a || x.to == b) again.push_back(i);
        else if (double y = win(x, p); y > x.win) x.win = y, x.to = a;
      }
      seek(a);
      for (u32 i : again) seek(i);
    }
  }
  void run() {
    vector<u32> l(c.size());
    for (u32 i = 0; i < l.size(); i++) l[i] = i;
    if (l.empty()) return;
    weigh();
    wt.resize((commits / 64 + 1) * 8);
    for (size_t i = 0; i < wt.size(); i++)
      for (int b = 0; b < 256; b++) {
        wt[i][b] = 0;
        for (int k = 0; k < 8; k++)
          if (b >> k & 1 && i * 8 + k < commits) wt[i][b] += w[i * 8 + k];
      }
    u64 z = 0;
    for (auto &x : c) z += x.z;
    least = std::max<u64>(T.gleast, z / 1000);
    grow(l);
    join();
    for (auto &p : parts)
      if (p.l.size()) {
        for (u32 i : p.l) c[i].group = groups;
        groups++;
      }
  }
};
}  // namespace dva
