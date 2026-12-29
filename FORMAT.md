# The DVA6 format: an archive of releases that gives the original files back byte for byte

This is everything needed to write a reader without the code of the program. A reader needs only zstd decompression (RFC 8878), including decompression with content that stands before the frame (part 5), CRC-32 (the one of zip and zlib) and, for checking, SHA-1 and SHA-256.

Parts 1-11 describe how the unpacked releases are kept, as git objects. Part 12 describes the original files: .tgz, .gem, .whl and any others.

Some things below are allowed by the format but never written by this program: names (part 8), tags (part 5b), and versions added to an archive that exists already (the lock and the rewritable tail in parts 2 and 3). They come from an earlier version of the format, DVA5.

One operation is not described here and will not be: repeating somebody else's deflate compression. The library preflate-rs does it, version 0.7.6 exactly (part 12.4). Everything else, including the plain content of every stream, can be read without it.

## 1. What is stored
Git objects of four **kinds**: 0 commit, 1 tree, 2 blob, 3 tag. Every object has a **number** within its kind: 0, 1, 2… Numbers may have gaps; a number that is in no frame does not exist. Objects refer to each other by number, and SHA-1 values are kept separately.

Objects of one kind are collected in **frames**: a frame is one compressed piece with objects whose numbers follow each other. Frames are listed in **pages**, pages in the **root**, and a **state record** at the start of the file points to the root.

Files (blobs) are kept in two ways. Files of the **first packing** (numbers below P; P is in the root) are **woven**: their frames hold only numbers (part 5a), and the text itself lies in the **text space**, one long string of bytes with places 0, 1, 2…, cut into frames of its own (part 4a). Each binary file (numbers from P) has a frame of its own (part 5). Tags keep their text in their own frame (part 5b). No frame lies on both sides of P, but one page may list frames of both sorts.

Notation:
- `u32`, `u64`: integers, lowest byte first.
- `v`: a number of variable length (LEB128): 7 bits in a byte, lowest first; the top bit of a byte means "another byte follows". At most 9 bytes; the program writes the shortest form.
- `z`: a signed number written as `v`: 0, -1, 1, -2, 2… are stored as 0, 1, 2, 3, 4…
- All numbers of objects, lengths of strings and counters are below 2^31, places in the file below 2^63, places in the text space below 2^60. Time is a signed 64-bit integer.

## 2. Start of the file (72 bytes)
| place | length | what |
|---|---|---|
| 0 | 8 | `44 56 41 36 0D 0A 1A 0A` |
| 8 | 32 | state record A |
| 40 | 32 | state record B |
| 72 | | data |

State record: `u64` generation; `u64` place of the root; `u32` length of the root; `u32` CRC-32 of the root; `u32` CRC-32 of the 24 bytes before it; `u32` zero.

A record is valid if its CRC is right, its last 4 bytes are zeros and its generation is above 0. The valid record with the larger generation is the current one. The other one may be empty (zeros), old or torn: that is not an error. The generations of two valid records always differ. If neither is valid, the archive is damaged. If the root of the current record has a wrong CRC, the archive is damaged too: do not fall back to the other record.

If the archive may be added to while it is read, a reader takes a shared `flock` before it reads the state record and holds it to the end.

The rest of the file may be in any order; data can be found only by references. There may be unused bytes between the data.

**Seal**, the last 40 bytes of the file: `44 56 41 36 45 4E 44 0A` and the SHA-256 of everything in the file before the hash itself, these eight bytes included. All references lead to places before the seal.

## 3. Root and pages
A **reference** to a piece of the file: `z` place minus the end of the previous piece; `v` length; 4 bytes CRC-32 of the piece (`u32`). For the first reference of the root the "end of the previous piece" is 0; after that it is place + length of the previous reference of the root, running through all kinds.

Root:
1. `v`: a note for the writing program (start of the rewritable tail); a reader skips it. `v`: P, the number of files of the first packing.
2. For each of the kinds 0, 1, 2, 3 and for the text space (called "kind 4" below; it has places instead of numbers): `v` number of pages, then for every page: `v` gap (first number of the page minus the end of the previous page of this kind, 0 at the start of a kind); `v` span (the number after the last one minus the first number); a reference to the page.
3. A reference to the names (part 8), in the same chain of places. Length 0 = there are no names; all three fields of the reference are present even then, and its place is still the end from which the next reference counts.
4. A reference to the list of original files (part 12), in the same chain of places. The list is always there.

