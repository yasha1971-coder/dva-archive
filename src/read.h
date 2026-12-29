// read.h: an archive opened for reading (FORMAT.md, parts 2-4, 12). Nothing but the root and the needed pages and frames is read.
#pragma once
#include "weave.h"

namespace dva {
static const char MAGIC[8] = {'D', 'V', 'A', '6', '\r', '\n', 0x1a, '\n'};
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
struct Name {
  string name;
  int kind;
  u32 number;
  i64 commit;
};  // commit: number of the commit this name leads to, -1 if none
struct Run {
  u32 n, id;
};  // n lines of a frame: id, id + 1, ...
static const u32 HOP = 16;
inline u32 sum(const Run *r) {
  u64 a[HOP], s = 0;
  memcpy(a, r, sizeof a);
  for (u32 i = 0; i < HOP; i++) s += a[i];
  return u32(s);
}                                               // lines in HOP runs (n is the low half, so carries do no harm)
typedef std::pair<Frame *, vector<Run>> Lines;  // a text as runs of lines

struct Archive {
  Fd f;
  u64 size = 0, reads = 0, bytes = 0;
  Slot slot;
  int which = 0;
  u64 tail = DATA;
  u32 packed = 0; /* two notes for the writer */
  vector<PageRef> pages[SPACES];
  u32 count[KINDS] = {}; /* number after the last one */
  PageRef names_at{}, origs_at{};
  Mem name_mem;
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
    f.fd = ::open(path.c_str(), (write ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    need(f.fd >= 0, "cannot open archive");
    need(!flock(f.fd, write ? LOCK_EX : LOCK_SH), "cannot lock archive");
    load();
  }
  void load() {
    struct stat st;
    need(!fstat(f.fd, &st), "stat");
    size = st.st_size;
    need(size >= DATA, "not a DVA6 archive");
    string_view h = read(0, DATA);
    need(!memcmp(h.data(), MAGIC, 8), "not a DVA6 archive");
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
    packed = in.v32();
    u64 at = 0;
    auto page = [&](PageRef &p) {
      p.off = at += unzz(in.v());
      p.len = in.v32();
      p.crc = get_le(in.take(4).data(), 4);
      at += p.len;
    };
    for (int k = 0; k < SPACES; k++) {
      u32 c = in.v32();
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
    }
    page(names_at);
    page(origs_at);
    need(in.p == in.e, "bad root");
    need(packed <= count[BLOB], "bad root");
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
  FrameRef where(int k, u64 x) {  // numbers may have gaps between frames
    size_t i =
        std::upper_bound(pages[k].begin(), pages[k].end(), x, [](u64 a, const PageRef &p) { return a < p.first; }) - pages[k].begin();
    need(i, "bad reference");
    auto &v = page(k, i - 1);
    size_t j = std::upper_bound(v.begin(), v.end(), x, [](u64 a, const FrameRef &r) { return a < r.first; }) - v.begin();
    need(j && x - v[j - 1].first < v[j - 1].n, "bad reference");
    return v[j - 1];
  }
  Frame &frame(int k, u32 x) {
    need(!woven(k, x), "bad reference");
    if (last[k] && x >= last[k]->first && x - last[k]->first < last[k]->n) return *last[k];
    FrameRef r = where(k, x);
    auto &p = fc[u64(k) << 32 | r.first];
    if (!p) p.reset(new Frame(k, r.first, r.n, read(r.off, r.len)));
    last[k] = p.get();
    return *p;
  }
  Frame *last[KINDS] = {};
  void prepare(int k, vector<u32> xs) {  // unpacks the frames of these objects, on several threads
    if (k == BLOB) {
      vector<u32> l;
      for (u32 x : xs)
        if (!woven(k, x)) l.push_back(x);
      if (l.size()) {
        binaries(l);
        xs.erase(std::remove_if(xs.begin(), xs.end(), [&](u32 x) { return !woven(k, x); }), xs.end());
      }
    }
    std::sort(xs.begin(), xs.end());
    vector<FrameRef> r;
    for (u32 x : xs)
      if (r.empty() || x - r.back().first >= r.back().n) r.push_back(where(k, x));
    r.erase(std::remove_if(r.begin(), r.end(),
                           [&](const FrameRef &q) { return woven(k, q.first) ? !!wc[q.first] : !!fc[u64(k) << 32 | q.first]; }),
            r.end());
    vector<string_view> z(r.size());
    vector<std::unique_ptr<Frame>> f(r.size());
    vector<std::unique_ptr<Weave>> w(r.size());
    u64 work = 0;
    for (size_t i = 0; i < r.size(); i++) z[i] = read(r[i].off, r[i].len), work += full_size(z[i]);
    parallel(r.size(), [&](size_t i) {
      if (woven(k, r[i].first)) w[i].reset(new Weave(r[i].first, r[i].n, z[i]));
      else f[i].reset(new Frame(k, r[i].first, r[i].n, z[i]));
    }, work);
    for (size_t i = 0; i < r.size(); i++)
      if (w[i]) wc[r[i].first] = std::move(w[i]);
      else fc[u64(k) << 32 | r[i].first] = std::move(f[i]);
  }
  // ---- binary files: a number from packed on. Every one has a frame of its own: distance to its base, zstd frame with the base before it
  struct Whole {
    const char *p = nullptr;
    u64 n = 0;
    u32 slot = ~0u;
  };
  std::unordered_map<u32, Whole> lone;
  Room lone_room;
  u64 lone_size = 0;
  void binaries(vector<u32> xs) {  // unpacks these files and everything they lean on, on several threads
    struct Job {
      u32 x, base;
      string_view z;
      Whole w;
    };
    vector<vector<Job>> level;  // by the length of the way to a file without a base
    std::unordered_map<u32, u32> deep;
    for (u32 x : xs) {
      vector<Job> way;
      while (!lone.count(x) && !deep.count(x)) {
        need(!woven(BLOB, x), "bad reference");
        FrameRef r = where(BLOB, x);
        need(r.n == 1, "bad page");
        In in(read(r.off, r.len));
        u32 d = in.v32();
        need(d <= x - packed && way.size() < 1000, "bad base");
        Job j{x, x - d, in.take(in.e - in.p), {}};
        j.w.n = full_size(j.z);
        way.push_back(j);
        if (!d) break;
        x -= d;
      }
      u32 k = deep.count(x) && (way.empty() || way.back().x != x) ? deep[x] + 1 : 0;
      for (size_t i = way.size(); i--; k++) {
        deep[way[i].x] = k;
        if (level.size() <= k) level.resize(k + 1);
        level[k].push_back(way[i]);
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
      }
      parallel(l.size(), [&](size_t i) {
        Job &j = l[i];
        ZSTD_DCtx *c = unzipper();
        if (j.base != j.x) {
          const Whole &b = lone.at(j.base);
          need(!ZSTD_isError(ZSTD_DCtx_refPrefix(c, b.p, b.n)), "zstd failed");
        }
        size_t k = ZSTD_decompressDCtx(c, (char *)j.w.p, j.w.n, j.z.data(), j.z.size());
        need(!ZSTD_isError(k) && k == j.w.n, "frame damaged");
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
  // ---- files of the first packing
  bool woven(int k, u32 x) const { return k == BLOB && x < packed; }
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
  Weave *wlast = nullptr;
  Room room;
  Weave &weave(u32 x) {
    if (wlast && x >= wlast->first && x - wlast->first < wlast->n) return *wlast;
    FrameRef r = where(BLOB, x);
    auto &p = wc[r.first];
    if (!p) p.reset(new Weave(r.first, r.n, read(r.off, r.len)));
    return *(wlast = p.get());
  }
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
  u64 pieces(Weave &w, u32 x, vector<Piece> &v) {  // appends the pieces of a file, returns its length
    u64 z = 0;
    size_t v0 = v.size();
    const Weave::Fam *f;
    size_t k = w.blocks(x - w.first, f);
    now.assign(f->parts, Now{1, 0, 0});
    for (const Weave::Hit *h = w.hits.get(), *e = h + k; h < e; h++) {
      Now &q = now[h->part];
      if (h->at < q.from || h->at >= q.to) {
        q.slot = slot_at(h->at);
        const FrameRef &r = slots[q.slot].r;
        q.from = r.first;
        q.to = r.first + r.n;
      }
      need(h->n && h->n <= q.to - h->at, "bad block");
      u32 off = h->at - q.from;
      z += h->n;
      if (v.size() > v0 && v.back().slot == q.slot && v.back().off + v.back().n == off) v.back().n += h->n;
      else v.push_back({q.slot, off, h->n});
    }
    need(z < 1u << 31, "text too long");
    return z;
  }
  u64 parts(u32 x, vector<Piece> &v) {  // pieces of any file: of a binary one the whole
    if (woven(BLOB, x)) return pieces(weave(x), x, v);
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
    v.push_back({w.slot, 0, u32(s.size())});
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
    u64 z = pieces(weave(x), x, v);
    vector<u32> l;
    for (auto &p : v) {
      Slot5 &s = slots[p.slot];
      s.want = std::max(s.want, p.off + p.n);
      if (std::find(l.begin(), l.end(), p.slot) == l.end()) l.push_back(p.slot);
    }
    load(l, sure);
    return z;
  }
  size_t woven_text(u32 x, string &s) {
    vector<Piece> v;
    u64 z = fetch(x, v);
    s.reserve(s.size() + z);
    for (auto &p : v) s.append(slots[p.slot].p + p.off, p.n);
    return z;
  }
  u64 woven_cost(u32 x) {  // bytes that are unpacked for this file
    vector<Piece> v;
    Weave &w = weave(x);
    pieces(w, x, v);
    std::set<u32> l;
    for (auto &p : v) l.insert(p.slot);
    u64 z = w.raw.size();
    for (u32 i : l) z += slots[i].r.n;
    return z;
  }
  Sha sha(int k, u32 x) {
    FrameRef r = where(k, x);
    string_view s = read(r.off + r.len + (x - r.first) * 20ull, 20);
    Sha h;
    memcpy(h.data(), s.data(), 20);
    return h;
  }
  template <class F> void all_sha(int k, F f) {
    for (size_t i = 0; i < pages[k].size(); i++)
      for (auto &r : page(k, i)) {
        string_view s = read(r.off + r.len, r.n * 20ull);
        for (u32 j = 0; j < r.n; j++) f(r.first + j, (const u8 *)&s[j * 20ull]);
      }
  }

  // ---- texts (blobs and tags). far: distinct other frames passed on the way to the text, with their sizes
  Lines lines(int k, u32 x, std::map<void *, u64> *far = nullptr) {
    Frame &f = frame(k, x);
    f.ready(x - f.first);
    vector<u32> path;
    vector<Run> v;
    if (far) (*far)[&f] = f.raw.size();
    for (u32 i = x - f.first;;) {
      path.push_back(i);
      u32 d = f.dist(i);
      if (!d) break;
      if (d <= i) {
        i -= d;
        continue;
      }
      if (woven(k, f.first + i - d)) {  // a file of the first packing
        string t;
        if (far) (*far)[(void *)(2 * size_t(f.first + i - d) + 1)] = woven_cost(f.first + i - d);
        woven_text(f.first + i - d, t);
        if (t.empty()) break;
        if (t.back() != '\n') t += '\n';
        u32 c = std::count(t.begin(), t.end(), '\n');
        char *m = f.mem.get(t.size() + 4 * (c + 2));
        memcpy(m, t.data(), t.size());
        v.push_back({c, f.add_outer(m, t.size(), c)});
        break;
      }
      Lines b = lines(k, f.first + i - d, far);
      u32 lines_n = 0;
      u64 z = 0;
      for (auto &q : b.second) lines_n += q.n;
      if (!lines_n) break;  // the base lies in another frame: its text comes here as one more stretch of lines
      vector<Line> parts;
      spans(b, [&](Line q) {
        parts.push_back(q);
        z += q.n;
      });
      need(z < 1u << 31, "text too long");
      char *m = f.mem.get(z + 4 * (lines_n + 2));
      char *w = m;
      for (auto &q : parts) memcpy(w, q.p, q.n), w += q.n;
      v.push_back({lines_n, f.add_outer(m, z, lines_n)});
      break;
    }
    while (path.size()) {  // from the first text on, the hunks of every version are applied in place
      u32 i = path.back();
      path.pop_back();
      const Frame::Hunk *h = f.h.data() + f.at[i], *e = f.h.data() + f.at[i + 1];
      u32 lit = f.lits[i];
      size_t p = 0;
      u32 off = 0;  // place: run p, line off in it
      for (; h < e; h++) {
        u32 left = h->keep;
        if (left)
          for (u32 s; p + HOP <= v.size() && (s = sum(&v[p]) - off) <= left;) left -= s, p += HOP, off = 0;
        while (left) {
          need(p < v.size(), "bad hunk");
          u32 m = v[p].n - off;
          if (left < m) {
            off += left;
            break;
          }
          left -= m;
          p++;
          off = 0;
        }
        u32 a0 = 0, a1 = 0;
        size_t q = p;
        u32 qo = off;
        if (h->del) {
          need(p < v.size(), "bad hunk");
          a0 = v[p].id + off;
          left = h->del;
          while (left) {
            need(q < v.size(), "bad hunk");
            u32 m = v[q].n - qo;
            if (left < m) {
              qo += left;
              a1 = v[q].id + qo - 1;
              break;
            }
            a1 = v[q].id + v[q].n - 1;
            left -= m;
            q++;
            qo = 0;
          }
        }
        Run r[5];
        int c = 0;
        if (off) r[c++] = {off, v[p].id};
        u32 n = h->ins, l = lit;
        lit += n;
        bool tail = false;
        Run last{};
        if (n && (h->pre || h->suf)) {  // the first and the last new line borrow their ends from the first and the last deleted line
          bool one = n == 1;
          if (h->pre) {
            r[c++] = {1, Frame::EXTRA + u32(f.extra.size())};
            f.extra.push_back({a0, l, a1, h->pre, one ? h->suf : 0, 0});
            l++;
            n--;
          }
          if (h->suf && n) {
            last = {1, Frame::EXTRA + u32(f.extra.size())};
            tail = true;
            f.extra.push_back({0, l + n - 1, a1, 0, h->suf, 0});
            n--;
          }
        }
        if (n) r[c++] = {n, l};
        if (tail) r[c++] = last;
        size_t at = p + c;
        if (qo) {
          r[c++] = {v[q].n - qo, v[q].id + qo};
          q++;
        }
        if (q == p) v.insert(v.begin() + p, r, r + c);
        else if (q - p >= size_t(c)) {
          std::copy(r, r + c, v.begin() + p);
          v.erase(v.begin() + p + c, v.begin() + q);
        } else {
          size_t had = q - p;
          std::copy(r, r + had, v.begin() + p);
          v.insert(v.begin() + q, r + had, r + c);
        }
        p = at;
        off = 0;
      }
    }
    return {&f, std::move(v)};
  }
  template <class F> static void spans(Lines &l, F out) {  // stretches of memory that make up the text
    Frame &f = *l.first;
    Line r{nullptr, 0};
    auto put = [&](Line q) {
      if (r.p + r.n == q.p) r.n += q.n;
      else {
        if (r.n) out(r);
        r = q;
      }
    };
    for (auto &a : l.second)
      if (a.id < Frame::EXTRA) put({f.col[L_TEXT].data() + f.ls[a.id], f.ls[a.id + a.n] - f.ls[a.id]});
      else if (a.id >= Frame::OUTER) {
        auto &q = f.outer_of(a.id);
        u32 i = a.id - q.id;
        put({q.p + q.ls[i], q.ls[i + a.n] - q.ls[i]});
      } else
        for (u32 j = 0; j < a.n; j++) put(f.line(a.id + j));
    if (r.n) out(r);
  }
  string text(int k, u32 x, bool whole = false) {
    string s;
    text(k, x, s, whole);
    return s;
  }                                                           // whole: with the newline that a text without one was given
  size_t text(int k, u32 x, string &s, bool whole = false) {  // appends the text
    if (woven(k, x)) {
      size_t z = woven_text(x, s);
      if (whole && z && s.back() != '\n') s += '\n', z++;
      return z;
    }
    if (k == BLOB) {
      if (lone_size > 256u << 20 && slots.empty()) lone.clear(), lone_room = Room(), lone_size = 0;  // many files one after another: not all of them stay
      string_view d = binary(x);
      s += d;
      return d.size();
    }
    Lines l = lines(k, x);
    size_t s0 = s.size();
    Frame &f = *l.first;
    vector<Line> parts;
    size_t z = 0;
    spans(l, [&](Line q) {
      parts.push_back(q);
      z += q.n;
    });
    s.reserve(s0 + z);
    for (auto &q : parts) s.append(q.p, q.n);
    if (f.flag(x - f.first)) {
      need(s.size() > s0, "bad text");
      if (!whole) s.pop_back();
    }
    return s.size() - s0;
  }
  // ---- trees
  vector<Entry> tree(u32 x, std::map<void *, u64> *far = nullptr) {
    Frame &f = frame(TREE, x);
    f.ready(x - f.first);
    vector<u32> path;
    vector<Entry> v, w;
    if (far) (*far)[&f] = f.raw.size();
    for (u32 i = x - f.first;;) {
      path.push_back(i);
      u32 d = f.dist(i);
      if (!d) break;
      if (d <= i) {
        i -= d;
        continue;
      }
      v = tree(f.first + i - d, far);
      break;
    }
    while (path.size()) {
      u32 i = path.back();
      path.pop_back();
      size_t a = f.at[i], e = f.at[i + 1], at = 0;
      int moves = 0;
      if (e - a > 3)
        for (size_t q = a; q < e; q++) moves += f.ops[q].v % 3 != 0;
      bool re = moves > 3;
      if (re) w.clear();
      for (size_t q = a; q < e; q++) {
        const Frame::Op &p = f.ops[q];
        u32 keep = p.v / 3, what = p.v % 3;
        need(at + keep + (what < 2) <= v.size(), "bad tree");
        if (re) w.insert(w.end(), v.begin() + at, v.begin() + at + keep);
        at += keep;
        if (what == 0) {
          Entry &y = v[at];
          i64 r = y.ref + p.d;
          need(y.to >= 0 && r >= 0 && r < 1ll << 31, "bad reference");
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
    if (k == BLOB || k == TAG) return text(k, x);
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
  // ---- names and versions
  vector<Name> names() {
    vector<Name> r;
    if (!names_at.len) return r;
    string_view z = read(names_at.off, names_at.len);
    need(crc32(z) == names_at.crc, "names damaged");
    In in(unzip(z, name_mem));
    while (in.p < in.e) {
      Name n;
      n.name = in.until(0);
      n.kind = in.v32();
      need(n.kind < KINDS, "bad name");
      n.number = in.v32();
      n.commit = i64(in.v()) - 1;
      need(n.number < count[n.kind] && n.commit < i64(count[COMMIT]), "bad name");
      r.push_back(n);
    }
    return r;
  }
  u32 version(const string &v) {  // name, or SHA of a commit (4 digits or more)
    for (auto &n : names())
      if (n.name == v) {
        need(n.commit >= 0, "this name does not lead to a commit");
        return n.commit;
      }
    string h = v;
    for (char &c : h) c = tolower(c);
    need(h.size() >= 4 && h.size() <= 40 && h.find_first_not_of("0123456789abcdef") == string::npos, "no such version");
    i64 got = -1;
    Sha lo;
    string p = h + string(40 - h.size(), '0');
    unhex(p, lo);
    size_t whole = h.size() / 2;
    all_sha(COMMIT, [&](u32 i, const u8 *s) {
      if (memcmp(s, lo.data(), whole) || (h.size() & 1 && (s[whole] ^ lo[whole]) >> 4)) return;
      need(got < 0, "short SHA fits several commits");
      got = i;
    });
    need(got >= 0, "no such version");
    return got;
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
    if (woven(BLOB, e.ref)) {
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
}  // namespace dva
