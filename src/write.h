// write.h: building an archive and adding to it.
#pragma once
#include "layout.h"
#include "patch.h"
#include "sha256.h"
#include <deque>
#include <set>

namespace dva {
struct Input {
  Sha sha;
  int kind;
  string_view data;
};
struct Given {
  string name;
  Sha sha;
};  // a version to be named
static const char LAST[8] = {'D', 'V', 'A', '6', 'E', 'N', 'D', '\n'};
inline void new_name(const string &from, const string &to) {  // rename that never replaces a file
  const char *there = "there is a file of this name already";
  if (!renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE)) return;
  need(errno != EEXIST, there);
  struct stat st;  // a file system that does not know this call
  need(lstat(to.c_str(), &st) && errno == ENOENT, there);
  need(!rename(from.c_str(), to.c_str()), "cannot give the file its name");
}
struct Stats {
  u32 added = 0, known = 0, frames = 0, outside = 0, whole = 0;
  u64 size = 0, written = 0;
  double t[6] = {};
};
inline double clock_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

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

struct Writer {
  Archive *old = nullptr;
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
    i64 base = -1, near = -1;
    bool seen = false;
    Delta d;
    TreeDelta td;
    u64 far = 0;
  };
  vector<Obj> v[KINDS];
  vector<u32> order[KINDS];
  u32 n0[KINDS] = {}, seq = 0;
  std::unique_ptr<Sha[]> shas[KINDS];  // SHA of old objects by number
  explicit Writer(Io &i) : io(&i) {}
  vector<string> lead;  // of every new commit: what goes before the paths of its files when files are sorted, so that packages stay apart
  std::function<string(u64, PageRef &)> more;  // the originals (orig.h): given their place in the file, returns the bytes, and where their index is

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
  u32 number(int k, i64 id) { return id < n0[k] ? u32(id) : v[k][id - n0[k]].num; }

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
    if (id >= n0[TREE]) return parse_tree(v[TREE][id - n0[TREE]].data, r);
    if (old->raw_tree(id)) return false;
    r = old->tree(id);
    return true;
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
      if (e.to < 0 || w == e.ref || e.ref < n0[e.to]) continue;
      Obj &o = v[e.to][e.ref - n0[e.to]];
      if (o.seen) continue;
      string p = path + string(entry_name(e));
      place(e.to, o, p, w);
      if (w < 0 && e.to == BLOB) {
        for (size_t q = i; q < a.size() && o.near < 0; q++)
          if (a[q].to == BLOB) o.near = a[q].ref;
        for (size_t q = i; q-- && o.near < 0;)
          if (a[q].to == BLOB) o.near = a[q].ref;
      }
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
    o.key = base >= n0[k] ? v[k][base - n0[k]].key : path;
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
        Obj &o = v[a.kind][a.id - n0[a.kind]];
        if (best->id >= n0[a.kind] && v[a.kind][best->id - n0[a.kind]].seq >= o.seq) continue;
        o.base = best->id;
        if (best->id >= n0[a.kind]) o.key = v[a.kind][best->id - n0[a.kind]].key;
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
        i64 p = i64(c[x].parents[q]) - n0[COMMIT];
        if (p >= 0 && !state[p]) state[p] = 1, stack.push_back({u32(p), 0});
      }
    }
    for (u32 i = 0; i < n; i++) v[COMMIT][ord[i]].num = n0[COMMIT] + i;
    order[COMMIT] = ord;
    for (u32 i : ord) {
      if (!ok[i]) continue;
      i64 t = c[i].tree, w = -1;
      if (c[i].parents.size()) {
        i64 p = c[i].parents[0];
        if (p >= n0[COMMIT]) {
          if (ok[p - n0[COMMIT]]) w = c[p - n0[COMMIT]].tree;
        } else if (!old->commit(p).raw) w = old->commit(p).tree;
      }
      if (t < n0[TREE] || t == w) continue;
      Obj &o = v[TREE][t - n0[TREE]];
      if (o.seen) continue;
      const string l = i < lead.size() ? lead[i] : "";
      place(TREE, o, l, w);
      visit(t, w, l);
      renames();
    }
  }
  void sort_all() {
    walk();
    for (int k : {TREE, BLOB, TAG}) {
      auto &o = order[k];
      o.resize(v[k].size());
      for (u32 i = 0; i < o.size(); i++) {
        o[i] = i;
        if (v[k][i].seq == ~0u) v[k][i].seq = seq + (k == TAG ? i : 0);
      }
      std::stable_sort(o.begin(), o.end(), [&](u32 a, u32 b) {
        auto &x = v[k][a], &y = v[k][b];
        int c = x.key.compare(y.key);
        return c ? c < 0 : x.seq < y.seq;
      });
      for (u32 i = 0; i < o.size(); i++) v[k][o[i]].num = n0[k] + i;
    }
  }

  // ---- edits. A base always has a smaller number than its object
  std::map<std::pair<int, u32>, string> kept;
  std::map<std::pair<int, u32>, u64> outer;  // texts of old bases; size of all frames an old text needs
  u64 weight(u64 raw) const { return raw + T.hop; }
  u64 old_cost(int k, u32 x) {
    u64 &r = outer[{k, x}];
    if (r) return r;
    std::map<void *, u64> m;
    if (old->woven(k, x)) return r = weight(old->woven_cost(x) / 3);  // all its frames are unpacked in one go: far cheaper than a chain of frames
    if (k == TREE) old->tree(x, &m);
    else old->lines(k, x, &m);
    for (auto &e : m) r += weight(e.second);
    return r;
  }
  Text base_text(int k, i64 id) {
    if (id >= n0[k]) return Text(v[k][id - n0[k]].data);
    return Text(kept.at({k, u32(id)}));
  }
  void fetch(int k, i64 id) {
    if (id >= 0 && id < n0[k]) {
      auto &s = kept[{k, u32(id)}];
      if (s.empty()) s = old->text(k, id);
    }
  }
  Delta edit(int k, const Text &b, i64 base) {
    if (base < 0) return diff(nullptr, b, T);
    Text a = base_text(k, base);
    return diff(&a, b, T);
  }
  void edits(int k) {
    auto &o = order[k];
    auto prev = [&](size_t i) -> i64 {
      return i && v[k][o[i - 1]].key == v[k][o[i]].key ? i64(n0[k]) + o[i - 1] : -1;
    };  // the object before it, when it is of the same path
    vector<u32> far;
    for (u32 i : o)
      if (i64 q = v[k][i].base; q >= 0 && q < n0[k]) far.push_back(q);
    if (far.size()) old->prepare(k, far);
    for (size_t i = 0; i < o.size(); i++) {
      auto &x = v[k][o[i]];
      if (k == TAG) x.base = i ? i64(n0[k]) + o[i - 1] : i64(n0[k]) - 1;
      if (x.base >= n0[k] && number(k, x.base) >= x.num) x.base = -1;
      fetch(k, x.base);
    }
    parallel(o.size(), [&](size_t i) {
      Obj &x = v[k][o[i]];
      Text b(x.data);
      i64 c[2] = {x.base, prev(i)};
      if (c[1] == c[0]) c[1] = -1;
      bool have = false;
      for (i64 q : c)
        if (q >= 0) {
          Delta d = edit(k, b, q);
          if (!have || d.cost < x.d.cost) x.d = std::move(d), x.base = q, have = true;
        }
      if (!have || x.d.cost > x.data.size() * .22) {
        Delta d = edit(k, b, -1);
        if (!have || d.cost <= x.d.cost) x.d = std::move(d), x.base = -1;
      }
    });
  }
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
    if (base >= 0 && !(base >= n0[TREE] ? parse_tree(v[TREE][base - n0[TREE]].data, a) : entries(base, a))) base = -1, a.clear();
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
      if (i && v[TREE][o[i - 1]].key == x.key && i64(n0[TREE]) + o[i - 1] != x.base) {
        TreeDelta d = tree_edit(o[i], i64(n0[TREE]) + o[i - 1]);
        if (d.bytes < x.td.bytes) x.td = std::move(d), x.base = i64(n0[TREE]) + o[i - 1];
      }
      if (x.td.some && x.td.bytes > x.data.size() / 2) {
        TreeDelta d = tree_edit(o[i], -1);
        if (d.bytes <= x.td.bytes) x.td = std::move(d), x.base = -1;
      }
    };
    if (old)
      for (size_t i = 0; i < o.size(); i++) one(i);
    else parallel(o.size(), one);
  }

  // ---- frames. New texts of files go to several frames that are filled side by side, so that the versions of one file meet in few frames.
  // Frame number first / span % banks tells the side; a new frame starts at the next free multiple of span with the right remainder
  struct Out {
    int kind;
    u64 first;
    std::unique_ptr<Cols> c;
    string z, shas;
    bool ready = false;
    u64 raw = 0;
    string plain;
    vector<string_view> parts;
    u32 bytes = 0;
    string_view own, base;  // a binary file: its content, its base's content
    u32 dist = 0;
    u32 n() const { return kind == TEXT ? bytes : shas.size() / 20; }
  };  // ready: z is already compressed. Text space: parts, bytes; numbers of woven files: plain
  std::deque<Out> outs;
  std::map<std::pair<int, u64>, u32> by;  // frames being written, by kind and first number
  // Frames of the first packing are dealt out in stretches, so neighbouring paths stay together
  u32 bank(int k, u32 first) {
    if (k != BLOB || !old) return 0;
    if (first >= old->packed) return first / T.span % T.banks;
    if (pack_firsts.empty())
      for (size_t i = 0; i < old->pages[k].size(); i++)
        for (auto &r : old->page(k, i))
          if (r.first < old->packed) pack_firsts.push_back(r.first);
    return (std::upper_bound(pack_firsts.begin(), pack_firsts.end(), first) - pack_firsts.begin() - 1) * T.banks / pack_firsts.size();
  }
  vector<u32> pack_firsts;
  struct At {
    u32 first;
    bool now;
    u32 out;
  };  // frame of an object: being written, or old and finished
  At at(int k, u32 num) {
    auto i = by.upper_bound({k, num});
    if (i != by.begin()) {
      --i;
      if (i->first.first == k && num - u32(i->first.second) < outs[i->second].n()) return {u32(i->first.second), true, i->second};
    }
    return {u32(old->where(k, num).first), false, 0};
  }
  Obj *fresh(int k, u32 num) {
    At a = at(k, num);
    if (!a.now) return nullptr;
    auto &q = mine[k];
    auto i = q.find(num);
    return i == q.end() ? nullptr : &v[k][i->second];
  }
  std::unordered_map<u32, u32> mine[KINDS];  // number -> new object
  u32 dist_of(int k, u32 num) {
    if (Obj *o = fresh(k, num)) return k == TREE ? o->td.base : o->d.base;
    if (old->woven(k, num)) return 0;
    Frame &f = old->frame(k, num);
    f.ready(num - f.first);
    return f.dist(num - f.first);
  }
  u64 frame_weight(int k, u32 num) {
    At a = at(k, num);
    if (!a.now && old->woven(k, num)) return old_cost(k, num);
    return weight(a.now ? outs[a.out].raw : old->frame(k, num).raw.size());
  }
  u64 far_of(int k, u32 num) {
    if (Obj *o = fresh(k, num)) return o->far;
    if (old->woven(k, num)) return 0;
    return old_cost(k, num) - weight(old->frame(k, num).raw.size());
  }
  void frames(int k) {
    auto &o = order[k];
    if (o.empty()) return;
    u32 limit = old ? T.grow(k) : T.fresh(k), nb = k == BLOB && old ? T.banks : 1, end = n0[k];
    vector<int> open(nb, -1);  // open frame of every side
    if (old && n0[k])
      for (size_t i = 0; i < old->pages[k].size(); i++)
        if (old->pages[k][i].off >= old->tail)
          for (auto &r : old->page(k, i))
            if (r.off >= old->tail && !old->woven(k, r.first)) { last_old[bank(k, r.first)] = r; }
    if (old) {
      for (auto &e : last_old) {
        FrameRef r = e.second;
        Frame &f = old->frame(k, r.first);
        if (f.raw.size() >= limit) continue;
        f.ready(f.n - 1);
        outs.emplace_back();
        Out &x = outs.back();
        x.kind = k;
        x.first = r.first;
        x.c.reset(new Cols(f));
        x.shas = old->read(r.off + r.len, r.n * 20ull);
        x.raw = f.raw.size();
        by[{k, r.first}] = open[e.first] = outs.size() - 1;
      }
      last_old.clear();
    }
    auto room = [&](int i) {
      if (i < 0) return false;
      if (k != BLOB || !old) return true;
      u32 f = outs[i].first, z = (f / T.span + 1) * T.span;
      auto n = by.upper_bound({k, f});
      if (n != by.end() && n->first.first == k) z = std::min<u32>(z, n->first.second);
      if (f < n0[k] && f + outs[i].n() < n0[k]) {
        u32 q = next_old(k, f);
        z = std::min(z, q);
      }
      return f + outs[i].n() < z;
    };
    auto start = [&](u32 b) {
      u32 f = end;
      if (k == BLOB && old) {
        f = (f + T.span - 1) / T.span * T.span;
        while (f / T.span % T.banks != b) f += T.span;
      }
      outs.emplace_back();
      Out &x = outs.back();
      x.kind = k;
      x.first = f;
      x.c.reset(new Cols(k));
      by[{k, f}] = open[b] = outs.size() - 1;
      end = f + 1;
    };
    for (u32 i : o) {
      Obj &x = v[k][i];
      Commit c;
      u64 z;
      if (k == COMMIT) {
        if (!parse_commit(x.data, c, true)) {
          c = Commit();
          c.raw = true;
          c.text = x.data;
        }
        for (u32 p : c.parents)
          if (p >= x.num) {
            c = Commit();
            c.raw = true;
            c.text = x.data;
            break;
          }
        z = c.text.size() + 24;
      } else z = k == TREE ? x.td.bytes + 3 : x.d.raw();
      for (int hops = 0; x.near >= n0[k]; hops++) {
        Obj &y = v[k][x.near - n0[k]];
        x.near = hops > 100 ? -1 : y.base >= 0 ? y.base : y.near;
      }  // an old neighbour
      u32 b = 0;
      if (nb > 1) {
        if (x.base >= 0) b = bank(k, at(k, number(k, x.base)).first);
        else if (x.near >= 0) b = bank(k, at(k, number(k, x.near)).first);
        else {
          for (u32 q = 1; q < nb; q++)
            if ((open[q] < 0 ? 0 : outs[open[q]].raw) < (open[b] < 0 ? 0 : outs[open[b]].raw)) b = q;
        }
      }
      if (open[b] < 0 || (outs[open[b]].raw && outs[open[b]].raw + z > limit) || !room(open[b])) start(b);
      Out &cur = outs[open[b]];
      x.num = cur.first + cur.n();
      end = std::max(end, x.num + 1);
      mine[k][x.num] = i;
      if (k == COMMIT) cur.c->add(c, x.num);
      else {
        auto inside = [&](u32 q) { return q >= cur.first && q < x.num; };
        auto cost = [&](u32 q) { return far_of(k, q) + (inside(q) ? 0 : frame_weight(k, q)); };
        i64 base = x.base;
        bool some = k == TREE ? x.td.some : base >= 0;
        if (some) {
          u32 q = number(k, base);
          if (q >= x.num) some = false, base = -1;
          else {
            x.far = cost(q);  // the way to the first text must not lead through too many frames
            if (!inside(q) && x.far + weight(limit) > T.limit(k)) {
              bool none = false;
              while (!inside(q) && cost(q) + weight(limit) > T.limit(k) / 2) {
                u32 f0 = at(k, q).first, d = 0;
                while (at(k, q).first == f0 && (d = dist_of(k, q))) q -= d;
                if (!d) {
                  none = true;
                  break;
                }
              }
              base = none ? -1 : id_of(k, q);
              st.whole++;
            }
          }
          if (base != x.base) {
            x.base = base;
            if (k == TREE) x.td = tree_edit(i, base);
            else {
              fetch(k, base);
              Text t(x.data);
              x.d = edit(k, t, base);
            }
            some = base >= 0;
            if (k == TREE) some = x.td.some;
          }
        }
        x.far = 0;
        u32 d = 0;
        if (some) {
          u32 q = number(k, base);
          x.far = cost(q);
          d = x.num - q;
          if (!inside(q)) st.outside++;
        }
        z = k == TREE ? x.td.bytes + 3 : x.d.raw();
        if (k == TREE) x.td.base = d, cur.c->add(x.td);
        else {
          x.d.base = d;
          cur.c->add(x.d);
          string().swap(x.d.lit);
        }
      }
      cur.raw += z;
      cur.shas.append((const char *)x.sha.data(), 20);
    }
  }
  std::map<u32, FrameRef> last_old;
  u32 next_old(int k, u32 first) {
    u32 z = ~0u;
    for (size_t i = 0; i < old->pages[k].size(); i++)
      if (old->pages[k][i].end > first)
        for (auto &r : old->page(k, i))
          if (r.first > first) z = std::min<u32>(z, r.first);
    return z;
  }
  i64 id_of(int k, u32 num) {
    auto i = mine[k].find(num);
    return i == mine[k].end() ? i64(num) : i64(n0[k]) + i->second;
  }

  void squeeze(Out &x) {
    if (x.own.size()) {
      putv(x.z, x.dist);
      x.z += zip_on(x.base, x.own, T.level);
      return;
    }
    if (x.kind != TEXT) {
      x.z = zip(x.c ? x.c->raw() : x.plain, T.level);
      return;
    }
    string s;
    s.reserve(x.bytes + 4);
    for (auto &p : x.parts) s += p;
    x.z = zip(s, T.level);
    if (x.z.size() + s.size() / 512 < s.size()) return;
    put_le(s, crc32(s), 4);  // hardly smaller: kept as it is
    x.z = std::move(s);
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
    vector<u32> o, lone;
    {
      Patcher p(T.pdepth);
      vector<u32> who;
      for (u32 i : order[BLOB])
        if (is_binary(v[BLOB][i].data)) who.push_back(i);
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
          o.push_back(i);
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

  // ---- everything together
  void build(const vector<Input> &in, const vector<Given> &given, const string &path) {
    double t0 = clock_ms();
    auto lap = [&](int i) {
      double t = clock_ms();
      st.t[i] += t - t0;
      t0 = t;
    };
    if (old) {
      size_t n = in.size();
      for (int k = 0; k < KINDS; k++) n += n0[k] = old->count[k];
      ids.reserve(n);
      for (int k = 0; k < KINDS; k++) {
        shas[k].reset(new Sha[n0[k]]);
        old->all_sha(k, [&](u32 i, const u8 *s) {
          Sha &h = shas[k][i];
          memcpy(h.data(), s, 20);
          ids.put(h, k, i);
        });
      }
    } else ids.reserve(in.size());
    for (auto &x : in) {
      if (!ids.put(x.sha, x.kind, n0[x.kind] + v[x.kind].size())) {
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
    if (old) edits(BLOB);
    else weave_files();
    edits(TAG);
    lap(2);
    if (old) frames(BLOB);
    frames(TAG);
    press();
    tree_edits();
    frames(TREE);
    press();
    lap(3);
    // names
    vector<Name> nm;
    if (old) nm = old->names();
    for (auto &g : given) {
      Name n;
      n.name = g.name;
      n.kind = -1;
      for (int k = 0; k < KINDS; k++) {
        i64 i = ids.get(g.sha, k);
        if (i >= 0) n.kind = k, n.number = number(k, i);
      }
      need(n.kind >= 0, "a named object is not in the archive");
      n.commit = leads(n.kind, n.number);
      for (size_t i = 0; i < nm.size(); i++)
        if (nm[i].name == n.name) nm.erase(nm.begin() + i--);
      nm.push_back(n);
    }
    std::sort(nm.begin(), nm.end(), [](const Name &a, const Name &b) { return a.name < b.name; });
    string ns;
    for (auto &n : nm) {
      ns += n.name;
      ns += '\0';
      putv(ns, n.kind);
      putv(ns, n.number);
      putv(ns, n.commit + 1);
    }
    string nz = nm.size() ? zip(ns, T.level) : "";
    jobs.wait();
    st.frames = outs.size();
    lap(4);
    save(path, nz);
    lap(5);
  }
  i64 leads(int k, u32 x) {
    for (int hops = 0; hops < 20; hops++) {
      if (k == COMMIT) return x;
      if (k != TAG) return -1;
      string s = x < n0[TAG] ? old->text(TAG, x) : string(v[TAG][order[TAG][x - n0[TAG]]].data);
      Sha h;
      if (s.compare(0, 7, "object ") || !unhex(string_view(s).substr(7, 40), h)) return -1;
      k = -1;
      for (int q = 0; q < KINDS; q++) {
        i64 i = ids.get(h, q);
        if (i >= 0) k = q, x = number(q, i);
      }
    }
    return -1;
  }

  // reads every new object back from the file, before the new state is announced
  void check(int fd, u64 size, const Slot &s) {
    struct Part {
      int k;
      size_t a, b;
    };
    vector<Part> p;
    for (int k : {BLOB, TREE, COMMIT, TAG}) {
      size_t n = order[k].size(), z = old ? n : 256;
      for (size_t i = 0; i < n; i += z) p.push_back({k, i, std::min(n, i + z)});
    }
    if (old)
      for (auto &e : by)
        old->fc.erase(u64(e.first.first) << 32 | e.first.second);  // finished frames that are unpacked already are used again
    parallel(p.size(), [&](size_t q) {
      Archive t;
      struct Keep {
        Fd &f;
        ~Keep() { f.fd = -1; }
      } keep{t.f};
      t.f.fd = fd;
      t.size = size;
      t.root(s);
      int k = p[q].k;
      if (old && k == BLOB) t.fc.swap(old->fc), t.wc.swap(old->wc), t.slots.swap(old->slots), t.slot_of.swap(old->slot_of), t.room.swap(old->room), old->wlast = nullptr;
      for (size_t j = p[q].a; j < p[q].b; j++) {
        Obj &x = v[k][order[k][j]];
        string y = t.object(k, x.num, [&](int kk, u32 z) {
          auto i = mine[kk].find(z);
          return i != mine[kk].end() ? v[kk][i->second].sha : shas[kk][z];
        });
        need(y == x.data, "self-check failed: an object does not come back the same, nothing was changed");
      }
    });
  }

  // ---- places. The tail (frames that may still grow, their pages, names, root) is written anew every time; what lies before it never changes
  struct Page {
    vector<FrameRef> r;
    PageRef p{};
    bool stay = false;
    vector<int> out;
    int kind = 0;
  };  // stay: finished, already at its place. out: number of the frame in outs, -1 if it is at its place
  void save(const string &path, const string &nz) {
    vector<Page> pg[SPACES];
    u64 base = old ? old->tail : DATA;
    for (int k = 0; k < SPACES; k++) {
      if (old)
        for (size_t i = 0; i < old->pages[k].size(); i++) {
          Page p;
          p.p = old->pages[k][i];
          p.kind = k;
          if (p.p.off < base) {
            p.stay = true;
            pg[k].push_back(p);
            continue;
          }
          for (auto &r : old->page(k, i)) {
            int o = -1;
            auto f = by.find({k, r.first});
            if (f != by.end()) o = f->second;
            else if (r.off >= base) {
              outs.emplace_back();
              Out &x = outs.back();
              x.kind = k;
              x.first = r.first;
              x.ready = true;
              x.z = old->read(r.off, r.len);
              x.shas = old->read(r.off + r.len, after(k, r));
              x.bytes = r.n;
              o = outs.size() - 1;
            }
            p.r.push_back(r);
            p.out.push_back(o);
          }
          pg[k].push_back(p);
        }
      for (auto &e : by)
        if (e.first.first == k && !(old && (k == TEXT || e.first.second < n0[k]))) {
          if (pg[k].empty() || pg[k].back().stay || pg[k].back().r.size() >= size_t(T.page)) pg[k].emplace_back(), pg[k].back().kind = k;
          pg[k].back().r.push_back({e.first.second, 0, 0, 0});
          pg[k].back().out.push_back(e.second);
        }
    }
    vector<char> grows(outs.size(), 0); /* the last frame of every side stays in the tail */
    {
      std::map<std::pair<int, u32>, u32> top;
      for (u32 i = 0; i < outs.size(); i++) {
        Out &x = outs[i];
        if (x.kind == TEXT || (x.kind == BLOB && (!old || x.first < old->packed))) continue;
        auto key = std::make_pair(x.kind, bank(x.kind, x.first));
        auto f = top.find(key);
        if (f == top.end()) top[key] = i;
        else if (outs[f->second].first < x.first) f->second = i;
      }
      for (auto &e : top) grows[e.second] = 1;
    }
    auto finish = [&](u64 at, Slot &sl, u64 gen, u64 note) {  // everything that is new, laid out for file place at
      string s;
      auto put = [&](Page &p, size_t j) {
        Out &x = outs[p.out[j]];
        p.r[j].n = x.n();
        p.r[j].len = x.kind == TEXT && x.z.size() == x.bytes + 4ull && !x.shas.size() ? x.bytes : x.z.size();
        p.r[j].off = at + s.size();
        s += x.z;
        s += x.shas;
      };
      auto page = [&](Page &p) {
        string t;
        u64 num = p.r[0].first;
        u64 q = 0;
        for (auto &r : p.r) {
          putv(t, r.first - num);
          putv(t, r.n);
          putv(t, r.len);
          putv(t, zz(i64(r.off - q)));
          num = r.first + r.n;
          q = r.off + r.len + after(p.kind, r);
        }
        p.p = {p.r[0].first, num, at + s.size(), u32(t.size()), crc32(t)};
        s += t;
      };
      for (auto &kp : pg)
        for (auto &p : kp)
          for (size_t j = 0; j < p.r.size(); j++)
            if (p.out[j] >= 0 && !grows[p.out[j]]) put(p, j);
      auto done = [&](Page &p) {
        if (p.stay || p.r.size() < size_t(T.page)) return false;
        for (int o : p.out)
          if (o >= 0 && grows[o]) return false;
        return true;
      };
      for (auto &kp : pg)
        for (auto &p : kp)
          if (done(p)) page(p);
      u64 tail = note ? note : at + s.size();  // note: the copy that is not at its place yet counts as tail as a whole
      for (auto &kp : pg)
        for (auto &p : kp)
          for (size_t j = 0; j < p.r.size(); j++)
            if (p.out[j] >= 0 && grows[p.out[j]]) put(p, j);
      for (auto &kp : pg)
        for (auto &p : kp)
          if (!p.stay && !done(p)) page(p);
      PageRef na{0, 0, at + s.size(), u32(nz.size()), crc32(nz)};
      s += nz;
      PageRef oa{0, 0, at + s.size(), 0, crc32("")};
      if (more) s += more(at + s.size(), oa);
      string r;
      putv(r, tail);
      putv(r, woven_n);
      u64 q = 0;
      auto ref = [&](const PageRef &p) {
        putv(r, zz(i64(p.off - q)));
        putv(r, p.len);
        put_le(r, p.crc, 4);
        q = p.off + p.len;
      };
      for (auto &kp : pg) {
        putv(r, kp.size());
        u64 num = 0;
        for (auto &p : kp) putv(r, p.p.first - num), putv(r, p.p.end - p.p.first), num = p.p.end, ref(p.p);
      }
      ref(na);
      ref(oa);
      sl.gen = gen;
      sl.off = at + s.size();
      sl.len = r.size();
      sl.crc = crc32(r);
      s += r;
      return s;
    };
    Slot sl;
    if (!old) {
      Fd f;
      string tmp = path + ".new";
      f.fd = ::open(tmp.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
      need(f.fd >= 0, "cannot create archive");
      string s = finish(DATA, sl, 1, 0);
      string h(MAGIC, 8);
      h += sl.bytes();
      h += string(SLOT, 0);
      Sum256 all;  // the last 40 bytes: a mark and the SHA-256 of everything before it
      all.add(h);
      all.add(s);
      all.add({LAST, 8});
      Sha256 sum = all.end();
      s.append(LAST, 8);
      s.append((const char *)sum.data(), 32);
      io->write(f.fd, h, 0);
      io->write(f.fd, s, h.size());
      check(f.fd, DATA + s.size(), sl);
      io->flush(f.fd);
      // the name is given at the very end, and never to a file that is there already: it may be the only copy of somebody's originals
      new_name(tmp, path);
      Fd dir;  // the name itself must be on the disk too
      size_t cut = path.rfind('/');
      dir.fd = ::open(cut == string::npos ? "." : cut ? path.substr(0, cut).c_str() : "/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
      if (dir.fd >= 0) fsync(dir.fd);
      st.size = DATA + s.size();
      st.written = st.size;
      return;
    }
    // 1. the new part goes behind the old tail, with room for its own copy before it; 2. it is copied to its place over the old tail; 3. the rest is cut off
    int fd = old->f.fd;
    string one = finish(base, sl, old->slot.gen + 2, 0);
    u64 far = std::max(old->size, base + one.size() + 64);
    Slot s1;
    string two = finish(far, s1, old->slot.gen + 1, base);
    int w = 1 - old->which;
    io->write(fd, two, far);
    check(fd, far + two.size(), s1);
    io->flush(fd);
    io->write(fd, s1.bytes(), 8 + w * SLOT);
    io->flush(fd);
    io->write(fd, one, base);
    io->flush(fd);
    io->write(fd, sl.bytes(), 8 + (1 - w) * SLOT);
    io->flush(fd);
    io->cut(fd, base + one.size());
    st.size = base + one.size();
    st.written = one.size() + two.size() + 2 * SLOT;
  }
};
}  // namespace dva