The root ends exactly here.

A page is frames one after another up to the end of the page, for each:
- `v` gap: first number of the frame minus the end of the previous frame of the page (for the first frame of a page: minus the first number of the page, so this gap is always 0);
- `v` number of objects n, above 0;
- `v` length of the compressed data (for a binary file, part 5, this includes the number d);
- `z` place of the frame minus the end of the previous frame of the page (for the first frame that end is 0; the field is still a `z`). Where a frame ends: below for kinds 0-3, part 4a for kind 4.

There are no empty pages. The end of the last frame of a page = first number of the page + span from the root.

For kind 4, n = number of bytes of text in the frame.

A frame in the file, kinds 0-3: the compressed data, and right after them n SHA-1 values of 20 bytes, in the order of the numbers. End of the frame = place + length of the compressed data + 20·n. These SHA-1 values have no checksum of their own: damage to them shows when the SHA-1 of the object is checked.

To find an object by number: the page through the root, the frame through the page, the number inside the frame = number − first number of the frame. The other pages need not be read.

## 4. Inside a frame, kinds 0-3
The compressed data are one ordinary zstd frame without a dictionary, with content size and checksum; treat a frame without them as damaged (the compression level does not matter for reading).

The content is laid out in **columns**: first the lengths of all columns (`v` each), then the columns themselves one after another. **Frames of binary files (kind 2, numbers from P) are built differently: this whole part is not about them, part 5 is.** There are 7 columns for a commit, 4 for a tree, 6 for a blob with a number below P and for a tag; their order is the one in which parts 5a, 5b, 6 and 7 list them. Every column is read from start to end, object by object; to read an object, the numbers of all objects of the frame before it have to be read.

## 4a. A frame of the text space, kind 4
The frame covers n places, starting at its first one. Two cases:
- the length of the compressed data is below n: they are one ordinary zstd frame without a dictionary, with content size (equal to n) and checksum; inside are n bytes of text. End of the frame = place in the file + length;
- the length equals n (it is never above n): the bytes lie as they are, followed by `u32` CRC-32 of these n bytes. End of the frame = place in the file + n + 4.

There are no SHA-1 values after frames of kind 4.

## 5. Binary files (kind 2, numbers from P)
Such a frame holds exactly one file (n = 1), and its compressed data are built differently from part 4: `v` d, and after it, to the end, one zstd frame with content size and checksum; then the SHA-1, as everywhere.
- d = 0: an ordinary zstd frame with the file in it.
- d > 0: the base is the file with the number (own number − d), and it is binary too (its number is not below P). The zstd frame is compressed as if the whole content of the base stood right before the file: references backwards may lead into it (in the zstd library this is `ZSTD_DCtx_refPrefix`, in the program `zstd -d --patch-from`). This is not a dictionary: the frame has no dictionary ID.

The base may lie on another base itself; the numbers go down, so the chain ends. The window of a frame may be above 128 MiB: streaming decompression has to be told to allow a large window; for decompression in one call it makes no difference.

## 5a. Files of the first packing (kind 2, numbers below P)
The objects of a frame are divided into **families**: a family holds versions of one file, and files like it. The text of all versions of a family is woven into one sequence of **blocks**; a version = those blocks of the family that it contains, in order. Every block lies in the text space once. Blocks cut the text anywhere, not only at lines; nothing is added to the text.

So that blocks needed by the same versions of the repository lie side by side, the space is divided into **groups**. Within a group, blocks go in the order of the families, and within a family in the order of its blocks, without gaps; so the place of a block is not written but computed.

