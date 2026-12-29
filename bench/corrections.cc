// corrections FOLDER : a rival. What preflate-rs, used plainly (every deflate stream as one piece), needs beside git gc to give the files of FOLDER back: bytes of corrections, not compressed. The last number is the sum.
// A file whose own stream is not managed counts whole; so does a stream inside a file (.gem, .whl). Nothing is counted for tar and zip headers, times and owners, although they would be needed too: that is in the rival's favour.
#define DVA_LIB
#include "dva.cc"
int main(int c, char **v) {
  if (c < 2) return 2;
  rc_quiet();
  string dir = v[1];
  Folder d = look(dir);
  std::atomic<u64> corr{0}, whole{0}, inner{0}, bytes{0};
  std::atomic<u32> files{0}, parts{0};
  parallel(d.files.size(), [&](size_t i) {
    string s = load(dir + "/" + d.files[i].name, d.files[i].size);
    bytes += s.size();
    Taken t;
    take_apart(s, d.files[i].name, t);
    Layer &l = t.top;
    auto one = [&](const Pieces &p, bool good, u64 size) {
      if (good && p.size() == 1) corr += p[0].second.size();
      else inner += size, parts++;
    };
    if (l.gz) {
      if (l.whole && l.pieces.size() == 1) corr += l.pieces[0].second.size();
      else whole += s.size(), files++;
    } else if (l.zip.size()) {
      for (auto &m : l.zip)
        if (m.deflated) one(m.pieces, m.whole, m.packed);
    } else if (l.sub.size()) {
      for (size_t k = 0; k < l.sub.size(); k++)
        if (l.sub[k]) one(l.sub[k]->pieces, l.sub[k]->whole, l.ents[k].size);
    } else whole += s.size(), files++;
  });
  printf("%s\t%zu\t%llu\t%llu\t%u\t%llu\t%u\t%llu\t%llu\n", v[1], d.files.size(), (unsigned long long)bytes, (unsigned long long)corr, u32(files), (unsigned long long)whole, u32(parts), (unsigned long long)inner, (unsigned long long)(corr + whole + inner));
}
