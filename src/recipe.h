// recipe.h: how an original file (.tgz, .gem, .tar, anything) is taken apart and put together again byte by byte (FORMAT.md, part 12).
// A release holds the files that were inside; the recipe holds the rest: tar headers, order, times, owners, gzip headers, and what the compressor did differently from the library.
#pragma once
#include "sha256.h"
#include <future>

extern "C" {
typedef void (*rc_sink)(void *ctx, int what, const uint8_t *data, size_t len);
struct rc_piece {
  const uint8_t *plain;
  size_t plain_len;
  const uint8_t *corr;
  size_t corr_len;
};
size_t rc_split(const uint8_t *data, size_t len, rc_sink sink, void *ctx);
size_t rc_split_soon(const uint8_t *data, size_t len, rc_sink sink, void *ctx, void **verdict);
int rc_verdict(void *verdict);
int rc_join(const rc_piece *p, size_t n, rc_sink sink, void *ctx);
void rc_quiet();
}

namespace dva {
static const size_t BIG = 64 << 10;  // larger pieces that stay as they are get a place of their own
struct Recipe {  // columns: numbers; headers; texts; bytes that hardly get smaller. big: contents with a place of their own
  string num, head, text, bin;
  vector<string> big;
  u64 size = 0;
  Sha256 sum{};
};
enum { N_TEXT, N_GZ, N_TAR, N_BIG, N_BIN, N_ZIP };        // nodes of a recipe
enum { E_END, E_FILE, E_INLINE, E_EMPTY, E_PAD };  // entries of a tar; + E_PAD: the filling behind the body is not zeros

inline double now_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
static thread_local double join_ms = 0;  // time spent on compressing again

// ---- the header of a tar entry, guessed from the one before
struct Heads {
  char h[512] = {};
  string lead;  // what stood before the path of the last file: "package/"
  static size_t field(const char *p, size_t n) { return strnlen(p, n); }
  static string name(const char *h) {
    string r(h, field(h, 100));
    if (!memcmp(h + 257, "ustar\0", 6) && h[345]) r = string(h + 345, field(h + 345, 155)) + "/" + r;
    return r;
  }
  static u32 sum(const char *h) {
    u32 s = 8 * ' ';
    for (int i = 0; i < 512; i++)
      if (i < 148 || i >= 156) s += u8(h[i]);
    return s;
  }
  static void octal(char *p, int n, u64 v) {  // writes over the digits that are there, everything else stays
    int d = 0;
    while (d < n && (p[d] == ' ' || (p[d] >= '0' && p[d] <= '7'))) d++;
    while (d && p[d - 1] == ' ') d--;
    if (!d) {
      d = n == 8 ? 6 : n - 1;
      if (n == 8) p[6] = 0, p[7] = ' ';
      else p[n - 1] = 0;
    }
    bool blank = p[0] == ' ';
    for (int i = d; i--; v >>= 3) p[i] = v || i == d - 1 || !blank ? '0' + (v & 7) : ' ';
  }
  void guess(char *g, const string *path, u64 size) const {
    memcpy(g, h, 512);
    if (path) {
      string f = lead + *path;
      memset(g, 0, 100);
      if (g[345]) memset(g + 345, 0, 155);
      if (f.size() > 100) {
        size_t i = f.find('/', f.size() - 101);
        if (i != string::npos && i <= 155 && i) memcpy(g + 345, f.data(), i), f.erase(0, i + 1);
      }
      memcpy(g, f.data(), std::min<size_t>(100, f.size()));
    }
    octal(g + 124, 12, size);
    octal(g + 148, 8, sum(g));
  }
  void take(const char *n, const string *path) {
    memcpy(h, n, 512);
    if (!path) return;
    string f = name(h);
    if (f.size() >= path->size() && !f.compare(f.size() - path->size(), string::npos, *path)) lead = f.substr(0, f.size() - path->size());
  }
  void write(const char *n, const string *path, u64 size, string &num, string &bytes) {
    char g[512];
    guess(g, path, size);
    // the checksum depends on the rest: it is guessed again when the rest is right
    string runs, b;
    u64 k = 0;
    int last = 0;
    auto diff = [&](int a, int e) {
      for (int i = a; i < e;) {
        if (g[i] == n[i]) {
          i++;
          continue;
        }
        int j = i + 1, end = j;
        while (j < e && j - end < 3) {
          if (g[j] != n[j]) end = j + 1;
          j++;
        }
        putv(runs, i - last);
        putv(runs, end - i);
        b.append(n + i, end - i);
        last = end;
        k++;
        i = end;
      }
    };
    diff(0, 148);
    diff(156, 512);
    memcpy(g, n, 148);
    memcpy(g + 156, n + 156, 512 - 156);
    octal(g + 148, 8, sum(g));
    bool own = memcmp(g + 148, n + 148, 8);
    putv(num, k * 2 + own);
    num += runs;
    bytes += b;
    if (own) bytes.append(n + 148, 8);
    take(n, path);
  }
  void read(string &out, const string *path, u64 size, In &num, In &bytes) {
    char g[512];
    guess(g, path, size);
    u64 k = num.v32();
    bool own = k & 1;
    u32 at = 0;
    for (k >>= 1; k--;) {
      u32 skip = num.v32(), n = num.v32();
      need(skip <= 512 - at && n <= 512 - at - skip, "bad recipe");
      at += skip;
      memcpy(g + at, bytes.take(n).data(), n);
      at += n;
    }
    if (own) memcpy(g + 148, bytes.take(8).data(), 8);
    else octal(g + 148, 8, sum(g));
    out.append(g, 512);
    take(g, path);
  }
};

// A stream that the library has put together already in this process: when the same text and the same corrections come back, so does the stream. An addition need not do it twice
struct Known {
  struct S {
    string_view plain, stream;
    const vector<std::pair<size_t, string>> *pieces;
  };
  vector<S> l;
  const S *find(const vector<rc_piece> &p, const string &plain) const {
    for (auto &x : l) {
      if (x.pieces->size() != p.size() || x.plain != plain) continue;
      bool same = true;
      for (size_t i = 0; i < p.size(); i++) same &= p[i].plain_len == (*x.pieces)[i].first && string_view((const char *)p[i].corr, p[i].corr_len) == (*x.pieces)[i].second;
      if (same) return &x;
    }
    return nullptr;
  }
};
// ---- putting together. Files: size_t count(); u64 total(); const string &path(i); u64 size(i); void append(i, string &out)
template <class Files> struct Cook {
  Files &f;
  In num, head, text, bin;
  std::function<void(u32, string &)> big;  // appends content number k of this recipe
  const Known *known = nullptr;
  static const u64 MOST = 1ull << 32;
  void node(string &out, int depth) {
    need(depth < 4, "bad recipe");
    u32 kind = num.v32();
    if (kind == N_TEXT) out += text.take(num.v());
    else if (kind == N_BIN) out += bin.take(num.v());
    else if (kind == N_BIG) big(num.v32(), out);
    else if (kind == N_GZ) gz(out, depth);
    else if (kind == N_TAR) tar(out, depth);
    else if (kind == N_ZIP) zip_file(out, depth);
    else throw Error("bad recipe");
    need(out.size() < MOST, "bad recipe");
  }
  vector<rc_piece> pieces() {  // of a deflate stream, still without their text
    u32 n = num.v32();
    need(n && n <= u64(num.e - num.p), "bad recipe");
    vector<rc_piece> p(n);
    for (u32 i = 0; i < n; i++) {
      p[i].plain_len = i + 1 < n ? num.v() : 0;
      string_view c = bin.take(num.v());
      p[i].corr = (const u8 *)c.data();
      p[i].corr_len = c.size();
    }
    return p;
  }
  void deflate(vector<rc_piece> &p, const string &plain, string &out) {
    u64 at = 0;
    for (size_t i = 0; i < p.size(); i++) {
      p[i].plain = (const u8 *)plain.data() + at;
      if (i + 1 == p.size()) p[i].plain_len = plain.size() - at;
      need(p[i].plain_len <= plain.size() - at, "bad recipe");
      at += p[i].plain_len;
    }
    if (auto k = known ? known->find(p, plain) : nullptr) {
      out += k->stream;
      return;
    }
    double t = now_ms();
    need(rc_join(p.data(), p.size(), [](void *o, int, const uint8_t *d, size_t z) { ((string *)o)->append((const char *)d, z); }, &out), "cannot compress again");
    join_ms += now_ms() - t;
  }
  void zip_file(string &out, int depth) {
    struct Done {
      u64 at, size, packed;
      u32 crc;
    };
    vector<Done> done;
    u64 start = out.size(), next = 0;
    auto fill = [&](size_t p, const Done &d) {
      string s;
      put_le(s, d.crc, 4), put_le(s, d.packed, 4), put_le(s, d.size, 4);
      memcpy(&out[p], s.data(), 12);
    };
    string plain;
    for (u32 n = num.v32(); n--;) {
      u32 e = num.v32(), kind = e & 3;
      need(e < 16 && (kind == E_FILE || kind == E_INLINE), "bad recipe");
      out += head.take(num.v());
      Done d{};
      if (e & 8) {
        u32 h = num.v32();
        need(h >= 30 && h <= out.size() - start, "bad recipe");
        d.at = out.size() - h;
      }
      vector<rc_piece> p;
      if (e & 4) p = pieces();
      plain.clear();
      if (kind == E_FILE) {
        next += unzz(num.v());
        need(next < f.count(), "bad recipe");
        f.append(next++, plain);
      } else node(plain, depth + 1);
      u64 a = out.size();
      if (e & 4) deflate(p, plain, out);
      else out += plain;
      need(out.size() < MOST, "bad recipe");
      d.size = plain.size();
      d.packed = out.size() - a;
      if (e & 8) {
        d.crc = crc32(plain);
        fill(d.at + 14, d);
      }
      done.push_back(d);
    }
    u64 tail = out.size(), at = tail;
    out += head.take(num.v());
    for (auto &d : done) {
      u64 k = num.v();
      if (!k) continue;
      at += k - 1;
      need(at <= out.size() && out.size() - at >= 46 && d.at >= start, "bad recipe");
      fill(at + 16, d);
      string s;
      put_le(s, d.at - start, 4);
      memcpy(&out[at + 42], s.data(), 4);
    }
  }
  void gz(string &out, int depth) {
    out += head.take(num.v32());
    vector<rc_piece> p = pieces();
    string plain;
    if (num.p < num.e && *num.p == N_TAR) plain.reserve(f.total() + f.count() * 1024 + 16384);
    node(plain, depth + 1);
    deflate(p, plain, out);
    u64 rest = num.v();
    if (rest & 1) put_le(out, crc32(plain), 4), put_le(out, plain.size(), 4);
    out += bin.take(rest >> 1);
  }
  void tar(string &out, int depth) {
    Heads h;
    u64 next = 0;
    for (;;) {
      u32 e = num.v32(), kind = e & 3;
      need(e < 8, "bad recipe");
      if (kind == E_END) break;
      u64 z = 0;
      if (kind == E_FILE) {
        next += unzz(num.v());
        need(next < f.count(), "bad recipe");
        z = f.size(next);
        h.read(out, &f.path(next), z, num, head);
        f.append(next++, out);
      } else if (kind == E_INLINE) {
        z = num.v();
        h.read(out, nullptr, z, num, head);
        u64 a = out.size();
        node(out, depth + 1);
        need(out.size() - a == z, "bad recipe");
      } else h.read(out, nullptr, 0, num, head);
      need(out.size() < MOST, "bad recipe");
      size_t fill = (512 - z % 512) % 512;
      if (e & E_PAD) out += bin.take(fill);
      else out.append(fill, '\0');
    }
    u64 z = num.v();
    need(z < MOST, "bad recipe");
    out.append(z, '\0');
    out += bin.take(num.v());
  }
  void run(string &out) {
    node(out, 0);
    need(num.p == num.e && head.p == head.e && text.p == text.e && bin.p == bin.e, "bad recipe");
  }
};

// ---- taking apart
// a small inflate, for the streams that the library cannot take apart: their files are still wanted as a release
struct Inflate {
  string_view s;
  size_t at = 0;
  u32 bits = 0;
  int have = 0;
  string out;
  bool ok = true;
  int bit() {
    if (!have) {
      if (at >= s.size()) return ok = false, 0;
      bits = u8(s[at++]), have = 8;
    }
    int b = bits & 1;
    bits >>= 1;
    have--;
    return b;
  }
  int get(int n) {
    int r = 0;
    for (int i = 0; i < n; i++) r |= bit() << i;
    return r;
  }
  struct Code {
    u16 count[16] = {}, sym[288];
    void make(const u8 *l, int n) {
      u16 o[16] = {};
      memset(count, 0, sizeof count);
      for (int i = 0; i < n; i++) count[l[i]]++;
      count[0] = 0;
      for (int i = 1; i < 15; i++) o[i + 1] = o[i] + count[i];
      for (int i = 0; i < n; i++)
        if (l[i]) sym[o[l[i]]++] = i;
    }
  };
  int symbol(const Code &c) {
    int code = 0, first = 0, idx = 0;
    for (int l = 1; l < 16 && ok; l++) {
      code |= bit();
      int n = c.count[l];
      if (code - n < first) return c.sym[idx + code - first];
      idx += n;
      first = (first + n) << 1;
      code <<= 1;
    }
    ok = false;
    return 256;
  }
  bool run(size_t most) {  // out: the plain text; at: end of the stream
    static const u16 LB[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258}, LX[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0},
                     DB[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577}, DX[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (int last = 0; ok && !last;) {
      last = bit();
      int type = get(2);
      if (type == 0) {
        have = 0;
        if (at + 4 > s.size()) return false;
        u32 n = get_le(&s[at], 2), m = get_le(&s[at + 2], 2);
        at += 4;
        if (n != (~m & 0xffff) || n > s.size() - at) return false;
        out += s.substr(at, n);
        at += n;
      } else if (type < 3) {
        u8 l[320] = {};
        int nl = 288, nd = 30;
        if (type == 1) {
          for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
          for (int i = 0; i < 30; i++) l[288 + i] = 5;
        } else {
          static const u8 ord[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
          nl = get(5) + 257, nd = get(5) + 1;
          int nc = get(4) + 4;
          u8 q[19] = {};
          for (int i = 0; i < nc; i++) q[ord[i]] = get(3);
          if (nl > 286 || nd > 30) return false;
          Code c;
          c.make(q, 19);
          for (int i = 0; i < nl + nd && ok;) {
            int y = symbol(c), v = 0, n = 1;
            if (y < 16) v = y;
            else if (y == 16) {
              if (!i) return false;
              v = l[i - 1], n = 3 + get(2);
            } else n = y == 17 ? 3 + get(3) : 11 + get(7);
            if (i + n > nl + nd) return false;
            while (n--) l[i++] = v;
          }
        }
        Code L, D;
        L.make(l, nl);
        D.make(l + nl, nd);
        while (ok) {
          int y = symbol(L);
          if (y == 256 || !ok) break;
          if (y < 256) {
            out += char(y);
            continue;
          }
          if ((y -= 257) > 28) return false;
          int n = LB[y] + get(LX[y]), d = symbol(D);
          if (d > 29) return false;
          size_t dist = DB[d] + get(DX[d]);
          if (dist > out.size() || out.size() > most) return false;
          for (size_t i = out.size() - dist; n--; i++) out += out[i];
        }
      } else return false;
    }
    return ok;
  }
};

struct Ent {
  size_t head, body;  // places of the header and of the body
  u64 size;           // of the body in the tar
  char type;          // '0' file, '1' hard link, '2' link, '5' directory, others as they are
  string path, link;
  u32 mode;
  i64 time;
  i64 file = -1;  // number among the files of the release
};
// entries of a tar; false: this is not one. end: behind the last entry
inline bool read_tar(string_view s, vector<Ent> &v, size_t &end) {
  auto num = [](const char *p, int n) -> i64 {
    if (u8(p[0]) == 0x80) {
      u64 r = 0;
      for (int i = n - 8; i < n; i++) r = r << 8 | u8(p[i]);
      return r;
    }
    int i = 0;
    while (i < n && p[i] == ' ') i++;
    i64 r = 0;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) r = r * 8 + (p[i] - '0');
    return i == n || p[i] == 0 || p[i] == ' ' ? r : -1;
  };
  string path, link;
  i64 psize = -1;
  end = 0;
  for (size_t p = 0; p + 512 <= s.size();) {
    const char *h = s.data() + p;
    if (!h[0] || num(h + 148, 8) != i64(Heads::sum(h))) break;
    i64 z = num(h + 124, 12);
    Ent e;
    e.head = p;
    e.body = p + 512;
    e.type = h[156] ? h[156] : '0';
    if (e.type == '7') e.type = '0';
    if (psize >= 0 && e.type != 'x' && e.type != 'g' && e.type != 'L' && e.type != 'K') z = psize;
    if (e.type >= '1' && e.type <= '6') z = 0;
    if (z < 0 || u64(z) > s.size() - e.body) break;
    e.size = z;
    e.mode = std::max<i64>(0, num(h + 100, 8));
    e.time = num(h + 136, 12);
    string_view b = s.substr(e.body, z);
    size_t next = e.body + (z + 511) / 512 * 512;
    if (next > s.size()) break;
    if (e.type == 'L' || e.type == 'K') (e.type == 'L' ? path : link) = string(b.substr(0, b.find('\0')));
    else if (e.type == 'x') {
      for (size_t q = 0; q < b.size();) {  // "LENGTH KEY=VALUE\n"
        size_t n = 0, i = q;
        while (i < b.size() && b[i] >= '0' && b[i] <= '9' && n < 1 << 26) n = n * 10 + (b[i++] - '0');
        if (i >= b.size() || b[i] != ' ' || n < i - q + 3 || n > b.size() - q) break;
        string_view r = b.substr(i + 1, q + n - i - 2);
        size_t eq = r.find('=');
        if (eq == string_view::npos) break;
        if (r.substr(0, eq) == "path") path = string(r.substr(eq + 1));
        else if (r.substr(0, eq) == "linkpath") link = string(r.substr(eq + 1));
        else if (r.substr(0, eq) == "size") psize = atoll(string(r.substr(eq + 1)).c_str());
        q += n;
      }
    } else if (e.type != 'g') {
      e.path = path.size() ? path : Heads::name(h);
      e.link = link.size() ? link : string(h + 157, Heads::field(h + 157, 100));
      if (e.type == '0' && e.path.size() && e.path.back() == '/') e.type = '5';
      path.clear();
      link.clear();
      psize = -1;
    }
    v.push_back(std::move(e));
    p = end = next;
  }
  return v.size() || (s.size() >= 1024 && s.size() % 512 == 0 && s.find_first_not_of('\0') == string_view::npos);  // nothing but the end: a tar without entries
}

typedef vector<std::pair<size_t, string>> Pieces;  // of a deflate stream: length of the plain text, corrections
struct Member {  // of a zip
  size_t lead, head, body, packed;  // places: end of the member before, local header, data; length of the data
  size_t central;                   // its record in the directory at the end
  bool deflated = false, whole = false;  // whole: the library puts the stream together again
  bool exact = false;                    // both headers hold the right sums, lengths and place
  string name, plain;
  Pieces pieces;
  u32 mode = 0;
  i64 file = -1;
};
struct Layer {  // one content, taken apart as far as it goes
  vector<Member> zip;
  string_view all;
  // gzip
  bool gz = false, whole = false;  // whole: the library puts the stream together again
  size_t hlen = 0, used = 0;
  string plain;
  Pieces pieces;
  std::unique_ptr<Layer> in;
  // tar
  bool tar = false;
  vector<Ent> ents;
  size_t end = 0;
  vector<std::unique_ptr<Layer>> sub;
  Layer *layer(int i) { return i < int(sub.size()) ? sub[i].get() : nullptr; }
};
inline size_t gz_head(string_view s) {  // length of a gzip header, 0: this is none
  if (s.size() < 18 || u8(s[0]) != 31 || u8(s[1]) != 139 || s[2] != 8 || s[3] & 0xE0) return 0;
  size_t p = 10;
  u8 f = s[3];
  if (f & 4) p += 2 + get_le(&s[10], 2);
  for (int b : {8, 16})
    if (f & b) {
      size_t q = p < s.size() ? s.find('\0', p) : string_view::npos;
      if (q == string_view::npos) return 0;
      p = q + 1;
    }
  if (f & 2) p += 2;
  return p < s.size() ? p : 0;
}
inline size_t take_stream(string_view d, string &plain, Pieces &pieces, void **verdict = nullptr) {  // length of the deflate stream at the start of d, 0: the library does not manage it
  std::pair<string *, Pieces *> to{&plain, &pieces};
  auto sink = [](void *c, int what, const uint8_t *p, size_t n) {
    auto &t = *(std::pair<string *, Pieces *> *)c;
    if (what == 0) t.second->push_back({n, ""}), t.first->append((const char *)p, n);
    else t.second->back().second.assign((const char *)p, n);
  };
  size_t n = verdict ? rc_split_soon((const u8 *)d.data(), d.size(), sink, &to, verdict) : rc_split((const u8 *)d.data(), d.size(), sink, &to);
  if (!n) plain.clear(), pieces.clear();
  return n;
}
// An addition wants the files of a release at once, and the library is slow: streams are unpacked the plain way first, and what the library has to say about them is asked for later, side by side
struct Later {
  bool soon = true;  // take answers of the library before it is known that it gives the same stream back; right() tells that in the end
  vector<std::function<void()>> jobs;
  std::mutex mu;
  vector<void *> verdicts;
  static Later *&now() {
    static thread_local Later *l = nullptr;
    return l;
  }
  size_t ask(string_view d, string &plain, Pieces &pieces) {
    void *v = nullptr;
    size_t n = take_stream(d, plain, pieces, soon ? &v : nullptr);
    std::lock_guard<std::mutex> l(mu);
    if (v) verdicts.push_back(v);
    return n;
  }
  bool right() {
    bool r = true;
    for (void *v : verdicts) r &= rc_verdict(v) == 1;
    verdicts.clear();
    return r;
  }
};
inline bool plain_first(string_view d, string &plain, size_t &used) {
  Inflate i;
  i.s = d;
  if (!i.run(1u << 30)) return false;
  plain = std::move(i.out);
  used = i.at;
  return true;
}
inline bool open_zip(Layer &l) {  // members by their place in the file
  string_view s = l.all;
  if (s.size() < 22 || s.substr(0, 4) != "PK\3\4") return false;
  size_t e = s.rfind("PK\5\6", s.size() - 22);
  if (e == string_view::npos || e + 22 > s.size()) return false;
  u32 n = get_le(&s[e + 10], 2);
  size_t p = get_le(&s[e + 16], 4), dir = p;
  if (dir > e) return false;
  vector<Member> v;
  for (u32 i = 0; i < n; i++) {
    if (p + 46 > e || s.substr(p, 4) != "PK\1\2") return false;
    Member m;
    u32 flags = get_le(&s[p + 8], 2), how = get_le(&s[p + 10], 2), nl = get_le(&s[p + 28], 2);
    m.central = p;
    m.packed = get_le(&s[p + 20], 4);
    m.head = get_le(&s[p + 42], 4);
    m.mode = get_le(&s[p + 38], 4) >> 16;
    if (p + 46 + nl > e || flags & 1 || (how && how != 8) || m.head + 30 > dir || s.substr(m.head, 4) != "PK\3\4") return false;
    m.name = string(s.substr(p + 46, nl));
    m.body = m.head + 30 + get_le(&s[m.head + 26], 2) + get_le(&s[m.head + 28], 2);
    if (m.body > dir || m.packed > dir - m.body) return false;
    m.deflated = how == 8;
    p += 46 + nl + get_le(&s[p + 30], 2) + get_le(&s[p + 32], 2);
    v.push_back(std::move(m));
  }
  std::stable_sort(v.begin(), v.end(), [](const Member &a, const Member &b) { return a.head < b.head; });
  size_t at = 0;
  for (auto &m : v) {
    if (m.head < at) return false;
    m.lead = at;
    at = m.body + m.packed;
    string_view d = s.substr(m.body, m.packed);
    bool wait = false;
    if (size_t used = 0; !m.deflated) m.plain = string(d), m.whole = true;
    else if (Later::now()) {
      if (!plain_first(d, m.plain, used) || used != d.size()) return false;
      wait = true;
    } else if (take_stream(d, m.plain, m.pieces) == d.size() && d.size()) m.whole = true;
    else {
      m.plain.clear(), m.pieces.clear();
      Inflate i;
      i.s = d;
      if (!i.run(1u << 30) || i.at != d.size()) return false;
      m.plain = std::move(i.out);
    }
    Member *q = &m;
    auto exact = [q, s] {
      string want;
      put_le(want, crc32(q->plain), 4), put_le(want, q->packed, 4), put_le(want, q->plain.size(), 4);
      q->exact = q->whole && s.substr(q->head + 14, 12) == want && s.substr(q->central + 16, 12) == want;
    };
    if (wait) Later::now()->jobs.push_back([q, d, exact, w = Later::now()] {
      string again;
      q->whole = w->ask(d, again, q->pieces) == d.size() && again == q->plain;
      if (!q->whole) q->pieces.clear();
      exact();
    });
    else exact();
  }
  l.zip = std::move(v);  // the members stay where they are in memory
  return true;
}
inline void open_gz(Layer &l) {
  l.hlen = gz_head(l.all);
  if (!l.hlen) return;
  string_view d = l.all.substr(l.hlen);
  if (Later *w = Later::now()) {  // the library begins right now
    struct Answer {
      string plain;
      Pieces pieces;
      size_t used = 0;
      std::future<void> done;
    };
    auto a = std::make_shared<Answer>();
    a->done = std::async(std::launch::async, [w, d, p = a.get()] { p->used = w->ask(d, p->plain, p->pieces); });
    if (plain_first(d, l.plain, l.used)) {
      l.gz = true;
      w->jobs.push_back([&l, a] {
        a->done.get();
        l.whole = a->used == l.used && a->plain == l.plain;
        if (l.whole) l.pieces.swap(a->pieces);
      });
      return;
    }
    a->done.get();
  }
  l.used = take_stream(d, l.plain, l.pieces);
  l.gz = l.whole = l.used > 0;
  if (l.gz) return;
  Inflate i;
  i.s = d;
  if (i.run(1u << 30)) l.gz = true, l.used = i.at, l.plain = std::move(i.out);
}

struct Item {
  string path;
  u32 mode;            // as git has it
  string_view data;
};
struct Taken {  // an original file taken apart
  Layer top;
  vector<Item> files;  // of the release, by path
  bool release = false;
  i64 time = 0;
  string pkg, version;
};
inline string yaml_value(string_view s, const char *key) {  // "key: value" at the start of a line
  string k = string("\n") + key + ": ";
  size_t p = s.find(k);
  if (p == string_view::npos) return "";
  p += k.size();
  string r(s.substr(p, s.find('\n', p) - p));
  while (r.size() && (r[0] == '"' || r[0] == '\'')) r.erase(0, 1);
  while (r.size() && (r.back() == '"' || r.back() == '\'' || r.back() == '\r' || r.back() == ' ')) r.pop_back();
  return r;
}
inline string json_value(string_view s, const char *key) {  // a text on the first level of an object
  int depth = 0;
  string word, want;
  for (size_t i = 0; i < s.size(); i++) {
    char c = s[i];
    if (c == '{' || c == '[') depth++;
    else if (c == '}' || c == ']') depth--;
    else if (c == ',') want.clear();
    else if (c == ':') want = depth == 1 ? word : "";
    else if (c == '"') {
      word.clear();
      for (i++; i < s.size() && s[i] != '"'; i++) {
        if (s[i] == '\\') i++;
        if (i < s.size()) word += s[i];
      }
      if (depth == 1 && want == key) return word;
    }
  }
  return "";
}
inline string clean(string_view p) {  // path as the release has it; empty: it cannot go there
  while (p.substr(0, 2) == "./") p.remove_prefix(2);
  string r(p);
  for (size_t a = 0; a <= r.size();) {
    size_t e = std::min(r.find('/', a), r.size());
    string x = r.substr(a, e - a);
    if (x.empty() || x == "." || x == ".." || (x.size() == 4 && !strcasecmp(x.c_str(), ".git"))) return "";
    a = e + 1;
  }
  return r;
}
inline void drop_below_files(std::map<string, size_t> &at) {  // a path cannot be a file and a directory
  for (auto i = at.begin(); i != at.end();) {
    bool bad = false;
    for (size_t q = i->first.find('/'); q != string::npos; q = i->first.find('/', q + 1)) bad |= at.count(i->first.substr(0, q));
    if (bad) i = at.erase(i);
    else ++i;
  }
}
inline void name_parts(string_view name, string &pkg, string &version) {  // package and version from the name of the file: up to the last - with a digit behind it
  string b(name.substr(name.rfind('/') + 1));
  for (const char *x : {".tgz", ".gem", ".tar.gz", ".tar", ".whl", ".zip"})
    if (b.size() > strlen(x) && !b.compare(b.size() - strlen(x), string::npos, x)) b.resize(b.size() - strlen(x));
  size_t q = 0, i = 0;
  while ((i = b.find('-', i)) != string::npos)
    if (++i < b.size() && isdigit(u8(b[i]))) {
      q = i;
      break;
    }
  pkg = q ? b.substr(0, q - 1) : b;
  version = q ? b.substr(q) : "";
}
inline void take_apart(string_view s, const string &name, Taken &t) {
  Layer &l = t.top;
  l.all = s;
  Layer *rel = nullptr;
  bool strip = true, gem = false;
  open_gz(l);
  if (l.gz) {
    l.in.reset(new Layer);
    l.in->all = l.plain;
    if (read_tar(l.plain, l.in->ents, l.in->end)) l.in->tar = true, rel = l.in.get();
  } else if (open_zip(l)) {
    t.release = true;
    std::map<string, size_t> at;
    for (size_t i = 0; i < l.zip.size(); i++) {
      const string &p = l.zip[i].name;
      string c = p.size() && p.back() != '/' ? clean(p) : "";
      if (c.size() && c.find('\0') == string::npos) at[c] = i;
    }
    drop_below_files(at);
    for (auto &x : at) {
      Member &m = l.zip[x.second];
      m.file = t.files.size();
      t.files.push_back({x.first, m.mode & 0100 ? 0100755u : 0100644u, m.plain});
    }
  } else if (read_tar(s, l.ents, l.end)) {
    l.tar = true;
    rel = &l;
    for (auto &e : l.ents) gem |= e.type == '0' && e.path == "data.tar.gz";
    if (gem) {
      rel = nullptr;
      strip = false;
      l.sub.resize(l.ents.size());
      for (size_t i = 0; i < l.ents.size(); i++) {
        Ent &e = l.ents[i];
        if (e.type != '0' || !gz_head(s.substr(e.body, e.size))) continue;
        Layer *q = new Layer;
        l.sub[i].reset(q);
        q->all = s.substr(e.body, e.size);
        open_gz(*q);
        if (!q->gz) continue;
        q->in.reset(new Layer);
        q->in->all = q->plain;
        if (e.path == "data.tar.gz" && read_tar(q->plain, q->in->ents, q->in->end)) q->in->tar = true, rel = q->in.get();
        if (e.path == "metadata.gz") t.pkg = yaml_value(q->plain, "name"), t.version = yaml_value(q->plain, "  version");
      }
    }
  }
  if (rel) {
    t.release = true;
    auto &v = rel->ents;
    auto path = [&](const Ent &e) {
      string_view p = e.path;
      while (p.substr(0, 2) == "./") p.remove_prefix(2);
      return p;
    };
    string first;
    for (auto &e : v) {  // one directory around everything goes away
      if (e.type < '0' || e.type > '2') continue;
      string_view p = path(e);
      size_t q = p.find('/');
      if (q == string_view::npos || (first.size() && p.substr(0, q) != first)) strip = false;
      else first = string(p.substr(0, q));
    }
    std::map<string, size_t> at;
    std::unordered_map<string, size_t> all;
    vector<string_view> data(v.size());
    for (size_t i = 0; i < v.size(); i++) {
      Ent &e = v[i];
      t.time = std::max(t.time, e.time);
      if (e.type < '0' || e.type > '2') continue;
      string_view p = path(e);
      data[i] = e.type == '2' ? string_view(e.link) : rel->all.substr(e.body, e.size);
      if (e.type == '1') {
        auto f = all.find(e.link);
        if (f == all.end()) continue;
        data[i] = data[f->second];
      }
      all[e.path] = i;
      string c = clean(strip ? p.substr(first.size() + 1) : p);
      if (c.size() && c.find('\0') == string::npos) at[c] = i;
    }
    drop_below_files(at);
    for (auto &x : at) {
      Ent &e = v[x.second];
      if (e.type == '0') e.file = t.files.size();
      t.files.push_back({x.first, e.type == '2' ? 0120000u : e.mode & 0100 ? 0100755u : 0100644u, data[x.second]});
      if (!gem && x.first == "package.json") t.pkg = json_value(data[x.second], "name"), t.version = json_value(data[x.second], "version");
    }
  }
  if (t.pkg.empty() || t.version.empty()) name_parts(name, t.pkg, t.version);
}

struct Writing {  // a recipe from what was taken apart
  Recipe &r;
  void raw(string_view s, bool text) {
    if (s.size() >= BIG) {
      putv(r.num, N_BIG);
      putv(r.num, r.big.size());
      r.big.emplace_back(s);
      return;
    }
    putv(r.num, text ? N_TEXT : N_BIN);
    putv(r.num, s.size());
    (text ? r.text : r.bin) += s;
  }
  void stream(const Pieces &p) {
    putv(r.num, p.size());
    for (size_t i = 0; i < p.size(); i++) {
      if (i + 1 < p.size()) putv(r.num, p[i].first);
      putv(r.num, p[i].second.size());
      r.bin += p[i].second;
    }
  }
  void zip_file(Layer &l) {
    putv(r.num, N_ZIP);
    putv(r.num, l.zip.size());
    i64 next = 0;
    string h;
    for (auto &m : l.zip) {
      bool file = m.whole && m.file >= 0;
      putv(r.num, (file ? E_FILE : E_INLINE) + (m.whole && m.deflated ? 4 : 0) + (m.exact ? 8 : 0));
      h = l.all.substr(m.lead, m.body - m.lead);
      if (m.exact) memset(&h[m.head - m.lead + 14], 0, 12);
      putv(r.num, h.size());
      r.head += h;
      if (m.exact) putv(r.num, m.body - m.head);
      if (m.whole && m.deflated) stream(m.pieces);
      if (file) putv(r.num, zz(m.file - next)), next = m.file + 1;
      else raw(m.whole ? string_view(m.plain) : l.all.substr(m.body, m.packed), m.whole);
    }
    size_t end = l.zip.empty() ? 0 : l.zip.back().body + l.zip.back().packed, at = 0;
    h = l.all.substr(end);
    string q;
    for (auto &m : l.zip) {
      size_t c = m.central - end;
      if (!m.exact || c < at) {
        putv(q, 0);
        continue;
      }
      memset(&h[c + 16], 0, 12);
      memset(&h[c + 42], 0, 4);
      putv(q, c - at + 1);
      at = c;
    }
    putv(r.num, h.size());
    r.head += h;
    r.num += q;
  }
  void node(Layer &l, const vector<Item> &f) {
    if (l.zip.size()) zip_file(l);
    else if (l.gz && l.whole) {
      putv(r.num, N_GZ);
      putv(r.num, l.hlen);
      r.head += l.all.substr(0, l.hlen);
      stream(l.pieces);
      node(*l.in, f);
      string_view rest = l.all.substr(l.hlen + l.used);
      string end;
      put_le(end, crc32(l.plain), 4);
      put_le(end, l.plain.size(), 4);
      bool same = rest.substr(0, 8) == end;
      if (same) rest.remove_prefix(8);
      putv(r.num, rest.size() * 2 + same);
      r.bin += rest;
    } else if (l.tar) {
      putv(r.num, N_TAR);
      Heads h;
      i64 next = 0;
      for (size_t i = 0; i < l.ents.size(); i++) {
        Ent &e = l.ents[i];
        string_view body = l.all.substr(e.body, e.size), fill = l.all.substr(e.body + e.size, (512 - e.size % 512) % 512);
        const char *hd = l.all.data() + e.head;
        bool pad = fill.find_first_not_of('\0') != string_view::npos;
        int kind = e.file >= 0 ? E_FILE : e.size ? E_INLINE : E_EMPTY;
        putv(r.num, kind + (pad ? E_PAD : 0));
        if (kind == E_FILE) {
          putv(r.num, zz(e.file - next));
          next = e.file + 1;
          h.write(hd, &f[e.file].path, e.size, r.num, r.head);
        } else {
          if (kind == E_INLINE) putv(r.num, e.size);
          h.write(hd, nullptr, e.size, r.num, r.head);
          if (kind == E_INLINE) {
            if (Layer *q = l.layer(i)) node(*q, f);
            else raw(body, true);
          }
        }
        if (pad) r.bin += fill;
      }
      putv(r.num, E_END);
      string_view rest = l.all.substr(l.end);
      size_t z = std::min(rest.find_first_not_of('\0'), rest.size());
      putv(r.num, z);
      putv(r.num, rest.size() - z);
      r.bin += rest.substr(z);
    } else raw(l.all, !gz_head(l.all));
  }
};
}  // namespace dva
