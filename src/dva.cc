// dva: archive of releases that gives back every original file byte by byte.   pack | check | get | restore | tar | list | verify.   Format: FORMAT.md
#include "orig.h"
#include <dirent.h>
#include <malloc.h>
#include <sys/resource.h>
using namespace dva;

static string slurp(int fd, u64 size = 0) {
  string r;
  size_t n = 0;
  r.resize(size + 1);
  for (;;) {
    if (r.size() < n + 1) r.resize(std::max<size_t>(r.size() * 2, 1 << 16));
    ssize_t k = ::read(fd, &r[n], r.size() - n);
    if (k < 0 && errno == EINTR) continue;
    need(k >= 0, "read failed");
    if (!k) break;
    n += k;
  }
  r.resize(n);
  return r;
}
static void die_usage() {
  fprintf(stderr,
          "dva pack FOLDER ARCHIVE REPORT       every file of the folder (.tgz, .gem, .tar, .whl, .zip and any other) into a new archive; the folder is only read\n"
          "dva pack --small FOLDER ARCHIVE REPORT   smaller archive, unpacked releases come out more slowly\n"
          "dva check ARCHIVE FOLDER             gets every file back from the archive and compares it with the folder, bytes and SHA-256; prints \"safe to delete\" only if everything matches. Deletes nothing itself\n"
          "dva get ARCHIVE FILE                 the original file, byte for byte, to standard output\n"
          "dva restore ARCHIVE NEW_FOLDER       every original file into a new folder\n"
          "dva tar ARCHIVE FILE [PATH]          the unpacked release as one tar; with PATH, one file of it\n"
          "dva list ARCHIVE                     name, bytes, SHA-256 of every original file\n"
          "dva verify ARCHIVE                   checks the whole archive without the folder\n");
  exit(2);
}
// ---- a whole version as the tar that git archive writes
struct Tar {  // goes out in pieces, so the buffer is used again and again
  string o;
  i64 time;
  u64 sent = 0;
  std::function<void(string_view)> to;
  void flush(size_t least) {
    if (o.size() < least) return;
    to(o);
    sent += o.size();
    o.clear();
  }
  static void octal(char *p, int n, u64 v) {
    if (v >> (3 * n - 3)) {  // too large for the field: as printf cuts it
      char b[32];
      snprintf(b, sizeof b, "%0*llo", n - 1, (unsigned long long)v);
      memcpy(p, b, n);
      return;
    }
    p[--n] = 0;
    for (; n--; v >>= 3) p[n] = '0' + (v & 7);
  }
  void head(string_view name, string_view prefix, char type, u32 mode, u64 size, string_view link) {
    char h[512] = {};
    memcpy(h, name.data(), name.size());
    octal(h + 100, 8, mode);
    octal(h + 108, 8, 0);
    octal(h + 116, 8, 0);
    octal(h + 124, 12, size);
    octal(h + 136, 12, time < 0 ? 0 : time);
    h[156] = type;
    memcpy(h + 157, link.data(), link.size());
    memcpy(h + 257, "ustar\00000", 8);
    memcpy(h + 265, "root", 4);
    memcpy(h + 297, "root", 4);
    octal(h + 329, 8, 0);
    octal(h + 337, 8, 0);
    memcpy(h + 345, prefix.data(), prefix.size());
    memset(h + 148, ' ', 8);
    u32 sum = 0;
    for (char c : h) sum += u8(c);
    octal(h + 148, 8, sum);
    o.append(h, 512);
  }
  void body(string_view s) {
    o += s;
    o.append((512 - s.size() % 512) % 512, '\0');
  }
  static string record(const string &k, string_view v) {
    size_t n = k.size() + v.size() + 3, l = n + 1;
    while (std::to_string(l).size() + n != l) l = n + std::to_string(l).size();
    return std::to_string(l) + " " + k + "=" + string(v) + "\n";
  }
  // more: called instead of writing data, when size is given
  template <class S> void entry(const string &path, char type, u32 mode, string_view data, S id, i64 given = -1,
                                const std::function<void()> &more = nullptr) {
    string name = path, prefix, ext, sha;
    u64 size = type != '0' ? 0 : given >= 0 ? given : data.size();
    string link;
    if (type == '2') link = string(data);
    if (path.size() > 100) {
      size_t i = path.size();
      if (i > 1 && path[i - 1] == '/') i--;
      if (i > 155) i = 155;
      do i--;
      while (i > 0 && path[i] != '/');
      size_t rest = path.size() - i - 1;
      if (i > 0 && rest <= 100) prefix = path.substr(0, i), name = path.substr(i + 1);
      else {
        sha = id();
        name = sha + ".data";
        ext += record("path", path);
      }
    }
    if (link.size() > 100) {
      if (sha.empty()) sha = id();
      ext += record("linkpath", link);
      link = "see " + sha + ".paxheader";
    }
    if (ext.size()) {
      head(sha + ".paxheader", "", 'x', 0666, ext.size(), "");
      body(ext);
    }
    head(name, prefix, type, mode, size, link);
    if (given >= 0) {
      more();
      o.append((512 - size % 512) % 512, '\0');
    } else if (type == '0') body(data);
    flush(1 << 16);
  }
};
static void emit(string_view s) {
  size_t g = 0;
  while (g < s.size()) {
    ssize_t k = ::write(1, s.data() + g, s.size() - g);
    if (k < 0 && errno == EINTR) continue;
    need(k > 0, "cannot write output");
    g += k;
  }
}
#ifdef DVA_TIME
static double lap_t0;
static void lap(const char *w) {
  double t = clock_ms();
  fprintf(stderr, "%s %.3f ", w, t - lap_t0);
  lap_t0 = clock_ms();
}
#else
#define lap(w)
#endif
static void whole(Archive &a, u32 n, std::function<void(string_view)> to) {
  auto top = a.top(n);
  lap("names+commit");
  struct F {
    string path;
    int to;
    u32 ref;
    u32 mode;
  };
  vector<F> f;
  std::function<void(u32, const string &)> walk = [&](u32 t, const string &p) {
    need(!a.raw_tree(t), "tree is kept as is");
    for (auto &e : a.tree(t)) {
      F x{p + string(entry_name(e)), e.to, e.ref, u32(strtoul(e.s, nullptr, 8))};
      if (e.to != BLOB) x.path += '/';
      f.push_back(x);
      if (e.to == TREE) walk(e.ref, x.path);
    }
  };
  walk(top.first, "");
  Tar t;
  t.to = to;
  t.time = top.second;
  Sha h = a.sha(COMMIT, n);
  string id = Tar::record("comment", hex(h.data()));
  t.head("pax_global_header", "", 'g', 0666, id.size(), "");
  t.body(id);
  lap("trees");
  vector<u32> need_them;
  for (auto &x : f)
    if (x.to == BLOB) need_them.push_back(x.ref);
  a.prepare(BLOB, need_them);
  lap("numbers-unzip");
  vector<Archive::Piece> v;
  v.reserve(16384);
  vector<std::pair<size_t, u64>> at;  // of every file of the first packing: end of its pieces, length
  for (u32 x : need_them)
    {
      u64 z = a.parts(x, v);
      at.push_back({v.size(), z});
    }
  lap("pieces");
  vector<u32> all(a.slots.size());
  for (u32 i = 0; i < all.size(); i++) all[i] = i;
  a.load(all);
  lap("text-unzip");
  string s;
  size_t file = 0, p = 0;
  for (auto &x : f) {
    if (x.to != BLOB) {
      t.entry(x.path, '5', 0775, "", [&] { return x.to < 0 ? string(40, '0') : hex(a.sha(TREE, x.ref).data()); });
      continue;
    }
    bool l = (x.mode & 0170000) == 0120000;
    auto id = [&] { return hex(a.sha(BLOB, x.ref).data()); };
    u32 mode = l ? 0777 : x.mode & 0100 ? 0775 : 0664;
    s.clear();
    {
      size_t e = at[file].first;
      u64 z = at[file++].second;
      if (!l) {
        t.entry(x.path, '0', mode, "", id, z, [&] {
          for (; p < e; p++) {
            string_view d(a.slots[v[p].slot].p + v[p].off, v[p].n);
            if (d.size() < 1 << 14) t.o += d;
            else t.flush(1), to(d), t.sent += d.size();
          }
        });
        continue;
      }
      for (; p < e; p++) s.append(a.slots[v[p].slot].p + v[p].off, v[p].n);
    }
    t.entry(x.path, l ? '2' : '0', mode, s, id);
  }
  t.o.append(1024, '\0');
  t.o.append((10240 - (t.sent + t.o.size()) % 10240) % 10240, '\0');
  t.flush(1);
  lap("assemble");
}

