// add.h: one more original file in an archive that is finished already. Nothing that lies there is packed again but the frames that are not full yet.
#pragma once
#include "orig.h"

namespace dva {
const size_t ADDED_RECIPES = 1 << 18;  // a frame of recipes that is full for an addition: it is packed anew every time, that has to be quick
// A file on its way into the archive: taken apart, its release at once, its recipe as soon as the library is through
struct Coming {
  string_view s;
  Original o;
  Taken k;
  Pool pool;
  Later later;
  Known known;
  std::exception_ptr bad;
  std::thread lib;
  Coming(const string &name, string_view x, bool inside, bool soon = true) : s(x) {
    later.soon = soon;
    Later::now() = &later;
    take_apart(s, name, k);
    Later::now() = nullptr;
    if (inside) name_inside(o, name);
    else o.name = name;
    list_files(k, o, pool, false);
    lib = std::thread([this] {
      try {
        parallel(later.jobs.size(), [&](size_t i) { later.jobs[i](); });
        auto tell = [&](Layer &l) {
          if (l.gz && l.whole) known.l.push_back({l.plain, l.all.substr(l.hlen, l.used), &l.pieces});
          for (auto &m : l.zip)
            if (m.whole && m.deflated) known.l.push_back({m.plain, s.substr(m.body, m.packed), &m.pieces});
        };
        tell(k.top);
        for (auto &x : k.top.sub)
          if (x) tell(*x);
        write_recipe(s, k, o, &known);
      } catch (...) { bad = std::current_exception(); }
    });
  }
  ~Coming() {
    if (lib.joinable()) lib.join();
  }
  Original &ready() {  // with its recipe
    if (lib.joinable()) lib.join();
    if (bad) std::rethrow_exception(bad);
    return o;
  }
};
struct Distrust : Error {  // the library did not give the same stream back after all: do it again the slow way, which looks first
  using Error::Error;
};
struct Moved : Error {  // a repacked archive took the place of the file in the middle of an addition: do it again
  using Error::Error;
};
typedef std::unordered_map<Sha, u32, ShaHash> Boxes;  // packed files inside a release that are in the archive as originals: their numbers in the list

struct Adder {
  Archive &a;
  Originals &og;
  Io &io;
  Tune T;
  Store st;
  IdMap ids;
  struct File {
    Sha sha;
    string_view data;
    string path;
    vector<u32> kin;  // files of the archive it may be alike to, the likeliest first
    i64 base = -1;
    bool binary = false;
    vector<Edits::Hunk> h;  // a text: edits of its base
    string ins;             // and its new bytes
    string z;               // a binary file: its frame
  };
  vector<File> f;  // new files. Their numbers follow the last one of the archive in this order
  struct Tree {
    Sha sha;
    string_view data;
    i64 was;
    string path;
  };
  vector<Tree> t;  // new trees, a directory before those in it, all of one level together: so every reference is one more than the last
  u32 f0, t0, c0;
  double at[8] = {};
  const Boxes &box;
  Adder(Archive &x, Originals &o, Io &i, const Boxes &b) : a(x), og(o), io(i), T(x.small), f0(x.count[BLOB]), t0(x.count[TREE]), c0(x.count[COMMIT]), box(b) { T.adding(), st.inner = keep_inner, st.take(a); }

  // ---- which release comes before the new one
  struct Way {
    std::unordered_map<string, Entry> at;
    std::map<string, u32> file;
    u32 commit = 0, tree = 0;
  };  // everything in an old release by its path
  void flat(u32 commit, Way &w) {
    w.commit = commit;
    w.tree = a.top(commit).first;
    std::function<void(u32, const string &)> walk = [&](u32 x, const string &p) {
      if (a.raw_tree(x)) return;
      for (auto &e : a.tree(x)) {
        string q = p + string(entry_name(e));
        w.at.emplace(q, e);
        if (e.to == TREE) walk(e.ref, q + "/");
        else if (e.to == BLOB) w.file.emplace(q, e.ref);
      }
    };
    walk(w.tree, "");
  }
  vector<Way> old;  // the release before this one by its version; the one that was added last, if that is another
  vector<i64> late;  // the last releases of the package
  void parents(const string &name, bool inside) {
    string dir = name.substr(0, name.rfind('/') + 1), p, v, q, w, best;
    name_parts(name, p, v);
    i64 before = -1, after = -1, last = -1;
    string bv, av;
    for (auto &o : og.one) {
      if (o.commit < 0 || o.inside != inside || o.name.substr(0, o.name.rfind('/') + 1) != dir) continue;
      name_parts(o.name, q, w);
      if (q != p) continue;
      last = std::max(last, o.commit);
      late.push_back(o.commit);
      if (!older(v, w)) {
        if (before < 0 || !older(w, bv)) before = o.commit, bv = w;
      } else if (after < 0 || older(w, av)) after = o.commit, av = w;
    }
    if (before < 0) before = after;
    for (i64 c : {before, last})
      if (c >= 0 && (old.empty() || old[0].commit != c)) old.emplace_back(), flat(c, old.back());
  }

