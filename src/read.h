// read.h: an archive opened for reading (FORMAT.md, parts 2-4, 12). Nothing but the root and the needed pages and frames is read.
#pragma once
#include "weave.h"

namespace dva {
static const char MAGIC[8] = {'D', 'V', 'A', '7', '\r', '\n', 0x1a, '\n'};  // the program before wrote '6' (FORMAT.md, part 13)
static const u32 SLOT = 32, DATA = 8 + 2 * SLOT;  // file: magic, two slots, data
struct Slot {
  u64 gen = 0, off = 0;
  u32 len = 0, crc = 0;  // newest valid slot points to the root
  string bytes() const {
    string s;
    put_le(s, gen, 8);
    put_le(s, off, 8);
    put_le(s, len, 4);
    put_le(s, crc, 4);
    put_le(s, crc32(s), 4);
    put_le(s, 0, 4);
    return s;
  }
  static bool get(const char *p, Slot &s) {
    if (get_le(p + 24, 4) != crc32({p, 24}) || get_le(p + 28, 4)) return false;
    s.gen = get_le(p, 8);
    s.off = get_le(p + 8, 8);
    s.len = get_le(p + 16, 4);
    s.crc = get_le(p + 20, 4);
    return s.gen > 0;
  }
};
struct FrameRef {
  u64 first;
  u32 n;
  u64 off;
  u32 len;
};  // zstd data at off, then n SHA of 20 bytes. Text space: n bytes from place first on; len == n: they lie there as they are, then their CRC
inline u64 after(int k, const FrameRef &r) { return k != TEXT ? r.n * 20ull : r.len == r.n ? 4 : 0; }  // bytes that follow the data
struct PageRef {
  u64 first, end;
  u64 off;
  u32 len, crc;
};  // first number of the page, number after its last one
struct Archive;
inline string (*original_inside)(Archive &, u32) = nullptr;  // orig.h: an original file that is a file of a release, too

struct Archive {
  Fd f;
  u64 size = 0, reads = 0, bytes = 0;
  Slot slot;
  int which = 0;
  bool six = false;     // written by the program before
  u64 tail = DATA;      // what lies before never changes, what comes after is written anew by every addition
  u64 jump = 0;         // bytes between the tail as it was and the place where it is now: not 0 only while an addition is going on
  bool small = false;   // how it was packed: an addition goes on the same way
  bool keep = false;    // --keep-inner: this, too
  u32 packed = 0;       // files below this number are woven
  u32 trees0 = 0;       // trees below this number belong to the first packing
  string mid;           // a note for the writer: state of SHA-256 over the part before the tail, up to its last whole 64 bytes
  vector<PageRef> pages[SPACES];
  u32 count[KINDS] = {};  // number after the last one
  u64 text_end = 0;
  PageRef origs_at{};
  std::unordered_map<u64, vector<FrameRef>> pc;
  std::unordered_map<u64, std::unique_ptr<Frame>> fc;

