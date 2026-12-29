#!/usr/bin/env python3
"""A reader of DVA6 archives, written from FORMAT.md alone.

    reader.py ARCHIVE --lib librecompress.so             check everything
    reader.py ARCHIVE --lib librecompress.so --out DIR   the same, and write the
                                                         original files into DIR

It needs Python 3, the system's libzstd.so.1 and a library that repeats deflate
streams (preflate-rs 0.7.6 behind a small C interface).  Numbers in brackets,
like (12.4), are the parts of FORMAT.md.

One line of totals goes to the standard output, a line for every error to the
standard error.  The exit code is 0 if there are no errors and 1 otherwise.
"""
import argparse
import bisect
import collections
import ctypes
import fcntl
import hashlib
import mmap
import os
import resource
import struct
import sys
import zlib

COMMIT, TREE, BLOB, TAG, TEXT = range(5)
KIND_NAMES = (b"commit", b"tree", b"blob", b"tag")
MODE_TREE, MODE_SUBMODULE = 0o40000, 0o160000
MAGIC = bytes.fromhex("44564136 0D0A1A0A")
SEAL = bytes.fromhex("44564136 454E440A")
DATA_START = 72


class Damaged(Exception):
    """The archive does not follow the format."""


# Absurd numbers in a damaged archive may also end in one of the last two.
FAILURES = (Damaged, MemoryError, OverflowError)


def need(condition, message):
    if not condition:
        raise Damaged(message)


# ---------------------------------------------------------------- the libraries

class Zstd:
    """The few calls of libzstd that a reader needs."""

    def __init__(self, path="libzstd.so.1"):
        lib = ctypes.CDLL(path)
        size, pointer = ctypes.c_size_t, ctypes.c_void_p
        for name, result, arguments in (
                ("ZSTD_createDCtx", pointer, []),
                ("ZSTD_isError", ctypes.c_uint, [size]),
                ("ZSTD_getErrorName", ctypes.c_char_p, [size]),
                ("ZSTD_getFrameContentSize", ctypes.c_ulonglong, [pointer, size]),
                ("ZSTD_findFrameCompressedSize", size, [pointer, size]),
                ("ZSTD_getDictID_fromFrame", ctypes.c_uint, [pointer, size]),
                ("ZSTD_DCtx_refPrefix", size, [pointer, pointer, size]),
                ("ZSTD_decompressDCtx", size, [pointer, pointer, size, pointer, size])):
            function = getattr(lib, name)
            function.restype, function.argtypes = result, arguments
        self.lib = lib
        self.context = lib.ZSTD_createDCtx()

    def unpack(self, data, prefix=None, size=None):
        """Unpack exactly one frame; prefix = content that stands before it (5)."""
        lib = self.lib
        need(len(data) > 5 and data[:4] == b"\x28\xb5\x2f\xfd", "not a zstd frame")
        need(data[4] & 4, "a zstd frame without a checksum")
        length = lib.ZSTD_getFrameContentSize(data, len(data))
        need(length < 1 << 62, "a zstd frame without the size of its content")
        need(size is None or length == size, "a zstd frame of a wrong size")
        need(lib.ZSTD_getDictID_fromFrame(data, len(data)) == 0,
             "a zstd frame with a dictionary")
        need(lib.ZSTD_findFrameCompressedSize(data, len(data)) == len(data),
             "extra bytes after a zstd frame")
        # Set anew every time, so that a prefix never outlives its frame.
        lib.ZSTD_DCtx_refPrefix(self.context, prefix, len(prefix) if prefix else 0)
        out = ctypes.create_string_buffer(max(length, 1))
        got = lib.ZSTD_decompressDCtx(self.context, out, length, data, len(data))
        if lib.ZSTD_isError(got):
            raise Damaged("zstd: " + lib.ZSTD_getErrorName(got).decode())
        need(got == length, "a zstd frame of a wrong size")
        return ctypes.string_at(out, length)


class Recompressor:
    """Plain text and corrections -> the deflate stream (12.4, item 4)."""

    class Piece(ctypes.Structure):
        _fields_ = [("plain", ctypes.c_void_p), ("plain_len", ctypes.c_size_t),
                    ("corr", ctypes.c_void_p), ("corr_len", ctypes.c_size_t)]

    SINK = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_int,
                            ctypes.c_void_p, ctypes.c_size_t)

    def __init__(self, path):
        lib = ctypes.CDLL(os.path.abspath(path))
        lib.rc_quiet.restype, lib.rc_quiet.argtypes = None, []
        lib.rc_join.restype = ctypes.c_int
        lib.rc_join.argtypes = [ctypes.POINTER(self.Piece), ctypes.c_size_t,
                                self.SINK, ctypes.c_void_p]
        lib.rc_quiet()
        self.lib = lib

    def join(self, plain, parts):
        """parts: (length of the plain text or None for "the rest", corrections)."""
        pieces = (self.Piece * len(parts))()
        start = ctypes.cast(plain, ctypes.c_void_p).value
        place = 0
        for piece, (length, corrections) in zip(pieces, parts):
            if length is None:
                length = len(plain) - place
            need(place + length <= len(plain), "parts of a stream beyond its text")
            piece.plain, piece.plain_len = start + place, length
            piece.corr = ctypes.cast(corrections, ctypes.c_void_p).value
            piece.corr_len = len(corrections)
            place += length
        answers = []

        def sink(_context, what, data, length):
            if what == 2:
                answers.append(ctypes.string_at(data, length) if length else b"")

        good = self.lib.rc_join(pieces, len(parts), self.SINK(sink), None)
        need(good == 1 and len(answers) == 1, "a deflate stream cannot be repeated")
        return answers[0]