  // ---- new trees and files, and what each of them may be made of
  void walk(const Sha &root, const std::unordered_map<Sha, string_view, ShaHash> &data) {
    if (ids.get(root, TREE) >= 0) return;
    ids.put(root, TREE, t0);
    t.push_back({root, data.at(root), old.size() ? i64(old[0].tree) : -1, ""});
    for (size_t i = 0; i < t.size(); i++) {
      string_view s = t[i].data;
      const string path = t[i].path;
      while (s.size()) {
        size_t e = s.find('\0');
        string_view head = s.substr(0, e);
        Sha h;
        memcpy(h.data(), &s[e + 1], 20);
        s.remove_prefix(e + 21);
        int k = target(head.data(), head.size());
        if (k < 0 || ids.get(h, k) >= 0) continue;
        string p = path + string(head.substr(head.find(' ') + 1));
        if (k == TREE) {
          ids.put(h, k, t0 + t.size());
          i64 was = -1;
          for (auto &o : old)
            if (auto x = o.at.find(p); was < 0 && x != o.at.end() && x->second.to == TREE) was = x->second.ref;
          t.push_back({h, data.at(h), was, p + "/"});
          continue;
        }
        ids.put(h, k, f0 + f.size());
        f.emplace_back();
        f.back().sha = h;
        f.back().data = data.at(h);
        f.back().path = p;
      }
    }
  }
  static string_view last(string_view p, char c) {
    size_t q = p.rfind(c);
    return q == string_view::npos ? string_view() : p.substr(q + 1);
  }
  void find_kin(const vector<Original::F> &now) {
    std::unordered_set<string> here;
    vector<Way> recent;
    for (auto &x : now) here.insert(x.path);
    for (auto &x : f) {
      x.binary = is_binary(x.data);
      if (auto q = box.find(x.sha); q != box.end()) {
        x.binary = true;
        x.z = string("\0\1", 2);
        putv(x.z, q->second);
        continue;
      }
      auto put = [&](u32 r) {
        if (std::find(x.kin.begin(), x.kin.end(), r) == x.kin.end()) x.kin.push_back(r);
      };
      for (auto &o : old)
        if (auto q = o.file.find(x.path); q != o.file.end()) put(q->second);
      if (x.binary) {  // of every one of the last releases the file whose path is most like this one's
        if (recent.empty()) {
          std::sort(late.rbegin(), late.rend());
          for (size_t i = 0; i < late.size() && i < 4; i++) recent.emplace_back(), flat(late[i], recent.back());
        }
        for (auto &o : recent) {
          size_t best = 0;
          u32 r = 0;
          for (auto &q : o.file) {
            if (last(q.first, '.') != last(x.path, '.') || a.texty(q.second) || a.boxed(q.second) >= 0) continue;
            size_t s = 1;
            while (s <= q.first.size() && s <= x.path.size() && q.first[s - 1] == x.path[s - 1]) s++;
            if (q.first == x.path) s = ~0ull;
            if (s > best) best = s, r = q.second;
          }
          if (best) put(r);
        }
        continue;
      }
      if (x.kin.size() || old.empty()) continue;
      // a new path: first a file of the same name that is gone from its place, then neighbours with the same ending
      vector<std::pair<size_t, u32>> l;
      string_view name = x.path;
      name = name.substr(name.rfind('/') + 1);
      for (auto &q : old[0].file) {
        string_view y = q.first, yn = y.substr(y.rfind('/') + 1);
        bool same = yn == name && !here.count(q.first);
        if (!same && last(y, '.') != last(x.path, '.')) continue;
        size_t s = 0, e = 0, m = std::min(y.size(), x.path.size());
        while (s < m && y[s] == x.path[s]) s++;
        while (e < m - s && y[y.size() - 1 - e] == x.path[x.path.size() - 1 - e]) e++;
        l.push_back({s + e + (same ? 1 << 20 : 0), q.second});
      }
      std::sort(l.rbegin(), l.rend());
      for (size_t i = 0; i < l.size() && i < 3; i++) put(l[i].second);
    }
  }

