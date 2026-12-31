// stop.cc: an addition that is cut off.   stop ARCHIVE FOLDER FILE MODE POINT SEED
// MODE kill: the program ends in the middle of write number POINT, a random part of it is in the file.
// MODE power: the machine stops at operation POINT (a write or a flush): of everything written since the last finished flush, every block of 512 bytes is on the disk or is not, and the length of the file is one of those it had.
// stop ARCHIVE repack - MODE POINT SEED : the same for a repack. Giving the new archive its name is an operation too: cut off there, it has happened or it has not.
// Ends with 9 when it was cut off, 0 when the addition was over before.
#define DVA_LIB
#include "../src/dva.cc"
#include <random>
struct Cut : Io {
  bool power;
  long left;
  std::mt19937_64 r;
  struct Was {
    u64 off;
    string s;
  };
  vector<Was> was;  // what stood there before every block written since the last flush; behind the old end: nothing
  vector<u64> sizes;
  static u64 length(int fd) {
    struct stat st;
    need(!fstat(fd, &st), "stat");
    return st.st_size;
  }
  void die(int fd) {
    if (power) {
      u64 now = length(fd);
      for (size_t i = was.size(); i--;)
        if (r() & 1) {
          string s = was[i].s;
          s.resize(512, '\0');
          if (was[i].off < now) Io::write(fd, string_view(s).substr(0, std::min<u64>(512, now - was[i].off)), was[i].off);
        }
      sizes.push_back(now);
      need(!ftruncate(fd, sizes[r() % sizes.size()]), "truncate");
    }
    _exit(9);
  }
  void write(int fd, string_view s, u64 off) override {
    bool last = !left--;
    if (last && !power) {
      Io::write(fd, s.substr(0, r() % (s.size() + 1)), off);
      die(fd);
    }
    if (power) {
      sizes.push_back(length(fd));
      for (u64 b = off / 512 * 512; b < off + s.size(); b += 512) {
        string old(512, '\0');
        ssize_t k = pread(fd, &old[0], 512, b);
        old.resize(std::max<ssize_t>(k, 0));
        was.push_back({b, old});
      }
    }
    Io::write(fd, s, off);
    if (last) die(fd);
  }
  void flush(int fd) override {
    if (!left--) die(fd);
    Io::flush(fd);
    was.clear();
    sizes.clear();
  }
  void cut(int fd, u64 size) override {
    if (!left--) die(fd);
    Io::cut(fd, size);
  }
  void name(const string &from, const string &to) override {
    bool last = !left--;
    if (!last || r() & 1) Io::name(from, to);
    if (last) _exit(9);
  }
};
int main(int, char **v) {
  Cut io;
  io.power = !strcmp(v[4], "power");
  io.left = atol(v[5]);
  io.r.seed(atoll(v[6]));
  rc_quiet();
  try {
    if (!strcmp(v[2], "repack")) _exit(repack(v[1], false, true, io));
    _exit(add(v[1], v[2], {v[3]}, io));
  } catch (std::exception &e) {
    fprintf(stderr, "%s\n", e.what());
    _exit(1);
  }
}
