// orig.h: the original files in an archive: their list, their recipes, and what is kept as it is (FORMAT.md, part 12).
#pragma once
#include "recipe.h"
#include "write.h"

namespace dva {
// ---- reading
struct Originals {
  struct One {
    string_view name;
    i64 commit;  // number of its release, -1: none
    bool inside;  // not a file of the folder, but a packed file found in one of them
  };
  struct Fr {
    u64 off;
    u32 len, first;
  };  // place, length, first original in it
  struct Big {
    u64 off, len, size;
    u32 crc;
  };  // len == size: as it is, otherwise one zstd frame
  Archive &a;
  Mem mem;
  vector<One> one;
  vector<Fr> fr;
  vector<Big> big;
  explicit Originals(Archive &x) : a(x) {
    string_view z = a.read(a.origs_at.off, a.origs_at.len);
    need(crc32(z) == a.origs_at.crc, "list of originals damaged");
    if (z.empty()) return;
    In in(unzip(z, mem));
    u32 n = in.v32(), nf = in.v32(), nb = in.v32();
    u64 at = a.six ? in.v() : 0;
    i64 next = 0;
    need(n <= u64(in.e - in.p) && nf <= n && nb <= u64(in.e - in.p), "bad list of originals");
    one.reserve(n);
    for (u32 i = 0; i < n; i++) {
      One o;
      o.name = in.until(0);
      u64 c = in.v();
      o.commit = a.six ? i64(c) - 1 : c ? next + unzz((c - 1) >> 1) : -1;
      o.inside = !a.six && c && !(c & 1);
      need(o.commit >= -1 && o.commit < i64(a.count[COMMIT]), "bad list of originals");
      if (o.commit >= 0) next = o.commit + 1;
      one.push_back(o);
    }
    auto place = [&](u64 len) {  // the old version has them one behind another
      need(at < 1ull << 62 && len <= a.size && at <= a.size - len, "bad list of originals");
    };
    for (u32 i = 0, k = 0; i < nf; i++) {
      Fr f{at, 0, k};
      u32 c = in.v32();
      need(c && c <= n - k, "bad list of originals");
      k += c;
      if (!a.six) f.off = at += unzz(in.v());
      f.len = in.v32();
      place(f.len);
      at += f.len;
      fr.push_back(f);
      need(i + 1 < nf || k == n, "bad list of originals");
    }
    for (u32 i = 0; i < nb; i++) {
      Big b;
      if (!a.six) at += unzz(in.v());
      b.off = at;
      b.len = in.v();
      b.size = in.v();
      b.crc = get_le(in.take(4).data(), 4);
      need(b.len <= b.size, "bad list of originals");
      place(b.len);
      at += b.len;
      big.push_back(b);
    }
    need(in.p == in.e, "bad list of originals");
  }
  u32 find(const string &name) const {
    i64 r = -1;
    for (u32 i = 0; i < one.size(); i++) {
      if (one[i].inside) continue;
      if (one[i].name == name) return i;
      size_t q = one[i].name.rfind('/');  // without its directories, if that says enough
      if (q != string_view::npos && one[i].name.substr(q + 1) == name) r = r == -1 ? i64(i) : -2;
    }
    need(r != -2, "several files have this name: give it with its directories");
    need(r >= 0, "no such file in the archive");
    return r;
  }
  void append(u32 k, string &out) {
    need(k < big.size(), "bad recipe");
    const Big &b = big[k];
    string_view z = a.read(b.off, b.len);
    if (b.len == b.size) {
      need(crc32(z) == b.crc, "content damaged");
      out += z;
      return;
    }
    need(full_size(z) == b.size, "content damaged");
    size_t n = out.size();
    out.resize(n + b.size);
    unzip_to(z, &out[n], b.size);
  }