  // ---- texts
  // B as edits of A: equal lines first, then as far to both sides as the bytes are equal
  double edit(string_view A, string_view B, vector<Edits::Hunk> &h, string &ins) {
    Text x = exact(A, T.wlong, T.wpiece), y = exact(B, T.wlong, T.wpiece);
    struct M {
      size_t a, b, n;
    };
    vector<M> g;
    for (auto &m : Weaver(T).matches(x, y, 0, y.lines())) g.push_back({x.at[m.a], y.at[m.b], x.span(m.a, m.a + m.n)});
    // what stands between two stretches may begin and end alike, too
    g.insert(g.begin(), {0, 0, 0});
    g.push_back({A.size(), B.size(), 0});
    for (size_t i = 0; i + 1 < g.size(); i++) {
      M &p = g[i], &q = g[i + 1];
      size_t la = p.a + p.n, lb = p.b + p.n;
      while (la < q.a && lb < q.b && A[la] == B[lb]) la++, lb++, p.n++;
      while (q.a > la && q.b > lb && A[q.a - 1] == B[q.b - 1]) q.a--, q.b--, q.n++;
    }
    vector<M> k;
    for (size_t i = 0; i < g.size(); i++) {
      bool edge = (!g[i].a && !g[i].b) || (g[i].a + g[i].n == A.size() && g[i].b + g[i].n == B.size());
      if (edge || g[i].n >= size_t(T.ashort)) k.push_back(g[i]);
    }
    h.clear();
    ins.clear();
    size_t pa = 0, pb = 0, keep = 0;
    k.push_back({A.size(), B.size(), 0});
    for (auto &m : k) {
      if (m.a > pa || m.b > pb) {
        h.push_back({u32(keep), u32(m.a - pa), u32(m.b - pb)});
        ins += B.substr(pb, m.b - pb);
        keep = 0;
      }
      keep += m.n;
      pa = m.a + m.n;
      pb = m.b + m.n;
    }
    return ins.size() * .25 + h.size() * 4 + 3;
  }
  // the same new text in two files of one release (a.js and esm/a.mjs): the later one may be edits of the earlier one
  void twins(vector<double> &cost) {
    vector<u32> l;
    for (u32 i = 0; i < f.size(); i++)
      if (!f[i].binary && f[i].ins.size() >= T.twin) l.push_back(i);
    if (l.size() < 2) return;
    vector<Text> t(l.size());
    parallel(l.size(), [&](size_t i) { t[i] = exact(f[l[i]].ins, T.wlong, T.wpiece); });
    std::unordered_map<u64, vector<u32>> has;  // a line of the new text -> files that bring it, the first few
    vector<vector<u32>> with(l.size());
    for (u32 i = 0; i < l.size(); i++) {
      vector<u64> same(i);
      for (u32 j = 0; j < t[i].lines(); j++) {
        auto &v = has[t[i].h[j]];
        for (u32 k : v)
          if (k < i) same[k] += t[i].span(j, j + 1);
        if (v.size() < 4 && (v.empty() || v.back() != i)) v.push_back(i);
      }
      for (int n = 0; n < 2; n++) {
        auto m = std::max_element(same.begin(), same.end());
        if (m == same.end() || *m < t[i].s.size() / 8) break;
        with[i].push_back(m - same.begin());
        *m = 0;
      }
    }
    parallel(l.size(), [&](size_t i) {
      File &x = f[l[i]];
      vector<Edits::Hunk> h;
      string ins;
      for (u32 k : with[i]) {
        double c = edit(f[l[k]].data, x.data, h, ins);
        if (c < cost[l[i]]) cost[l[i]] = c, x.h.swap(h), x.ins.swap(ins), x.base = f0 + l[k];
      }
    });
  }
  void texts() {
    vector<u32> l;
    for (auto &x : f)
      if (!x.binary)
        for (u32 r : x.kin)
          if (a.texty(r)) l.push_back(r);
    std::sort(l.begin(), l.end());
    l.erase(std::unique(l.begin(), l.end()), l.end());
    a.prepare(BLOB, l);
    vector<Archive::Piece> v;
    vector<size_t> to;
    for (u32 r : l) a.pieces(r, v), to.push_back(v.size());
    vector<u32> all(a.slots.size());
    for (u32 i = 0; i < all.size(); i++) all[i] = i;
    a.load(all);
    vector<string> s(l.size());
    parallel(l.size(), [&](size_t i) {
      for (size_t p = i ? to[i - 1] : 0; p < to[i]; p++) s[i].append(a.slots[v[p].slot].p + v[p].off, v[p].n);
    });
    vector<u32> job;
    for (u32 i = 0; i < f.size(); i++)
      if (!f[i].binary) job.push_back(i);
    std::stable_sort(job.begin(), job.end(), [&](u32 x, u32 y) { return f[x].data.size() > f[y].data.size(); });
    vector<double> cost(f.size());
    parallel(job.size(), [&](size_t j) {
      File &x = f[job[j]];
      if (x.data.size()) x.h = {{0, 0, u32(x.data.size())}};
      x.ins = string(x.data);
      double best = x.data.size() * .25 + 4;
      vector<Edits::Hunk> h;
      string ins;
      for (u32 r : x.kin) {
        size_t i = std::lower_bound(l.begin(), l.end(), r) - l.begin();
        if (i == l.size() || l[i] != r) continue;
        double c = edit(s[i], x.data, h, ins);
        if (c < best) best = c, x.h.swap(h), x.ins.swap(ins), x.base = r;
      }
      cost[job[j]] = best;
    });
    twins(cost);
  }