  const char *map = nullptr;
  u64 mapped = 0;
  Archive() {}
  Archive(const Archive &) = delete;
  Archive &operator=(const Archive &) = delete;
  ~Archive() {
    if (map) munmap((void *)map, mapped);
  }
  string_view read(u64 off, u64 n) {  // the file is mapped into memory once, nothing is copied
    need(off <= size && n <= size - off, "archive cut short");
    if (!map) {
      void *m = mmap(nullptr, size, PROT_READ, MAP_SHARED, f.fd, 0);
      need(m != MAP_FAILED, "mmap failed");
      map = (const char *)m;
      mapped = size;
    }
    need(off + n <= mapped, "archive cut short");
    reads++;
    bytes += n;
    return {map + off, n};
  }
  void open(const string &path, bool write = false) {
    for (;;) {
      f.fd = ::open(path.c_str(), (write ? O_RDWR : O_RDONLY) | O_CLOEXEC);
      need(f.fd >= 0, "cannot open archive");
      need(!flock(f.fd, write ? LOCK_EX : LOCK_SH), "cannot lock archive");
      if (!write || is(path)) try {  // while this one waited, a repacked archive may have taken the place of the file: what is written to the old one would be lost
          load();
          return;
        } catch (Error &) {
          if (write || is(path)) throw;  // a reader that came just before the change: the old file does not count any more
        }
      if (map) munmap((void *)map, mapped), map = nullptr;
      ::close(f.fd);
      f.fd = -1;
    }
  }
  bool is(const string &path) const {  // the open file still has this name
    struct stat x, y;
    need(!fstat(f.fd, &x), "stat");
    return !stat(path.c_str(), &y) && x.st_ino == y.st_ino && x.st_dev == y.st_dev;
  }
  void load() {
    struct stat st;
    need(!fstat(f.fd, &st), "stat");
    size = st.st_size;
    need(size >= DATA, "not a dva archive");
    string_view h = read(0, DATA);
    need(!memcmp(h.data(), MAGIC, 3) && !memcmp(h.data() + 4, MAGIC + 4, 4) && (h[3] == '6' || h[3] == '7'), "not a dva archive, or one of another version");
    Slot s[2];
    bool ok[2];
    for (int i = 0; i < 2; i++) ok[i] = Slot::get(&h[8 + i * SLOT], s[i]);
    need(ok[0] || ok[1], "both state records damaged");
    which = ok[1] && (!ok[0] || s[1].gen > s[0].gen);
    root(s[which]);
  }
  void root(const Slot &s) {
    slot = s;
    string_view r = read(slot.off, slot.len);
    need(crc32(r) == slot.crc, "root damaged");
    In in(r);
    tail = in.v();
    six = tail != 7;  // the root tells the version; an old one starts with a place in the file, which is never below 72
    if (!six) {
      tail = in.v();
      jump = in.v();
      u32 how = in.v32();
      need(how < 4, "archive of a later version");
      small = how & 1;
      keep = how >> 1;
    }
    need(tail >= DATA && tail <= size, "bad root");
    packed = in.v32();
    trees0 = ~0u;
    if (!six) trees0 = in.v32(), mid = string(in.take(32));
    u64 at = 0;
    auto page = [&](PageRef &p) {
      p.off = at += unzz(in.v());
      p.len = in.v32();
      p.crc = get_le(in.take(4).data(), 4);
      at += p.len;
    };
    for (int k = 0; k < SPACES; k++) {
      u32 c = in.v32();
      need(!six || k != EDIT || !c, "this archive holds tags, dva never wrote such a one");
      u64 first = 0, most = k == TEXT ? 1ull << 60 : 1ull << 31;
      pages[k].clear();
      while (c--) {
        PageRef p;
        u64 gap = in.v(), wide = in.v();
        need(wide && gap < most && wide < most && gap + wide < most - first, "bad root");
        p.first = first + gap;
        p.end = first = p.first + wide;
        page(p);
        pages[k].push_back(p);
      }
      if (k < KINDS) count[k] = first;
      else if (k == EDIT) count[BLOB] = std::max<u64>(count[BLOB], first);
      else text_end = first;
    }
    PageRef names{};
    if (six) page(names), need(!names.len, "this archive holds names, dva never wrote such a one");
    page(origs_at);
    need(in.p == in.e, "bad root");
    need(packed <= count[BLOB], "bad root");
    if (six) trees0 = count[TREE];
  }
  const vector<FrameRef> &page(int k, size_t i) {
    auto &keep = pc[u64(k) << 32 | i];
    if (keep.size()) return keep;
    vector<FrameRef> v;
    const PageRef &p = pages[k][i];
    string_view s = read(p.off, p.len);
    need(crc32(s) == p.crc, "page damaged");
    In in(s);
    u64 first = p.first;
    u64 at = 0;
    while (in.p < in.e) {
      FrameRef r;
      r.first = first += in.v32();
      r.n = in.v32();
      r.len = in.v32();
      at += unzz(in.v());
      r.off = at;
      at += r.len + after(k, r);
      need(r.n, "bad page");
      first += r.n;
      v.push_back(r);
    }
    need(v.size() && v[0].first == p.first && first == p.end, "bad page");
    return keep = std::move(v);
  }
  bool where(int k, u64 x, FrameRef &r) {  // numbers may have gaps between frames
    size_t i =
        std::upper_bound(pages[k].begin(), pages[k].end(), x, [](u64 a, const PageRef &p) { return a < p.first; }) - pages[k].begin();
    if (!i || x >= pages[k][i - 1].end) return false;
    auto &v = page(k, i - 1);
    size_t j = std::upper_bound(v.begin(), v.end(), x, [](u64 a, const FrameRef &r) { return a < r.first; }) - v.begin();
    if (!j || x - v[j - 1].first >= v[j - 1].n) return false;
    r = v[j - 1];
    return true;
  }
  FrameRef where(int k, u64 x) {
    FrameRef r;
    need(where(k, x, r), "bad reference");
    return r;
  }
  FrameRef holder(int k, u32 x) {  // the frame that has this object, and its SHA-1
    FrameRef r;
    if (k == BLOB && x >= packed && where(EDIT, x, r)) return r;
    return where(k, x);
  }
  Frame &frame(int k, u32 x) {
    if (last[k] && x >= last[k]->first && x - last[k]->first < last[k]->n) return *last[k];
    FrameRef r = where(k, x);
    auto &p = fc[u64(k) << 32 | r.first];
    if (!p) p.reset(new Frame(k, r.first, r.n, read(r.off, r.len), trees0));
    last[k] = p.get();
    return *p;
  }
  Frame *last[KINDS] = {};
  void prepare(int k, vector<u32> xs) {  // unpacks the frames of these objects, on several threads
    if (k == BLOB) {
      vector<u32> l;
      size_t n = 0;
      for (u32 x : xs) {
        while (!woven(x) && x != ~0u) {
          Edits *e = edits(x);
          if (!e) {
            l.push_back(x);
            break;
          }
          u32 b = e->one[x - e->first].base;
          x = b == x ? ~0u : b;
        }
        if (woven(x)) xs[n++] = x;
      }
      xs.resize(n);
      if (l.size()) binaries(l);
    }
    std::sort(xs.begin(), xs.end());
    vector<FrameRef> r;
    for (u32 x : xs)
      if (r.empty() || x - r.back().first >= r.back().n) r.push_back(where(k, x));
    r.erase(std::remove_if(r.begin(), r.end(),
                           [&](const FrameRef &q) { return k == BLOB ? !!wc[q.first] : !!fc[u64(k) << 32 | q.first]; }),
            r.end());
    vector<string_view> z(r.size());
    vector<std::unique_ptr<Frame>> f(r.size());
    vector<std::unique_ptr<Weave>> w(r.size());
    u64 work = 0;
    for (size_t i = 0; i < r.size(); i++) z[i] = read(r[i].off, r[i].len), work += full_size(z[i]);
    parallel(r.size(), [&](size_t i) {
      if (k == BLOB) w[i].reset(new Weave(r[i].first, r[i].n, z[i]));
      else f[i].reset(new Frame(k, r[i].first, r[i].n, z[i], trees0));
    }, work);
    for (size_t i = 0; i < r.size(); i++)
      if (w[i]) wc[r[i].first] = std::move(w[i]);
      else fc[u64(k) << 32 | r[i].first] = std::move(f[i]);
  }
  // ---- binary files. Every one has a frame of its own: distance to its base, then one zstd frame with the base before it,
  // or a zero byte and several of them, each with its own stretch of the base
  struct Whole {
    const char *p = nullptr;
    u64 n = 0;
    u32 slot = ~0u;
  };
  struct Part {
    string_view z;
    u64 at, n, from, len;
  };  // zstd frame; place and length in the file; stretch of the base
  static u32 take_parts(string_view s, vector<Part> &p, u64 &n) {  // distance to the base, parts, length of the file
    In in(s);
    u32 d = in.v32();
    n = 0;
    if (in.p < in.e && !*in.p) {
      in.p++;
      u32 c = in.v32();
      need(c && c <= u64(in.e - in.p), "bad frame");
      vector<u32> z;
      while (c--) {
        z.push_back(in.v32());
        Part q{{}, n, in.v32(), in.v32(), in.v32()};
        n += q.n;
        p.push_back(q);
      }
      for (size_t i = 0; i < z.size(); i++) p[i].z = in.take(z[i]), need(full_size(p[i].z) == p[i].n, "bad frame");
      need(in.p == in.e, "bad frame");
    } else {
      Part q{in.take(in.e - in.p), 0, 0, 0, ~0ull};
      n = q.n = full_size(q.z);
      p.push_back(q);
    }
    need(n < 1ull << 31, "file too long");
    return d;
  }
  i64 boxed(u32 x) {  // a file that is kept as an original of its own, taken apart: its number in the list of originals; -1: this is not one
    FrameRef r;
    if (x < packed || !where(BLOB, x, r) || r.len < 3) return -1;
    string_view z = read(r.off, r.len);
    if (z[0] || z[1] != 1) return -1;
    In in(z.substr(2));
    u32 k = in.v32();
    need(in.p == in.e, "bad frame");
    return k;
  }
  int depth = 0;                                      // an archive opened to get a file for another one
  std::function<bool(u32, string &)> box_known;  // for an addition, which has such a file in memory
  string unbox(u32 k) {
    string s;
    if (box_known && box_known(k, s)) return s;
    need(depth < 2, "bad frame");
    return original_inside(*this, k);
  }
  std::unordered_map<u32, Whole> lone;
  Room lone_room;
  u64 lone_size = 0;
  void binaries(vector<u32> xs) {  // unpacks these files and everything they lean on, on several threads
    struct Job {
      u32 x, base;
      vector<Part> z;
      Whole w;
    };
    auto keep = [&](u32 x, const string &s) {
      Whole w;
      w.p = lone_room.get(s.size() + 1);
      w.n = s.size();
      lone_size += w.n;
      memcpy((char *)w.p, s.data(), s.size());
      lone[x] = w;
    };
    vector<std::pair<u32, u32>> box;  // files that have to be put together: side by side
    for (u32 x : xs)
      if (!lone.count(x) && !texty(x))
        if (i64 k = boxed(x); k >= 0) box.push_back({x, u32(k)});
    std::sort(box.begin(), box.end());
    box.erase(std::unique(box.begin(), box.end()), box.end());
    vector<string> back(box.size());
    parallel(box.size(), [&](size_t i) { back[i] = unbox(box[i].second); });
    for (size_t i = 0; i < box.size(); i++) keep(box[i].first, back[i]), string().swap(back[i]);
    vector<vector<Job>> level;  // by the length of the way to a file without a base
    std::unordered_map<u32, u32> deep;
    for (u32 x : xs) {
      vector<Job> way;
      while (!lone.count(x) && !deep.count(x)) {
        if (texty(x)) {  // a text as a base
          keep(x, text(BLOB, x));
          break;
        }
        FrameRef r = where(BLOB, x);
        need(r.n == 1, "bad page");
        Job j{x, 0, {}, {}};
        u32 d = take_parts(read(r.off, r.len), j.z, j.w.n);
        need(d <= x && way.size() < 1000, "bad base");
        j.base = x - d;
        way.push_back(std::move(j));
        if (!d) break;
        x -= d;
      }
      u32 k = deep.count(x) && (way.empty() || way.back().x != x) ? deep[x] + 1 : 0;
      for (size_t i = way.size(); i--; k++) {
        deep[way[i].x] = k;
        if (level.size() <= k) level.resize(k + 1);
        level[k].push_back(std::move(way[i]));
      }
    }
    // a file nobody asked for is needed only until the files on it are unpacked: its room is used again
    std::unordered_set<u32> asked(xs.begin(), xs.end());
    struct Spare {
      char *p;
      u64 n;
    };
    vector<Spare> spare;
    std::unordered_map<u32, Spare> kept;
    for (auto &l : level) {
      u64 all = 0;
      vector<std::pair<Job *, Part *>> work;
      for (auto &j : l) {
        u64 n = j.w.n + 64;
        size_t q = 0;
        while (q < spare.size() && spare[q].n < n) q++;
        Spare y;
        if (q < spare.size()) y = spare[q], spare.erase(spare.begin() + q);
        else y = {nullptr, n + n / 8}, y.p = lone_room.get(y.n), lone_size += y.n;
        j.w.p = y.p;
        all += j.w.n;
        if (!asked.count(j.x)) kept[j.x] = y;
        for (auto &p : j.z) work.push_back({&j, &p});
      }
      parallel(work.size(), [&](size_t i) {
        const Job &j = *work[i].first;
        const Part &p = *work[i].second;
        ZSTD_DCtx *c = unzipper();
        if (j.base != j.x) {
          const Whole &b = lone.at(j.base);
          u64 len = p.len == ~0ull ? b.n : p.len;
          need(p.from <= b.n && len <= b.n - p.from, "bad base");
          need(!ZSTD_isError(ZSTD_DCtx_refPrefix(c, b.p + p.from, len)), "zstd failed");
        }
        size_t k = ZSTD_decompressDCtx(c, (char *)j.w.p + p.at, p.n, p.z.data(), p.z.size());
        need(!ZSTD_isError(k) && k == p.n, "frame damaged");
      }, all);
      for (auto &j : l) lone[j.x] = j.w;
      if (&l != &level.front())
        for (auto &j : *(&l - 1))
          if (auto k = kept.find(j.x); k != kept.end()) spare.push_back(k->second), lone.erase(j.x);
    }
    for (auto &j : level.empty() ? vector<Job>() : level.back())
      if (kept.count(j.x)) lone.erase(j.x);
  }
  string_view binary(u32 x) {
    if (!lone.count(x)) binaries({x});
    const Whole &w = lone.at(x);
    return {w.p, w.n};
  }
  u32 steps(u32 x) {  // files that have to be unpacked before this binary one
    for (u32 n = 0;; n++) {
      if (woven(x) || edits(x) || boxed(x) >= 0) return n;
      FrameRef r = where(BLOB, x);
      u32 d = In(read(r.off, r.len)).v32();
      need(d <= x, "bad base");
      if (!d) return n;
      x -= d;
    }
  }
  // ---- texts: files of the first packing, and those that were added as edits
  bool woven(u32 x) const { return x < packed; }
  struct Slot5 {
    FrameRef r;
    const char *p = nullptr;
    u32 got = 0, want = 0;
  };  // a frame of the text space, its text, how much of it is unpacked and how much is wanted
  struct Piece {
    u32 slot, off, n;
  };
  vector<Slot5> slots;
  std::unordered_map<u64, u32> slot_of;
  std::unordered_map<u32, std::unique_ptr<Weave>> wc;
  vector<std::unique_ptr<Edits>> ec;
  Weave *wlast = nullptr;
  Weave::Work wwork;
  Edits *elast = nullptr;
  Room room;
  Weave &weave(u32 x) {
    if (wlast && x >= wlast->first && x - wlast->first < wlast->n) return *wlast;
    FrameRef r = where(BLOB, x);
    auto &p = wc[r.first];
    if (!p) p.reset(new Weave(r.first, r.n, read(r.off, r.len)));
    return *(wlast = p.get());
  }
  struct Looked {
    const Weave::Fam *f;
    vector<Weave::Hit> h;
  };
  std::unordered_map<u32, Looked> looked;  // files whose blocks are found already
  void look_up(const vector<u32> &xs) {  // finds the blocks of these files on several threads: a frame of numbers tells of all versions, and every file goes through those of its family. Call prepare() first
    struct Job {
      Weave *w;
      u32 x, runs;
      Looked *to;
    };
    vector<Job> l;
    u64 work = 0;
    for (u32 x : xs)
      if (woven(x)) {
        auto i = looked.emplace(x, Looked{nullptr, {}});
        if (!i.second) continue;
        Weave &w = weave(x);
        l.push_back({&w, x, w.family(x - w.first).run_n, &i.first->second});
        work += l.back().runs * 4ull;
      }
    std::sort(l.begin(), l.end(), [](const Job &a, const Job &b) { return a.runs > b.runs; });
    parallel(l.size(), [&](size_t i) {
      static thread_local Weave::Work room;
      const Job &j = l[i];
      size_t k = j.w->blocks(j.x - j.w->first, j.to->f, room);
      j.to->h.assign(room.hits.get(), room.hits.get() + k);
    }, work);
  }
  vector<Edits *> el;  // the frames of added texts that are unpacked, in the order of their numbers
  Edits *edits(u32 x) {  // the frame of an added text; null: this file is not one
    if (elast && x >= elast->first && x - elast->first < elast->n) return elast;
    if (x < packed) return nullptr;
    auto i = std::upper_bound(el.begin(), el.end(), x, [](u32 a, const Edits *e) { return a < e->first; });
    if (i != el.begin() && x - i[-1]->first < i[-1]->n) return elast = i[-1];
    FrameRef r;
    if (!where(EDIT, x, r)) return nullptr;
    ec.emplace_back(new Edits(r.first, r.n, read(r.off, r.len)));
    elast = ec.back().get();
    el.insert(i, elast);
    return elast;
  }
  bool texty(u32 x) { return woven(x) || edits(x); }
  u32 slot_at(u64 at) {
    FrameRef r = where(TEXT, at);
    auto i = slot_of.emplace(r.first, u32(slots.size()));
    if (i.second) slots.emplace_back(), slots.back().r = r;
    return i.first->second;
  }
  struct Now {
    u64 from, to;
    u32 slot;
  };
  vector<Now> now;  // of every part of a family: the frame it is in at the moment
  void look(Now &q, u64 at) {
    if (at >= q.from && at < q.to) return;
    q.slot = slot_at(at);
    const FrameRef &r = slots[q.slot].r;
    q.from = r.first;
    q.to = r.first + r.n;
  }
  struct Span {
    u64 at, n;
  };  // a stretch of the text space
  // An edited text = stretches of its base and new ones; of a base that is edited itself, stretches of its own base; and so on. Neighbouring steps are put together
  // in pairs, then pairs of pairs, so a long way costs little more than a short one
  static const u64 OF_BASE = 1ull << 62, REST = 1ull << 40;  // a stretch of the base, at + OF_BASE; up to its end
  struct Step {
    size_t from, to;
    int rank;
  };
  vector<Span> line;
  vector<Step> step;
  void fold() {  // the last two steps become one
    const Step in = step[step.size() - 2], out = step.back();
    const size_t start = line.size();
    auto put = [&](u64 at, u64 n) {
      if (line.size() > start && line.back().at + line.back().n == at) line.back().n += n;
      else line.push_back({at, n});
    };
    size_t p = in.from;
    u64 at = 0;  // place of stretch p in the text it is a part of
    for (size_t i = out.from; i < out.to; i++) {
      Span x = line[i];
      if (x.at < OF_BASE) {
        put(x.at, x.n);
        continue;
      }
      u64 from = x.at - OF_BASE, left = x.n;
      while (left) {
        while (p < in.to && at + line[p].n <= from) at += line[p++].n;
        if (p == in.to) {
          need(left >= REST / 2, "bad edit");
          break;
        }
        const Span y = line[p];
        u64 skip = from - at, n = std::min(left, y.n - skip);
        if (left >= REST / 2 && y.n >= REST / 2) n = left;  // the rest of the rest
        put(y.at + skip, n);
        from += n;
        left -= n;
      }
    }
    std::copy(line.begin() + start, line.end(), line.begin() + in.from);
    line.resize(in.from + (line.size() - start));
    step.pop_back();
    step.back() = {in.from, line.size(), in.rank + 1};
  }
  const vector<Span> &spans(u32 x) {  // of an added text: where its bytes are
    vector<std::pair<const Edits *, u32>> way;
    line.clear();
    step.clear();
    for (;;) {
      const Edits *e = edits(x);
      if (!e) {
        need(woven(x), "bad base");
        Weave &w = weave(x);
        const Weave::Fam *f;
        size_t k = w.blocks(x - w.first, f, wwork);
        for (const Weave::Hit *h = wwork.hits.get(), *t = h + k; h < t; h++)
          if (line.size() && line.back().at + line.back().n == h->at) line.back().n += h->n;
          else line.push_back({h->at, h->n});
        break;
      }
      way.push_back({e, x - e->first});
      u32 q = e->one[x - e->first].base;
      if (q == x) break;
      x = q;
    }
    step.push_back({0, line.size(), 100});
    for (size_t i = way.size(); i--;) {
      const Edits &e = *way[i].first;
      const Edits::Hunk *h = e.h.data() + e.one[way[i].second].hunk, *t = e.h.data() + e.one[way[i].second + 1].hunk;
      u64 text = e.one[way[i].second].text, at = 0;
      size_t from = line.size();
      for (; h < t; h++) {
        if (h->keep) line.push_back({OF_BASE + at, h->keep});
        at += u64(h->keep) + h->del;
        if (h->ins) line.push_back({text, h->ins}), text += h->ins;
      }
      line.push_back({OF_BASE + at, REST});
      step.push_back({from, line.size(), 0});
      while (step.size() > 2 && step[step.size() - 2].rank == step.back().rank) fold();
    }
    while (step.size() > 1) fold();
    return line;
  }
  u64 pieces(u32 x, vector<Piece> &v) {  // appends the pieces of a text, returns its length
    u64 z = 0;
    size_t v0 = v.size();
    auto put = [&](Now &q, u64 at, u64 n) {
      look(q, at);
      need(n && n <= q.to - at, "bad block");
      u32 off = at - q.from;
      z += n;
      if (v.size() > v0 && v.back().slot == q.slot && v.back().off + v.back().n == off) v.back().n += n;
      else v.push_back({q.slot, off, u32(n)});
    };
    if (woven(x)) {
      const Weave::Fam *f;
      const Weave::Hit *h, *e;
      if (auto i = looked.find(x); i != looked.end()) f = i->second.f, h = i->second.h.data(), e = h + i->second.h.size();
      else {
        Weave &w = weave(x);
        size_t k = w.blocks(x - w.first, f, wwork);
        h = wwork.hits.get(), e = h + k;
      }
      now.assign(f->parts, Now{1, 0, 0});
      for (; h < e; h++) put(now[h->part], h->at, h->n);
    } else {
      Now q[8];  // the frames of the last pieces
      for (Now &y : q) y = {1, 0, 0};
      for (Span s : spans(x))
        while (s.n) {
          size_t i = 0;
          while (i < 7 && !(s.at >= q[i].from && s.at < q[i].to)) i++;
          look(q[i], s.at);
          std::rotate(q, q + i, q + i + 1);
          u64 n = std::min(s.n, q[0].to - s.at);
          put(q[0], s.at, n);
          s.at += n;
          s.n -= n;
        }
    }
    need(z < 1u << 31, "text too long");
    return z;
  }
  u64 parts(u32 x, vector<Piece> &v) {  // pieces of any file: of a binary one the whole
    if (texty(x)) return pieces(x, v);
    string_view s = binary(x);
    Whole &w = lone.at(x);
    if (w.slot == ~0u) {
      w.slot = slots.size();
      slots.emplace_back();
      Slot5 &q = slots.back();
      q.r = {0, u32(s.size()), 0, 0};
      q.p = s.data();
      q.got = q.want = s.size();
    }
    if (s.size()) v.push_back({w.slot, 0, u32(s.size())});
    return s.size();
  }
  // unpacks these slots, on several threads. sure: whole frames, with their checksums; otherwise only as far as wanted, for callers that compare SHA-1
  void load(vector<u32> l, bool sure = true) {
    if (sure)
      for (u32 i : l) slots[i].want = slots[i].r.n;
    l.erase(std::remove_if(l.begin(), l.end(), [&](u32 i) { return slots[i].got >= slots[i].want; }), l.end());
    std::sort(l.begin(), l.end(), [&](u32 a, u32 b) { return slots[a].r.off < slots[b].r.off; });
    vector<string_view> z(l.size());
    u64 all = 0;
    for (size_t j = 0; j < l.size(); j++) {
      const FrameRef &r = slots[l[j]].r;
      z[j] = read(r.off, r.len + after(TEXT, r));
      if (r.len != r.n) need(full_size(z[j]) == r.n, "bad frame"), all += r.n + 64;
    }
    char *to = all ? room.get(all) : nullptr, *all_of_it = to;
    vector<char *> at(l.size());
    for (size_t j = 0; j < l.size(); j++) {
      const FrameRef &r = slots[l[j]].r;
      if (r.len != r.n) at[j] = to, to += (r.n + 63) & ~63u;
    }
    try {
      parallel(l.size(), [&](size_t j) {
      Slot5 &s = slots[l[j]];
      const FrameRef &r = s.r;
      if (r.len == r.n) need(!sure || crc32({z[j].data(), r.n}) == get_le(z[j].data() + r.n, 4), "text damaged"), s.p = z[j].data(), s.got = r.n;
      else s.got = unzip_part(z[j], at[j], r.n, s.want), s.p = at[j];
      }, all);
    } catch (...) {  // a damaged frame may be asked for again and again: its room must not pile up
      for (u32 i : l) slots[i].p = nullptr, slots[i].got = 0;
      if (all_of_it) room.drop(all_of_it);
      throw;
    }
  }
  u64 fetch(u32 x, vector<Piece> &v, bool sure = true) {  // pieces of one file, unpacked
    u64 z = pieces(x, v);
    vector<u32> l;
    for (auto &p : v) {
      Slot5 &s = slots[p.slot];
      s.want = std::max(s.want, p.off + p.n);
      if (std::find(l.begin(), l.end(), p.slot) == l.end()) l.push_back(p.slot);
    }
    load(l, sure);
    return z;
  }
  Sha sha(int k, u32 x) {
    FrameRef r = holder(k, x);
    string_view s = read(r.off + r.len + (x - r.first) * 20ull, 20);
    Sha h;
    memcpy(h.data(), s.data(), 20);
    return h;
  }
  template <class F> void all_sha(int k, F f) {
    for (int l : {k, int(EDIT)})
      if (l == k || k == BLOB)
        for (size_t i = 0; i < pages[l].size(); i++)
          for (auto &r : page(l, i)) {
            string_view s = read(r.off + r.len, r.n * 20ull);
            for (u32 j = 0; j < r.n; j++) f(r.first + j, (const u8 *)&s[j * 20ull]);
          }
  }

