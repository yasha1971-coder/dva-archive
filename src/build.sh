#!/usr/bin/env bash
# build.sh SOURCE_DIR ZSTD_1.5.7_DIR OUT_DIR : makes OUT_DIR/dva. Needs g++, cargo (Rust 1.89 or later), and the network once, for the packages named in recompress/Cargo.lock
set -euo pipefail
S=$(realpath "$1"); Z=$(realpath "$2")/lib; mkdir -p "$3"; O=$(realpath "$3")
cargo build --release --locked --quiet --manifest-path "$S/recompress/Cargo.toml" --target-dir "$O/rust"
g++ -O2 -std=c++17 -static -I"$S" -I"$Z" -o "$O/dva" "$S/dva.cc" "$O/rust/release/librecompress.a" "$Z/libzstd.a" -lpthread -ldl -lm