struct Checked {
  u64 right = 0, wrong = 0, bytes = 0, state = 0, size = 0;
  u32 n[KINDS] = {};
  size_t names = 0;
  bool half = false;
};  // half: one of the two state records is damaged
static Checked check_all(const string &ar, bool talk) {
  Checked r;
  Archive a;
  a.open(ar);
  r.size = a.size;
  r.state = a.slot.gen;
  string h(a.read(0, DATA));
  for (int i = 0; i < 2; i++) {
    Slot s;
    if (!Slot::get(&h[8 + i * SLOT], s) && h.substr(8 + i * SLOT, SLOT) != string(SLOT, '\0')) r.half = true;
  }
  vector<Sha> sh[KINDS];
  for (int k = 0; k < KINDS; k++) {
    sh[k].resize(a.count[k]);
    a.all_sha(k, [&](u32 i, const u8 *s) {
      memcpy(sh[k][i].data(), s, 20);
      r.n[k]++;
    });
  }
  struct Job {
    int k;
    FrameRef r;
  };
  vector<Job> jobs;
  for (int k = 0; k < KINDS; k++)
    for (size_t i = 0; i < a.pages[k].size(); i++)
      for (auto &f : a.page(k, i)) jobs.push_back({k, f});
  std::atomic<u64> right{0}, wrong{0}, bytes{0};
  std::mutex mu;
  size_t step =
      std::max<size_t>(1, std::min<size_t>(8, jobs.size() / 32));  // neighbouring frames together: texts lean on texts of the frame before
  parallel((jobs.size() + step - 1) / step, [&](size_t q) {
    Archive b;
    b.open(ar);
    for (size_t j = q * step; j < std::min(jobs.size(), (q + 1) * step); j++)
      for (u32 i = 0; i < jobs[j].r.n; i++) {
        int k = jobs[j].k;
        u32 x = jobs[j].r.first + i;
        string why;
        try {
          string s = b.object(k, x, [&](int kk, u32 y) {
            need(y < sh[kk].size(), "bad reference");
            return sh[kk][y];
          });
          bytes += s.size();
          if (Archive::git_sha(k, s) != sh[k][x]) why = "SHA-1 differs";
        } catch (std::exception &e) { why = e.what(); }
        if (why.empty()) {
          right++;
          continue;
        }
        std::lock_guard<std::mutex> l(mu);
        if (wrong++ < 10 && talk) fprintf(stderr, "damaged: %s %s: %s\n", KNAME[k], hex(sh[k][x].data()).c_str(), why.c_str());
      }
  });
  r.right = right;
  r.wrong = wrong;
  r.bytes = bytes;
  return r;
}

