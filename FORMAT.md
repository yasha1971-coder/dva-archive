# The DVA7 format: an archive of releases that gives the original files back byte for byte

This is everything needed to write a reader without the code of the program. A reader needs only zstd decompression (RFC 8878), including decompression with content that stands before the frame (part 5), CRC-32 (the one of zip and zlib) and, for checking, SHA-1 and SHA-256.

Parts 1-11 describe how the unpacked releases are kept, as git objects. Part 12 describes the original files: .tgz, .gem, .whl and any others. Part 13 says what is different in archives of the version before, DVA6; a reader of DVA7 should read them too.

One operation is not described here and will not be: repeating somebody else's deflate compression. The library preflate-rs does it, version 0.7.6 exactly (part 12.4). Everything else, including the plain content of every stream, can be read without it.

## 1. What is stored
Git objects of three **kinds**: 0 commit, 1 tree, 2 blob (a file). Every object has a **number** within its kind: 0, 1, 2… Numbers may have gaps; a number that is in no frame does not exist. Objects refer to each other by number, and SHA-1 values are kept separately.

Objects of one kind are collected in **frames**: a frame is one compressed piece with objects whose numbers follow each other. Frames are listed in **pages**, pages in the **root**, and a **state record** at the start of the file points to the root.

An archive is made by a **first packing**; after that, files may be added to it one by one. Files (blobs) are kept in four ways:
- texts of the first packing (numbers below P; P is in the root) are **woven**: their frames hold only numbers (part 5a);
- binary files (numbers from P) have a frame of their own each (part 5);
- texts that were added later (numbers from P too) are **edits** of an earlier file (part 5b);
- a packed file inside a release (a .tar.gz in a .gem) may be kept as an original file of its own and be put together from it (part 5, last case).

The bytes of woven texts and the new bytes of edits lie in the **text space**, one long string of bytes with places 0, 1, 2…, cut into frames of its own (part 4a). An addition puts its new bytes at the end of the space. This program leaves no gaps in the space; a reference into a gap is damage.

There are five lists of pages, called **lists 0-4**: 0 commits, 1 trees, 2 woven texts and binary files, 3 edits, 4 the text space (it has places instead of numbers). Lists 2 and 3 share one row of numbers: a number from P is in one of the two, or it does not exist. No frame of list 2 lies on both sides of P, but one page may have frames of both sorts, and a page of list 2 may span numbers that are in list 3 and the other way round.

Notation:
- `u32`, `u64`: integers, lowest byte first.
- `v`: a number of variable length (LEB128): 7 bits in a byte, lowest first; the top bit of a byte means "another byte follows". At most 9 bytes; the program writes the shortest form.
- `z`: a signed number written as `v`: 0, -1, 1, -2, 2… are stored as 0, 1, 2, 3, 4…
- All numbers of objects, lengths of strings, of compressed data and of parts (part 5) and counters are below 2^31, places in the file below 2^63, places in the text space below 2^60. The length of an original file is below 2^32, of a separate content (part 12) too. Time is a signed 64-bit integer.

## 2. Start of the file (72 bytes)
| place | length | what |
|---|---|---|
| 0 | 8 | `44 56 41 37 0D 0A 1A 0A` |
| 8 | 32 | state record A |
| 40 | 32 | state record B |
| 72 | | data |

State record: `u64` generation; `u64` place of the root; `u32` length of the root; `u32` CRC-32 of the root; `u32` CRC-32 of the 24 bytes before it; `u32` zero.

A record is valid if its CRC is right, its last 4 bytes are zeros and its generation is above 0. The valid record with the larger generation is the current one. The other one may be empty (zeros), old or torn: that is not an error. The generations of two valid records always differ; if they do not, the archive is damaged. If neither is valid, the archive is damaged. If one of them is neither valid nor 32 zero bytes, it was torn or damaged later, and the state that is read may be an older one, without the last addition; a reader should say so, but it is not an error. If the root of the current record has a wrong CRC, the archive is damaged too: do not fall back to the other record.

If the archive may be added to while it is read, a reader takes a shared `flock` before it reads the state record and holds it to the end.

The rest of the file may be in any order; data can be found only by references. There may be unused bytes between the data, and behind the seal: an addition that was cut off leaves them there, they are not an error.