# ----------------------------------------------------------------- small helpers

class Column:
    """Bytes that are read from the start to the end (notation: part 1)."""
    __slots__ = ("data", "place", "end")

    def __init__(self, data, start=0, end=None):
        self.data, self.place = data, start
        self.end = len(data) if end is None else end

    def more(self):
        return self.place < self.end

    def v(self):
        """An unsigned number of variable length."""
        data, place, end = self.data, self.place, self.end
        value = shift = 0
        while True:
            if place >= end:
                raise Damaged("reading beyond the end of a column")
            byte = data[place]
            place += 1
            value |= (byte & 127) << shift
            if byte < 128:
                break
            shift += 7
            if shift > 63:
                raise Damaged("a number is too long")
        self.place = place
        return value

    def z(self):
        """A signed number."""
        value = self.v()
        return -(value + 1 >> 1) if value & 1 else value >> 1

    def take(self, length):
        start = self.place
        if length > self.end - start:
            raise Damaged("reading beyond the end of a column")
        self.place = start + length
        return self.data[start:start + length]

    def u32(self):
        return int.from_bytes(self.take(4), "little")

    def until(self, byte):
        """The bytes up to this one, which is skipped too."""
        start, stop = self.place, self.data.find(byte, self.place, self.end)
        need(stop >= 0, "a string without its end")
        self.place = stop + 1
        return self.data[start:stop]

    def finish(self):
        need(self.place == self.end, "bytes left over in a column")


def split_columns(content, count):
    """The columns of a frame (4): all the lengths, then the columns."""
    head = Column(content)
    lengths = [head.v() for _ in range(count)]
    columns, place = [], head.place
    for length in lengths:
        columns.append(Column(content, place, place + length))
        place += length
    need(place == len(content), "columns do not fill their frame")
    return columns


class Cache:
    """Keeps the values used last, up to a sum of sizes."""

    def __init__(self, limit):
        self.limit, self.used, self.items = limit, 0, collections.OrderedDict()

    def get(self, key):
        item = self.items.get(key)
        if item is None:
            return None
        self.items.move_to_end(key)
        return item[0]

    def put(self, key, value, size):
        old = self.items.pop(key, None)
        if old:
            self.used -= old[1]
        self.items[key] = (value, size)
        self.used += size
        while self.used > self.limit and len(self.items) > 1:
            self.used -= self.items.popitem(last=False)[1][1]


Frame = collections.namedtuple("Frame", "first count place length")
Original = collections.namedtuple("Original", "name commit")
Content = collections.namedtuple("Content", "place length real crc")


# ------------------------------------------------------------------- the archive