// ---- folders
struct Seen {
  string name;  // path inside the folder
  u64 size, inode, dev;
  timespec time;
  bool operator==(const Seen &o) const { return name == o.name && size == o.size && inode == o.inode && dev == o.dev && time.tv_sec == o.time.tv_sec && time.tv_nsec == o.time.tv_nsec; }
};
struct Folder {
  vector<Seen> files;
  vector<string> odd;  // what is not a plain file: links, devices, sockets
};
static Folder look(const string &dir) {
  Folder r;
  std::function<void(const string &)> walk = [&](const string &in) {
    string d = in.empty() ? dir : dir + "/" + in;
    DIR *h = opendir(d.c_str());
    if (!h) throw Error("cannot open folder " + d);
    vector<string> l;
    errno = 0;
    while (dirent *e = readdir(h))
      if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) l.push_back(e->d_name);
    bool bad = errno;
    closedir(h);
    if (bad) throw Error("cannot read folder " + d);
    std::sort(l.begin(), l.end());
    for (auto &x : l) {
      string p = in.empty() ? x : in + "/" + x;
      struct stat s;
      if (lstat((dir + "/" + p).c_str(), &s)) throw Error("cannot read " + p);
      if (S_ISDIR(s.st_mode)) walk(p);
      else if (S_ISREG(s.st_mode)) r.files.push_back({p, u64(s.st_size), s.st_ino, s.st_dev, s.st_mtim});
      else r.odd.push_back(p);
    }
  };
  walk("");
  return r;
}
static string load(const string &path, u64 size) {
  Fd f;
  f.fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (f.fd < 0) throw Error("cannot open " + path);
  return slurp(f.fd, size);
}
static string real(const string &p) {
  char *r = realpath(p.c_str(), nullptr);
  if (!r) throw Error("no such place: " + p);
  string s = r;
  free(r);
  return s;
}
static bool inside(const string &file, const string &dir) {  // the file is, or would be, somewhere in dir
  size_t q = file.rfind('/');
  string d = real(q == string::npos ? "." : q ? file.substr(0, q) : "/"), top = real(dir);
  return top == "/" || d == top || !d.compare(0, top.size() + 1, top + "/");
}
static bool there(const string &p) {
  struct stat s;
  return !lstat(p.c_str(), &s);
}
static string shown(string_view s) {  // a name for one line of a report
  string r;
  for (char c : s)
    if (u8(c) < 32 || c == 127 || c == '\\') {
      char b[8];
      snprintf(b, sizeof b, "\\x%02x", u8(c));
      r += b;
    } else r += c;
  return r;
}
static string sign(const Sha256 &s) { return hex(s.data(), 32); }
static string number(u64 v) {
  string s = std::to_string(v);
  for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(i, ",");
  return s;
}

