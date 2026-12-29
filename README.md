# dva

dva packs a folder of package releases (`.tgz`, `.gem`, `.whl`, `.zip`, `.tar`) into one archive and gives every original file back **byte for byte**, so checksums and signatures still match.

Releases of one package are mostly the same files, but each release is compressed on its own, so ordinary tools see almost no repetition. dva takes the packages apart, stores the repeated content once, and keeps the small corrections needed to rebuild each file exactly.

**Who it is for:** anyone who keeps every release of a package: mirrors, private registries, build and audit archives. It is not meant for a single release.

## Example

```
bin/dva pack releases releases.dva report.txt
bin/dva check releases.dva releases
bin/dva get releases.dva lodash-4.17.21.tgz > lodash-4.17.21.tgz
bin/dva restore releases.dva restored
```

Run `get` in another folder than the originals: the shell empties the file behind `>` before dva starts.

`check` rebuilds every file, compares it with the folder and prints `safe to delete` only if all of them match. dva itself never deletes anything. After you delete the folder the archive is the only copy: keep a second one.

`dva tar ARCHIVE FILE | tar x -C DIR` unpacks a release without rebuilding the package first. `dva pack --small` makes a smaller archive that is slower to read. Run `dva` without arguments for all commands.

## Build

Linux x86-64, bash, g++ 13 or later with the static C and C++ libraries, make, curl, tar, Rust 1.89 or later, and the network once. In the folder of this file:

```
curl -sSfLO https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
echo "eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3  zstd-1.5.7.tar.gz" | sha256sum -c
tar xzf zstd-1.5.7.tar.gz
make -C zstd-1.5.7 -j4 lib-release
bash src/build.sh src zstd-1.5.7 bin
```

## Size, MB (10^6 bytes)

**Original files come back byte for byte.** Everything needed for that is counted.

| set | files | originals | git gc + pristine-tar | git gc + preflate-rs | dva | dva --small |
|---|---|---|---|---|---|---|
| aceapex | 24 | 30.59 | 7.79 | 7.53 | 6.22 | 5.16 |
| orjson | 158 | 31.95 | - | 12.18 | 8.80 | 7.76 |
| puma | 201 | 29.97 | - | 1.07 | 0.77 | 0.64 |
| axios | 151 | 51.02 | - | 6.82 | 6.11 | 4.47 |
| moment | 77 | 33.62 | 38.03 | 5.44 | 4.50 | 3.70 |
| sass | 327 | 82.40 | - | 1.73 | 1.14 | 0.99 |
| lodash | 117 | 91.38 | 99.08 | 8.41 | 7.47 | 7.05 |
| rails | 523 | 184.14 | - | 7.37 | 6.71 | 6.36 |
| bundler | 444 | 131.08 | - | 3.54 | 2.31 | 1.88 |
| nokogiri | 197 | 997.91 | - | 147.52 | 146.71 | 146.52 |
| bootstrap | 71 | 87.47 | - | 20.89 | 15.75 | 12.51 |
| core-js | 291 | 81.29 | 106.43 | 13.22 | 7.71 | 5.92 |

**Only the unpacked files come back,** not the packages. The dva columns here leave out the data that rebuild the packages.

| set | git gc | git --path-walk | one zstd frame | dva | dva --small |
|---|---|---|---|---|---|
| aceapex | 7.50 | 7.50 | 4.34 | 6.19 | 5.13 |
| orjson | 11.84 | 11.84 | 5.38 | 8.52 | 7.49 |
| puma | 1.04 | 1.03 | 0.72 | 0.70 | 0.57 |
| axios | 6.20 | 6.07 | 2.58 | 5.47 | 3.83 |
| moment | 4.47 | 4.45 | 1.79 | 3.53 | 2.73 |
| sass | 1.65 | 1.65 | 1.77 | 1.03 | 0.88 |
| lodash | 8.37 | 8.37 | 6.95 | 7.41 | 6.98 |
| rails | 7.28 | 7.20 | 6.19 | 6.52 | 6.17 |
| bundler | 3.43 | 3.45 | 2.72 | 2.12 | 1.69 |
| nokogiri | 147.41 | 147.41 | 144.57 | 146.55 | 146.35 |
| bootstrap | 18.17 | 19.18 | 8.01 | 15.13 | 11.89 |
| core-js | 11.14 | 11.58 | 7.29 | 7.38 | 5.59 |