  string text(int k, u32 x) {  // a file
    need(k == BLOB, "bad reference");
    string s;
    if (texty(x)) {
      vector<Piece> v;
      s.reserve(fetch(x, v));
      for (auto &p : v) s.append(slots[p.slot].p + p.off, p.n);
      return s;
    }
    if (lone_size > 256u << 20 && slots.empty()) lone.clear(), lone_room = Room(), lone_size = 0;  // many files one after another: not all of them stay
    s = binary(x);
    return s;
  }
  // ---- trees
  vector<Entry> tree(u32 x) {
    Frame &f = frame(TREE, x);
    f.ready(x - f.first);
    vector<u32> path;
    vector<Entry> v, w;
    for (u32 i = x - f.first;;) {
      path.push_back(i);
      u32 d = f.dist(i);
      if (!d) break;
      if (d <= i) {
        i -= d;
        continue;
      }
      v = tree(f.first + i - d);
      break;
    }
    while (path.size()) {
      u32 i = path.back();
      path.pop_back();
      size_t a = f.at[i], e = f.at[i + 1], at = 0;
      int moves = 0;
      if (e - a > 3)
        for (size_t q = a; q < e; q++) moves += f.ops[q].what == 1 || f.ops[q].what == 2;
      bool re = moves > 3;
      if (re) w.clear();
      for (size_t q = a; q < e; q++) {
        const Frame::Op &p = f.ops[q];
        u32 keep = p.keep, what = p.what;
        need(at + keep + (what != 2) <= v.size(), "bad tree");
        if (re) w.insert(w.end(), v.begin() + at, v.begin() + at + keep);
        at += keep;
        if (what == 0 || what > 2) {
          Entry &y = v[at];
          i64 r = what ? p.d : i64(y.ref) + p.d;
          need(y.to >= 0 && (!what || y.to == (what == 4 ? TREE : BLOB)) && r >= 0 && r < 1ll << 31, "bad reference");
          y.ref = r;
          if (re) w.push_back(y);
          at++;
        } else if (what == 1) {
          if (re) at++;
          else v.erase(v.begin() + at);
        } else {
          if (re) w.push_back(f.ins[p.d]);
          else v.insert(v.begin() + at++, f.ins[p.d]);
        }
      }
      if (re) {
        w.insert(w.end(), v.begin() + at, v.end());
        v.swap(w);
      }
    }
    return v;
  }
  bool raw_tree(u32 x) {
    Frame &f = frame(TREE, x);
    f.ready(x - f.first);
    return f.flag(x - f.first);
  }
  Commit &commit(u32 x) {
    Frame &f = frame(COMMIT, x);
    f.ready(x - f.first);
    return f.cm[x - f.first];
  }