  // ---- binary files: tried out on every likely base, and on the bases of those; a long way to the first one has its price
  void binaries() {
    for (auto &x : f) {
      if (!x.binary || x.z.size()) continue;
      vector<std::pair<u32, u32>> l;  // base, steps to it
      for (u32 r : x.kin) {
        if (a.boxed(r) >= 0) continue;
        if (a.texty(r)) {
          l.push_back({r, 0});
          continue;
        }
        for (u32 q = r;;) {
          if (std::none_of(l.begin(), l.end(), [&](auto &y) { return y.first == q; })) l.push_back({q, a.steps(q)});
          FrameRef w = a.where(BLOB, q);
          u32 d = In(a.read(w.off, w.len)).v32();
          if (!d || a.texty(q - d)) break;
          q -= d;
        }
      }
      if (l.size() > 12) l.resize(12);
      l.erase(std::remove_if(l.begin(), l.end(), [&](auto &y) { return int(y.second) >= T.adepth; }), l.end());
      vector<u32> need_them;
      for (auto &y : l) need_them.push_back(y.first);
      a.binaries(need_them);
      vector<double> c(l.size() + 1);
      string none;
      parallel(c.size(), [&](size_t i) {
        if (i == l.size()) none = zip_on("", x.data, 3), c[i] = none.size();
        else c[i] = zip_on(a.binary(l[i].first), x.data, 3).size() * std::pow(T.astep, l[i].second + 1);
      });
      size_t b = std::min_element(c.begin(), c.end()) - c.begin();
      string z;
      if (b == l.size()) z = none.size() > x.data.size() * .97 ? none : patch("", x.data, T.level);
      else x.base = l[b].first, z = patch(a.binary(l[b].first), x.data, T.level);
      putv(x.z, x.base < 0 ? 0 : f0 + (&x - &f[0]) - x.base);
      x.z += z;
    }
  }

