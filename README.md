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
bin/dva add releases.dva new-releases
bin/dva repack releases.dva
```

Run `get` in another folder than the originals: the shell empties the file behind `>` before dva starts.

`check` rebuilds every file, compares it with the folder and prints `safe to delete` only if all of them match. dva itself never deletes anything. After you delete the folder the archive is the only copy: keep a second one.

`add` puts more files into an archive that is there already, one after another, without packing the rest again. When it is stopped at any moment, the releases that were in the archive before stay whole. Run `check` with a folder of all the files afterwards.

`repack` packs an archive anew out of itself, without the folder. It takes the new archive only if it is smaller; if not, the old one stays, and dva says so. `repack --for-reading` takes the new one in any case. It needs room for a second archive beside the first, and replaces the first only after every file came back from both the same. Stopped at any moment, it leaves the archive as it was.

`dva tar ARCHIVE FILE | tar x -C DIR` unpacks a release without rebuilding the package first. `dva pack --small` makes a smaller archive that is slower to read. `--keep-inner`, with `pack` or with any `add`, leaves a `.tar.gz` inside a package as it is, and the archive remembers that: see nokogiri below. Run `dva` without arguments for all commands.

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

| set | files | originals | git gc + pristine-tar | git gc + preflate-rs | dva | dva --small (version 8) |
|---|---|---|---|---|---|---|
| aceapex | 24 | 30.59 | 7.79 | 7.53 | 4.78 | 5.16 |
| orjson | 158 | 31.95 | - | 12.18 | 7.25 | 7.76 |
| puma | 201 | 29.97 | - | 1.07 | 0.63 | 0.64 |
| axios | 151 | 51.02 | - | 6.82 | 4.27 | 4.47 |
| moment | 77 | 33.62 | 38.03 | 5.44 | 3.48 | 3.70 |
| sass | 327 | 82.40 | - | 1.73 | 1.00 | 0.99 |
| lodash | 117 | 91.38 | 99.08 | 8.41 | 6.60 | 6.73 |
| rails | 523 | 184.14 | - | 7.37 | 6.22 | 6.36 |
| bundler | 444 | 131.08 | - | 3.54 | 1.86 | 1.88 |
| nokogiri | 197 | 997.91 | - | 147.52 | 74.61 | 74.78 |
| bootstrap | 71 | 87.47 | - | 20.89 | 12.36 | 12.51 |
| core-js | 291 | 81.29 | 106.43 | 13.22 | 5.04 | 5.92 |
| rubocop | 339 | 161.59 | - | 5.99 | 3.46 | 3.44 |
| vue | 610 | 320.75 | - | 40.70 | 13.09 | 15.12 |
| aiohttp | 206 | 224.65 | - | 42.01 | 25.29 | 25.31 |
| eslint | 436 | 196.41 | - | 7.34 | 4.30 | 4.29 |
| prettier | 203 | 408.84 | - | 75.83 | 43.22 | 45.57 |
| pydantic-core | 160 | 284.99 | - | 185.55 | 119.68 | 120.51 |

**Only the unpacked files come back,** not the packages. The dva columns here leave out the data that rebuild the packages.

| set | git gc | git --path-walk | one zstd frame | dva | dva --small (version 8) |
|---|---|---|---|---|---|
| aceapex | 7.50 | 7.50 | 4.34 | 4.75 | 5.13 |
| orjson | 11.84 | 11.84 | 5.38 | 6.97 | 7.49 |
| puma | 1.04 | 1.03 | 0.72 | 0.57 | 0.57 |
| axios | 6.20 | 6.07 | 2.58 | 3.63 | 3.83 |
| moment | 4.47 | 4.45 | 1.79 | 2.51 | 2.73 |
| sass | 1.65 | 1.65 | 1.77 | 0.89 | 0.88 |
| lodash | 8.37 | 8.37 | 6.95 | 6.54 | 6.67 |
| rails | 7.28 | 7.20 | 6.19 | 6.03 | 6.17 |
| bundler | 3.43 | 3.45 | 2.72 | 1.67 | 1.69 |
| nokogiri | 147.41 | 147.41 | 144.57 | 74.32 | 74.49 |
| bootstrap | 18.17 | 19.18 | 8.01 | 11.74 | 11.89 |
| core-js | 11.14 | 11.58 | 7.29 | 4.70 | 5.59 |
| rubocop | 5.88* | - | 5.01 | 3.17 | 3.15 |
| vue | 22.34* | - | 8.00 | 11.61 | 13.63 |
| aiohttp | 40.46* | - | 23.62 | 24.73 | 24.75 |
| eslint | 6.85* | - | 5.17 | 3.79 | 3.78 |
| prettier | 74.70* | - | 30.28 | 42.04 | 44.39 |
| pydantic-core | 149.10* | - | 75.55 | 83.41 | 84.23 |

\* git 2.43.0. All six are blind sets, see below.

What the rivals are:
- **git gc**: one commit per release, `git gc --aggressive --prune=now`, git 2.55.0, `.pack` + `.idx`.
- **git --path-walk**: the same repository, `git repack -a -d -f --depth=50 --window=250 --path-walk`, git 2.55.0. It is the command that `gc --aggressive` runs, plus the flag. Against git gc: from 2.2% smaller (axios) to 5.5% larger (bootstrap), 0.5% larger in total.
- **pristine-tar**: 1.50+nmu2build1, sum of its deltas. Measured by this project in a separate run with its own git gc, not by `bench/run.sh`, and on four sets only; "-" means not measured. On npm packages its delta is nearly the whole file.
- **preflate-rs**: 0.7.6, the library that dva uses too, given each deflate stream whole. Counted: its corrections, and in full whatever it could not take. Tar and zip headers are not counted, in the rival's favour.
- **one zstd frame**: all unpacked releases as one tar, `zstd -19 --long=27`, zstd 1.5.7.

git searches in several threads, so its sizes can differ by up to 1% between runs.

**Where dva loses:**
- **One zstd frame is smaller than the whole `--small` archive of version 8 on 10 sets of 18** (aceapex, orjson, axios, moment, rails, bootstrap, vue, aiohttp, prettier, pydantic-core). But it holds no original packages, and to get one release the frame has to be decompressed from its start: 116-445 ms for all of it on the seven sets where this was timed.
- **nokogiri opens slowly.** 77 of its 197 gems hold `.tar.gz` files that dva takes apart: the set is half as large for it, but the inner archives have to be compressed again when such a release comes out. `--keep-inner` leaves them as they are:

  | nokogiri | default | `--keep-inner` |
  |---|---|---|
  | archive | 74.61 MB | 146.71 MB (version 8) |
  | one of the 77, unpacked (an earlier version): median, worst | 2.43 s, 3.19 s | 9 ms, 26 ms |
  | one of the 77, original package (an earlier version) | 2.80 s, 3.98 s | 0.41 s, 0.58 s |
  | adding (an earlier version): median, p99 | 0.43 s, 5.25 s | 0.44 s, 0.66 s |

  The other 120 gems take the same time in both.
- **An archive that grew by additions** can be larger than one packed at once, here by up to 8.7% (devise): see Adding.

**Versions:** DVA6 is commit [de9f074](https://github.com/yasha1971-coder/dva-archive/tree/de9f074), this one is version 9. Versions 7 and 8, named here for comparison, were not published.

**Tuned or blind:** the code was tuned on sass, lodash and aceapex first. This version was tuned on the 21 sets of the version before, above all on chart.js, prettier, puma, sidekiq, lodash, orjson, aceapex and vue, so none of the numbers in these two tables is blind for it. devise, d3 and greenlet were named before they were downloaded and run once after the freeze; nothing was changed after that run. They, and sidekiq, chart.js and regex, are in the tables below; git and zstd were not run on them. Files: `bench/releases.tsv`, `-2` (eslint, prettier, pydantic-core), `-3` (sidekiq, chart.js, regex), `-4` (devise, d3, greenlet).

## Adding

Releases were added one by one, in the order of publication, to an archive of the releases before them, packed by this version. One addition is one process, from its start to its end: reading the package, taking it apart, writing, four flushes to the disk, and getting the new file back from the archive to compare it. Xeon 2.1 GHz, 4 virtual cores, archive in the page cache. "Against packing anew" is the size after all additions against `dva pack` of the same files.

| set | timed | median, s | p99 (of 10: the slowest), s | added in all | against packing anew |
|---|---|---|---|---|---|
| bootstrap | 10 | 1.57 | 1.65 | 20 | -3.9% |
| aceapex | 10 | 1.09 | 2.06 | 20 | -1.2% |
| moment | 10 | 0.39 | 0.68 | 20 | -0.2% |
| sass | 10 | 0.19 | 0.24 | 100 | +1.3% |
| lodash | 10 | 0.10 | 1.00 | 100 | -0.2% |
| puma | 10 | 0.12 | 0.14 | 100 | +1.5% |
| axios | 10 | 0.12 | 0.42 | 100 | +6.9% |
| orjson | 10 | 0.39 | 0.48 | 100 | -10.1% |
| rails | 10 | 0.04 | 0.06 | 100 | +0.0% |
| bundler | 10 | 0.27 | 0.39 | 100 | +0.2% |
| core-js | 10 | 0.12 | 0.16 | 100 | +0.7% |
| rubocop | 10 | 0.52 | 0.77 | 100 | +2.6% |
| aiohttp | 10 | 0.67 | 1.45 | 100 | +1.1% |
| vue | 10 | 0.31 | 0.46 | 100 | +3.0% |
| nokogiri | 10 | 0.50 | 5.72 | 100 | +0.0% |
| eslint | 10 | 0.39 | 0.46 | 100 | -0.5% |
| prettier | 10 | 1.79 | 2.40 | 100 | -5.1% |
| pydantic-core | 10 | 1.41 | 4.46 | 100 | +0.5% |
| sidekiq | 10 | 0.20 | 0.27 | 100 | -5.0% |
| chart.js | 10 | 0.36 | 0.74 | 92 | +0.9% |
| regex | 10 | 0.63 | 0.81 | 94 | -2.0% |
| devise | 100 | 0.16 | 0.60 | 100 | +8.7% |
| d3 | 100 | 0.21 | 0.48 | 100 | -1.7% |
| greenlet | 33 | 0.59 | 1.07 | 33 | +1.3% |

- **Slowest:** the median is above one second for four sets: bootstrap, aceapex, prettier and pydantic-core. In turns with version 8 on the same archive one addition takes 0.85-1.05 of its time.
- **An archive that grew by additions is between 10% smaller (orjson) and 8.7% larger (devise) than one packed at once.** `repack` takes the difference back where there is one.

## Packing anew

`dva pack` now makes archives that are smaller than those the version before (version 8) reached with additions; only aceapex, orjson and regex are up to 1.3% larger. "After additions" is that archive; "unpacked" and "original" are the median times of a late release from a fresh archive, in ms, the two versions in turns.

| set | v8 packed at once, B | v8 after additions, B | now, B | now against after additions | unpacked v8 | now | original v8 | now |
|---|---|---|---|---|---|---|---|---|
| bootstrap | 15,748,958 | 14,285,715 | 12,359,456 | -13.5% | 27.1 | 39.3 | 664 | 700 |
| aceapex | 6,221,166 | 4,723,957 | 4,783,058 | +1.3% | 13.5 | 14.6 | 200 | 187 |
| moment | 4,502,946 | 4,054,389 | 3,480,776 | -14.1% | 9.0 | 10.8 | 179 | 181 |
| sass | 1,141,062 | 1,111,201 | 998,477 | -10.1% | 4.2 | 4.7 | 126 | 129 |
| lodash | 7,164,097 | 6,669,485 | 6,601,702 | -1.0% | 5.1 | 6.2 | 43 | 43 |
| puma | 767,623 | 677,398 | 630,915 | -6.9% | 3.4 | 4.3 | 62 | 62 |
| axios | 6,113,471 | 4,844,750 | 4,272,850 | -11.8% | 9.3 | 12.1 | 161 | 162 |
| orjson | 8,801,133 | 7,181,716 | 7,247,177 | +0.9% | 3.2 | 4.0 | 26 | 27 |
| rails | 6,711,035 | 6,734,469 | 6,222,497 | -7.6% | 1.5 | 1.6 | 3 | 3 |
| bundler | 2,308,318 | 2,196,849 | 1,860,851 | -15.3% | 7.4 | 8.6 | 185 | 186 |
| core-js | 7,713,176 | 7,584,971 | 5,036,367 | -33.6% | 9.4 | 10.4 | 120 | 120 |
| rubocop | 3,975,560 | 3,975,864 | 3,455,962 | -13.1% | 8.0 | 9.8 | 394 | 395 |
| aiohttp | 26,558,208 | 26,525,413 | 25,289,418 | -4.7% | 18.4 | 16.1 | 221 | 220 |
| vue | 21,249,338 | 18,951,785 | 13,090,208 | -30.9% | 24.7 | 25.0 | 102 | 108 |
| nokogiri | 75,797,160 | 75,676,446 | 74,610,699 | -1.4% | 1111.2 | 1098.3 | 1331 | 1321 |
| eslint | 5,021,953 | 4,844,581 | 4,300,171 | -11.2% | 6.9 | 8.4 | 208 | 194 |
| prettier | 54,126,767 | 44,422,032 | 43,216,721 | -2.7% | 21.5 | 26.6 | 447 | 395 |
| pydantic-core | 128,665,538 | 122,188,633 | 119,681,074 | -2.1% | 22.9 | 22.4 | 304 | 310 |
| sidekiq | 1,900,995 | 1,764,235 | 1,695,752 | -3.9% | 3.9 | 5.2 | 72 | 74 |
| chart.js | 12,384,250 | 9,357,208 | 8,992,481 | -3.9% | 6.4 | 8.6 | 59 | 60 |
| regex | 22,965,471 | 20,914,916 | 20,962,197 | +0.2% | 11.1 | 11.5 | 127 | 121 |
| devise | 1,145,941 | 1,140,020 | 996,313 | -12.6% | 4.6 | 4.7 | 34 | 37 |
| d3 | 7,856,021 | 6,842,193 | 5,863,778 | -14.3% | 6.8 | 10.1 | 53 | 57 |
| greenlet | 7,404,194 | 7,276,285 | 7,056,222 | -3.0% | 9.7 | 9.6 | 101 | 105 |

What it does: text lies in frames of up to 1 MiB, not 192 KiB; groups of text are put together more freely, and text of the same release goes together; files that are much alike (`a.js` and `esm/a.mjs`) are woven together, up to 16; long lines are compared in pieces of 8 bytes and more, not 24; a binary file may be up to 12 steps from one that is stored whole, not 2, and a large one goes in parts that are unpacked side by side.

`dva repack ARCHIVE` packs an archive anew out of itself and takes the new one only if it is smaller. `dva repack --for-reading ARCHIVE` takes it in any case; that is the very file that `dva pack` gives for a folder with the same releases. Of 12 archives with additions tried here, 6 became smaller and 6 stayed as they were, because packing anew would have made them larger.

- **Memory:** up to 2.6 GB here (pydantic-core), for `pack`; `repack` was not measured.
- It keeps `--small` and `--keep-inner` as the archive was packed. An archive of the version DVA6 does not tell about `--small`: say `dva repack --small`.

## Speed

Measured with an earlier version (DVA6, commit [de9f074](https://github.com/yasha1971-coder/dva-archive/tree/de9f074)): median over the 1,970 files of sass, lodash, rails, bundler, nokogiri, bootstrap and core-js; Xeon 2.30 GHz, 4 virtual cores, each read a new process, files in the page cache.

- **Unpacked release:** 4.9 ms, `--small` 5.9 ms, one thread.
- **Original package:** 34 ms, p99 483 ms, worst 724 ms. Nearly all of it is repeating the original compression.
- **Packing:** these files in one folder, 1,656 MB, took 207 s and 2.5 GB of memory; `check` took 49 s.

The one after it against it on 11 sets, the two in turns: medians of an unpacked release 0.94-1.04, of an original package 0.91-1.06. nokogiri is the exception, see above; lodash has one release of that kind.

**Second machine,** also with that version. The five sets sass, lodash, rails, bundler and nokogiri (1,608 files, 1,487 MB) were repeated on an EPYC 4344P with git 2.51.0: the same archive sizes to the byte, every file back in both modes, 162.79 MB `--small` against 167.98 MB for the smaller of git gc and `--path-walk` per set. Original package: median 22 ms, p99 229 ms, worst 291 ms. All sets were run on one CPU.

## Limits

- **An archive grows by one file at a time.** `add` is slower than copying the file: see Speed. Nothing can be taken out: `restore`, delete, `pack` again.
- **`repack` holds the unpacked content in memory,** as packing does, and needs room for a second archive on the disk. If it is killed, a file ARCHIVE.repack stays: the next `repack` writes over it, and it can be deleted. An addition that comes while it runs waits for it.
- **An older dva must not add to an archive while it is packed anew.** A dva before version 8 does not notice that the file was replaced while it waited. This version takes the mark off the old file, so the older one stops with "not a dva archive"; say `add` again then. That does not help in three cases: the old file has a second name (a hard link; dva warns), `repack` is killed in the moment between the two steps, or the older dva adds a package with a `.tar.gz` inside, which takes several steps. Afterwards `check` with the folder finds what is missing.
- **`add` reads the end of the archive and what the new release resembles, not all of it.** Old damage elsewhere is not found by it. `check` and `verify` find it.
- **An archive of the version before (DVA6)** is read as it is; the first `add` turns it into the new format in place.
- **Original files can be read only with preflate-rs 0.7.6 exactly.** Its corrections mean nothing to another version. Unpacked releases do not depend on it. Keep the source and the crates (`cargo vendor`) beside your archives.
- **What cannot be repeated is stored as is.** `.deb`, `.xz` and `.bz2` are not taken apart, inside a package neither. A `.tar.gz` inside a package is.
- **Not kept:** times, modes and owners of the files in the folder, empty directories, links. What is inside the packages comes back with their bytes.
- **Files of 1 GiB and more** are refused.
- **Memory for packing** is about 4-6 times the distinct unpacked content.

## Checks

- [FORMAT.md](FORMAT.md) describes the archive. [reader/reader.py](reader/reader.py) was written from that text alone, without the C++ code; it uses the same library for deflate: `python3 reader/reader.py releases.dva --lib bin/rust/release/librecompress.so`.
- `tests/odd.py` makes 74 strange and broken files, and `tests/damage.py` damages archives and folders and looks for a false `safe to delete`.
- `tests/more.py` adds those files one by one; `tests/stop.py` with `tests/stop.cc` cuts additions off (kill -9, the end in the middle of every write, a power cut that loses what was not flushed), and `tests/full.sh` runs into a full disk. `tests/inner.py` mixes releases with and without `--keep-inner` in one archive.
- `tests/repack.py` cuts a repack off in the same three ways, gives it damaged archives, and runs it beside additions; `tests/race.py` does the last with packages that hold packed files, `tests/oldadd.py` with additions by an older dva. `tests/full.sh` lets it run into a full disk.
- `bench/run.sh` repeats the sizes, except pristine-tar. Exact bytes are in `bench/results.tsv`; every input with its address and SHA-256 is in `bench/releases.tsv` and `bench/releases-2.tsv` to `-4.tsv`.

## How it was made

The code and this text were written with AI assistants. Direction and decisions: Yakiv Shavidze.

## License

MIT, see [LICENSE](LICENSE). The program you build contains other people's code, one part of it under the LGPL: see [THIRD_PARTY.md](THIRD_PARTY.md) before you pass a built program on.
