#!/usr/bin/env bash
# full.sh DVA ARCHIVE OLD_FOLDER ALL_FOLDER FILE WORK : an addition on a full disk (a small tmpfs, needs the right to mount): the archive must stay as it was, byte for byte. Then a repack in the same way: it needs room for a second archive
set -euo pipefail
D=$(realpath "$1") A=$(realpath "$2") O=$(realpath "$3") F=$(realpath "$4") N=$5 W=$6; mkdir -p "$W/m"; bad=0; S=$(stat -c %s "$A")
for more in 0 4 16 64 256; do
  mount -t tmpfs -o size=$((S/1024+8+more))k none "$W/m"; cp "$A" "$W/m/a.dva"
  if "$D" add "$W/m/a.dva" "$F" "$N" > "$W/out" 2>&1; then r=added; T=$F; else r=refused; T=$O; cmp "$A" "$W/m/a.dva" || bad=1; fi
  c=$("$D" check "$W/m/a.dva" "$T" | tail -1); [ "$c" = "safe to delete" ] || bad=1; echo "free $((8+more)) KiB: $r, $(tail -1 "$W/out"); check: $c"; umount "$W/m"
done
for more in 0 40 80 96 97 98 99 100 110; do
  mount -t tmpfs -o size=$(((S+S*more/100)/1024+12))k none "$W/m"; cp "$A" "$W/m/a.dva"
  if "$D" repack "$W/m/a.dva" > "$W/out" 2>&1; then r=repacked; else r=refused; cmp "$A" "$W/m/a.dva" || bad=1; fi
  [ ! -e "$W/m/a.dva.repack" ] || bad=1; c=$("$D" check "$W/m/a.dva" "$O" | tail -1); [ "$c" = "safe to delete" ] || bad=1; echo "free $more% of the archive: $r, $(tail -1 "$W/out" | cut -c1-120); check: $c"; umount "$W/m"
done
echo "ERRORS: $bad"; exit $bad