  // ---- frames that go on growing. Every kind is one job: jobs run side by side, each one changes only its own pages
  void grow_texts() {
    string s;
    for (auto &x : f)
      if (!x.binary) s += x.ins;
    if (s.empty()) return;
    u64 first = a.text_end;
    Store::Fr *o = st.open(TEXT);
    if (o && o->r.n < T.atext) {
      Mem m;
      s.insert(0, o->r.len == o->r.n ? o->z.substr(0, o->r.n) : unzip(o->z, m));
      first = o->r.first;
    } else if (o) o->open = false, o = nullptr;
    vector<string> z((s.size() + T.atext - 1) / T.atext);
    vector<u32> len(z.size()), n(z.size());
    parallel(z.size(), [&](size_t i) {
      string p = s.substr(i * T.atext, T.atext);
      n[i] = p.size();
      // a frame that will be packed again by the next addition is not worth the slowest level; the last time, when it is full, it gets that
      z[i] = zip_text(std::move(p), n[i] < T.atext && n[i] > T.aslow ? T.afast : T.level, len[i]);
    });
    for (size_t i = 0; i < z.size(); i++) {
      bool grows = i + 1 == z.size() && n[i] < T.atext;
      if (o) *o = {{first, n[i], 0, len[i]}, st.hold(std::move(z[i])), grows}, o = nullptr;
      else st.add(TEXT, first, n[i], len[i], std::move(z[i]), grows);
      first += n[i];
    }
  }
  void grow_edits() {
    string col[Edits::EC], shas;
    u32 first = 0, n = 0;
    u64 text = a.text_end;
    Store::Fr *o = st.open(EDIT);
    auto raw = [&] {
      size_t z = 0;
      for (auto &c : col) z += c.size();
      return z;
    };
    auto close = [&](bool grows) {
      if (!n) return;
      string s;
      for (auto &c : col) putv(s, c.size());
      for (auto &c : col) s += c, c.clear();
      string z = zip(s, T.level);
      u32 len = z.size();
      if (o) *o = {{first, n, 0, len}, st.hold(z + shas), grows}, o = nullptr;
      else st.add(EDIT, first, n, len, z + shas, grows);
      shas.clear();
      n = 0;
    };
    if (o) {
      Edits e(o->r.first, o->r.n, o->z.substr(0, o->r.len));
      if (e.end == text && o->r.first + o->r.n == f0 && (f.empty() || !f[0].binary)) {
        first = e.first, n = e.n, shas = string(o->z.substr(o->r.len));
        for (int i = 0; i < Edits::EC; i++) col[i].swap(e.col[i]);
      } else o->open = f.empty(), o = nullptr;
    }
    if (f.empty()) return;
    for (u32 i = 0; i < f.size(); i++) {
      File &x = f[i];
      if (x.binary || (n && raw() > T.wnum)) close(false);
      if (x.binary) continue;
      if (!n) first = f0 + i, putv(col[Edits::START], text);
      putv(col[Edits::HEAD], x.base < 0 ? 0 : f0 + i - x.base);
      putv(col[Edits::HEAD], x.h.size());
      for (auto &h : x.h) putv(col[Edits::KEEP], h.keep), putv(col[Edits::DEL], h.del), putv(col[Edits::INS], h.ins);
      shas.append((const char *)x.sha.data(), 20);
      text += x.ins.size();
      n++;
    }
    close(true);
  }
  template <class Add> void grow(int k, u32 count, u32 number, u32 limit, const Sha *(*sha)(Adder &, u32), Add add) {
    if (!count) return;
    Store::Fr *o = st.open(k);
    std::unique_ptr<Frame> f;
    std::unique_ptr<Cols> c;
    string shas;
    u32 first = number, n = 0;
    if (o) {
      f.reset(new Frame(k, o->r.first, o->r.n, o->z.substr(0, o->r.len), a.trees0));
      f->ready(f->n - 1);
      if (f->raw.size() < limit) c.reset(new Cols(*f)), first = o->r.first, n = o->r.n, shas = string(o->z.substr(o->r.len));
      else o->open = false, o = nullptr;
    }
    auto close = [&](bool grows) {
      string z = zip(c->raw(), T.level);
      u32 len = z.size();
      if (o) *o = {{first, n, 0, len}, st.hold(z + shas), grows}, o = nullptr;
      else st.add(k, first, n, len, z + shas, grows);
      c.reset();
    };
    for (u32 i = 0; i < count; i++) {
      if (c && c->size() > limit) close(false);
      if (!c) c.reset(new Cols(k)), first = number + i, n = 0, shas.clear();
      add(*c, i);
      shas.append((const char *)sha(*this, i)->data(), 20);
      n++;
    }
    close(true);
  }
  vector<vector<Entry>> was;  // the trees that new trees are edits of
  TreeDelta tree_edit(u32 i) {
    vector<Entry> b;
    for (string_view s = t[i].data; s.size();) {
      size_t e = s.find('\0');
      Entry x{s.data(), u32(e), 0, target(s.data(), e)};
      Sha h;
      memcpy(h.data(), &s[e + 1], 20);
      if (x.to >= 0) x.ref = ids.get(h, x.to);
      b.push_back(x);
      s.remove_prefix(e + 21);
    }
    TreeDelta d = tree_diff({}, b);
    if (was[i].size()) {
      TreeDelta e = tree_diff(was[i], b);
      if (e.bytes < d.bytes) d = std::move(e), d.some = true;
    }
    if (d.some) d.base = t0 + i - t[i].was;
    return d;
  }
  Commit commit;
  Sha commit_sha;

