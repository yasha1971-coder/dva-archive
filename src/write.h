// write.h: building an archive.
#pragma once
#include "layout.h"
#include "patch.h"
#include "store.h"
#include <deque>
#include <set>

namespace dva {
struct Input {
  Sha sha;
  int kind;
  string_view data;
};
struct Stats {
  u32 added = 0, known = 0, frames = 0;
  double t[6] = {};
};
// SHA -> (kind, number)
struct IdMap {
  struct E {
    Sha s;
    u32 v;
  };
  vector<E> t;
  size_t n = 0, mask = 0;
  void reserve(size_t k) {
    size_t z = 64;
    while (z < k * 2) z *= 2;
    vector<E> o;
    o.swap(t);
    t.assign(z, E{{}, ~0u});
    mask = z - 1;
    n = 0;
    for (auto &e : o)
      if (e.v != ~0u) put(e.s, e.v >> 30, e.v & ((1u << 30) - 1));
  }
  E &at(const Sha &s) {
    size_t i;
    memcpy(&i, s.data(), 8);
    for (i &= mask;; i = (i + 1) & mask)
      if (t[i].v == ~0u || t[i].s == s) return t[i];
  }
  bool put(const Sha &s, int kind, u32 x) {
    if ((n + 1) * 2 > t.size()) reserve(n * 2 + 64);
    E &e = at(s);
    if (e.v != ~0u) return false;
    e.s = s;
    e.v = u32(kind) << 30 | x;
    n++;
    return true;
  }
  i64 get(const Sha &s, int kind) {
    if (t.empty()) return -1;
    E &e = at(s);
    return e.v == ~0u || int(e.v >> 30) != kind ? -1 : i64(e.v & ((1u << 30) - 1));
  }
  bool has(const Sha &s) { return t.size() && at(s).v != ~0u; }
};

inline string zip_text(string s, int level, u32 &len) {  // a frame of the text space; len: of the data, without the checksum that stands behind a text kept as it is
  string z = zip(s, level);
  len = z.size();
  if (z.size() + s.size() / 512 < s.size()) return z;
  len = s.size();
  put_le(s, crc32(s), 4);
  return s;
}

struct Writer {
  Tune T;
  Io *io;
  Stats st;
  IdMap ids;
  // new objects; "id" is the number before sorting: old numbers stay, new objects follow in order of arrival
  struct Obj {
    Sha sha;
    string_view data;
    string key;
    u32 seq = ~0u, num = 0, out = 0;
    i64 base = -1;
    bool seen = false;
    TreeDelta td;
    u64 far = 0;
  };
  vector<Obj> v[KINDS];
  vector<u32> order[KINDS];
  u32 seq = 0;
  Writer(Io &i, bool small) : T(small), io(&i) { store.small = small; }
  std::unordered_map<Sha, u32, ShaHash> box;  // files that are kept as originals of their own: their numbers in the list of originals
  vector<string> lead;  // of every new commit: what goes before the paths of its files when files are sorted, so that packages stay apart
  Store store;

  // ---- commits as numbers
  bool parse_commit(string_view s, Commit &c, bool final) {
    size_t p = 0;
    auto line = [&](const char *w, string_view &r) {
      size_t l = strlen(w);
      if (s.compare(p, l, w)) return false;
      size_t e = s.find('\n', p);
      if (e == string_view::npos) return false;
      r = s.substr(p + l, e - p - l);
      p = e + 1;
      return true;
    };
    auto id = [&](string_view h, int k) -> i64 {
      Sha x;
      if (!unhex(h, x)) return -1;
      i64 i = ids.get(x, k);
      return i < 0 || !final ? i : i64(number(k, i));
    };
    auto who = [&](string_view l, Person &q) {
      size_t a = l.rfind(' ');
      if (a == string_view::npos || !a) return false;
      size_t b = l.rfind(' ', a - 1);
      if (b == string_view::npos) return false;
      q.name = l.substr(0, b);
      q.time = atoll(string(l.substr(b + 1, a - b - 1)).c_str());
      q.zone = atoll(string(l.substr(a + 1)).c_str());
      return string(l.substr(b + 1)) == std::to_string(q.time) + " " + zone_text(q.zone);
    };
    string_view l;
    if (!line("tree ", l)) return false;
    i64 x = id(l, TREE);
    if (x < 0) return false;
    c.tree = x;
    while (line("parent ", l)) {
      if ((x = id(l, COMMIT)) < 0) return false;
      c.parents.push_back(x);
    }
    if (!line("author ", l) || !who(l, c.author) || !line("committer ", l) || !who(l, c.committer)) return false;
    c.text = s.substr(p);
    return c.text.find('\0') == string_view::npos;
  }
  u32 number(int k, i64 id) { return v[k][id].num; }