class Archive:
    def __init__(self, path, zstd):
        self.zstd = zstd
        self.file = open(path, "rb")
        fcntl.flock(self.file, fcntl.LOCK_SH)                              # (2)
        need(os.fstat(self.file.fileno()).st_size >= DATA_START + 40,
             "the file is too short")
        self.data = mmap.mmap(self.file.fileno(), 0, access=mmap.ACCESS_READ)
        self.end = len(self.data) - 40                    # where the seal starts
        need(self.data[:8] == MAGIC, "not a DVA6 archive")
        self.read_root()

        self.texts = Cache(256 << 20)       # frames of the text space, unpacked
        self.blobs = Cache(384 << 20)       # contents of files
        self.woven = Cache(128 << 20)       # frames of files: where versions lie
        self.trees = {}                     # number -> entries
        self.raw_trees = {}                 # those kept as they are; never bases (6)
        self.tree_of_commit = {}            # number of a commit -> of its tree
        self.tags = {}                      # number -> lines, with the added 0A
        self.releases = Cache(1 << 20)      # number of a commit -> its files
        self.bad_blobs = set()
        self.by_sha = {}

    # ........................................................ start, root, pages

    def seal_is_right(self):
        if self.data[self.end:self.end + 8] != SEAL:
            return False
        digest, place, stop = hashlib.sha256(), 0, self.end + 8
        while place < stop:
            step = min(stop - place, 1 << 20)
            digest.update(self.data[place:place + step])
            place += step
        return digest.digest() == self.data[stop:]

    def piece(self, place, length):
        need(DATA_START <= place and place + length <= self.end,
             "a reference leads out of the archive")
        return self.data[place:place + length]

    def referred(self, reference, what):
        place, length, crc = reference
        data = self.piece(place, length)
        need(zlib.crc32(data) == crc, "wrong CRC of " + what)
        return data

    def read_root(self):
        records = []
        for place in (8, 40):                                              # (2)
            record = self.data[place:place + 32]
            generation, root, length, crc, own, zero = struct.unpack("<QQIIII", record)
            if zlib.crc32(record[:24]) == own and zero == 0 and generation > 0:
                records.append((generation, root, length, crc))
        need(records, "neither state record is valid")
        need(len(records) == 1 or records[0][0] != records[1][0],
             "two state records of one generation")
        root = Column(self.referred(max(records)[1:], "the root"))

        previous_end = 0

        def reference():                                                   # (3)
            nonlocal previous_end
            place = previous_end + root.z()
            length = root.v()
            previous_end = place + length
            return place, length, root.u32()

        root.v()                                   # a note for the writing program
        self.first_binary = root.v()                                       # P
        pages = []
        for kind in range(5):
            end = 0
            for _ in range(root.v()):
                first = end + root.v()
                end = first + root.v()
                pages.append((kind, first, end, reference()))
        names, originals = reference(), reference()
        root.finish()

        self.frames = [[] for _ in range(5)]
        for kind, first, end, where in pages:
            self.read_page(kind, first, end, self.referred(where, "a page"))
        self.starts = [[frame.first for frame in frames] for frames in self.frames]
        self.names = self.referred(names, "the names") if names[1] else None
        self.originals = self.referred(originals, "the list of original files")

    def read_page(self, kind, number, end, data):
        page, place = Column(data), 0
        need(page.more(), "an empty page")
        while page.more():
            first = number + page.v()
            count = page.v()
            length = page.v()
            place += page.z()
            number = first + count
            need(count > 0, "an empty frame")
            self.frames[kind].append(Frame(first, count, place, length))
            if kind == TEXT:
                need(length <= count, "a frame of text is too long")
                tail = 4 if length == count else 0                         # (4a)
            else:
                tail = 20 * count
                if kind == BLOB:
                    need(number <= self.first_binary
                         or first >= self.first_binary and count == 1,
                         "a frame of files lies on both sides of P or is not single")
            need(DATA_START <= place and place + length + tail <= self.end,
                 "a frame lies outside of the archive")
            place += length + tail
        need(number == end, "a page does not end where the root says")

    def frame_of(self, kind, number):
        """The index of the frame that holds this number."""
        index = bisect.bisect_right(self.starts[kind], number) - 1
        if index >= 0:
            frame = self.frames[kind][index]
            if number < frame.first + frame.count:
                return index
        raise Damaged("a reference to %s %d, which does not exist"
                      % ("place" if kind == TEXT else KIND_NAMES[kind].decode(), number))

    def sha(self, kind, number):
        frame = self.frames[kind][self.frame_of(kind, number)]
        place = frame.place + frame.length + 20 * (number - frame.first)
        return self.data[place:place + 20]

    def number_by_sha(self, kind, sha):
        """Only objects kept as they are need this search (6, 7)."""
        if kind not in self.by_sha:
            self.by_sha[kind] = {
                self.sha(kind, number): number
                for frame in self.frames[kind]
                for number in range(frame.first, frame.first + frame.count)}
        need(sha in self.by_sha[kind], "a reference to an unknown SHA-1")
        return self.by_sha[kind][sha]

    # ........................................... trees, commits and tags: a frame
    # Each function yields (number, bytes of the object) in order and remembers
    # what later objects and the walk through a release need.

    def read_trees(self, frame):                                           # (6)
        head, op, ref, name = columns = split_columns(
            self.zstd.unpack(self.piece(frame.place, frame.length)), 4)
        last = {TREE: 0, BLOB: 0}
        for number in range(frame.first, frame.first + frame.count):
            distance, c = head.v(), head.v()
            if c & 1:
                need(distance == 0, "a tree kept as it is has a base")
                yield number, name.take(c >> 1)
                continue
            old = []
            if distance:
                old = self.trees.get(number - distance)
                need(old is not None, "a tree without its base")
            # An entry: "mode name\0" with SHA-1, kind of the target, its number.
            entries, place = [], 0
            for _ in range(c >> 1):
                copy, sort = divmod(op.v(), 3)
                need(place + copy + (sort != 2) <= len(old), "an edit beyond a tree")
                entries += old[place:place + copy]
                place += copy
                if sort == 0:
                    text, kind, target = old[place]
                    need(kind is not None, "a new reference for a submodule")
                    target += ref.z()
                    entries.append((text[:-20] + self.sha(kind, target), kind, target))
                    place += 1
                elif sort == 1:
                    place += 1
                else:
                    text = name.until(b"\0") + b"\0"
                    kind = target_kind(text)
                    if kind is None:
                        entries.append((text + name.take(20), None, None))
                    else:
                        last[kind] = target = last[kind] + ref.z()
                        entries.append((text + self.sha(kind, target), kind, target))
            entries += old[place:]
            self.trees[number] = entries
            yield number, b"".join([entry[0] for entry in entries])
        for column in columns:
            column.finish()

    def read_commits(self, frame):                                         # (7)
        head, tree, parent, who, time, people, text = columns = split_columns(
            self.zstd.unpack(self.piece(frame.place, frame.length)), 7)
        last_tree = last_time = 0
        known = []

        def person():
            w = who.v()
            if w == 0:
                known.append(people.until(b"\n"))
            need(w <= len(known), "an unknown person")
            return known[w - 1]

        for number in range(frame.first, frame.first + frame.count):
            f = head.v()
            if f & 1:
                yield number, text.take(f >> 1)
                continue
            last_tree += tree.z()
            self.tree_of_commit[number] = last_tree
            lines = [b"tree %s\n" % self.sha(TREE, last_tree).hex().encode()]
            for _ in range(f >> 2):
                lines.append(b"parent %s\n"
                             % self.sha(COMMIT, number - parent.v()).hex().encode())
            author = person()
            last_time += time.z()
            when = b"%d %+05d\n" % (last_time, time.z())
            lines.append(b"author %s %s" % (author, when))
            if not f & 2:
                author = person()
                moment = last_time + time.z()
                when = b"%d %+05d\n" % (moment, time.z())
            lines.append(b"committer %s %s" % (author, when))
            lines.append(text.until(b"\0"))
            yield number, b"".join(lines)
        for column in columns:
            column.finish()

    def read_tags(self, frame):                                            # (5b)
        head, keep, delete, insert, trim, text = columns = split_columns(
            self.zstd.unpack(self.piece(frame.place, frame.length)), 6)
        for number in range(frame.first, frame.first + frame.count):
            distance, c = head.v(), head.v()
            old = []
            if distance:
                old = self.tags.get(number - distance)
                need(old is not None, "a tag without its base")
            lines, place = [], 0
            for _ in range(c >> 1):
                k, m, i = keep.v(), delete.v(), insert.v()
                p, s = (trim.v(), trim.v()) if m and i else (0, 0)
                need(place + k + m <= len(old), "an edit beyond a tag")
                lines += old[place:place + k]
                skipped = old[place + k:place + k + m]
                place += k + m
                new = [text.until(b"\n") + b"\n" for _ in range(i)]
                if p:
                    need(p < len(skipped[0]), "a wrong trim of a line")
                    new[0] = skipped[0][:p] + new[0]
                if s:
                    need(s <= len(skipped[-1]), "a wrong trim of a line")
                    new[-1] = new[-1][:-1] + skipped[-1][-s:]
                lines += new
            lines += old[place:]
            self.tags[number] = lines
            content = b"".join(lines)
            if c & 1:
                need(content, "the last 0A of an empty tag")
                content = content[:-1]
            yield number, content
        for column in columns:
            column.finish()

    # ..................................................................... files

    def text_frame(self, index):                                           # (4a)
        text = self.texts.get(index)
        if text is None:
            frame = self.frames[TEXT][index]
            data = self.piece(frame.place, frame.length)
            if frame.length < frame.count:
                text = self.zstd.unpack(data, size=frame.count)
            else:
                text = data
                crc = self.piece(frame.place + frame.length, 4)
                need(zlib.crc32(text) == int.from_bytes(crc, "little"),
                     "wrong CRC of a frame of text")
            self.texts.put(index, text, len(text))
        return text

    def text_range(self, start, stop, pieces):
        while start < stop:
            index = self.frame_of(TEXT, start)
            frame = self.frames[TEXT][index]
            end = min(stop, frame.first + frame.count)
            pieces.append(self.text_frame(index)[start - frame.first:end - frame.first])
            start = end

    def woven_frame(self, index):
        """For every file of the frame: [start, end, start, end...] in the text
        space, with neighbours joined (5a)."""
        versions = self.woven.get(index)
        if versions is not None:
            return versions
        frame = self.frames[BLOB][index]
        base, fam, part, sets_, run, len_ = columns = split_columns(
            self.zstd.unpack(self.piece(frame.place, frame.length)), 6)
        groups = []                      # where this frame goes on in each group
        place = 0
        while base.more():
            place += base.v()
            groups.append(place)
        versions = []
        while fam.more():
            count, group_count, set_count = fam.v(), fam.v(), fam.v()
            set_bytes, run_bytes, len_bytes = fam.v(), fam.v(), fam.v()
            need(count > 0, "a family without versions")
            need(len(versions) + count <= frame.count, "too many versions in a frame")
            ranges = [[] for _ in range(count)]
            versions += ranges

            pointers, ends = [], []
            group = -1
            for _ in range(group_count):
                group += part.v() + 1
                need(group < len(groups), "an unknown group")
                pointers.append(groups[group])
                groups[group] += part.v()
                ends.append(groups[group])

            stop = sets_.place + set_bytes
            sets = []
            for _ in range(set_count):
                group = sets_.v()
                need(group < group_count, "an unknown group of a family")
                members, a = [], sets_.v()
                while True:
                    need(a < count, "a set beyond the versions of its family")
                    k = sets_.v()
                    if k == 0:
                        members += ranges[a:]
                        break
                    need(a + k <= count, "a set beyond the versions of its family")
                    members += ranges[a:a + k]
                    w = sets_.v()
                    if w == 0:
                        break
                    a += k + w
                sets.append((group, members))
            need(sets_.place == stop, "the sets of a family do not fit their length")

            run_stop, len_stop = run.place + run_bytes, len_.place + len_bytes
            need(run_stop <= run.end, "blocks beyond their column")
            frame_ends = [0] * group_count         # of the frame of text being read
            while run.place < run_stop:
                number, length = run.v(), len_.v()
                need(number < set_count, "an unknown set")
                need(length > 0, "an empty block")
                group, members = sets[number]
                start = pointers[group]
                pointers[group] = end = start + length
                if end > frame_ends[group]:
                    text = self.frames[TEXT][self.frame_of(TEXT, start)]
                    frame_ends[group] = text.first + text.count
                    need(end <= frame_ends[group], "a block lies in two frames")
                for member in members:
                    if member and member[-1] == start:
                        member[-1] = end
                    else:
                        member += (start, end)
            need(run.place == run_stop and len_.place == len_stop,
                 "the blocks of a family do not fit their length")
            need(pointers == ends, "the blocks of a family do not fill its groups")
        need(len(versions) == frame.count, "too few versions in a frame")
        for column in columns:
            column.finish()
        self.woven.put(index, versions, sum(64 + 40 * len(v) for v in versions))
        return versions

    def blob(self, number):
        """The content of a file; its SHA-1 is checked elsewhere."""
        content = self.blobs.get(number)
        if content is not None:
            return content
        need(number not in self.bad_blobs, "a file that is damaged")
        index = self.frame_of(BLOB, number)
        if number < self.first_binary:
            version = self.woven_frame(index)[number - self.frames[BLOB][index].first]
            pieces = []
            for i in range(0, len(version), 2):
                self.text_range(version[i], version[i + 1], pieces)
            content = b"".join(pieces)
        else:                                                              # (5)
            chain = []                            # from this file down to a known one
            while content is None:
                frame = self.frames[BLOB][self.frame_of(BLOB, number)]
                data = Column(self.piece(frame.place, frame.length))
                distance = data.v()
                chain.append((number, data.take(data.end - data.place), distance))
                if distance == 0:
                    break
                number -= distance
                need(number >= self.first_binary, "the base of a file is not binary")
                content = self.blobs.get(number)
            while chain:
                number, data, distance = chain.pop()
                content = self.zstd.unpack(data, prefix=content if distance else None)
                if chain:
                    self.blobs.put(number, content, len(content))
        self.blobs.put(number, content, len(content))
        return content

    # .................................................................. releases

    def release(self, commit):
        """The files of a release (12.5): a list of (path, number of the file)."""
        files = self.releases.get(commit)
        if files is not None:
            return files
        need(commit in self.tree_of_commit, "a release without its commit")
        files = []
        stack = [(b"", iter(self.tree_entries(self.tree_of_commit[commit])))]
        while stack:
            path, entries = stack[-1]
            for text, kind, target in entries:
                name = path + text[text.index(b" ") + 1:-21]
                if kind == TREE:
                    need(len(stack) < 4096, "directories are too deep")
                    stack.append((name + b"/", iter(self.tree_entries(target))))
                    break
                if kind == BLOB:
                    files.append((name, target))
            else:
                stack.pop()
        self.releases.put(commit, files, 200 * len(files))
        return files

    def tree_entries(self, number):
        entries = self.trees.get(number)
        if entries is None:
            need(number in self.raw_trees, "a tree that is missing or damaged")
            raw, entries = Column(self.raw_trees[number]), []
            while raw.more():
                text = raw.until(b"\0") + b"\0"
                kind, sha = target_kind(text), raw.take(20)
                entries.append((text + sha, kind,
                                kind and self.number_by_sha(kind, sha)))
        return entries


