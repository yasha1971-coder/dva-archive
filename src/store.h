// store.h: where everything goes in the file, and how a new state of an archive takes the place of the old one (FORMAT.md, parts 2, 3, 11).
#pragma once
#include "delta.h"
#include "sha256.h"

namespace dva {
inline double clock_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
inline void new_name(const string &from, const string &to) {  // rename that never replaces a file
  const char *there = "there is a file of this name already";
  if (!renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE)) return;
  need(errno != EEXIST, there);
  struct stat st;  // a file system that does not know this call
  need(lstat(to.c_str(), &st) && errno == ENOENT, there);
  need(!rename(from.c_str(), to.c_str()), "cannot give the file its name");
}

// The seal of the version before (FORMAT.md, part 13)
inline bool old_seal(Archive &a) {
  u64 end = a.slot.off + a.slot.len + 40;
  if (end > a.size || a.read(end - 40, 8) != "DVA6END\n") return false;
  string head(a.read(0, DATA));
  head.replace(8 + (1 - a.which) * SLOT, SLOT, SLOT, '\0');  // an addition that was cut off may have left something in the record that does not count
  Sum256 m;
  m.add(head);
  m.add(a.read(DATA, end - 32 - DATA));
  Sha256 h = m.end();
  return !memcmp(h.data(), a.read(end - 32, 32).data(), 32);
}

// The file: start (mark, two state records), the part that never changes, the tail. An addition writes new finished frames behind the part that never changes
// and the tail anew: frames that are not full yet, unfinished pages, the list of originals, the root, the seal.
struct Store {
  struct Fr {
    FrameRef r;
    string_view z;  // what is to be written: data, and the SHA-1 values or the checksum behind them. Empty: it is at its place
    bool open = false;
  };
  struct Page {
    PageRef p{};
    bool stay = false;
    vector<Fr> f;
  };  // stay: finished, at its place
  struct Rec {
    u32 count, len;
    u64 off;
    string_view z;
    bool open = false;
  };  // a frame of recipes: number of originals in it
  struct Big {
    u64 off, len, size;
    u32 crc;
    string_view z;
    bool put = false;
  };
  struct Named {
    string name;
    i64 commit;
    bool inside;
  };
  vector<Page> pg[SPACES];
  vector<Rec> rec;
  vector<Big> big;
  vector<Named> one;
  std::deque<string> keep;
  u64 base = DATA, tail = DATA;  // end of the part that never changes: before, after
  bool small = false, inner = false;  // inner: --keep-inner
  u32 packed = 0, trees0 = 0;
  Sum256 sum;  // of the file from place 72 to base
  size_t page_size = 64;
  int level = 19;
  u64 size = 0, recipes = 0, kept = 0, list = 0;  // sizes of the last state