  // ---- the recipe of the original
  void grow_recipes(Original &o) {
    vector<Recipe> r;
    vector<u64> first;
    Store::Rec *q = st.rec.size() && st.rec.back().open ? &st.rec.back() : nullptr;
    size_t size = o.r.num.size() + o.r.head.size() + o.r.text.size() + o.r.bin.size() + 48;
    if (q) {
      u32 n = og.one.size();
      for (u32 i = n - q->count; i < n; i++) {
        auto &x = og.note(i);
        Recipe y;
        y.num = x.num, y.head = x.head, y.text = x.text, y.bin = x.bin, y.size = x.size, y.sum = x.sum;
        size += x.num.size() + x.head.size() + x.text.size() + x.bin.size() + 48;
        r.push_back(std::move(y));
        first.push_back(x.big);
      }
      if (size > ADDED_RECIPES) q->open = false, q = nullptr, r.clear(), first.clear();
    }
    vector<const Recipe *> l;
    for (auto &x : r) l.push_back(&x);
    l.push_back(&o.r);
    first.push_back(og.big.size());
    string_view z = st.hold(zip(recipe_frame(l, first), T.level));
    if (q) *q = {u32(l.size()), u32(z.size()), 0, z, true};
    else st.rec.push_back({1, u32(z.size()), 0, z, true});
  }