  // ---- whole objects as git has them. S: SHA of an object, by kind and number
  template <class S> string object(int k, u32 x, S sha_of) {
    if (k == BLOB) return text(k, x);
    string s;
    auto put = [&](int kk, u32 y) {
      Sha h = sha_of(kk, y);
      s.append((const char *)h.data(), 20);
    };
    if (k == TREE) {
      bool raw = raw_tree(x);
      for (auto &e : tree(x)) {
        s.append(e.s, e.n);
        if (raw) continue;
        s += '\0';
        if (e.to < 0) s.append(e.s + e.n + 1, 20);
        else put(e.to, e.ref);
      }
      return s;
    }
    Commit &c = commit(x);
    if (c.raw) return string(c.text);
    auto line = [&](const char *w, int kk, u32 y) {
      Sha h = sha_of(kk, y);
      s += w + hex(h.data()) + "\n";
    };
    line("tree ", TREE, c.tree);
    for (u32 p : c.parents) line("parent ", COMMIT, p);
    auto who = [&](const char *w, const Person &p) {
      s += w;
      s += p.name;
      s += " " + std::to_string(p.time) + " " + zone_text(p.zone) + "\n";
    };
    who("author ", c.author);
    who("committer ", c.committer);
    s += c.text;
    return s;
  }
  // tree of a commit, and its time as git archive takes it; a commit that is kept as is gives them in its text
  std::pair<u32, i64> top(u32 n) {
    Commit &c = commit(n);
    auto when = [](string_view who, i64 t) { return who.size() && who.back() == '>' ? t : 0; };
    if (!c.raw) return {c.tree, when(c.committer.name, c.committer.time)};
    Sha want;
    need(c.text.substr(0, 5) == "tree " && unhex(c.text.substr(5, 40), want), "commit without a tree");
    i64 t = -1, time = 0;
    all_sha(TREE, [&](u32 i, const u8 *s) {
      if (!memcmp(s, want.data(), 20)) t = i;
    });
    need(t >= 0, "the tree of this commit is not in the archive");
    size_t a = c.text.find("\ncommitter "), b = c.text.find('\n', a + 1), g = a == string_view::npos ? a : c.text.substr(0, b).rfind('>');
    if (g != string_view::npos && g > a) time = std::max(0ll, atoll(string(c.text.substr(g + 1, 20)).c_str()));
    return {t, time};
  }
  // entry at a path of a version
  Entry find(u32 commit_no, string_view path) {
    u32 t = top(commit_no).first;
    for (;;) {
      size_t q = path.find('/');
      string_view name = path.substr(0, q);
      need(!raw_tree(t), "tree is kept as is");
      Entry hit{};
      for (auto &e : tree(t)) {
        size_t m = e.n - name.size();
        if (e.n > name.size() + 1 && e.s[m - 1] == ' ' && !memcmp(e.s + m, name.data(), name.size()) && !memchr(e.s, ' ', m - 1)) {
          hit = e;
          break;
        }
      }
      need(hit.s, "no such file in this version");
      if (q == string_view::npos) return hit;
      need(hit.to == TREE, "no such file in this version");
      path.remove_prefix(q + 1);
      while (path.size() && path[0] == '/') path.remove_prefix(1);
      if (path.empty()) return hit;
      t = hit.ref;
    }
  }
  string kept;
  string_view file(u32 v, const string &path) {  // stays valid as long as the archive is open and no other file is asked for
    Entry e = find(v, path);
    need(e.to == BLOB, "this path is not a file");
    kept.clear();
    if (texty(e.ref)) {
      vector<Piece> p;
      u64 z = fetch(e.ref, p, false);
      if (p.size() == 1) {
        string_view s(slots[p[0].slot].p + p[0].off, p[0].n);
        check(BLOB, e.ref, s);
        return s;
      }
      kept.reserve(z);
      for (auto &q : p) kept.append(slots[q.slot].p + q.off, q.n);
    } else {
      string_view s = binary(e.ref);
      check(BLOB, e.ref, s);
      return s;
    }
    check(BLOB, e.ref, kept);
    return kept;
  }
  static Sha git_sha(int k, string_view s) {
    Sha1 h;
    string t = string(KNAME[k]) + " " + std::to_string(s.size());
    h.add({t.c_str(), t.size() + 1});
    h.add(s);
    return h.end();
  }
  void check(int k, u32 x, string_view s) { need(git_sha(k, s) == sha(k, x), "object damaged: SHA-1 differs"); }
};
struct Borrow {  // an archive that reads a state of a file somebody else has open
  Archive &a;
  Borrow(Archive &x, int fd, u64 size, const Slot &s) : a(x) {
    a.f.fd = fd;
    a.size = size;
    a.root(s);
  }
  ~Borrow() { a.f.fd = -1; }
};
}  // namespace dva