  // ---- trees as entries whose references are ids
  bool parse_tree(string_view s, vector<Entry> &r) {
    size_t i = 0;
    r.clear();
    while (i < s.size()) {
      size_t e = s.find('\0', i);
      if (e == string_view::npos || e + 21 > s.size()) return false;
      size_t m = s.find(' ', i);
      if (m == string_view::npos || m == i || m > e || m - i > 7) return false;
      for (size_t q = i; q < m; q++)
        if (s[q] < '0' || s[q] > '7') return false;
      Entry x{s.data() + i, u32(e - i), 0, target(s.data() + i, e - i)};
      if (x.to >= 0) {
        Sha h;
        memcpy(h.data(), s.data() + e + 1, 20);
        i64 id = ids.get(h, x.to);
        if (id < 0) return false;
        x.ref = id;
      }
      r.push_back(x);
      i = e + 21;
    }
    return true;
  }
  bool entries(i64 id, vector<Entry> &r) {
    return parse_tree(v[TREE][id].data, r);
  }

  // ---- where a new object belongs: walk every commit against its first parent
  struct Loose {
    string path;
    i64 id;
    int kind;
  };
  vector<Loose> added, gone;
  void visit(i64 id, i64 was, const string &path) {
    vector<Entry> a, b;
    if (!entries(id, b)) return;
    if (was >= 0 && !entries(was, a)) a.clear();
    size_t i = 0;
    for (auto &e : b) {
      while (i < a.size() && before(a[i], e)) {
        if (a[i].to >= 0) gone.push_back({path + string(entry_name(a[i])), a[i].ref, a[i].to});
        i++;
      }
      i64 w = -1;
      if (i < a.size() && entry_name(a[i]) == entry_name(e)) {
        if (a[i].to == e.to) w = a[i].ref;
        else if (a[i].to >= 0) gone.push_back({path + string(entry_name(a[i])), a[i].ref, a[i].to});
        i++;
      }
      if (e.to < 0 || w == e.ref) continue;
      Obj &o = v[e.to][e.ref];
      if (o.seen) continue;
      string p = path + string(entry_name(e));
      place(e.to, o, p, w);
      if (w < 0) added.push_back({p, e.ref, e.to});
      if (e.to == TREE) visit(e.ref, w, p + "/");
    }
    for (; i < a.size(); i++)
      if (a[i].to >= 0) gone.push_back({path + string(entry_name(a[i])), a[i].ref, a[i].to});
  }
  void place(int k, Obj &o, const string &path, i64 base) {
    o.seen = true;
    o.seq = seq++;
    o.base = base;
    o.key = base >= 0 ? v[k][base].key : path;
  }
  void list(const Loose &d, vector<Loose> &out, size_t cap) {
    if (out.size() >= cap) return;
    out.push_back(d);
    if (d.kind != TREE) return;
    vector<Entry> e;
    if (!entries(d.id, e)) return;
    for (auto &x : e)
      if (x.to >= 0) list({d.path + "/" + string(entry_name(x)), x.ref, x.to}, out, cap);
  }
  void renames() {  // a new file or directory takes a removed one of the same name as its base
    if (added.size() && gone.size()) {
      vector<Loose> all;
      for (auto &g : gone) list(g, all, 20000);
      std::unordered_map<string, vector<Loose *>> by;
      auto last = [](const string &p) { return p.substr(p.rfind('/') + 1); };
      for (auto &g : all) by[last(g.path)].push_back(&g);
      for (auto &a : added) {
        auto f = by.find(last(a.path));
        if (f == by.end()) continue;
        Loose *best = nullptr;
        size_t bs = 0;
        for (Loose *g : f->second)
          if (g->kind == a.kind && g->id != a.id) {
            size_t x = 0, y = 0, m = std::min(g->path.size(), a.path.size());
            while (x < m && g->path[x] == a.path[x]) x++;
            while (y < m && g->path[g->path.size() - 1 - y] == a.path[a.path.size() - 1 - y]) y++;
            if (x + y + 1 > bs) bs = x + y + 1, best = g;
          }
        if (!best) continue;
        Obj &o = v[a.kind][a.id];
        if (v[a.kind][best->id].seq >= o.seq) continue;
        o.base = best->id;
        o.key = v[a.kind][best->id].key;
      }
    }
    added.clear();
    gone.clear();
  }
  void walk() {
    size_t n = v[COMMIT].size();
    vector<Commit> c(n);
    vector<char> ok(n), state(n, 0);
    parallel(n, [&](size_t i) { ok[i] = parse_commit(v[COMMIT][i].data, c[i], false); });
    vector<u32> ord;
    vector<std::pair<u32, u32>> stack;
    for (size_t i = n; i--;) {  // git gives new commits first; parents must come before children
      if (state[i]) continue;
      stack.push_back({u32(i), 0});
      state[i] = 1;
      while (stack.size()) {
        u32 x = stack.back().first, q = stack.back().second++;
        if (!ok[x] || q >= c[x].parents.size()) {
          ord.push_back(x);
          stack.pop_back();
          continue;
        }
        i64 p = c[x].parents[q];
        if (!state[p]) state[p] = 1, stack.push_back({u32(p), 0});
      }
    }
    for (u32 i = 0; i < n; i++) v[COMMIT][ord[i]].num = i;
    order[COMMIT] = ord;
    for (u32 i : ord) {
      if (!ok[i]) continue;
      i64 t = c[i].tree, w = -1;
      if (c[i].parents.size()) {
        i64 p = c[i].parents[0];
        if (ok[p]) w = c[p].tree;
      }
      if (t == w) continue;
      Obj &o = v[TREE][t];
      if (o.seen) continue;
      const string l = i < lead.size() ? lead[i] : "";
      place(TREE, o, l, w);
      visit(t, w, l);
      renames();
    }
  }
  void sort_all() {
    walk();
    for (int k : {TREE, BLOB}) {
      auto &o = order[k];
      o.resize(v[k].size());
      for (u32 i = 0; i < o.size(); i++) {
        o[i] = i;
        if (v[k][i].seq == ~0u) v[k][i].seq = seq;
      }
      std::stable_sort(o.begin(), o.end(), [&](u32 a, u32 b) {
        auto &x = v[k][a], &y = v[k][b];
        int c = x.key.compare(y.key);
        return c ? c < 0 : x.seq < y.seq;
      });
      for (u32 i = 0; i < o.size(); i++) v[k][o[i]].num = i;
    }
  }