  std::mutex mu;
  string_view hold(string s) {
    std::lock_guard<std::mutex> l(mu);
    keep.push_back(std::move(s));
    return keep.back();
  }
  // everything that is in an archive already
  void take(Archive &a) {
    base = a.tail;
    small = a.small;
    inner |= a.keep;
    packed = a.packed;
    trees0 = a.trees0;
    // the seal is compared before anything is built on this archive. The part that never changes is not read again: if it is damaged, the seal of the next state will not fit either
    if (a.six) {
      need(old_seal(a), "the archive has changed since it was written: SHA-256 differs, nothing was added");
      sum.add(a.read(DATA, base - DATA));
    } else {
      sum.total = (base - DATA) / 64 * 64;
      for (int i = 0; i < 8; i++) sum.h[i] = get_le(&a.mid[4 * i], 4);
      sum.add(a.read(DATA + sum.total, base - DATA - sum.total));
      Sum256 all = sum;
      u64 from = base + a.jump, end = a.slot.off + a.slot.len;
      need(from <= end, "bad root");
      all.add(a.read(from, end - from));
      all.add(a.slot.bytes());
      Sha256 h = all.end();
      need(!memcmp(h.data(), a.read(end, 32).data(), 32), "the archive has changed since it was written: SHA-256 differs, nothing was added");
    }
    for (int k = 0; k < SPACES; k++)
      for (size_t i = 0; i < a.pages[k].size(); i++) {
        Page p;
        p.p = a.pages[k][i];
        p.stay = p.p.off < base;
        if (!p.stay)
          for (auto &r : a.page(k, i)) {
            Fr f{r, {}, false};
            if (r.off >= base) f.z = a.read(r.off, r.len + after(k, r));
            p.f.push_back(f);
          }
        pg[k].push_back(std::move(p));
      }
    for (int k : {COMMIT, TREE, EDIT, TEXT})
      if (pg[k].size() && !pg[k].back().stay && pg[k].back().f.back().z.size()) pg[k].back().f.back().open = true;
  }
  // the last frame of a kind, if it may go on growing
  Fr *open(int k) { return pg[k].size() && !pg[k].back().stay && pg[k].back().f.back().open ? &pg[k].back().f.back() : nullptr; }
  Fr &add(int k, u64 first, u32 n, u32 len, string z, bool grows) {
    if (pg[k].empty() || pg[k].back().stay || pg[k].back().f.size() >= page_size) pg[k].emplace_back();
    auto &l = pg[k].back().f;
    if (l.size()) l.back().open = false;
    l.push_back({{first, n, 0, len}, hold(std::move(z)), grows});
    return l.back();
  }
  // the bytes of a new state, laid out for place at. at == base: the final place; otherwise a copy far behind, which leaves everything from base on alone
  string lay(u64 at, u64 gen, Slot &sl) {
    string s;
    auto put = [&](Page &p, bool open) {
      for (auto &f : p.f)
        if (f.z.size() && f.open == open) f.r.off = at + s.size(), s += f.z;
    };
    auto page = [&](int k, Page &p) {
      string t;
      u64 num = p.f[0].r.first, q = 0;
      for (auto &f : p.f) {
        auto &r = f.r;
        putv(t, r.first - num);
        putv(t, r.n);
        putv(t, r.len);
        putv(t, zz(i64(r.off - q)));
        num = r.first + r.n;
        q = r.off + r.len + after(k, r);
      }
      p.p = {p.f[0].r.first, num, at + s.size(), u32(t.size()), crc32(t)};
      s += t;
    };
    auto done = [&](Page &p) {
      bool open = p.f.size() < page_size;
      for (auto &f : p.f) open |= f.open;
      return !open;
    };
    auto recs = [&](bool open) {
      for (auto &r : rec)
        if (r.z.size() && r.open == open) r.off = at + s.size(), s += r.z;
    };
    for (auto &kp : pg)
      for (auto &p : kp)
        if (!p.stay) put(p, false);
    recs(false);
    for (auto &b : big)
      if (b.put) b.off = at + s.size(), s += b.z;
    for (int k = 0; k < SPACES; k++)
      for (auto &p : pg[k])
        if (!p.stay && done(p)) page(k, p);
    Sum256 all = sum;
    size_t from = 0;
    if (at == base) all.add(s), from = s.size();
    tail = base + from;
    string mid;
    for (u32 h : all.h) put_le(mid, h, 4);
    for (auto &kp : pg)
      for (auto &p : kp)
        if (!p.stay) put(p, true);
    recs(true);
    for (int k = 0; k < SPACES; k++)
      for (auto &p : pg[k])
        if (!p.stay && !done(p)) page(k, p);
    // the list of originals
    string l;
    putv(l, one.size());
    putv(l, rec.size());
    putv(l, big.size());
    i64 next = 0;
    for (auto &o : one) {
      l += o.name;
      l += '\0';
      putv(l, o.commit < 0 ? 0 : zz(o.commit - next) * 2 + 1 + o.inside);
      if (o.commit >= 0) next = o.commit + 1;
    }
    u64 q = 0;
    recipes = kept = 0;
    for (auto &r : rec) putv(l, r.count), putv(l, zz(i64(r.off - q))), putv(l, r.len), q = r.off + r.len, recipes += r.len;
    for (auto &b : big) putv(l, zz(i64(b.off - q))), putv(l, b.len), putv(l, b.size), put_le(l, b.crc, 4), q = b.off + b.len, kept += b.len;
    string z = zip(l, level);
    PageRef oa{0, 0, at + s.size(), u32(z.size()), crc32(z)};
    list = z.size();
    s += z;
    string r;
    putv(r, 7);
    putv(r, tail);
    putv(r, at - base);
    putv(r, small + 2 * inner);
    putv(r, packed);
    putv(r, trees0);
    r += mid;
    q = 0;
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
    ref(oa);
    sl.gen = gen;
    sl.off = at + s.size();
    sl.len = r.size();
    sl.crc = crc32(r);
    s += r;
    all.add(string_view(s).substr(from));
    all.add(sl.bytes());
    Sha256 h = all.end();
    s.append((const char *)h.data(), 32);
    return s;
  }
  typedef std::function<void(int fd, u64 size, const Slot &)> Check;  // reads everything new back before the new state counts; throws if anything differs