Columns: `BASE FAM PART SET RUN LEN`.
- `BASE`: the groups that this frame has, to the end of the column: `v` place minus the previous place in this column (for the first one, minus 0). Place = where the blocks of this frame start in that group. Groups are numbered 0, 1, 2… within the frame.
- `FAM`: families one after another to the end of the column, six `v` for each: number of versions m, above 0; number of groups q; number of sets s; number of bytes of this family in `SET`, in `RUN`, in `LEN`. The versions of the family = the next m numbers of the frame; the sum of all m = the number of objects in the frame.
- `PART`: q pairs for each family: `v` g, `v` b. The number of the group in the frame = g + number of the previous group of this family + 1 (for the first one simply g). b = how many bytes all blocks of the family take in this group. Within the family its groups are numbered 0…q−1. The family's piece in a group starts at the place of the group from `BASE` + the sum of b of this group over the earlier families of the frame.
- `SET`: the s **sets** of the family. A set says which versions contain a block and which group it is in. For each: `v` number of the group within the family; `v` a = first version (versions of a family are counted from 0); then repeat: `v` k; if k = 0, the set holds from a to the last version, and it is finished; otherwise it holds in the versions a…a+k−1, then `v` w; if w = 0, the set is finished, otherwise the new a = a + k + w. All these versions are below m.
- `RUN` and `LEN`: the blocks of the family in order, until the family's bytes in `RUN` end: `RUN`: `v` number of the set; `LEN`: `v` length of the block in bytes, above 0.

To get version t: for every group of the family keep a pointer to the start of the family's piece; go through all blocks of the family: place of the block = the pointer of the group of its set; if version t is in the set, append these bytes of the space to the text; move the pointer by the length of the block in any case. At the end every pointer stands at the end of its piece, and the family's bytes in `SET`, `RUN` and `LEN` have been read exactly. A block always lies within one frame of kind 4.

A family of empty files may have no groups, no sets and no blocks.

## 5b. Tags (kind 3)
A text is a sequence of lines. A line ends with the byte `0A` (included). There are no other separators; `0D` is an ordinary byte. An empty text has 0 lines. If a text that is not empty has no final `0A`, one is added and the object carries a flag.

Columns: `HEAD KEEP DEL INS TRIM TEXT`. `TEXT` holds the new lines of all objects of the frame one after another; if the column is not empty, it ends with `0A`.

Object:
- `HEAD`: `v` d; `v` c. The lowest bit of c = the flag "remove the last `0A`", c >> 1 = number of edits.
- d = 0: no base, the old text is empty. Otherwise the base is the tag with the number (own number − d), in this frame or another. The lines of the base are taken with the added `0A`; the flag of the base has no effect.
- Edits in order; the pointer in the old text starts at line 0. An edit: `KEEP`: `v` k; `DEL`: `v` m; `INS`: `v` i. If m > 0 and i > 0, also `TRIM`: `v` p; `v` s (otherwise p = s = 0).
  1. copy k lines of the old text;
  2. skip m lines of the old text;
  3. take the next i lines from `TEXT` and write them. If p > 0, put before the first of them the first p bytes of the first skipped line (p is less than its length). If s > 0, remove `0A` from the last of them and append the last s bytes of the last skipped line (s is not above its length). With i = 1 both are the same line. p + s may be larger than the length of the skipped line.
- After the edits, copy the rest of the old text. With the flag, remove the last byte of the result.

Joining lines in step 3 does not change `TEXT`: the next object takes the next lines from `TEXT`.

After the last object of the frame all columns have been read exactly to their ends.

## 6. Trees (kind 1)
A tree is a sequence of entries: mode (octal digits), space, name, zero byte, 20 bytes of SHA-1. The mode ends at the first space; a name may contain any byte except `00`. Modes are compared as octal numbers: 40000 points to a tree, 160000 to a submodule, any other to a blob; the digits themselves are kept as they are.

Columns: `HEAD OP REF NAME`.

Object: `HEAD`: `v` d; `v` c.
- Lowest bit of c = 1: the tree is kept as it is. d = 0; take c >> 1 bytes from `NAME`, they are the whole object (with SHA-1 values). Such a tree is never a base for others and does not affect the last inserted numbers. Its references are written as SHA-1; look for the number of the target among the SHA-1 values of the frames of kind 1 or 2.
- Otherwise c >> 1 = number of edits, d = distance to the base: it is the tree with the number (own number − d), in this frame or another (d = 0: the old tree is empty). The pointer starts at entry 0. An edit: `OP`: `v` x; copy x / 3 entries, then by x mod 3:
  - 0: the next entry has a new reference. `REF`: `z` change of the number. Write an entry with the same mode and name and the number (old + change), move the pointer by 1. Not used for a submodule: its change is written as a skip and an insertion;
  - 1: skip the next entry;
  - 2: insert an entry. `NAME`: mode, space and name up to the zero byte. For a submodule, 20 bytes of its SHA-1 follow the zero byte in `NAME`, and `REF` has nothing. Otherwise `REF`: `z` change; number = change + the number in the last insertion of this frame with the same kind of target (tree and blob separately; 0 at the start of a frame). Only insertions count; edits of type 0 have no effect on this.