**Seal**: right behind the root (at its place + its length) stand 32 bytes, a SHA-256. T and J are item 2 of the root (part 3). It is taken over these three pieces, one after another:
1. the file from place 72 up to T;
2. the file from T + J up to the end of the root;
3. the 32 bytes of the current state record.

So neither the mark at the start nor the other state record is covered. Everything that the root leads to lies in the pieces 1 and 2.

The fourth byte of the mark is `37` or `36` (part 13), anything else is not this format. Which of the two it is decides nothing, the root does.

## 3. Root and pages
A **reference** to a piece of the file: `z` place minus the end of the previous piece; `v` length; 4 bytes CRC-32 of the piece (`u32`). For the first reference of the root the "end of the previous piece" is 0; after that it is place + length of the previous reference of the root, running through all lists.

Root:
1. `v` 7: the version. (In an archive of the version before a number of 72 or more stands here: part 13. Any other number below 72: a later version, stop.)
2. `v` T: end of the part of the file that never changes; what lies behind it is written anew by every addition. `v` J: 0, except while an addition is going on; needed for the seal only. T is not below 72, and T + J not above the place of the root.
3. `v`: how the archive was packed; a note for the writing program: 1 for `--small`, plus 2 for `--keep-inner`, so 0-3. Any other value: a later version, stop. (Older programs wrote 0 or 1 only and refuse 2 and 3 as a later version: they would not have gone on with `--keep-inner`.)
4. `v` P. `v` Q: trees with numbers below Q belong to the first packing (part 6).
5. 32 bytes: a note for the writing program (part 11).
6. For each of the lists 0, 1, 2, 3, 4: `v` number of pages, then for every page: `v` gap (first number of the page minus the end of the previous page of this list, 0 at the start of a list); `v` span (the number after the last one minus the first number); a reference to the page.
7. A reference to the list of original files (part 12), in the same chain of places. It is always there.

The root ends exactly here.

A page is frames one after another up to the end of the page, for each:
- `v` gap: first number of the frame minus the end of the previous frame of the page (for the first frame of a page: minus the first number of the page, so this gap is always 0);
- `v` number of objects n, above 0;
- `v` length of the compressed data (for a binary file, part 5, this includes the number d);
- `z` place of the frame minus the end of the previous frame of the page (for the first frame that end is 0; the field is still a `z`). Where a frame ends: below for lists 0-3, part 4a for list 4.

There are no empty pages. The end of the last frame of a page = first number of the page + span from the root.

For list 4, n = number of bytes of text in the frame.

A frame in the file, lists 0-3: the compressed data, and right after them n SHA-1 values of 20 bytes, in the order of the numbers. End of the frame = place + length of the compressed data + 20·n. These SHA-1 values have no checksum of their own: damage to them shows when the SHA-1 of the object is checked.

To find an object by number: the page through the root (for a file from P on in list 2 or list 3: numbers inside the span of a page may be missing in it, then look in the other list), the frame through the page, the number inside the frame = number − first number of the frame. The other pages need not be read.

## 4. Inside a frame, lists 0, 1, 2 below P, and 3
The compressed data are one ordinary zstd frame without a dictionary, with content size and checksum; treat a frame without them as damaged (the compression level does not matter for reading).

The content is laid out in **columns**: first the lengths of all columns (`v` each), then the columns themselves one after another. **Frames of list 2 with numbers from P are built differently: this whole part is not about them, part 5 is.** There are 7 columns for commits, 4 for trees, 6 for woven texts, 5 for edits; their order is the one in which parts 5a, 5b, 6 and 7 list them. Every column is read from start to end, object by object; to read an object, the numbers of all objects of the frame before it have to be read.

## 4a. A frame of the text space, list 4
The frame covers n places, starting at its first one. Two cases:
- the length of the compressed data is below n: they are one ordinary zstd frame without a dictionary, with content size (equal to n) and checksum; inside are n bytes of text. End of the frame = place in the file + length;
- the length equals n (it is never above n): the bytes lie as they are, followed by `u32` CRC-32 of these n bytes. End of the frame = place in the file + n + 4.

There are no SHA-1 values after frames of list 4.