static int pack(const string &dir, const string &ar, const string &rep) {
  double t0 = clock_ms();
  for (auto &p : {ar, rep}) {
    if (there(p)) throw Error(p + " already exists: dva never replaces a file, it may be the only copy");
    if (inside(p, dir)) throw Error(p + " is inside the folder being packed: put the archive and the report somewhere else");
  }
  need(ar != rep, "the archive and the report cannot be the same file");
  Folder d = look(dir);
  if (d.files.empty()) throw Error("no files in the folder: " + dir);
  for (auto &f : d.files)
    if (f.size >= 1u << 30) throw Error("files of 1 GiB and more are not supported: " + f.name);
  Pool pool;
  vector<Original> o(d.files.size());
  std::atomic<size_t> done{0};
  bool talk = isatty(2);
  parallel(o.size(), [&](size_t i) {
    o[i].name = d.files[i].name;
    string s = load(dir + "/" + o[i].name, d.files[i].size);
    if (s.size() != d.files[i].size) throw Error("file changes while it is read: " + o[i].name);
    prepare_original(s, o[i], pool);
    size_t k = ++done;
    if (talk && k % 16 == 0) fprintf(stderr, "\rtaken apart: %zu of %zu", k, o.size());
  });
  if (talk) fprintf(stderr, "\r%60s\r", "");
  double t1 = clock_ms();
  std::stable_sort(o.begin(), o.end(), [](const Original &a, const Original &b) {
    if (a.pkg != b.pkg) return a.pkg < b.pkg;
    if (older(a.version, b.version)) return true;
    return !older(b.version, a.version) && a.name < b.name;
  });
  Commits c;
  c.make(o, pool);
  Io io;
  Writer w(io);
  Originals_writer x{o};
  if (const char *e = getenv("DVA_RECIPE")) x.frame = atof(e) * 1024;
  x.press();
  w.lead = c.lead;
  w.more = [&](u64 at, PageRef &index) {
    for (u32 i = 0; i < c.of.size(); i++) o[c.of[i]].commit = w.v[COMMIT][i].num;
    return x.place(at, index);
  };
  w.build(pool.in, {}, ar);
  double t2 = clock_ms();
  u64 in = 0, as = 0;
  u32 how[3] = {}, rel = 0;
  string rows;
  for (auto &f : o) {
    static const char *const H[] = {"rebuilt", "as is", "rebuilt, a part inside as is"};
    in += f.r.size;
    how[f.how]++;
    rel += f.release;
    if (f.how == 1) as += f.r.size;
    rows += shown(f.name) + "\t" + std::to_string(f.r.size) + "\t" + sign(f.r.sum) + "\t" + H[f.how] + "\t" + (f.release ? shown(f.pkg + " " + f.version) : "-") + "\t" + (f.why.empty() ? "-" : f.why) + "\n";
  }
  string s = "Archive: " + shown(ar) + "\nFolder: " + shown(dir) + "\n\n";
  s += "Files: " + number(o.size()) + ", original bytes: " + number(in) + "\n";
  char b[64];
  snprintf(b, sizeof b, "%.1f", in ? 100. * w.st.size / in : 0);
  s += "Archive: " + number(w.st.size) + " B, " + b + "% of the originals\n";
  s += "  of which data to give back the original files: " + number(x.recipes + x.kept + x.list + 40) + " B (files kept as is " + number(x.kept) + ")\n";
  s += "Rebuilt: " + number(how[0] + how[2]) + ", of which with a part inside kept as is: " + number(how[2]) + "\n";
  s += "Kept as is: " + number(how[1]) + ", their original size " + number(as) + " B\n";
  s += "Available unpacked: " + number(rel) + "\n";
  if (d.odd.size()) {
    s += "NOT TAKEN, these are not regular files (links, devices): " + number(d.odd.size()) + "\n";
    for (auto &p : d.odd) s += "  " + shown(p) + "\n";
  }
  snprintf(b, sizeof b, "%.1f", (t2 - t0) / 1e3);
  s += string("Time: ") + b + " s\n\nThis is not yet permission to delete. First run: dva check ARCHIVE FOLDER\n\n";
  s += "file\tbytes\tSHA-256\thow it is kept\tpackage and version\tnote\n";
  size_t head = s.find("\n\nfile\t");
  fwrite(s.data(), 1, head + 1, stdout);
  s += rows;
  Fd f;
  f.fd = open(rep.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
  if (f.fd < 0) throw Error("the archive is ready, but the report cannot be written: " + rep);
  io.write(f.fd, s, 0);
  io.flush(f.fd);
  if (getenv("DVA_SIZES"))
    fprintf(stderr, "recipes %llu, as is %llu, list %llu; taking apart %.1f s, archive %.1f s\n", (unsigned long long)x.recipes, (unsigned long long)x.kept, (unsigned long long)x.list, (t1 - t0) / 1e3, (t2 - t1) / 1e3);
  return d.odd.size() ? 3 : 0;
}

// The whole archive file against the SHA-256 at its end: no byte of it has changed since it was written
static void sealed(Archive &a) {
  need(a.size >= DATA + 40, "archive cut short");
  string_view s = a.read(0, a.size);
  need(!memcmp(&s[s.size() - 40], LAST, 8), "the end of the archive is missing");
  Sha256 h = sha256(s.substr(0, s.size() - 32));
  need(!memcmp(h.data(), &s[s.size() - 32], 32), "the archive has changed since it was written: SHA-256 differs");
}

static int check(const string &ar, const string &dir) {
  vector<string> bad;
  std::mutex mu;
  auto no = [&](const string &s) {
    std::lock_guard<std::mutex> l(mu);
    bad.push_back(s);
  };
  u64 bytes = 0;
  size_t files = 0;
  double t0 = clock_ms();
  try {
    if (inside(ar, dir)) no("the archive is inside this folder and would be lost with it");
    Archive a;
    a.open(ar);
    struct stat s0, s1;
    need(!fstat(a.f.fd, &s0), "stat");
    posix_fadvise(a.f.fd, 0, 0, POSIX_FADV_DONTNEED);  // read from the disk, not from memory, where the system allows it
    sealed(a);
    Originals all(a);
    Folder d = look(dir);
    for (auto &p : d.odd) no("not a regular file, and it is not in the archive: " + shown(p));
    std::unordered_map<string, u32> at;
    for (u32 i = 0; i < all.one.size(); i++)
      if (!at.emplace(string(all.one[i].name), i).second) no("name twice in the archive: " + shown(all.one[i].name));
    vector<std::pair<const Seen *, u32>> job;
    vector<char> met(all.one.size());
    for (auto &f : d.files) {
      files++;
      bytes += f.size;
      for (auto &x : {ar})
        if (struct stat q; !stat(x.c_str(), &q) && q.st_ino == f.inode && q.st_dev == f.dev) no("the folder holds the archive itself: " + shown(f.name));
      auto i = at.find(f.name);
      if (i == at.end()) {
        no("not in the archive: " + shown(f.name));
        continue;
      }
      met[i->second] = 1;
      job.push_back({&f, i->second});
    }
    for (u32 i = 0; i < met.size(); i++)
      if (!met[i]) no("in the archive, but not in the folder: " + shown(all.one[i].name));
    if (d.files.empty()) no("no files in the folder");
    std::sort(job.begin(), job.end(), [](auto &x, auto &y) { return x.second < y.second; });
    std::atomic<size_t> done{0};
    bool talk = isatty(2);
    size_t step = 4;
    parallel((job.size() + step - 1) / step, [&](size_t k) {
      std::unique_ptr<Archive> b;
      std::unique_ptr<Originals> one;
      for (size_t j = k * step; j < std::min(job.size(), (k + 1) * step); j++) {
        const Seen &f = *job[j].first;
        try {
          if (!b || b->slots.size() > 64) one.reset(), b.reset(new Archive), b->open(ar), one.reset(new Originals(*b));
          string back;
          one->build(job[j].second, back);
          string want = load(dir + "/" + f.name, f.size);
          if (sha256(want) != one->note(job[j].second).sum || want != back) no("the file in the folder differs from the one in the archive: " + shown(f.name));
        } catch (std::exception &e) {
          no("does not come back: " + shown(f.name) + ": " + e.what());
          one.reset();
          b.reset();
        }
        size_t n = ++done;
        if (talk && n % 16 == 0) fprintf(stderr, "\rchecked: %zu of %zu", n, job.size());
      }
    });
    if (talk) fprintf(stderr, "\r%60s\r", "");
    Folder e = look(dir);
    if (!(e.files == d.files) || e.odd != d.odd) no("the folder changed during the check");
    need(!stat(ar.c_str(), &s1), "archive is gone");
    if (s1.st_ino != s0.st_ino || s1.st_dev != s0.st_dev || s1.st_size != s0.st_size || s1.st_mtim.tv_sec != s0.st_mtim.tv_sec || s1.st_mtim.tv_nsec != s0.st_mtim.tv_nsec) no("the archive changed during the check");
  } catch (std::exception &e) { no(string("the check failed: ") + e.what()); }
  if (bad.size() || !files) {
    printf("DO NOT DELETE. Reasons: %zu\n", bad.size());
    for (size_t i = 0; i < std::min<size_t>(bad.size(), 20); i++) printf("  %s\n", bad[i].c_str());
    if (bad.size() > 20) printf("  and %zu more\n", bad.size() - 20);
    return 1;
  }
  printf("Every file of the folder came back from the archive: %s files, %s B. Each one is the same byte for byte and by SHA-256. %.1f s\nsafe to delete\n", number(files).c_str(), number(bytes).c_str(), (clock_ms() - t0) / 1e3);
  return fflush(stdout) ? 1 : 0;
}

static int restore(const string &ar, const string &dir) {
  Archive a;
  a.open(ar);
  Originals all(a);
  if (mkdir(dir.c_str(), 0755)) throw Error("a new folder is needed, and it cannot be created: " + dir);
  for (auto &o : all.one) {
    string p = clean(o.name);
    if (p != o.name || p[0] == '/') {  // an archive from a stranger must not write anywhere else
      bool dots = false;
      for (size_t i = 0; i <= o.name.size();) {
        size_t e = std::min(o.name.find('/', i), o.name.size());
        string_view x = o.name.substr(i, e - i);
        dots |= x.empty() || x == "." || x == "..";
        i = e + 1;
      }
      if (dots) throw Error("the archive holds a name that leads out of the folder: " + shown(o.name));
    }
  }
  size_t step = 4;
  std::mutex mu;
  Io io;
  parallel((all.one.size() + step - 1) / step, [&](size_t k) {
    Archive b;
    b.open(ar);
    Originals one(b);
    for (size_t j = k * step; j < std::min(all.one.size(), (k + 1) * step); j++) {
      string s, name(all.one[j].name);
      one.build(j, s);
      {
        std::lock_guard<std::mutex> l(mu);
        for (size_t q = name.find('/'); q != string::npos; q = name.find('/', q + 1))
          need(!mkdir((dir + "/" + name.substr(0, q)).c_str(), 0755) || errno == EEXIST, "cannot make a directory");
      }
      Fd f;
      f.fd = open((dir + "/" + name).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
      if (f.fd < 0) throw Error("cannot write " + shown(name));
      io.write(f.fd, s, 0);
      io.flush(f.fd);
    }
  });
  printf("Files restored: %zu, the SHA-256 of each is right\n", all.one.size());
  return 0;
}

static int verify(const string &ar) {
  double t0 = clock_ms();
  Checked r = check_all(ar, true);
  Archive a;
  a.open(ar);
  string seal = "";
  try {
    sealed(a);
  } catch (std::exception &e) { seal = e.what(); }
  Originals all(a);
  std::atomic<u64> good{0}, bad{0};
  std::mutex mu;
  size_t step = 4;
  parallel((all.one.size() + step - 1) / step, [&](size_t k) {
    std::unique_ptr<Archive> b;
    std::unique_ptr<Originals> one;
    for (size_t j = k * step; j < std::min(all.one.size(), (k + 1) * step); j++) try {
        if (!b) b.reset(new Archive), b->open(ar), one.reset(new Originals(*b));
        string s;
        one->build(j, s);
        good++;
      } catch (std::exception &e) {
        one.reset();
        b.reset();
        std::lock_guard<std::mutex> l(mu);
        if (bad++ < 10) fprintf(stderr, "damaged: %s: %s\n", shown(all.one[j].name).c_str(), e.what());
      }
  });
  printf("%s: %llu B; releases %u, trees %u, files %u: right %llu, damaged %llu; originals: right %llu, damaged %llu; seal %s; %.2f s\n", ar.c_str(), (unsigned long long)r.size, r.n[COMMIT], r.n[TREE], r.n[BLOB],
         (unsigned long long)r.right, (unsigned long long)r.wrong, (unsigned long long)good, (unsigned long long)bad, seal.empty() ? "whole" : seal.c_str(), (clock_ms() - t0) / 1e3);
  return r.wrong || bad || seal.size() || r.half ? 1 : 0;
}

#ifndef DVA_LIB
int main(int c, char **v) {
  mallopt(M_MMAP_THRESHOLD, 1 << 30);
  mallopt(M_TRIM_THRESHOLD, 1 << 30);
  mallopt(M_TOP_PAD, 1 << 20);  // memory is kept, not given back and asked for again
  string m = c > 1 ? v[1] : "";
  try {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGBUS, [](int) {  // the archive is mapped: the disk failed under it, or somebody cut it
      static const char w[] = "dva: read failed\n";
      (void)!::write(2, w, sizeof w - 1);
      _exit(1);
    });
    if (m == "tar" && (c == 4 || c == 5)) {
#ifdef DVA_TIME
      lap_t0 = clock_ms();
#endif
      Archive a;
      a.open(v[2]);
      Originals o(a);
      i64 n = o.one[o.find(v[3])].commit;
      need(n >= 0, "this file has no unpacked form, only the original: use dva get");
      if (c == 5) emit(a.file(n, v[4]));
      else whole(a, n, emit);
      _exit(0);
    }
    rc_quiet();
    if (struct stat q; m != "pack" && c > 2 && !stat(v[2], &q)) {  // the library can ask for memory without end when its input is wrong: it must not take the machine down
      rlimit l;
      l.rlim_cur = l.rlim_max = u64(sysconf(_SC_PHYS_PAGES)) * sysconf(_SC_PAGESIZE) + q.st_size * (threads() + 4ull);
      setrlimit(RLIMIT_AS, &l);
    }
    if (m == "get" && c == 4) {
      Archive a;
      a.open(v[2]);
      Originals o(a);
      string s;
      o.build(o.find(v[3]), s);
      emit(s);
      _exit(0);
    }
    if (m == "pack" && c == 6 && !strcmp(v[2], "--small")) {
      setenv("DVA_TUNE", "gain=1000,wtext=1024,wjoin=24,wpiece=16,wnum=64,pdepth=4", 1);
      return pack(v[3], v[4], v[5]);
    }
    if (m == "pack" && c == 5) return pack(v[2], v[3], v[4]);
    if (m == "check" && c == 4) return check(v[2], v[3]);
    if (m == "restore" && c == 4) return restore(v[2], v[3]);
    if (m == "verify" && c == 3) return verify(v[2]);
    if (m == "list" && c == 3) {
      Archive a;
      a.open(v[2]);
      Originals o(a);
      for (u32 i = 0; i < o.one.size(); i++) {
        auto &n = o.note(i);
        printf("%s\t%llu\t%s\n", shown(o.one[i].name).c_str(), (unsigned long long)n.size, sign(n.sum).c_str());
      }
      return 0;
    }
    die_usage();
  } catch (std::exception &e) {
    fprintf(stderr, "dva: %s\n", e.what());
    return 1;
  }
}
#endif