- After the edits, copy the rest.

To get the bytes of a tree, replace numbers by the SHA-1 values from the frames of those objects. To walk to a file through ordinary trees, no SHA-1 is needed.

## 7. Commits (kind 0)
Columns: `HEAD TREE PARENT WHO TIME PEOPLE TEXT`. At the start of a frame: last tree = 0, last time = 0, the list of people is empty.

Object: `HEAD`: `v` f.
- Lowest bit of f = 1: the commit is kept as it is; take f >> 1 bytes from `TEXT`. Its tree is then read from the line `tree …` by SHA-1. Such a commit does not change the last tree, the last time or the list of people.
- Otherwise:
  - `TREE`: `z`, number of the tree = last tree + z; it becomes the last one;
  - f >> 2 = number of parents, for each `PARENT`: `v` q, number of the parent = own number − q;
  - author: `WHO`: `v` w. w = 0: a new person, a string from `PEOPLE` up to `0A` (without it), append it to the list of people; w > 0: person number w of the list (counted from one). `TIME`: `z` time minus the last time (the author's time becomes the last one); `TIME`: `z` time zone as a number: +0200 = 200, −0730 = −730;
  - if the second bit of f (value 2) = 1, everything about the committer is the same as for the author. Otherwise `WHO` in the same way, `TIME`: `z` time minus the author's time; `TIME`: `z` time zone;
  - `TEXT`: the rest of the commit up to a zero byte (without it): everything after the `0A` of the committer line, that is, also the extra headers and the empty line before the message.

Bytes of the commit: `tree SHA\n`, for each parent `parent SHA\n`, `author PERSON TIME ZONE\n`, `committer PERSON TIME ZONE\n`, the rest. PERSON already contains the e-mail address in angle brackets; ZONE = a sign (`+` for zero) and at least four digits.

## 8. Names
The piece behind the reference is a zstd frame; inside, one after another to the end: name up to a zero byte; `v` kind (0-3); `v` number of the object; `v` number of the commit that the name leads to, plus 1 (0: to none). Names are bytes exactly as they were given when packing, do not repeat, and come in any order. The name `@` = the last version that was added by SHA.

A version is looked for among the names first (a name with zero in the last field is not a version), then as a SHA or its beginning, at least 4 digits, among the SHA-1 values of the frames of kind 0; several matches = an error.

## 9. How to get a file
Name or SHA → number of the commit → number of the root tree → tree entries by the parts of the path → number of the blob → text (part 5a if the number is below P, otherwise part 5). Check: the SHA-1 of `blob LENGTH\0` (LENGTH in decimal digits) and the text equals the SHA-1 from the frame. The same for a tree, a commit and a tag, with the word for the kind.

## 10. Checks
CRC and zero field of the state record; CRC of the root, of pages and of names; the zstd checksum of every frame; CRC of text that lies as it is; SHA-1 of every object; the seal of the file; CRC of the list of original files; the zstd checksum of the frames of recipes; CRC of separate contents; length and SHA-256 of every original file. A base always has a smaller number, so a chain of bases ends. A reference to a number that does not exist, reading beyond a column, bytes left over in a column or in a frame, a page that does not end where the root says, or a reference outside the data = the archive is damaged.

## 11. How this program writes (not needed for reading)
- Frames of kind 4 and frames of files with numbers below P are written once, at the first packing, and do not change afterwards. A decision tree with questions "does version c need this block" lays the blocks out into groups; then small groups are merged as long as the bytes saved in the archive are worth more than the extra decompression.
- A reader takes a shared `flock`, a writer an exclusive one.

## 12. Original files
### 12.1. The list
The piece behind the reference from the root is a zstd frame. Inside: `v` number of original files N; `v` number of frames of recipes F; `v` number of separate contents B; `v` place of the first frame of recipes in the file (from the start of the file). Then:
- N times: name up to a zero byte (path inside the folder, bytes as they are, names do not repeat; there are no empty parts, no `.` and `..`, and no `/` at the start: a program that writes files must check this); `v` number of the commit of the release plus 1 (0: there is no unpacked release);
- F times: `v` number of original files in the frame, above 0; `v` length of the frame. The frames lie one after another; files are distributed over them in the order of the list;
- B times: `v` length in the archive; `v` real length; 4 bytes CRC-32 of the real content (always present). The contents lie one after another right behind the last frame of recipes; each one belongs to exactly one original file. Lengths equal: bytes as they are. Length in the archive smaller: one zstd frame with content size and checksum. It is never larger.

### 12.2. A frame of recipes
A zstd frame (with content size and checksum). Inside, six `v` for every original file of the frame: length of the file; number of its first separate content (for a file that has none: the count of separate contents of all files before it); lengths of its columns `NUM`, `HEAD`, `TEXT`, `BIN`. Then the columns: `NUM` of all files one after another, `HEAD` of all, `TEXT` of all, and then for every file its SHA-256 (32 bytes) followed at once by its `BIN`.

A recipe is one node (12.3). After it, all four columns of the file have been read exactly to their ends, and the length and SHA-256 of the result match the recorded ones.

### 12.3. Nodes
A node gives a string of bytes. `NUM`: `v` kind:
- 0: `NUM`: `v` n; take n bytes from `TEXT`;
- 1: gzip, part 12.4;
- 2: tar, part 12.5;
- 3: `NUM`: `v` k; the separate content with the number (first number of the file + k);
- 4: `NUM`: `v` n; take n bytes from `BIN`;
- 5: zip, part 12.5a.

Nodes are nested at most four deep, counting the first: .gem = a tar, in it a gzip, in it a tar, in it a body.

### 12.4. gzip
1. `NUM`: `v` length of the header; the header itself from `HEAD`.
2. `NUM`: `v` number of parts of the stream m, above 0. For each: for all but the last one, `v` length of the plain text of this part; for every one, `v` length of the corrections, and the corrections from `BIN`. The text of the last part is what remains.
3. A node: the plain text of the whole stream.
4. The deflate stream. `preflate_rs::RecreateStreamProcessor` of version 0.7.6 makes it: one object for a stream, for every part in order `recompress(text of the part, corrections of the part)`, the answers one after another.

   **Careful:** if the text is not the one the corrections were made for, the library may use memory without limit. Before the call, the checksums of all frames that were read must be right, and it is better to limit the memory of the process.
5. `NUM`: `v` x. If x is odd, the CRC-32 of the plain text (`u32`) and its length (`u32`, modulo 2^32) come next. Then x >> 1 bytes from `BIN`.

### 12.5. tar
All tars and zips of one original file take their files from the same release (the commit from the list 12.1). The files of a release = its blob entries (files and links, without directories and submodules), numbered from 0 in the order of a walk through the tree: the entries of every tree in order, a directory opened at its place. Path of a file: from the root of the release, parts joined by `/`, no `/` at the start.

State (every tar node has its own, fresh one): a sample header (512 zeros), a start of the path (empty), next number = 0. Records one after another, `NUM`: `v` e, type = e and 3, flag "padding is not zeros" = 4 (only with the types 1-3; e above 7 = the archive is damaged):
- 0: end of the records;
- 1: a file of the release. `NUM`: `z` to add to the next number, this is the number of the file j; next number = j + 1. Length of the body = length of the file. A header (with the path of file j), then its content;
- 2: a body in the recipe. `NUM`: `v` length of the body. A header (without a path), then a node of exactly this length;
- 3: no body, length 0. A header (without a path).

After a body, padding to a multiple of 512: zeros, or with the flag the same number of bytes from `BIN`.

After type 0: `NUM`: `v` a; `v` b; give a zeros, then b bytes from `BIN`.

A **header** = a guess and corrections to it.

The guess: a copy of the sample. If a path is given: full = start of the path + path; set the field 0..99 to zeros; if byte 345 is not zero, set 345..499 to zeros; if full is longer than 100, find in it the first slash at a place not before (length − 101), and if that place is between 1 and 155, put what stands before it into the field at 345 and let full be what stands after it; put the first 100 bytes of full into the field at 0. Then **write the number** length of the body into the field at 124 (12 bytes); then the **sum** of the guess into the field at 148 (8 bytes).

Sum = the sum of all bytes of the header, with 148..155 counted as spaces.

To write a number x into a field of n bytes: d = how many bytes from the start of the field are, without interruption, spaces or digits 0-7; while d > 0 and byte d − 1 is a space, decrease d. If d = 0: for n = 8, d = 6 and bytes 6, 7 = `00 20` (hexadecimal); for n = 12, d = 11 and byte 11 = `00`. If the first byte of the field is now a space, it is a field with spaces. Write x in octal digits into bytes d−1 … 0 (extra high digits are lost); in front stand zeros, or spaces in a field with spaces (the last digit is always there). The other bytes of the field do not change.

Corrections: `NUM`: `v` k; k >> 1 times: `v` gap from the end of the previous replacement (at first from 0), `v` n, n bytes from `HEAD` to this place. If k is odd, take 8 more bytes from `HEAD` into the field 148; otherwise write the sum of the header as corrected by now into it, by the same rule for a field of 8 bytes, starting from what the field holds at that moment.

The finished header becomes the sample. If a path was given: name from the header = field 0..99 up to a zero byte, and if 257..262 = `ustar` and a zero, and byte 345 is not zero, then the field 345..499 up to a zero byte and `/` stand before it; if the name ends with the path, start of the path = what stands before it. Otherwise the start of the path does not change.

### 12.5a. zip (.whl, .zip)
Start of the zip = the place where the output of this node began. `NUM`: `v` number of records n. Records in the order of their places in the file, `NUM`: `v` e: type = e and 3 (1: content = a file of the release, 2: content = a node; there are no others); flag 4: compressed with deflate; flag 8: "fill in the numbers". e is below 16. Then for the record:
1. `NUM`: `v` length; that many bytes from `HEAD` = everything from the end of the previous record to the data of this one; its local header comes last in them.
2. With flag 8: `NUM`: `v` length of the local header (not below 30): it starts that many bytes before the data; this length is not above the one from item 1.
3. With flag 4: the parts of the stream, as in 12.4, item 2.
4. Type 1: `NUM`: `z` to add to the next number of a file, as in 12.5 (it is 0 at the start of the node). Type 2: a node.
5. With flag 4, compress the content as in 12.4, item 4, and give the result; without it, give the content as it is.
6. With flag 8, fill in the local header from byte 14: `u32` CRC-32 of the content, `u32` length of the data in the file, `u32` length of the content.

After the records: `NUM`: `v` length; that many bytes from `HEAD` = everything to the end of the zip. In them, for every record in order, `NUM`: `v` k. k = 0: nothing, the previous place does not change. A record without flag 8 always has k = 0; one with flag 8 may have it too. For k > 0, place = previous place (at first 0) + k − 1, counted from the start of these bytes; write there from byte 16 the same three numbers of the record, and from byte 42 `u32` the place of its local header from the start of the zip (46 bytes from this place do not go beyond the end). All numbers are modulo 2^32; this program does not take zip64 apart, such a file is kept as it is.

### 12.6. How this program takes files apart (not needed for reading)
- Release of a .whl or .zip = the files in it; release of a .gem = the files of data.tar.gz; release of a .tgz or .tar = its files, with the first directory removed if all of them share it. If a file has two contents under one path, the last one goes into the release and the earlier one stays in the recipe (type 2).
- A stream is first given to the library whole, as one part; if the library does not take it, the first part is made shorter: a half, a quarter, 131072, 65536, 40000 bytes.
- A file counts as binary if it has 4096 bytes or more and a zero byte among the first 8000. Similar ones are found by content: a file is cut into chunks of about 64 bytes where the content itself says so, and the hashes of an eighth of the chunks are compared. Bases are chosen so that the sum of sizes is smallest with a limited length of the chain. A binary file that no base helped, and on which no other rests, lies with the texts (part 5a).
- Every recipe is checked by rebuilding the file before it is written. If the result differs, the file is kept as it is: a recipe of one node of kind 3.
