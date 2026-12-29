# Third-party code

This folder holds no third-party code: only names, versions and SHA-256 values in `src/recompress/Cargo.lock`. `src/build.sh` downloads the Rust packages from crates.io, and you download zstd yourself. The program that you build does contain them, linked statically, so the licenses below matter when you pass **a built program** on. This page is a list of facts and one reading of them, not legal advice.

## The one that needs attention: cabac 0.15.0, LGPL-3.0-or-later

cabac is linked into `dva` through preflate-rs. Whoever passes a built `dva` on has to follow the LGPL for it. Among other things, the person who receives it must be able to build `dva` again with a changed cabac. This source with `src/build.sh` makes that possible, so pass it on, or point to it, together with the program and the license texts. The code of dva itself stays under MIT.

By its NOTICE.txt, cabac contains parts of libde265 (LGPL-3.0) and of libwebp (BSD-3-Clause).

## Linked into the program

| package | version | license | license files in the package | SHA-256 of the package |
|---|---|---|---|---|
| bitcode | 0.6.9 | MIT OR Apache-2.0 | LICENSE-MIT | `0a6ed1b54d8dc333e7be604d00fa9262f4635485ffea923647b6521a5fff045d` |
| bytemuck | 1.25.2 | Zlib OR Apache-2.0 OR MIT | LICENSE-APACHE, LICENSE-MIT, LICENSE-ZLIB | `95832e849adfb21180ccb6826a99da14e5d266ae5c2e668e1602cf234f153797` |
| byteorder | 1.5.1 | Unlicense OR MIT | COPYING, LICENSE-MIT, UNLICENSE | `34fb07aac3b9f547c7af8dc897dfe73c10847b6c71130c364bdd7891d979c816` |
| cabac | 0.15.0 | LGPL-3.0-or-later | LICENSE, NOTICE.txt | `606873b80c9b424f9b6ed0cd03da139edc26d325eb9b31969ebf27c2bdd98f68` |
| default-boxed | 0.2.0 | MIT | LICENSE | `b48cc7cb0b3bcd8acee5eb26e45f8f4b597c5e57a67deb86e3d1d4a1e57a1c31` |
| deranged | 0.5.9 | MIT OR Apache-2.0 | LICENSE-Apache, LICENSE-MIT | `9e9de72ce2ad1f90dc62fa25f0f430ef85eb4b0d8fa0be4f30373bc40a21d28e` |
| preflate-rs | 0.7.6 | Apache-2.0 | none | `1a2e9d0ac8c6cd9bb134681e11b5a32c7c56b89c5958cf785775080def38537c` |

| other | version | license | |
|---|---|---|---|
| zstd | 1.5.7 | BSD-3-Clause or GPL-2.0, at your choice | texts in `LICENSE` and `COPYING` of the release; SHA-256 of zstd-1.5.7.tar.gz: `eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3` |
| Rust standard library | of your rustc | MIT or Apache-2.0, with parts under other licenses | comes with the compiler |
| libstdc++, libgcc | of your g++ | GPL-3.0 with the GCC Runtime Library Exception | comes with the compiler |
| glibc | of your system | LGPL-2.1-or-later, with parts under other licenses | linked statically; the same care as for cabac |

## Used only while building

| package | version | license | license files in the package | SHA-256 of the package |
|---|---|---|---|---|
| bitcode_derive | 0.6.9 | MIT OR Apache-2.0 | none | `238b90427dfad9da4a9abd60f3ec1cdee6b80454bde49ed37f1781dd8e9dc7f9` |
| default-boxed-derive | 0.2.0 | MIT | none | `94bbd6a078996f7e3af0e053377eb5577dee801eae2f22af2cd1e58fa33a0f5e` |
| proc-macro2 | 1.0.113 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `00f528c9ee4b908f08eb962dc889d0131b4f10de6eecd9e83c18fbaee1bef229` |
| quote | 1.0.47 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `1fbf4db142a473a8d80c26bbf18454ed458bf8d26c8219c331daecfdbd079001` |
| syn | 1.0.109 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `72b64191b275b66ffe2469e8af2c1cfe3bafa67b529ead792a6d0160888b4237` |
| syn | 2.0.119 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `872831b642d1a07999a962a351ed35b955ea2cfc8f3862091e2a240a84f17297` |
| unicode-ident | 1.0.27 | (MIT OR Apache-2.0) AND Unicode-3.0 | LICENSE-APACHE, LICENSE-MIT, LICENSE-UNICODE | `a2c754d6c33795a1c324727428e5a7dedb5b06195f9890bdbcba760d3e246563` |

## Named in Cargo.lock, but neither compiled nor linked

They belong to optional features of bitcode that are switched off here.

| package | version | license | license files in the package | SHA-256 of the package |
|---|---|---|---|---|
| arrayvec | 0.7.9 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `47a64a0fd06e123e9e3cf3ad01432af17dcab8185e8023edcf184fe696f9675d` |
| glam | 0.34.4 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `b93da4f759d49f7398a60c73c09a2a417115ca8056950037a3a7a8fa236ae73c` |
| serde | 1.0.230 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `8437a8b4601ee770ce0c773480d21c760ee62f8fd64acfa662c4ab70a984f7a9` |
| serde_core | 1.0.230 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `10d1b8f4d9b0d838d1d99669695e4f1624eee663c864b8082bf19e9ee97d9d28` |
| serde_derive | 1.0.230 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `b0ae7ca74a3d1f19b1f0505dd53c9be96d8f4b54175516764124da7422cfb85e` |
| syn | 3.0.12 | MIT OR Apache-2.0 | LICENSE-APACHE, LICENSE-MIT | `b72eeaa69e2cd64084ba427a92c2838858189ee7942021345e2e5cedf20f3ae5` |

## Packages without a license text

- **preflate-rs 0.7.6** states Apache-2.0 in its Cargo.toml, but the package holds no copy of the license.
- **bitcode_derive 0.6.9** states MIT OR Apache-2.0 and holds no copy; bitcode, from the same repository, holds the MIT text.
- **default-boxed-derive 0.2.0** states MIT and holds no copy; default-boxed, from the same repository, does.

The first is linked into the program: add the text of Apache-2.0 when you pass a built program on.

## How this was checked

The licenses are those that each package states in its own Cargo.toml, read with `cargo metadata --locked`; the license files are those found in the unpacked packages. What is compiled comes from the output of `cargo build --release --locked`. Packages used only while building are procedural macros and what those need.