## 5. Binary files (list 2, numbers from P)
Such a frame holds exactly one file (n = 1), and its compressed data are built differently from part 4: `v` d, then by the next byte:
- `28` (the first byte of every zstd frame): to the end, one zstd frame with content size and checksum. It gives the whole file.
- `00`: the file in **parts**. `v` number of parts, above 0; for each of them `v` length of its zstd frame, `v` number of bytes of the file in it, `v` f, `v` g; then the zstd frames one after another, each with content size and checksum. The parts one after another are the file. They can be decompressed side by side.
- `01`: the file is an **original file inside**: `v` its number in the list of originals (part 12.1). The file is what the recipe of that original gives (part 12). d is 0 here. Such originals do not themselves contain files of this sort.

Then the SHA-1, as everywhere.

The number d, for the first two cases:
- d = 0: ordinary zstd frames (f and g are 0 then).
- d > 0: the base is the file with the number (own number − d); it may be a file of any sort. The zstd frame is compressed as if the whole content of the base, or for parts its g bytes from place f on, stood right before the content: references backwards may lead into it (in the zstd library this is `ZSTD_DCtx_refPrefix`, in the program `zstd -d --patch-from`). This is not a dictionary: the frame has no dictionary ID.

The base may lie on another base itself; the numbers go down, so the chain ends. The window of a frame may be above 128 MiB: streaming decompression has to be told to allow a large window; for decompression in one call it makes no difference.

## 5a. Texts of the first packing (list 2, numbers below P)
The objects of a frame are divided into **families**: a family holds versions of one file, and files like it. The text of all versions of a family is woven into one sequence of **blocks**; a version = those blocks of the family that it contains, in order. Every block lies in the text space once. Blocks cut the text anywhere, not only at lines; nothing is added to the text.

So that blocks needed by the same versions of the repository lie side by side, the space is divided into **groups**. Within a group, blocks go in the order of the families, and within a family in the order of its blocks, without gaps; so the place of a block is not written but computed.

Columns: `BASE FAM PART SET RUN LEN`.
- `BASE`: the groups that this frame has, to the end of the column: `v` place minus the previous place in this column (for the first one, minus 0). Place = where the blocks of this frame start in that group. Groups are numbered 0, 1, 2… within the frame.
- `FAM`: families one after another to the end of the column, six `v` for each: number of versions m, above 0; number of groups q; number of sets s; number of bytes of this family in `SET`, in `RUN`, in `LEN`. The versions of the family = the next m numbers of the frame; the sum of all m = the number of objects in the frame.
- `PART`: q pairs for each family: `v` g, `v` b. The number of the group in the frame = g + number of the previous group of this family + 1 (for the first one simply g). b = how many bytes all blocks of the family take in this group. Within the family its groups are numbered 0…q−1. The family's piece in a group starts at the place of the group from `BASE` + the sum of b of this group over the earlier families of the frame.
- `SET`: the s **sets** of the family. A set says which versions contain a block and which group it is in. For each: `v` number of the group within the family; `v` a = first version (versions of a family are counted from 0); then repeat: `v` k; if k = 0, the set holds from a to the last version, and it is finished; otherwise it holds in the versions a…a+k−1, then `v` w; if w = 0, the set is finished, otherwise the new a = a + k + w. All these versions are below m.
- `RUN` and `LEN`: the blocks of the family in order, until the family's bytes in `RUN` end: `RUN`: `v` number of the set; `LEN`: `v` length of the block in bytes, above 0.

To get version t: for every group of the family keep a pointer to the start of the family's piece; go through all blocks of the family: place of the block = the pointer of the group of its set; if version t is in the set, append these bytes of the space to the text; move the pointer by the length of the block in any case. At the end every pointer stands at the end of its piece, and the family's bytes in `SET`, `RUN` and `LEN` have been read exactly. A block always lies within one frame of list 4.

A family of empty files may have no groups, no sets and no blocks.

## 5b. Edits (list 3)
Texts that were added to a finished archive. Columns: `HEAD KEEP DEL INS START`.

`START` holds one `v` for the whole frame: the place in the text space of the first new byte of its first object. The new bytes of all objects of the frame lie there one after another without gaps, in the order of the objects and of their edits.

Object:
- `HEAD`: `v` d; `v` number of edits.
- d = 0: no base, the old text is empty. Otherwise the base is the file with the number (own number − d): a woven text or an edited one, never a binary file.
- Edits in order; the pointer in the old text starts at byte 0. An edit: `KEEP`: `v` k; `DEL`: `v` m; `INS`: `v` i. Copy k bytes of the old text; skip m bytes of it; append the next i bytes of the text space.
- After the edits, copy the rest of the old text.