  // Adds the file to the archive
  void run(Coming &c) {
    double t9 = clock_ms();
    auto lap = [&](int i) {
      double x = clock_ms();
      at[i] += x - t9;
      t9 = x;
    };
    Original &o = c.o;
    Pool &pool = c.pool;
    // everything the archive has, by SHA-1
    size_t n = 0;
    for (u32 c : a.count) n += c;
    ids.reserve(n + pool.in.size());
    for (int q = 0; q < KINDS; q++)
      a.all_sha(q, [&](u32 i, const u8 *h) {
        Sha x;
        memcpy(x.data(), h, 20);
        ids.put(x, q, i);
      });
    if (o.release) {
      Commits m;
      Sha root = m.tree(pool, o.files, 0, o.files.size(), 0);
      std::unordered_map<Sha, string_view, ShaHash> data;
      for (auto &x : pool.in) data.emplace(x.sha, x.data);
      parents(o.name, o.inside);
      walk(root, data);
      find_kin(o.files);
      lap(1);
      texts();
      lap(2);
      binaries();
      lap(3);
      i64 p = old.size() ? i64(old[0].commit) : -1;
      Sha ps;
      if (p >= 0) ps = a.sha(COMMIT, p);
      string text = m.text(root, p >= 0 ? &ps : nullptr, o.time, og.one.size());
      commit_sha = pool.put(COMMIT, text);
      commit.tree = ids.get(root, TREE);
      if (p >= 0) commit.parents.push_back(p);
      commit.author.name = commit.committer.name = "dva <dva>";
      commit.author.time = commit.committer.time = o.time;
      commit.text = string_view(pool.keep.back()).substr(text.find("\n\n") + 1);
      o.commit = c0;
      for (auto &x : t) {
        was.emplace_back();
        if (x.was >= 0 && !a.raw_tree(x.was)) was.back() = a.tree(x.was);
      }
      vector<std::function<void()>> job{
          [&] { grow_texts(); }, [&] { grow_edits(); },
          [&] { grow(TREE, t.size(), t0, T.tree, [](Adder &x, u32 i) -> const Sha * { return &x.t[i].sha; }, [&](Cols &q, u32 i) { q.add(tree_edit(i), true); }); },
          [&] { grow(COMMIT, 1, c0, T.commit, [](Adder &x, u32) -> const Sha * { return &x.commit_sha; }, [&](Cols &q, u32) { q.add(commit, c0); }); }};
      // the store keeps strings of its own, one job after another puts them there
      parallel(job.size(), [&](size_t i) { job[i](); });
      for (auto &x : f)
        if (x.binary) {
          u32 len = x.z.size();
          st.add(BLOB, f0 + (&x - &f[0]), 1, len, x.z + string((const char *)x.sha.data(), 20), false);
        }
    }
    lap(4);
    c.ready();
    lap(5);
    for (auto &x : og.one) st.one.push_back({string(x.name), x.commit, x.inside});
    st.one.push_back({o.name, o.commit, o.inside});
    for (size_t i = 0; i < og.fr.size(); i++) {
      auto &x = og.fr[i];
      u32 e = i + 1 < og.fr.size() ? og.fr[i + 1].first : og.one.size();
      st.rec.push_back({e - x.first, x.len, x.off, x.off >= a.tail ? a.read(x.off, x.len) : string_view(), false});
    }
    if (st.rec.size() && st.rec.back().z.size()) st.rec.back().open = true;
    for (auto &x : og.big) st.big.push_back({x.off, x.len, x.size, x.crc, x.off >= a.tail ? a.read(x.off, x.len) : string_view(), x.off >= a.tail});
    grow_recipes(o);
    for (auto &b : o.r.big) {
      Pressed p(b, T.level);
      u64 len = p.z.size();
      st.big.push_back({0, len, p.size, p.crc, st.hold(std::move(p.z)), true});
    }
    lap(6);
    st.replace(io, a, [&](int fd, u64 size, const Slot &sl) {  // from the file, before the new state counts
      Archive x;
      Borrow b(x, fd, size, sl);
      Originals all(x), others(x);  // two, because all is in the middle of a recipe when the archive asks
      std::mutex mu;
      x.box_known = [&](u32 k, string &out) {  // it was checked when it was added, and the archive has the right SHA-256 for it. Asked by several threads at once
        for (auto &y : f)
          if (auto q = box.find(y.sha); q != box.end() && q->second == k) return out = string(y.data), true;
        u64 size;
        Sha256 sum;
        {
          std::lock_guard<std::mutex> l(mu);
          auto &n = others.note(k);
          size = n.size, sum = n.sum;
        }
        for (auto &y : c.k.files)
          if (y.data.size() == size && sha256(y.data) == sum) return out = string(y.data), true;
        return false;
      };
      string back;
      need(all.one.size() == og.one.size() + 1 && all.one.back().name == o.name, "self-check failed");
      all.build(all.one.size() - 1, back, &c.known);
      need(back == c.s, "self-check failed: the file does not come back the same, nothing was changed");
      for (u32 i = 0; i < f.size(); i++) need(x.text(BLOB, f0 + i) == f[i].data, "self-check failed: a file of the release does not come back the same, nothing was changed");
      auto sha = [&](int k, u32 i) { return x.sha(k, i); };
      for (u32 i = 0; i < t.size(); i++) need(x.object(TREE, t0 + i, sha) == t[i].data, "self-check failed: a directory of the release does not come back the same, nothing was changed");
      if (o.commit >= 0) need(Archive::git_sha(COMMIT, x.object(COMMIT, c0, sha)) == commit_sha, "self-check failed: the release does not come back the same, nothing was changed");
      if (!c.later.right()) throw Distrust("the library does not repeat the compressed stream");
    });
    lap(7);
  }
};
}  // namespace dva