  void fill(Io &io, int fd, const Check &check) {  // a whole new archive into an empty file; it is on the disk when this ends
    Slot sl;
    string s = lay(DATA, 1, sl), h(MAGIC, 8);
    h += sl.bytes();
    h += string(SLOT, 0);
    io.write(fd, h, 0);
    io.write(fd, s, DATA);
    size = DATA + s.size();
    check(fd, size, sl);
    io.flush(fd);
  }
  static void flush_folder(const string &path) {  // the name itself must be on the disk too
    Fd dir;
    size_t cut = path.rfind('/');
    dir.fd = ::open(cut == string::npos ? "." : cut ? path.substr(0, cut).c_str() : "/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir.fd >= 0) fsync(dir.fd);
  }
  int into = -1;  // repack: an open file that gets its name later
  void create(Io &io, const string &path, const Check &check) {
    if (into >= 0) return fill(io, into, check);
    Fd f;
    string tmp = path + ".new";
    f.fd = ::open(tmp.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
    need(f.fd >= 0, "cannot create archive");
    fill(io, f.fd, check);
    // the name is given at the very end, and never to a file that is there already: it may be the only copy of somebody's originals
    new_name(tmp, path);
    flush_folder(path);
  }
  // 1. the new state goes behind everything, with room for its final copy before it; 2. it counts from now on; 3. it is copied to its place over the old tail;
  // 4. the copy counts; 5. the rest is cut off. Whenever this stops, one of the two state records leads to a whole state.
  void replace(Io &io, Archive &a, const Check &check) {
    int fd = a.f.fd, w = 1 - a.which;
    Slot sl, s1;
    u64 room = lay(base, a.slot.gen + 2, sl).size();
    u64 far = std::max(a.size, base + room + 64);
    string s = lay(far, a.slot.gen + 1, s1);
    try {
      io.write(fd, s, far);
      check(fd, far + s.size(), s1);
      io.flush(fd);
    } catch (...) {  // a full disk, or the check failed: the archive is as it was, what was written behind it goes away
      if (ftruncate(fd, a.size)) {}
      throw;
    }
    io.write(fd, s1.bytes(), 8 + w * SLOT);
    io.flush(fd);
    if (a.six) io.write(fd, {MAGIC, 8}, 0);
    s = lay(base, a.slot.gen + 2, sl);
    need(base + s.size() <= far, "no room for the tail");
    io.write(fd, s, base);
    io.flush(fd);
    io.write(fd, sl.bytes(), 8 + (1 - w) * SLOT);
    io.flush(fd);
    size = base + s.size();
    io.cut(fd, size);
  }
};
}  // namespace dva