These are bytes, not lines: an edit may begin and end anywhere. New bytes of one edit may lie on both sides of the border between two frames of list 4. Bases can form a long chain, one step for every addition that changed the file. It is quicker to work out where the bytes of the text lie (stretches of the text space) step by step, and to take the bytes only at the end.

## 6. Trees (kind 1)
A tree is a sequence of entries: mode (octal digits), space, name, zero byte, 20 bytes of SHA-1. The mode ends at the first space; a name may contain any byte except `00`. Modes are compared as octal numbers: 40000 points to a tree, 160000 to a submodule, any other to a blob; the digits themselves are kept as they are.

Columns: `HEAD OP REF NAME`.

Object: `HEAD`: `v` d; `v` c.
- Lowest bit of c = 1: the tree is kept as it is. d = 0; take c >> 1 bytes from `NAME`, they are the whole object (with SHA-1 values). Such a tree is never a base for others and does not affect the last inserted numbers. Its references are written as SHA-1; look for the number of the target among the SHA-1 values of the frames of kind 1 or 2.
- Otherwise c >> 1 = number of edits, d = distance to the base: it is the tree with the number (own number − d), in this frame or another (d = 0: the old tree is empty). The pointer starts at entry 0. **Trees with numbers below Q** (Q is in the root): an edit: `OP`: `v` x; copy x / 3 entries, then by x mod 3:
  - 0: the next entry has a new reference. `REF`: `z` change of the number. Write an entry with the same mode and name and the number (old + change), move the pointer by 1. Not used for a submodule: its change is written as a skip and an insertion;
  - 1: skip the next entry;
  - 2: insert an entry. `NAME`: mode, space and name up to the zero byte. For a submodule, 20 bytes of its SHA-1 follow the zero byte in `NAME`, and `REF` has nothing. Otherwise `REF`: `z` change; number = change + the number in the last insertion of this frame with the same kind of target (tree and blob separately; 0 at the start of a frame). Only insertions count; edits of type 0 have no effect on this.
- **Trees with numbers from Q on** (added later) are written differently. An edit: `OP`: `v` x; copy x / 4 entries, then by x mod 4:
  - 0: the next entry leads to another file, 3: the next entry leads to another tree. `REF`: `z` change; new number = change + 1 + the last number of this sort (files and trees separately). Write an entry with the same mode and name and this number, move the pointer by 1. The old entry leads to something of the same sort already, never to a submodule;
  - 1: skip the next entry;
  - 2: insert an entry, `NAME` as above; for a submodule as above, otherwise the number as in 0 and 3.

  "The last number" is the one that the edit before gave, of type 0, 2 or 3, in this tree or an earlier one of the frame; 0 at the start of a frame. One frame may hold trees of both ways: a tree from Q on goes on from the last number that an insertion of a tree below Q left there.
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

## 8. (no longer used)

## 9. How to get a file
Original file (part 12.1) → number of the commit → number of the root tree → tree entries by the parts of the path → number of the blob → content (part 5a if the number is below P, otherwise part 5 or 5b). Check: the SHA-1 of `blob LENGTH\0` (LENGTH in decimal digits) and the text equals the SHA-1 from the frame. The same for a tree and a commit, with the word for the kind.

## 10. Checks
CRC and zero field of the state record; CRC of the root and of pages; the zstd checksum of every frame; CRC of text that lies as it is; SHA-1 of every object; the seal of the file; CRC of the list of original files; the zstd checksum of the frames of recipes; CRC of separate contents; length and SHA-256 of every original file. A base always has a smaller number, so a chain of bases ends. A reference to a number that does not exist, reading beyond a column, bytes left over in a column or in a frame, a page that does not end where the root says, or a reference that leads outside the places 72…T and T + J…end of the root (part 13: 72…end of the root) = the archive is damaged.

