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
    u64 at = in.v();
    need(n <= u64(in.e - in.p) && nf <= n && nb <= u64(in.e - in.p), "bad list of originals");
    one.reserve(n);
    for (u32 i = 0; i < n; i++) {
      One o;
      o.name = in.until(0);
      o.commit = i64(in.v()) - 1;
      need(o.commit < i64(a.count[COMMIT]), "bad list of originals");
      one.push_back(o);
    }
    for (u32 i = 0, k = 0; i < nf; i++) {
      Fr f{at, 0, k};
      u32 c = in.v32();
      need(c && c <= n - k, "bad list of originals");
      k += c;
      at += f.len = in.v32();
      fr.push_back(f);
      need(i + 1 < nf || k == n, "bad list of originals");
    }
    for (u32 i = 0; i < nb; i++) {
      Big b;
      b.off = at;
      b.len = in.v();
      b.size = in.v();
      b.crc = get_le(in.take(4).data(), 4);
      need(b.len <= b.size && b.len <= a.size - std::min(a.size, at), "bad list of originals");
      at += b.len;
      big.push_back(b);
    }
    need(in.p == in.e, "bad list of originals");
  }
  u32 find(const string &name) const {
    i64 r = -1;
    for (u32 i = 0; i < one.size(); i++) {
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
  Mem fmem;
  vector<Note> notes;
  const Note &note(u32 i) {
    u32 k = std::upper_bound(fr.begin(), fr.end(), i, [](u32 x, const Fr &f) { return x < f.first; }) - fr.begin() - 1;
    if (k != now) {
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
  void build(u32 i, string &out) {  // the original, byte by byte; its SHA-256 is compared
    const Note &t = note(i);
    Files f;
    if (one[i].commit >= 0 && t.num.size() && t.num[0] != N_BIG) f.open(a, one[i].commit);
    Cook<Files> c{f, t.num, t.head, t.text, t.bin, [&](u32 k, string &o) { append(t.big + k, o); }};
    out.clear();
    need(t.size < 1ull << 32, "bad recipe");
    out.reserve(t.size + 64);
    c.run(out);
    need(out.size() == t.size && sha256(out) == t.sum, "the original does not come back the same: SHA-256 differs");
  }
};

// ---- writing
struct Pool {  // contents without repetition; they stay in memory until the archive is written
  std::mutex mu;
  std::unordered_set<Sha, ShaHash> have;
  std::deque<string> keep;
  vector<Input> in;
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
struct Original {  // one file of the folder, ready for the archive
  string name, pkg, version;
  Recipe r;
  struct F {
    string path;
    u32 mode;
    Sha sha;
  };
  vector<F> files;
  bool release = false;
  i64 time = 0, commit = -1;
  int how = 0;  // 0: put together again, 1: as it is, 2: put together, a part inside as it is
  string why;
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
inline void prepare_original(string_view s, Original &o, Pool &pool) {
  Taken t;
  take_apart(s, o.name, t);
  o.pkg = t.pkg;
  o.version = t.version;
  o.release = t.release;
  o.time = std::min<i64>(std::max<i64>(t.time, 0), 1ll << 33);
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
      Cook<FromMemory> c{f, In(o.r.num), In(o.r.head), In(o.r.text), In(o.r.bin), [&](u32 k, string &to) { to += o.r.big.at(k); }};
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
  for (auto &f : t.files) o.files.push_back({f.path, f.mode, pool.put(BLOB, f.data)});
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

struct Originals_writer {
  vector<Original> &o;  // in their order in the archive
  size_t frame = 1 << 20;
  int level = 19;
  u64 recipes = 0, kept = 0, list = 0;  // bytes in the archive
  struct B {
    string z;
    u64 size;
    u32 crc;
  };
  string body, fr;
  vector<B> bigs;
  u32 frames = 0;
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
    vector<string *> big;
    vector<u32> first;
    for (auto &x : o) {
      first.push_back(big.size());
      for (auto &b : x.r.big) big.push_back(&b);
    }
    vector<string> f(cut.size());
    bigs.resize(big.size());
    parallel(cut.size() + big.size(), [&](size_t i) {
      if (i < cut.size()) {
        string s;
        auto each = [&](auto g) {
          for (u32 j = cut[i].first; j < cut[i].second; j++) g(o[j].r, j);
        };
        each([&](Recipe &r, u32 j) {
          for (u64 q : {r.size, u64(first[j]), u64(r.num.size()), u64(r.head.size()), u64(r.text.size()), u64(r.bin.size())}) putv(s, q);
        });
        each([&](Recipe &r, u32) { s += r.num; });
        each([&](Recipe &r, u32) { s += r.head; });
        each([&](Recipe &r, u32) { s += r.text; });
        each([&](Recipe &r, u32) { s.append((const char *)r.sum.data(), 32), s += r.bin; });
        f[i] = zip(s, level);
        return;
      }
      string &b = *big[i - cut.size()];
      B &q = bigs[i - cut.size()];
      q.size = b.size();
      q.crc = crc32(b);
      if (b.size() && b.size() < 1u << 31) {
        q.z = zip(b, level);
        if (q.z.size() + b.size() / 512 < b.size()) {
          string().swap(b);
          return;
        }
      }
      q.z.swap(b);
    });
    frames = cut.size();
    for (u32 i = 0; i < cut.size(); i++) {
      putv(fr, cut[i].second - cut[i].first);
      putv(fr, f[i].size());
      body += f[i];
    }
    recipes = body.size();
    for (auto &b : bigs) kept += b.z.size();
  }
  string place(u64 at, PageRef &index) {
    string s = body, l;
    putv(l, o.size());
    putv(l, frames);
    putv(l, bigs.size());
    putv(l, at);
    for (auto &x : o) {
      l += x.name;
      l += '\0';
      putv(l, x.commit + 1);
    }
    l += fr;
    for (auto &b : bigs) {
      putv(l, b.z.size());
      putv(l, b.size);
      put_le(l, b.crc, 4);
      s += b.z;
    }
    string z = zip(l, level);
    index = {0, 0, at + s.size(), u32(z.size()), crc32(z)};
    list = z.size();
    return s + z;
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
  void make(vector<Original> &o, Pool &p) {
    string last;
    Sha parent{};
    bool have = false;
    size_t groups = 0;
    for (size_t i = 0; i < o.size(); i++) groups += o[i].release && (!i || o[i].pkg != o[i - 1].pkg);
    for (u32 i = 0; i < o.size(); i++) {
      if (!o[i].release) continue;
      if (!have || o[i].pkg != last) have = false, last = o[i].pkg;
      string t = " " + std::to_string(o[i].time) + " +0000\n", s = "tree " + hex(tree(p, o[i].files, 0, o[i].files.size(), 0).data()) + "\n";
      if (have) s += "parent " + hex(parent.data()) + "\n";
      s += "author dva <dva>" + t + "committer dva <dva>" + t + "\n" + std::to_string(i) + "\n";
      parent = p.put(COMMIT, s);
      have = true;
      of.push_back(i);
      lead.push_back(groups > 1 ? last + "\x01" : "");
    }
  }
};
}  // namespace dva