def target_kind(entry):
    """TREE, BLOB or None for a submodule, from "mode name\\0" (6)."""
    try:
        mode = int(entry[:entry.index(b" ")], 8)
    except ValueError:
        raise Damaged("an entry of a tree without its mode") from None
    return {MODE_TREE: TREE, MODE_SUBMODULE: None}.get(mode, BLOB)


# ---------------------------------------------------------------- original files

def write_number(header, start, size, value):
    """Write a number into a field of a tar header as the field is used to (12.5)."""
    d = 0
    while d < size and header[start + d] in b" 01234567":
        d += 1
    while d > 0 and header[start + d - 1] == 0x20:
        d -= 1
    if d == 0:
        d = 6 if size == 8 else 11
        header[start + d:start + size] = b"\0 " if size == 8 else b"\0"
    digits = b"%o" % value
    fill = b" " if header[start] == 0x20 else b"0"
    header[start:start + d] = digits.rjust(d, fill)[-d:]


def write_sum(header):
    write_number(header, 148, 8, sum(header) - sum(header[148:156]) + 8 * 0x20)


class Recipe:
    """Rebuilds one original file from its recipe (12.2-12.5a)."""

    def __init__(self, archive, recompressor, columns, commit, content):
        self.archive, self.recompressor = archive, recompressor
        self.num, self.head, self.text, self.bin = columns
        self.commit = commit
        self.content = content                # number within the file -> its bytes

    def build(self):
        result = self.node(1)
        for column in (self.num, self.head, self.text, self.bin):
            column.finish()
        return result

    def node(self, depth):                                                 # (12.3)
        need(depth <= 4, "nodes are nested too deep")
        kind = self.num.v()
        if kind == 0:
            return self.text.take(self.num.v())
        if kind == 1:
            return self.gzip(depth)
        if kind == 2:
            return self.tar(depth)
        if kind == 3:
            return self.content(self.num.v())
        if kind == 4:
            return self.bin.take(self.num.v())
        if kind == 5:
            return self.zip(depth)
        raise Damaged("an unknown kind of a node")

    def file(self, number):
        """(path, content) of a file of the release."""
        need(self.commit > 0, "a recipe needs a release and has none")
        files = self.archive.release(self.commit - 1)
        need(0 <= number < len(files), "a file that the release does not have")
        path, blob = files[number]
        return path, self.archive.blob(blob)

    def stream_parts(self):                                         # (12.4, item 2)
        count = self.num.v()
        need(count > 0, "a stream without parts")
        parts = []
        for i in range(count):
            length = self.num.v() if i < count - 1 else None
            parts.append((length, self.bin.take(self.num.v())))
        return parts

    def gzip(self, depth):                                                 # (12.4)
        header = self.head.take(self.num.v())
        parts = self.stream_parts()
        plain = self.node(depth + 1)
        out = [header, self.recompressor.join(plain, parts)]
        x = self.num.v()
        if x & 1:
            out.append(struct.pack("<II", zlib.crc32(plain), len(plain) & 0xFFFFFFFF))
        out.append(self.bin.take(x >> 1))
        return b"".join(out)

    def tar(self, depth):                                                  # (12.5)
        sample, prefix, next_file = bytes(512), b"", 0
        out = []
        while True:
            e = self.num.v()
            need(e <= 7 and e != 4, "an unknown record of a tar")
            sort = e & 3
            if sort == 0:
                break
            path, body = None, b""
            if sort == 1:
                number = next_file + self.num.z()
                next_file = number + 1
                path, body = self.file(number)
                length = len(body)
            else:
                length = self.num.v() if sort == 2 else 0
            sample, prefix = self.tar_header(sample, prefix, path, length)
            if sort == 2:
                body = self.node(depth + 1)
                need(len(body) == length, "a body of a tar has a wrong length")
            out += (sample, body)
            padding = -length % 512
            out.append(self.bin.take(padding) if e & 4 else bytes(padding))
        zeros = self.num.v()
        out.append(bytes(zeros))
        out.append(self.bin.take(self.num.v()))
        return b"".join(out)

    def tar_header(self, sample, prefix, path, length):
        """The next header and the new start of the path."""
        header = bytearray(sample)
        if path is not None:
            full = prefix + path
            header[0:100] = bytes(100)
            if header[345]:
                header[345:500] = bytes(155)
            if len(full) > 100:
                slash = full.find(b"/", len(full) - 101)
                if 1 <= slash <= 155:
                    header[345:345 + slash] = full[:slash]
                    full = full[slash + 1:]
            full = full[:100]
            header[0:len(full)] = full
        write_number(header, 124, 12, length)
        write_sum(header)

        k, place = self.num.v(), 0
        for _ in range(k >> 1):
            place += self.num.v()
            size = self.num.v()
            need(place + size <= 512, "a correction beyond a header")
            header[place:place + size] = self.head.take(size)
            place += size
        if k & 1:
            header[148:156] = self.head.take(8)
        else:
            write_sum(header)

        if path is not None:
            name = bytes(header[0:100]).split(b"\0")[0]
            if header[257:263] == b"ustar\0" and header[345]:
                name = bytes(header[345:500]).split(b"\0")[0] + b"/" + name
            if name.endswith(path):
                prefix = name[:len(name) - len(path)]
        return bytes(header), prefix

    def zip(self, depth):                                                  # (12.5a)
        out, position, next_file, records = [], 0, 0, []
        for _ in range(self.num.v()):
            e = self.num.v()
            sort = e & 3
            need(e < 16 and sort in (1, 2), "an unknown record of a zip")
            before = bytearray(self.head.take(self.num.v()))
            local = None
            if e & 8:
                local = len(before) - self.num.v()
                need(0 <= local <= len(before) - 30, "a wrong length of a local header")
            parts = self.stream_parts() if e & 4 else None
            if sort == 1:
                number = next_file + self.num.z()
                next_file = number + 1
                content = self.file(number)[1]
            else:
                content = self.node(depth + 1)
            data = self.recompressor.join(content, parts) if parts else content
            if local is None:
                records.append(None)
            else:
                numbers = struct.pack("<III", zlib.crc32(content),
                                      len(data) & 0xFFFFFFFF, len(content) & 0xFFFFFFFF)
                before[local + 14:local + 26] = numbers
                records.append((numbers, position + local & 0xFFFFFFFF))
            out += (before, data)
            position += len(before) + len(data)
        tail = bytearray(self.head.take(self.num.v()))
        place = 0
        for record in records:
            k = self.num.v()
            if k:
                need(record, "numbers for a record that has none")
                place += k - 1
                need(place + 46 <= len(tail), "an entry beyond the end of a zip")
                tail[place + 16:place + 28] = record[0]
                tail[place + 42:place + 46] = struct.pack("<I", record[1])
        out.append(tail)
        return b"".join(out)