What the rivals are:
- **git gc**: one commit per release, `git gc --aggressive --prune=now`, git 2.55.0, `.pack` + `.idx`.
- **git --path-walk**: the same repository, `git repack -a -d -f --depth=50 --window=250 --path-walk`, git 2.55.0. It is the command that `gc --aggressive` runs, plus the flag. Against git gc: from 2.2% smaller (axios) to 5.5% larger (bootstrap), 0.5% larger in total.
- **pristine-tar**: 1.50+nmu2build1, sum of its deltas. Measured by this project in a separate run with its own git gc, not by `bench/run.sh`, and on four sets only; "-" means not measured. On npm packages its delta is nearly the whole file.
- **preflate-rs**: 0.7.6, the library that dva uses too, given each deflate stream whole. Counted: its corrections, and in full whatever it could not take. Tar and zip headers are not counted, in the rival's favour.
- **one zstd frame**: all unpacked releases as one tar, `zstd -19 --long=27`, zstd 1.5.7.

git searches in several threads, so its sizes can differ by up to 1% between runs.

**Where dva loses:**
- **One zstd frame is smaller than the whole `--small` archive on 8 sets of 12,** on moment by half. But it holds no original packages, and to get one release the frame has to be decompressed from its start: 116-445 ms for all of it on the seven sets where this was timed.
- **nokogiri:** only 0.5% smaller than git gc with corrections. Nearly all of it is `.tar.gz` files inside the gem, which dva does not take apart.
- **moment and axios:** the default archive is larger than plain git with `--path-walk`, which cannot give the packages back; `--small` is smaller.

**Tuned or blind:** the code was tuned on sass, lodash and aceapex. orjson was named before it was downloaded and run after the code was frozen. axios and puma were run that way for the version before. The other six had been seen during development.

## Speed

Median over the 1,970 files of sass, lodash, rails, bundler, nokogiri, bootstrap and core-js; Xeon 2.30 GHz, 4 virtual cores, each read a new process, files in the page cache.

- **Unpacked release:** 4.9 ms, `--small` 5.9 ms, one thread.
- **Original package:** 34 ms, p99 483 ms, worst 724 ms. Nearly all of it is repeating the original compression.
- **Packing:** these files in one folder, 1,656 MB, took 207 s and 2.5 GB of memory; `check` took 49 s.

**Second machine.** The five sets sass, lodash, rails, bundler and nokogiri (1,608 files, 1,487 MB) were repeated on an EPYC 4344P with git 2.51.0: the same archive sizes to the byte, every file back in both modes, 162.79 MB `--small` against 167.98 MB for the smaller of git gc and `--path-walk` per set. Original package: median 22 ms, p99 229 ms, worst 291 ms. All sets were run on one CPU.

## Limits

- **No adding to an archive.** To add files: `restore`, put the new ones in, `pack` again.
- **Original files can be read only with preflate-rs 0.7.6 exactly.** Its corrections mean nothing to another version. Unpacked releases do not depend on it. Keep the source and the crates (`cargo vendor`) beside your archives.
- **What cannot be repeated is stored as is.** `.deb`, `.xz` and `.bz2` are not taken apart.
- **Not kept:** times, modes and owners of the files in the folder, empty directories, links. What is inside the packages comes back with their bytes.
- **Files of 1 GiB and more** are refused.
- **Memory for packing** is about 4-6 times the distinct unpacked content.

## Checks

- [FORMAT.md](FORMAT.md) describes the archive. [reader/reader.py](reader/reader.py) was written from that text alone, without the C++ code; it uses the same library for deflate: `python3 reader/reader.py releases.dva --lib bin/rust/release/librecompress.so`.
- `tests/odd.py` makes 74 strange and broken files, and `tests/damage.py` damages archives and folders and looks for a false `safe to delete`.
- `bench/run.sh` repeats the sizes, except pristine-tar. Exact bytes are in `bench/results.tsv`; every input with its address and SHA-256 is in `bench/releases.tsv`.

## How it was made

The code and this text were written with AI assistants. Direction and decisions: Yakiv Shavidze.

## License

MIT, see [LICENSE](LICENSE). The program you build contains other people's code, one part of it under the LGPL: see [THIRD_PARTY.md](THIRD_PARTY.md) before you pass a built program on.