  // ---- edits. A base always has a smaller number than its object
  u64 weight(u64 raw) const { return raw + T.hop; }
  void final_entries(vector<Entry> &e) {
    for (auto &x : e)
      if (x.to >= 0) x.ref = number(x.to, x.ref);
  }
  TreeDelta tree_edit(u32 i, i64 base) {
    Obj &x = v[TREE][i];
    TreeDelta d;
    vector<Entry> a, b;
    if (!parse_tree(x.data, b)) {
      d.raw = true;
      d.text = string(x.data);
      d.bytes = d.text.size();
      return d;
    }
    final_entries(b);
    if (base >= 0 && !entries(base, a)) base = -1, a.clear();
    final_entries(a);
    d = tree_diff(a, b);
    if (base >= 0) d.some = true;
    return d;
  }
  void tree_edits() {
    auto &o = order[TREE];
    for (u32 i : o) {
      auto &x = v[TREE][i];
      if (x.base >= 0 && number(TREE, x.base) >= x.num) x.base = -1;
    }
    auto one = [&](size_t i) {
      Obj &x = v[TREE][o[i]];
      x.td = tree_edit(o[i], x.base);
      if (i && v[TREE][o[i - 1]].key == x.key && i64(o[i - 1]) != x.base) {
        TreeDelta d = tree_edit(o[i], i64(o[i - 1]));
        if (d.bytes < x.td.bytes) x.td = std::move(d), x.base = i64(o[i - 1]);
      }
      if (x.td.some && x.td.bytes > x.data.size() / 2) {
        TreeDelta d = tree_edit(o[i], -1);
        if (d.bytes <= x.td.bytes) x.td = std::move(d), x.base = -1;
      }
    };
    parallel(o.size(), one);
  }