# --------------------------------------------------------------- the whole check

class Check:
    def __init__(self, archive, recompressor, out):
        self.archive, self.recompressor, self.out = archive, recompressor, out
        self.errors = 0
        self.objects = [0] * 4
        self.originals = self.original_bytes = 0

    def error(self, where, reason, count=1):
        self.errors += count
        print("%s: %s" % (where, str(reason) or type(reason).__name__), file=sys.stderr)

    def run(self):
        if not self.archive.seal_is_right():
            self.error("seal", "it is wrong or missing")
        for kind in (TREE, COMMIT, TAG):
            self.check_simple(kind)
        self.check_blobs()
        try:
            self.check_names()
        except FAILURES as reason:
            self.error("names", reason)
        try:
            self.check_originals()
        except FAILURES as reason:
            self.error("original files", reason)

    def check_sha(self, kind, number, content):
        digest = hashlib.sha1(b"%s %d\0" % (KIND_NAMES[kind], len(content)))
        digest.update(content)
        need(digest.digest() == self.archive.sha(kind, number), "wrong SHA-1")
        self.objects[kind] += 1

    def check_simple(self, kind):
        """Trees, commits, tags: a frame is read whole, in order."""
        archive = self.archive
        reader = {TREE: archive.read_trees, COMMIT: archive.read_commits,
                  TAG: archive.read_tags}[kind]
        for frame in archive.frames[kind]:
            done = 0
            try:
                for number, content in reader(frame):
                    done += 1
                    try:
                        self.check_sha(kind, number, content)
                    except Damaged as reason:
                        self.error("%s %d" % (KIND_NAMES[kind].decode(), number), reason)
                        if kind == TREE:
                            archive.trees.pop(number, None)
                        continue
                    if kind == TREE:
                        if number not in archive.trees:
                            archive.raw_trees[number] = content
                    elif kind == COMMIT and number not in archive.tree_of_commit:
                        need(content[:5] == b"tree ", "a commit without its tree")
                        archive.tree_of_commit[number] = archive.number_by_sha(
                            TREE, bytes.fromhex(content[5:45].decode("ascii")))
            except (*FAILURES, ValueError) as reason:
                self.error("%s %d and the rest of its frame"
                           % (KIND_NAMES[kind].decode(), frame.first + done),
                           reason, max(1, frame.count - done))

    def check_blobs(self):
        archive = self.archive
        for index in range(len(archive.frames[TEXT])):
            try:
                archive.text_frame(index)
            except FAILURES as reason:
                self.error("frame %d of the text" % index, reason)
        for frame in archive.frames[BLOB]:
            for number in range(frame.first, frame.first + frame.count):
                try:
                    self.check_sha(BLOB, number, archive.blob(number))
                except FAILURES as reason:
                    self.error("blob %d" % number, reason)
                    archive.bad_blobs.add(number)
                    archive.blobs.items.pop(number, None)

    def check_names(self):                                                 # (8)
        if self.archive.names is None:
            return
        names, seen = Column(self.archive.zstd.unpack(self.archive.names)), set()
        while names.more():
            name = names.until(b"\0")
            kind, number, commit = names.v(), names.v(), names.v()
            need(name not in seen, "a name that repeats")
            seen.add(name)
            need(kind <= TAG, "a name of an unknown kind")
            self.archive.frame_of(kind, number)
            if commit:
                self.archive.frame_of(COMMIT, commit - 1)

    def check_originals(self):                                             # (12.1)
        archive = self.archive
        listing = Column(archive.zstd.unpack(archive.originals))
        file_count, frame_count, content_count = listing.v(), listing.v(), listing.v()
        place = listing.v()
        files, seen = [], set()
        for _ in range(file_count):
            files.append(Original(listing.until(b"\0"), listing.v()))
            need(files[-1].name not in seen, "a name of an original file repeats")
            seen.add(files[-1].name)
        frames = []
        for _ in range(frame_count):
            count, length = listing.v(), listing.v()
            need(count > 0, "a frame of recipes without files")
            frames.append((count, place, length))
            place += length
        need(sum(frame[0] for frame in frames) == file_count,
             "frames of recipes do not cover the original files")
        contents = []
        for _ in range(content_count):
            length, real = listing.v(), listing.v()
            need(length <= real, "a separate content is longer than it should be")
            contents.append(Content(place, length, real, listing.u32()))
            place += length
        listing.finish()

        owners = {}
        position = 0
        for count, start, length in frames:
            batch = files[position:position + count]
            position += count
            try:
                recipes = self.split_recipes(
                    archive.zstd.unpack(archive.piece(start, length)), count)
            except FAILURES as reason:
                self.error("recipes from %s" % show(batch[0].name), reason, count)
                continue
            for original, recipe in zip(batch, recipes):
                try:
                    self.check_original(original, recipe, contents, owners)
                except (*FAILURES, OSError) as reason:
                    self.error(show(original.name), reason)
        for number in range(content_count):
            if number not in owners:
                self.error("separate content %d" % number, "no file needs it")

    @staticmethod
    def split_recipes(data, count):                                        # (12.2)
        table = Column(data)
        rows = [[table.v() for _ in range(6)] for _ in range(count)]
        columns, place = [[] for _ in rows], table.place
        for i in range(2, 5):                      # NUM, HEAD, TEXT of all the files
            for row, own in zip(rows, columns):
                own.append(Column(data, place, place + row[i]))
                place += row[i]
        recipes = []
        for row, own in zip(rows, columns):
            digest = data[place:place + 32]
            own.append(Column(data, place + 32, place + 32 + row[5]))
            place += 32 + row[5]
            recipes.append((row[0], row[1], digest, own))
        need(place == len(data), "columns do not fill their frame of recipes")
        return recipes

    def check_original(self, original, recipe, contents, owners):
        length, first_content, digest, columns = recipe

        def content(k):
            number = first_content + k
            need(number < len(contents), "an unknown separate content")
            need(owners.setdefault(number, original.name) == original.name,
                 "a separate content of another file")
            entry = contents[number]
            data = self.archive.piece(entry.place, entry.length)
            if entry.length < entry.real:
                data = self.archive.zstd.unpack(data, size=entry.real)
            need(zlib.crc32(data) == entry.crc, "wrong CRC of a separate content")
            return data

        name_parts = original.name.split(b"/")
        need(not {b"", b".", b".."} & set(name_parts), "a name that is not allowed")
        if original.commit:
            self.archive.frame_of(COMMIT, original.commit - 1)
        result = Recipe(self.archive, self.recompressor, columns,
                        original.commit, content).build()
        need(len(result) == length, "a wrong length")
        need(hashlib.sha256(result).digest() == digest, "wrong SHA-256")
        if self.out is not None:
            path = os.path.join(self.out, *name_parts)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "xb") as file:
                file.write(result)
        self.originals += 1
        self.original_bytes += length