## 11. How this program writes (not needed for reading)
- A decision tree with questions "does version c need this block" lays the blocks of the first packing out into groups; then small groups are merged, up to 3 MiB, as long as the bytes saved in the archive are worth more than the extra decompression; groups that bring new text of the same release save more. A frame of text holds up to 1 MiB (192 KiB in archives packed by a program before version 9). Files that are much alike, up to 16, are woven together as one family (`a.js` and `esm/a.mjs`). These frames do not change afterwards.
- An addition writes: new frames of edits, trees, commits, recipes and of the text space, each of which goes on filling the last frame of its list as long as that one is not full (1 MiB of text, 256 KiB of recipes, 16 KiB of edits, 24 KiB of trees, 64 KiB of commits; `--small`: 64 KiB of edits; archives written before may have frames of text of 192 KiB). A frame of text above 192 KiB that is not full is packed with level 17, once more with level 19 when it is full; a frame for every new binary file; the unfinished pages; the list of originals; the root; the seal. Frames that are not full and everything after them in this list stand behind T and are written anew every time.
- It writes in these steps, each one is on the disk before the next begins: (1) the new state behind the end of the file, with J > 0; (2) the state record that is not the current one leads to it; (3) the same state once more at its final place, from the old T on, with J = 0; (4) the other state record leads to that; in an archive of the version before, the mark is changed to `37` between (2) and (4), so a current root of the version before always stands with the mark `36`, and its seal is taken with it; (5) the file is cut behind the seal. Whenever this stops, one of the two records leads to a whole state, the old one or the new one.
- The 32 bytes in the root are the inner state (eight u32) of SHA-256 over the file from place 72 on, after the last whole 64 bytes that lie before T. So an addition does not have to read the whole archive to make the seal.
- A new text gets as its base the file at the same path in the release before it (by version), or in the one that was added last, or a file of a like name; or an earlier new text of the same release, when both bring the same new lines (`a.js` and `esm/a.mjs`). A new binary file is tried out on up to 12 earlier ones; a way of up to 12 steps to a file without a base is allowed, every step counts as 8% more bytes.
- A repack (`dva repack`) reads every original file out of the archive and packs them all anew, into the file ARCHIVE.repack beside it; the result has the very bytes that `dva pack` gives for a folder with these files. If it is not smaller than the old file, it is thrown away, unless it was asked for with `--for-reading`. Then every file is built from both archives and compared; the new file takes the name of the old one in one step (`rename`). So a program that waits for the exclusive `flock` of an archive must look, once it has it, whether the open file still has this name, and open it again if not. The programs before version 8 do not look. For them the old file, once it has no name any more and before its lock ends, gets the bytes `DVAgone` and a line feed in place of its mark, and they refuse it. If the old file still has another name (a hard link), it stays as it is.
- With `--keep-inner` no file inside a release is taken apart: it is kept like any other binary file, and there are no originals inside. Archives of both kinds have the same format, and one archive may hold both kinds of releases.
- A reader takes a shared `flock`, a writer an exclusive one.

## 12. Original files
### 12.1. The list
The piece behind the reference from the root is a zstd frame. Inside: `v` number of original files N; `v` number of frames of recipes F; `v` number of separate contents B. Then:
- N times: name up to a zero byte; `v` c. c = 0: there is no unpacked release. Otherwise the lowest bit of c − 1 = 1: this is an **original inside**: not a file of the folder, but a packed file that was found in one of the releases (part 5); the commit of the release has the number ((c − 1) >> 1, read as a `z`) + e, where e = the number of the last commit named in this list + 1 (at first 0).
  - The name of a file of the folder is its path inside the folder, bytes as they are; these names do not repeat; there are no empty parts, no `.` and `..`, and no `/` at the start: a program that writes files must check this.
  - The name of an original inside is its path in the release. It may repeat. A program that lists or restores the folder leaves such originals out.
- F times: `v` number of original files in the frame, above 0; `z` place of the frame minus the end of the previous one (at first minus 0); `v` length of the frame. Files are distributed over the frames in the order of the list;
- B times: `z` place of the content minus the end of the previous content (of the last frame of recipes for the first one, 0 if there is none); `v` length in the archive; `v` real length; 4 bytes CRC-32 of the real content (always present). They are numbered from 0 in the order of the files: the first number of a file (12.2) is never smaller than that of the file before it, and a recipe uses only contents from its own first number up to, not including, the first number of the next file. One that no recipe asks for is not an error. Lengths equal: bytes as they are. Length in the archive smaller: one zstd frame with content size and checksum. It is never larger.

The list holds the files of the first packing in an order of its own and after them the added ones in the order of their addition.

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