  // ---- frames
  struct Out {
    int kind;
    u64 first;
    std::unique_ptr<Cols> c;
    string z, shas;
    u32 len = 0;  // of the data without the checksum behind them, text space only
    u64 raw = 0;
    string plain;
    vector<string_view> parts;
    u32 bytes = 0;
    string_view own, base;  // a binary file: its content, its base's content
    u32 dist = 0;
    u32 n() const { return kind == TEXT ? bytes : shas.size() / 20; }
  };  // text space: parts, bytes; numbers of woven files: plain
  std::deque<Out> outs;
  std::map<std::pair<int, u64>, u32> by;  // frames being written, by kind and first number
  std::unordered_map<u32, u32> mine[KINDS];  // number -> new object
  // Trees and commits, one frame after another. The way from a tree to its first base must not lead through too many frames
  void frames(int k) {
    auto &o = order[k];
    u32 limit = T.fresh(k);
    Out *cur = nullptr;
    auto far = [&](u32 q) { return v[k][mine[k].at(q)].far; };
    auto raw = [&](u32 q) { return std::prev(by.upper_bound({k, q})); };
    for (u32 i : o) {
      Obj &x = v[k][i];
      Commit c;
      u64 z;
      if (k == COMMIT) {
        bool good = parse_commit(x.data, c, true);
        for (u32 p : c.parents) good &= p < x.num;
        if (!good) c = Commit(), c.raw = true, c.text = x.data;
        z = c.text.size() + 24;
      } else z = x.td.bytes + 3;
      if (!cur || (cur->raw && cur->raw + z > limit)) {
        outs.emplace_back();
        cur = &outs.back();
        cur->kind = k;
        cur->first = x.num;
        cur->c.reset(new Cols(k));
        by[{k, x.num}] = outs.size() - 1;
      }
      mine[k][x.num] = i;
      if (k == COMMIT) cur->c->add(c, x.num);
      else {
        auto cost = [&](u32 q) { return far(q) + (q >= cur->first ? 0 : weight(outs[raw(q)->second].raw)); };
        i64 base = x.base;
        if (x.td.some) {
          u32 q = number(k, base);
          if (q < cur->first && cost(q) + weight(limit) > T.tchain) {
            bool none = false;
            while (q < cur->first && cost(q) + weight(limit) > T.tchain / 2) {
              u32 f0 = raw(q)->first.second, d = 0;
              while (raw(q)->first.second == f0 && (d = v[k][mine[k].at(q)].td.base)) q -= d;
              if (!d) {
                none = true;
                break;
              }
            }
            base = none ? -1 : i64(mine[k].at(q));
          }
          if (base != x.base) x.base = base, x.td = tree_edit(i, base);
        }
        x.td.base = 0;
        if (x.td.some) {
          u32 q = number(k, base);
          x.far = cost(q);
          x.td.base = x.num - q;
        }
        z = x.td.bytes + 3;
        cur->c->add(x.td);
      }
      cur->raw += z;
      cur->shas.append((const char *)x.sha.data(), 20);
    }
  }