def show(name):
    return name.decode("utf-8", "backslashreplace")


def main():
    parser = argparse.ArgumentParser(description="Check a DVA6 archive and give "
                                     "the original files back.")
    parser.add_argument("archive")
    parser.add_argument("--lib", required=True, metavar="FILE",
                        help="the library that repeats deflate streams")
    parser.add_argument("--out", metavar="DIR",
                        help="write the original files into this new folder")
    parser.add_argument("--memory", type=int, default=4096, metavar="MIB",
                        help="limit of the address space, 4096 MiB if not given")
    options = parser.parse_args()

    # With a wrong text the deflate library may take memory without end (12.4).
    limit = options.memory << 20
    hard = resource.getrlimit(resource.RLIMIT_AS)[1]
    if hard != resource.RLIM_INFINITY:
        limit = min(limit, hard)
    resource.setrlimit(resource.RLIMIT_AS, (limit, hard))

    recompressor = Recompressor(options.lib)
    try:
        archive = Archive(options.archive, Zstd())
    except (*FAILURES, OSError) as reason:
        print("%s: %s" % (options.archive, reason), file=sys.stderr)
        print("0 objects, 0 original files, 1 error")
        return 1
    out = None
    if options.out is not None:
        out = os.fsencode(options.out)
        try:
            os.mkdir(out)
        except OSError as reason:
            sys.exit("cannot make the folder: %s" % reason)
    check = Check(archive, recompressor, out)
    check.run()
    commits, trees, blobs, tags = check.objects
    print("%d objects (%d commits, %d trees, %d files, %d tags), %d original files "
          "of %d bytes, errors: %d"
          % (sum(check.objects), commits, trees, blobs, tags,
             check.originals, check.original_bytes, check.errors))
    return 1 if check.errors else 0


if __name__ == "__main__":
    sys.exit(main())