The guess: a copy of the sample. If a path is given: full = start of the path + path; set the field 0..99 to zeros; if byte 345 is not zero, set 345..499 to zeros; if full is longer than 100, find in it the first slash at a place not before (length − 101), and if that place is between 1 and 155, put what stands before it into the field at 345 (only these bytes; nothing else in the field changes) and let full be what stands after it; put the first 100 bytes of full into the field at 0. Then **write the number** length of the body into the field at 124 (12 bytes); then the **sum** of the guess into the field at 148 (8 bytes).

Sum = the sum of all bytes of the header, with 148..155 counted as spaces.

To write a number x into a field of n bytes: d = how many bytes from the start of the field are, without interruption, spaces or digits 0-7; while d > 0 and byte d − 1 is a space, decrease d. If d = 0: for n = 8, d = 6 and bytes 6, 7 = `00 20` (hexadecimal); for n = 12, d = 11 and byte 11 = `00`. If the first byte of the field is now a space, it is a field with spaces. Write x in octal digits into bytes d−1 … 0 (extra high digits are lost); in front stand zeros, or spaces in a field with spaces (the last digit is always there). The other bytes of the field do not change.

Corrections: `NUM`: `v` k; k >> 1 times: `v` gap from the end of the previous replacement (at first from 0), `v` n, n bytes from `HEAD` to this place. If k is odd, take 8 more bytes from `HEAD` into the field 148; otherwise write the sum of the header as corrected by now into it, by the same rule for a field of 8 bytes, starting from what the field holds at that moment.

The finished header becomes the sample. If a path was given: name from the header = field 0..99 up to a zero byte, and if 257..262 = `ustar` and a zero, and byte 345 is not zero, then the field 345..499 up to a zero byte and `/` stand before it; if the name ends with the path, start of the path = what stands before it. Otherwise the start of the path does not change.

### 12.5a. zip (.whl, .zip)
Start of the zip = the place where the output of this node began. `NUM`: `v` number of records n. Records in the order of their places in the file, `NUM`: `v` e: type = e and 3 (1: content = a file of the release, 2: content = a node; 0 and 3 = the archive is damaged); flag 4: compressed with deflate; flag 8: "fill in the numbers". e is below 16. Then for the record:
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
- A file counts as binary if it has 4096 bytes or more and a zero byte among the first 8000. Similar ones are found by content: a file is cut into chunks of about 64 bytes where the content itself says so, and the hashes of an eighth of the chunks are compared. Bases are chosen so that the sum of sizes is smallest with a limited length of the chain, 12 steps (2 before version 9), and every step has its price, 0.3% of the size of the file, because it takes time to read. A binary file that no base helped, and on which no other rests, lies with the texts (part 5a).
- Every recipe is checked by rebuilding the file before it is written. If the result differs, the file is kept as it is: a recipe of one node of kind 3.
- A file of a release whose name ends with .tar.gz or .tgz, of 16384 bytes or more, becomes an original inside if everything in it can be repeated.

## 13. Archives of the version before (DVA6)
The mark at the start has `36` in place of `37`. What decides is the root: if its first number is 72 or more, the root and everything it leads to is of the version before. (A file whose first addition was cut off may still have the old mark and a new root.) After an addition the archive is a DVA7 archive; the frames of the first packing stay as they were. The differences:
- Root: `v` the number of 72 or more that has just been looked at (a note, skip it); `v` P; then item 6 as in part 3, where list 3 is always empty (it was meant for tags); a reference to names, in the chain of places, always of length 0 and with CRC 0; the reference to the list of originals. Items 1, 2, 3 and 5 of part 3 and Q are not there: all trees are written the first way.
- Seal: 40 bytes right behind the root: `44 56 41 36 45 4E 44 0A` and a SHA-256. It is taken over the file from place 0 up to the hash itself, these eight bytes included, but the state record that is not the current one counts as 32 zero bytes, whatever stands there. What lies behind the seal is no error here either: an addition that was cut off before its first state record was written leaves such bytes.
- Binary files: only the case `28` of part 5, and the base is always a binary file.
- List of originals: after F and B one more number, `v` place of the first frame of recipes. N times: name; `v` number of the commit plus 1 (0: no release). F times: `v` number of files, `v` length; the frames lie one after another. B times: `v` length in the archive, `v` real length, 4 bytes CRC-32; the contents lie one after another right behind the last frame of recipes. There are no originals inside.