  void squeeze(Out &x) {
    if (x.z.size()) return;
    if (x.own.size()) {
      putv(x.z, x.dist);
      x.z += patch(x.base, x.own, T.level);  // a large one in parts, or a long way to it would take too long
      return;
    }
    if (x.kind != TEXT) {
      x.z = zip(x.c ? x.c->raw() : x.plain, T.level);
      return;
    }
    string s;
    s.reserve(x.bytes + 4);
    for (auto &p : x.parts) s += p;
    x.z = zip_text(std::move(s), T.level, x.len);
  }

  // ---- the first packing of files (layout.h)
  vector<Bits> needed(u32 &commits) {  // of every file: the commits that have it, out of at most T.sample, spread evenly
    vector<u32> tops;
    Commit c;
    for (u32 i : order[COMMIT])
      if (parse_commit(v[COMMIT][i].data, c, false)) tops.push_back(c.tree);
    commits = std::min<size_t>(tops.size(), T.sample);
    size_t w = commits / 64 + 1;
    vector<Bits> t(v[TREE].size(), Bits(w)), b(v[BLOB].size(), Bits(w));
    vector<char> seen(t.size());
    vector<u32> post;
    for (size_t i = 0; i < tops.size(); i++) {
      size_t q = i * commits / tops.size();
      t[tops[i]][q / 64] |= 1ull << q % 64;
    }
    vector<vector<Entry>> kids(t.size());
    parallel(t.size(), [&](size_t i) {
      if (!parse_tree(v[TREE][i].data, kids[i])) kids[i].clear();
    });
    vector<std::pair<u32, u32>> stack;
    for (u32 r : tops) {
      if (seen[r]) continue;
      seen[r] = 1;
      stack.push_back({r, 0});
      while (stack.size()) {
        u32 x = stack.back().first, q = stack.back().second++;
        if (q >= kids[x].size()) {
          post.push_back(x);
          stack.pop_back();
        } else if (auto &e = kids[x][q]; e.to == TREE && !seen[e.ref]) seen[e.ref] = 1, stack.push_back({e.ref, 0});
      }
    }
    for (size_t i = post.size(); i--;)  // a directory comes before everything it holds
      for (auto &e : kids[post[i]])
        if (e.to >= 0) Weaver::merge(e.to == TREE ? t[e.ref] : b[e.ref], t[post[i]]);
    return b;
  }
  // Different files that are much alike (builds of one source, copies with changes) become one family
  void join_families(vector<Family> &fam) {
    if (!T.kin) return;
    size_t n = fam.size();
    struct Key {
      u64 h;
      u32 z;
    };
    vector<vector<Key>> l(n);
    vector<u64> size(n);
    parallel(n, [&](size_t i) {  // lines of the first and the last version, every one once
      auto &o = fam[i].objs;
      auto &k = l[i];
      for (u32 q : {o.front(), o.back()}) {
        string_view d = v[BLOB][q].data;
        if (d.size() < T.kinmin || d.size() > (8u << 20)) return k.clear();
        Text t = exact(d, T.wlong, T.wpiece);
        for (u32 j = 0; j < t.lines(); j++)
          if (t.span(j, j + 1) >= 12) k.push_back({t.h[j], t.span(j, j + 1)});
        if (o.size() == 1) break;
      }
      std::sort(k.begin(), k.end(), [](const Key &a, const Key &b) { return a.h < b.h; });
      k.erase(std::unique(k.begin(), k.end(), [](const Key &a, const Key &b) { return a.h == b.h; }), k.end());
      for (auto &x : k) size[i] += x.z;
    });
    vector<u32> ord(n), to(n), members(n, 1);
    for (u32 i = 0; i < n; i++) ord[i] = to[i] = i;
    std::stable_sort(ord.begin(), ord.end(), [&](u32 a, u32 b) { return size[a] > size[b]; });  // the larger one takes the smaller one
    std::unordered_map<u64, vector<u32>> has;
    std::unordered_map<u32, u64> both;
    for (u32 i : ord) {
      if (!size[i]) break;
      both.clear();
      for (auto &x : l[i]) {
        auto f = has.find(x.h);
        if (f != has.end() && f->second.size() <= 16)
          for (u32 g : f->second) both[g] += x.z;
      }
      u32 best = i;
      u64 bz = size[i] * T.kin / 100;
      for (auto &b : both)
        if (members[b.first] < u32(T.kinmost) && (b.second > bz || (b.second == bz && b.first < best))) bz = b.second, best = b.first;
      to[i] = best;
      if (best != i) members[best]++;
      for (auto &x : l[i]) {
        auto &h = has[x.h];
        if (std::find(h.begin(), h.end(), best) == h.end()) h.push_back(best);
      }
    }
    vector<Family> r;
    vector<u32> at(n);
    for (u32 i = 0; i < n; i++)
      if (to[i] == i) at[i] = r.size(), r.push_back(std::move(fam[i]));
    vector<char> mixed(r.size());
    for (u32 i = 0; i < n; i++)
      if (to[i] != i) {
        auto &o = r[at[to[i]]].objs;
        o.insert(o.end(), fam[i].objs.begin(), fam[i].objs.end());
        mixed[at[to[i]]] = 1;
      }
    for (size_t i = 0; i < r.size(); i++)
      if (mixed[i]) std::stable_sort(r[i].objs.begin(), r[i].objs.end(), [&](u32 a, u32 b) { return v[BLOB][a].seq < v[BLOB][b].seq; });
    fam.swap(r);
  }
  u32 woven_n = 0;  // files in the text space; the ones after them are binary files on their own (patch.h)
  void weave_files() {
    if (order[BLOB].empty()) return;
    vector<u32> o, lone, boxed;
    {
      Patcher p(T.pdepth, T.pstep);
      vector<u32> who;
      for (u32 i : order[BLOB])
        if (is_binary(v[BLOB][i].data) && !box.count(v[BLOB][i].sha)) who.push_back(i);
      std::sort(who.begin(), who.end(), [&](u32 a, u32 b) { return v[BLOB][a].seq < v[BLOB][b].seq; });
      for (u32 i : who) {
        Patcher::File f;
        f.s = v[BLOB][i].data;
        f.key = &v[BLOB][i].key;
        f.seq = v[BLOB][i].seq;
        p.f.push_back(std::move(f));
      }
      p.run();
      patch_base.assign(v[BLOB].size(), -2);
      for (u32 i = 0; i < who.size(); i++)
        if (p.f[i].in) patch_base[who[i]] = p.f[i].base < 0 ? -1 : i64(who[p.f[i].base]);
      // a base comes before its files: they are put down branch by branch
      vector<char> done(v[BLOB].size());
      for (u32 i : order[BLOB]) {
        if (patch_base[i] == -2) {
          (box.count(v[BLOB][i].sha) ? boxed : o).push_back(i);
          continue;
        }
        vector<u32> way;
        for (i64 x = i; x >= 0 && !done[x]; x = patch_base[x]) way.push_back(x), done[x] = 1;
        lone.insert(lone.end(), way.rbegin(), way.rend());
      }
    }
    if (o.size()) weave_texts(o);
    woven_n = o.size();
    u32 num = woven_n;
    for (u32 q : boxed) {
      auto &y = v[BLOB][q];
      y.num = num;
      mine[BLOB][num] = q;
      outs.emplace_back();
      Out &x = outs.back();
      x.kind = BLOB;
      x.first = num;
      x.z = string("\0\1", 2);
      putv(x.z, box.at(y.sha));
      x.shas.assign((const char *)y.sha.data(), 20);
      by[{BLOB, num++}] = outs.size() - 1;
    }
    for (u32 q : lone) {
      auto &y = v[BLOB][q];
      y.num = num;
      mine[BLOB][num] = q;
      outs.emplace_back();
      Out &x = outs.back();
      x.kind = BLOB;
      x.first = num;
      x.own = y.data;
      if (patch_base[q] >= 0) x.base = v[BLOB][patch_base[q]].data, x.dist = num - v[BLOB][patch_base[q]].num;
      x.shas.assign((const char *)y.sha.data(), 20);
      by[{BLOB, num++}] = outs.size() - 1;
    }
  }
  vector<i64> patch_base;  // of every file: -2 text, -1 binary without a base, otherwise its base
  void weave_texts(const vector<u32> &o) {
    u32 commits;
    vector<Bits> who = needed(commits);
    vector<Family> fam;
    for (size_t i = 0; i < o.size(); i++) {
      auto &x = v[BLOB][o[i]];
      if (!i || x.key.empty() || x.key != v[BLOB][o[i - 1]].key) fam.emplace_back();
      fam.back().objs.push_back(o[i]);
    }
    join_families(fam);
    parallel(fam.size(), [&](size_t i) {
      Family &f = fam[i];
      vector<string_view> d;
      vector<const Bits *> by;
      vector<int> parent;
      std::unordered_map<u32, int> at;
      for (u32 q : f.objs) {
        auto &x = v[BLOB][q];
        auto p = x.base >= 0 ? at.find(x.base) : at.end();
        parent.push_back(p == at.end() ? -1 : p->second);
        at.emplace(q, d.size());
        d.push_back(x.data);
        by.push_back(&who[q]);
      }
      Weaver(T).run(d, by, parent, f);
    });
    Grouper g(T, commits);
    for (auto &f : fam) {
      vector<u64> z(f.sets.size());
      for (auto &b : f.blocks) z[b.set] += b.n;
      for (size_t i = 0; i < z.size(); i++) f.sets[i].cls = g.add(f.sets[i].by, z[i]);
    }
    g.run();
    // the text space: groups one after another, inside a group the order of families and lines
    vector<vector<std::pair<const Family *, const Block *>>> in(g.groups);
    for (auto &f : fam)
      for (auto &b : f.blocks) in[g.c[f.sets[b.set].cls].group].push_back({&f, &b});
    vector<u64> start(g.groups);
    u64 at = 0;
    for (u32 i = 0; i < g.groups; i++) {
      start[i] = at;
      bool open = false;
      for (auto &q : in[i]) {
        const Block &b = *q.second;
        if (!open || outs.back().bytes + u64(b.n) > T.wtext) {
          outs.emplace_back();
          outs.back().kind = TEXT;
          outs.back().first = at;
          by[{TEXT, at}] = outs.size() - 1;
          open = true;
        }
        Out &x = outs.back();
        for (u32 e = b.e0; e < b.e1; e++) x.parts.push_back(q.first->e[e]);
        x.bytes += b.n;
        at += b.n;
        if (b.n > T.wtext) open = false;
      }
    }
    // numbers
    vector<u64> cur = start;
    u32 num = 0;
    size_t i = 0;
    while (i < fam.size()) {
      string col[WC];
      std::map<u32, u64> used;  // group -> bytes before this frame
      struct Part {
        u32 g;
        u64 z;
      };
      vector<vector<Part>> parts;
      outs.emplace_back();
      Out &x = outs.back();
      x.kind = BLOB;
      x.first = num;
      by[{BLOB, num}] = outs.size() - 1;
      size_t j = i;
      u64 size = 0;
      for (; j < fam.size() && size < T.wnum; j++) {
        Family &f = fam[j];
        std::map<u32, u64> p;
        for (auto &b : f.blocks) p[g.c[f.sets[b.set].cls].group] += b.n;
        parts.emplace_back();
        std::map<u32, u32> idx;
        for (auto &q : p) idx[q.first] = parts.back().size(), parts.back().push_back({q.first, q.second}), used.emplace(q.first, cur[q.first]);
        for (auto &q : p) cur[q.first] += q.second;
        string s, r, l;
        u32 n = f.objs.size();
        for (auto &y : f.sets) {
          putv(s, idx.at(g.c[y.cls].group));
          putv(s, y.in[0].first);
          for (size_t k = 0; k < y.in.size(); k++) {
            if (y.in[k].second == n) {
              putv(s, 0);
              break;
            }
            putv(s, y.in[k].second - y.in[k].first);
            putv(s, k + 1 < y.in.size() ? y.in[k + 1].first - y.in[k].second : 0);
          }
        }
        for (auto &b : f.blocks) putv(r, b.set), putv(l, b.n);
        for (u64 q : {u64(n), u64(p.size()), u64(f.sets.size()), u64(s.size()), u64(r.size()), u64(l.size())}) putv(col[W_FAM], q);
        col[W_SET] += s;
        col[W_RUN] += r;
        col[W_LEN] += l;
        size += s.size() + r.size() + l.size() + 16;
        for (u32 q : f.objs) {
          auto &y = v[BLOB][q];
          y.num = num;
          mine[BLOB][num++] = q;
          x.shas.append((const char *)y.sha.data(), 20);
        }
      }
      u64 b0 = 0;
      std::map<u32, u32> idx;
      for (auto &q : used) idx.emplace(q.first, u32(idx.size())), putv(col[W_BASE], q.second - b0), b0 = q.second;
      for (auto &p : parts) {
        u32 e = 0;
        for (auto &q : p) putv(col[W_PART], idx[q.g] - e), putv(col[W_PART], q.z), e = idx[q.g] + 1;
      }
      for (auto &c : col) putv(x.plain, c.size());
      for (auto &c : col) x.plain += c;
      x.raw = x.plain.size();
      i = j;
    }
  }

