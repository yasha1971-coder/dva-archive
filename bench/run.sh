#!/usr/bin/env bash
# run.sh BIN_DIR ZSTD_1.5.7_DIR WORK_DIR PACKAGE... : sizes of dva and of its rivals for packages of releases.tsv; one line for each in WORK_DIR/sizes.tsv.
# Needs what build.sh needs, python3, the program zstd ("make -C zstd-1.5.7 -j4 zstd-release"), network. GIT=path: another git; "git repack --path-walk" needs git 2.51 or later, with an older one that column is "-".
# git may give slightly different sizes from run to run, because it searches in several threads.
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); B=$(realpath "$1"); Z=$(realpath "$2"); mkdir -p "$3"; cd "$3"; shift 3; G=${GIT:-git}
python3 -I "$H/fetch.py" dl --list "$H/releases.tsv" "$@"
g++ -O2 -std=c++17 -static -w -I"$H/../src" -I"$Z/lib" -o corrections "$H/corrections.cc" "$B/rust/release/librecompress.a" "$Z/lib/libzstd.a" -lpthread -ldl -lm
size() { cat "$1"/objects/pack/*.pack "$1"/objects/pack/*.idx | wc -c; }
[ -s sizes.tsv ] || printf 'package\tfiles\toriginals\tgit gc\tpath-walk\tone zstd frame\tcorrections\tdva\tdva --small\n' > sizes.tsv
for p in "$@"; do
  rm -rf $p.git $p.gc.git $p.walk.git $p.dva $p.txt $p.small.dva $p.small.txt
  python3 -I "$H/import.py" dl $p .
  cp -r $p.git $p.gc.git; "$G" -C $p.gc.git gc --aggressive --prune=now --quiet
  # what "gc --aggressive" runs, plus the flag. The setting pack.usePathWalk had no effect on gc with git 2.55.0, so the trace is asked whether the walk ran
  walk=-; cp -r $p.git $p.walk.git; rm -f trace
  if GIT_TRACE2_PERF=$PWD/trace "$G" -C $p.walk.git repack -a -d -f --depth=50 --window=250 --path-walk -q 2> walk.err && grep -q 'label:path-walk' trace; then walk=$(size $p.walk.git); fi
  "$Z/programs/zstd" -q -19 --long=27 -T1 -f $p.tar -o $p.tar.zst
  c=$(./corrections dl/$p)
  "$B/dva" pack dl/$p $p.dva $p.txt; "$B/dva" check $p.dva dl/$p
  "$B/dva" pack --small dl/$p $p.small.dva $p.small.txt; "$B/dva" check $p.small.dva dl/$p
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' $p "$(cut -f2 <<< "$c")" "$(cut -f3 <<< "$c")" "$(size $p.gc.git)" "$walk" "$(stat -c %s $p.tar.zst)" "$(cut -f9 <<< "$c")" "$(stat -c %s $p.dva)" "$(stat -c %s $p.small.dva)" >> sizes.tsv
done
cat sizes.tsv