  // the files of a release, all of them unpacked
  struct Files {
    Archive *a = nullptr;
    struct F {
      string path;
      u32 ref, mode, from, to;
      u64 size;
    };  // from, to: its pieces
    vector<F> f;
    vector<Archive::Piece> v;
    u64 sum = 0;
    size_t count() const { return f.size(); }
    u64 total() const { return sum; }
    const string &path(size_t i) const { return f[i].path; }
    u64 size(size_t i) const { return f[i].size; }
    void append(size_t i, string &out) const {
      for (u32 p = f[i].from; p < f[i].to; p++) out.append(a->slots[v[p].slot].p + v[p].off, v[p].n);
    }
    void open(Archive &x, u32 commit) {
      a = &x;
      std::function<void(u32, const string &)> walk = [&](u32 t, const string &p) {
        need(!a->raw_tree(t) && p.size() < 1 << 16, "bad tree");
        for (auto &e : a->tree(t)) {
          string q = p + string(entry_name(e));
          if (e.to == TREE) walk(e.ref, q + "/");
          else if (e.to == BLOB) f.push_back({q, e.ref, u32(strtoul(e.s, nullptr, 8)), 0, 0, 0});
        }
      };
      walk(a->top(commit).first, "");
      vector<u32> l;
      for (auto &y : f) l.push_back(y.ref);
      a->prepare(BLOB, l);
      a->look_up(l);
      v.reserve(16384);
      for (auto &y : f) {
        y.from = v.size();
        sum += y.size = a->parts(y.ref, v);
        y.to = v.size();
      }
      l.resize(a->slots.size());
      for (u32 i = 0; i < l.size(); i++) l[i] = i;
      a->load(l);
    }
  };
  // what a frame of recipes holds of one original
  struct Note {
    u64 size;
    Sha256 sum;
    u32 big;
    string_view num, head, text, bin;
  };
  u32 now = ~0u;
  bool busy = false;  // a recipe is being followed: its frame must stay
  Mem fmem;
  vector<Note> notes;
  const Note &note(u32 i) {
    u32 k = std::upper_bound(fr.begin(), fr.end(), i, [](u32 x, const Fr &f) { return x < f.first; }) - fr.begin() - 1;
    if (k != now) {
      need(!busy, "internal error: another frame of recipes while one is in use");
      now = ~0u;
      notes.clear();
      fmem = Mem();
      In in(unzip(a.read(fr[k].off, fr[k].len), fmem));
      u32 n = (k + 1 < fr.size() ? fr[k + 1].first : one.size()) - fr[k].first;
      vector<std::array<u64, 4>> z(n);
      notes.resize(n);
      for (u32 j = 0; j < n; j++) {
        notes[j].size = in.v();
        notes[j].big = in.v32();
        for (u64 &q : z[j]) q = in.v();
      }
      for (u32 j = 0; j < n; j++) notes[j].num = in.take(z[j][0]);
      for (u32 j = 0; j < n; j++) notes[j].head = in.take(z[j][1]);
      for (u32 j = 0; j < n; j++) notes[j].text = in.take(z[j][2]);
      for (u32 j = 0; j < n; j++) {
        memcpy(notes[j].sum.data(), in.take(32).data(), 32);
        notes[j].bin = in.take(z[j][3]);
      }
      need(in.p == in.e, "bad frame of recipes");
      now = k;
    }
    return notes[i - fr[k].first];
  }
  void build(u32 i, string &out, const Known *known = nullptr) {  // the original, byte by byte; its SHA-256 is compared
    const Note &t = note(i);
    Files f;
    struct Hold {
      bool &b;
      Hold(bool &x) : b(x) { b = true; }
      ~Hold() { b = false; }
    } hold(busy);
    if (one[i].commit >= 0 && t.num.size() && t.num[0] != N_BIG) f.open(a, one[i].commit);
    Cook<Files> c{f, t.num, t.head, t.text, t.bin, [&](u32 k, string &o) { append(t.big + k, o); }, known};
    out.clear();
    need(t.size < 1ull << 32, "bad recipe");
    out.reserve(t.size + 64);
    c.run(out);
    need(out.size() == t.size && sha256(out) == t.sum, "the original does not come back the same: SHA-256 differs");
  }
};

inline const bool can_unbox = [] {
  original_inside = [](Archive &a, u32 k) {
    Archive b;
    Borrow l(b, a.f.fd, a.size, a.slot);
    b.depth = a.depth + 1;
    Originals o(b);
    need(k < o.one.size(), "bad reference");
    string s;
    o.build(k, s);
    return s;
  };
  return true;
}();

// ---- writing
struct Original {  // one file of the folder, ready for the archive
  string name, pkg, version;
  Recipe r;
  struct F {
    string path;
    u32 mode;
    Sha sha;
  };
  vector<F> files;
  bool release = false, inside = false;  // inside: a packed file found in a file of the folder
  i64 time = 0, commit = -1;
  int how = 0;  // 0: put together again, 1: as it is, 2: put together, a part inside as it is
  string why;
};
struct Pool {  // contents without repetition; they stay in memory until the archive is written
  std::mutex mu;
  std::unordered_set<Sha, ShaHash> have;
  std::deque<string> keep;
  vector<Input> in;
  std::unordered_set<Sha, ShaHash> tried;                       // packed files inside others
  std::deque<Original> inside;                                  // those that can be taken apart
  std::unordered_map<Sha, Original *, ShaHash> box;  // by the SHA-1 of the packed file
  Sha put(int kind, string_view d) {
    Sha h = Archive::git_sha(kind, d);
    std::lock_guard<std::mutex> l(mu);
    if (have.insert(h).second) {
      keep.emplace_back(d);
      in.push_back({h, kind, keep.back()});
    }
    return h;
  }
};
struct FromMemory {
  const vector<Item> &v;
  size_t count() const { return v.size(); }
  u64 total() const {
    u64 z = 0;
    for (auto &x : v) z += x.data.size();
    return z;
  }
  const string &path(size_t i) const { return v[i].path; }
  u64 size(size_t i) const { return v[i].data.size(); }
  void append(size_t i, string &out) const { out += v[i].data; }
};
inline void write_recipe(string_view s, Taken &t, Original &o, const Known *known = nullptr) {  // tried out before it is kept
  auto fresh = [&] {
    o.r = Recipe();
    o.r.size = s.size();
    o.r.sum = sha256(s);
  };
  fresh();
  bool good = false;
  if (t.top.gz && !t.top.whole) o.why = "the library cannot repeat the compressed stream";
  else if (t.top.gz || t.top.tar || t.top.zip.size()) {
    Writing{o.r}.node(t.top, t.files);
    FromMemory f{t.files};
    string back;
    try {
      Cook<FromMemory> c{f, In(o.r.num), In(o.r.head), In(o.r.text), In(o.r.bin), [&](u32 k, string &to) { to += o.r.big.at(k); }, known};
      c.run(back);
    } catch (std::exception &e) { back.clear(); }
    good = back == s;
    if (!good) o.why = "the rebuilt file differs from the original";
    int part = 0;
    for (size_t i = 0; i < t.top.ents.size(); i++) {
      auto &e = t.top.ents[i];
      Layer *l = t.top.layer(i);
      if (l && !l->whole) {
        part++;
        o.why += (o.why.empty() ? "" : ", ") + e.path + " as is, " + std::to_string(e.size) + " B";
      }
    }
    for (auto &m : t.top.zip)
      if (!m.whole) part++, o.why += (o.why.empty() ? "" : ", ") + m.name + " as is, " + std::to_string(m.packed) + " B";
    o.how = part ? 2 : 0;
  } else o.why = "not a .tgz, .gem, .tar, .whl or .zip, or damaged";
  if (!good) {
    fresh();
    o.how = 1;
    putv(o.r.num, N_BIG);
    putv(o.r.num, 0);
    o.r.big.emplace_back(s);
  }
}
inline bool keep_inner = false;  // --keep-inner: packed files inside a release stay as they are
// a packed file inside a release that is worth taking apart
inline bool worth_opening(string_view path, string_view s) {
  auto ends = [&](string_view e) { return path.size() > e.size() && path.substr(path.size() - e.size()) == e; };
  return !keep_inner && s.size() >= 16384 && (ends(".tar.gz") || ends(".tgz")) && gz_head(s);
}
inline void name_inside(Original &o, const string &path) {
  o.inside = true;
  o.name = path;
  name_parts(path, o.pkg, o.version);
  o.pkg = "\x02" + path.substr(0, path.rfind('/') + 1) + o.pkg;
}
inline void open_inside(const string &path, string_view s, const Sha &h, Pool &pool);
inline void list_files(const Taken &t, Original &o, Pool &pool, bool open = true) {  // what the archive has to know of the release
  if (!o.inside) o.pkg = t.pkg, o.version = t.version;
  o.release = t.release;
  o.time = std::min<i64>(std::max<i64>(t.time, 0), 1ll << 33);
  for (auto &f : t.files) {
    o.files.push_back({f.path, f.mode, pool.put(BLOB, f.data)});
    if (open && worth_opening(f.path, f.data)) open_inside(f.path, f.data, o.files.back().sha, pool);
  }
}
inline void open_inside(const string &path, string_view s, const Sha &h, Pool &pool) {
  {
    std::lock_guard<std::mutex> l(pool.mu);
    if (!pool.tried.insert(h).second) return;
  }
  Taken t;
  Original o;
  take_apart(s, path, t);
  if (!t.release || t.files.empty()) return;
  write_recipe(s, t, o);
  if (o.how) return;
  name_inside(o, path);
  list_files(t, o, pool, false);
  std::lock_guard<std::mutex> l(pool.mu);
  pool.inside.push_back(std::move(o));
  pool.box[h] = &pool.inside.back();
}
inline void prepare_original(string_view s, Original &o, Pool &pool) {
  Taken t;
  take_apart(s, o.name, t);
  write_recipe(s, t, o);
  list_files(t, o, pool);
}

// "1.10.0-beta.2" as numbers and words. A word stands before the end, the end before a number: 1.0.0-rc.1 < 1.0.0 < 1.0.0.1
inline bool older(const string &a, const string &b) {
  size_t i = 0, j = 0;
  auto next = [](const string &s, size_t &p, string &w) {  // 0 word, 1 end, 2 number
    while (p < s.size() && s[p] == '.') p++;
    w.clear();
    if (p >= s.size() || s[p] == '+') return 1;
    bool num = isdigit(u8(s[p]));
    if (!num && !isalpha(u8(s[p]))) return w += s[p++], 0;
    while (p < s.size() && (num ? isdigit(u8(s[p])) : isalpha(u8(s[p])))) w += s[p++];
    if (num) w.erase(0, std::min(w.find_first_not_of('0'), w.size() - 1));
    return num ? 2 : 0;
  };
  for (;;) {
    string x, y;
    int p = next(a, i, x), q = next(b, j, y);
    if (p != q) return p < q;
    if (p == 1) return false;
    if (p == 2 && x.size() != y.size()) return x.size() < y.size();
    if (x != y) return x < y;
  }
}

// a frame of recipes: the files a..e of o. first: number of the first separate content of every one of them
inline string recipe_frame(const vector<const Recipe *> &r, const vector<u64> &first) {
  string s;
  for (size_t j = 0; j < r.size(); j++)
    for (u64 q : {r[j]->size, first[j], u64(r[j]->num.size()), u64(r[j]->head.size()), u64(r[j]->text.size()), u64(r[j]->bin.size())}) putv(s, q);
  for (auto x : r) s += x->num;
  for (auto x : r) s += x->head;
  for (auto x : r) s += x->text;
  for (auto x : r) s.append((const char *)x->sum.data(), 32), s += x->bin;
  return s;
}
struct Pressed {  // a content with a place of its own
  string z;
  u64 size;
  u32 crc;
  Pressed(string &b, int level) : size(b.size()), crc(crc32(b)) {
    if (b.size() && b.size() < 1u << 31) {
      z = zip(b, level);
      if (z.size() + b.size() / 512 < b.size()) return;
    }
    z = b;
  }
};
const size_t RECIPES = 1 << 20;  // bytes in a frame of recipes, before zstd
struct Originals_writer {
  vector<Original> &o;  // in their order in the archive
  size_t frame = RECIPES;
  int level = 19;
  struct F {
    u32 count;
    string z;
  };
  vector<F> f;
  vector<std::unique_ptr<Pressed>> big;
  // everything that does not depend on the place in the file
  void press() {
    vector<std::pair<u32, u32>> cut;
    size_t z = 0;
    for (u32 i = 0; i < o.size(); i++) {
      auto &r = o[i].r;
      size_t k = r.num.size() + r.head.size() + r.text.size() + r.bin.size() + 48;
      if (cut.empty() || z + k > frame) cut.push_back({i, i}), z = 0;
      cut.back().second = i + 1;
      z += k;
    }
    vector<string *> all;
    vector<u64> first;
    for (auto &x : o) {
      first.push_back(all.size());
      for (auto &b : x.r.big) all.push_back(&b);
    }
    f.resize(cut.size());
    big.resize(all.size());
    parallel(cut.size() + all.size(), [&](size_t i) {
      if (i < cut.size()) {
        vector<const Recipe *> r;
        for (u32 j = cut[i].first; j < cut[i].second; j++) r.push_back(&o[j].r);
        f[i] = {cut[i].second - cut[i].first, zip(recipe_frame(r, vector<u64>(first.begin() + cut[i].first, first.begin() + cut[i].second)), level)};
        return;
      }
      string &b = *all[i - cut.size()];
      big[i - cut.size()].reset(new Pressed(b, level));
      string().swap(b);
    });
  }
  void place(Store &s) {
    for (auto &x : o) s.one.push_back({x.name, x.commit, x.inside});
    for (auto &x : f) s.rec.push_back({x.count, u32(x.z.size()), 0, x.z, &x == &f.back()});
    for (auto &b : big) s.big.push_back({0, b->z.size(), b->size, b->crc, b->z, true});
  }
};

// git objects of the releases: every package is a chain of commits, one for every original
struct Commits {
  vector<u32> of;       // input number of every commit -> original
  vector<string> lead;  // Writer::lead
  Sha tree(Pool &p, const vector<Original::F> &f, size_t a, size_t e, size_t skip) {
    string s;
    while (a < e) {
      const string &x = f[a].path;
      size_t q = x.find('/', skip), z = a + 1;
      auto add = [&](const char *mode, string_view name, const Sha &h) {
        s += mode;
        s += ' ';
        s += name;
        s += '\0';
        s.append((const char *)h.data(), 20);
      };
      if (q == string::npos) add(f[a].mode == 0120000 ? "120000" : f[a].mode == 0100755 ? "100755" : "100644", string_view(x).substr(skip), f[a].sha);
      else {
        while (z < e && !f[z].path.compare(0, q + 1, x, 0, q + 1)) z++;
        add("40000", string_view(x).substr(skip, q - skip), tree(p, f, a, z, q + 1));
      }
      a = z;
    }
    return p.put(TREE, s);
  }
  static string text(const Sha &tree, const Sha *parent, i64 time, size_t i) {
    string t = " " + std::to_string(time) + " +0000\n", s = "tree " + hex(tree.data()) + "\n";
    if (parent) s += "parent " + hex(parent->data()) + "\n";
    return s + "author dva <dva>" + t + "committer dva <dva>" + t + "\n" + std::to_string(i) + "\n";
  }
  void make(vector<Original> &o, Pool &p) {
    string last;
    Sha parent{};
    bool have = false;
    size_t groups = 0;
    for (size_t i = 0; i < o.size(); i++) groups += o[i].release && (!i || o[i].pkg != o[i - 1].pkg);
    for (u32 i = 0; i < o.size(); i++) {
      if (!o[i].release) continue;
      if (!have || o[i].pkg != last) have = false, last = o[i].pkg;
      parent = p.put(COMMIT, text(tree(p, o[i].files, 0, o[i].files.size(), 0), have ? &parent : nullptr, o[i].time, i));
      have = true;
      of.push_back(i);
      lead.push_back(groups > 1 ? last + "\x01" : "");
    }
  }
};
}  // namespace dva