  // ---- everything together. done: called when the numbers of all objects are known, puts the originals into the store
  void build(const vector<Input> &in, const string &path, const std::function<void()> &done, const Store::Check &check) {
    double t0 = clock_ms();
    auto lap = [&](int i) {
      double t = clock_ms();
      st.t[i] += t - t0;
      t0 = t;
    };
    ids.reserve(in.size());
    for (auto &x : in) {
      if (!ids.put(x.sha, x.kind, v[x.kind].size())) {
        st.known++;
        continue;
      }
      Obj o;
      o.sha = x.sha;
      o.data = x.data;
      v[x.kind].push_back(std::move(o));
      st.added++;
    }
    Jobs jobs;
    size_t sent = 0;
    auto press = [&] {
      for (; sent < outs.size(); sent++) {
        Out *x = &outs[sent];
        jobs.add([this, x] { squeeze(*x); });
      }
    };  // frames are compressed while the next ones are prepared
    lap(0);
    sort_all();
    lap(1);
    frames(COMMIT);
    press();
    weave_files();
    lap(2);
    press();
    tree_edits();
    frames(TREE);
    press();
    lap(3);
    jobs.wait();
    st.frames = outs.size();
    lap(4);
    store.packed = woven_n;
    store.trees0 = v[TREE].size();
    for (auto &e : by) {
      Out &x = outs[e.second];
      u32 len = x.kind == TEXT ? x.len : x.z.size();
      bool last = std::next(by.find(e.first)) == by.end() || std::next(by.find(e.first))->first.first != e.first.first;
      store.add(x.kind, x.first, x.n(), len, x.z + x.shas, last && (x.kind == TREE || x.kind == COMMIT));
    }
    done();
    store.create(*io, path, [&](int fd, u64 size, const Slot &s) {
      verify(fd, size, s);
      check(fd, size, s);
    });
    lap(5);
  }
  // reads every object back from the file
  void verify(int fd, u64 size, const Slot &s) {
    struct Part {
      int k;
      size_t a, b;
    };
    vector<Part> p;
    for (int k : {BLOB, TREE, COMMIT})
      for (size_t i = 0, n = order[k].size(); i < n; i += 256) p.push_back({k, i, std::min(n, i + 256)});
    parallel(p.size(), [&](size_t q) {
      Archive t;
      Borrow b(t, fd, size, s);
      int k = p[q].k;
      for (size_t j = p[q].a; j < p[q].b; j++) {
        Obj &x = v[k][order[k][j]];
        string y = t.object(k, x.num, [&](int kk, u32 z) { return v[kk][mine[kk].at(z)].sha; });
        need(y == x.data, "self-check failed: an object does not come back the same, nothing was written");
      }
    });
  }
};
}  // namespace dva
