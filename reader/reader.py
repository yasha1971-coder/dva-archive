#!/usr/bin/env python3
"""Reader for DVA7 (and DVA6) archives, written only from FORMAT.md.

    python3 reader.py ARCHIVE --lib librecompress.so [--list] [--out DIR] [--only NAME]

"part N" in the comments is part N of FORMAT.md.
Needs the package zstandard; everything else is the standard library.
"""
import argparse
import ctypes
import fcntl
import hashlib
import mmap
import os
import resource
import struct
import sys
import zlib
from bisect import bisect_right
from collections import OrderedDict

import zstandard

COMMIT, TREE, BLOB = 0, 1, 2
KIND_NAME = (b"commit", b"tree", b"blob")
WOVEN, EDITS, SPACE = 2, 3, 4  # lists 2-4, part 1
MAX_COUNT = 1 << 31            # limits, part 1, "Notation"
MAX_TEXT = 1 << 60
MAX_FILE = 1 << 32


class Damaged(Exception):
    pass


def need(condition, message):
    if not condition:
        raise Damaged(message)


# ---------------------------------------------------------------- numbers, part 1

class Column:
    """A piece of bytes that is read from start to end."""

    def __init__(self, data, start=0, end=None, name="data"):
        self.data, self.at, self.end, self.name = data, start, len(data) if end is None else end, name

    def v(self, limit=1 << 63):
        data, at, end = self.data, self.at, self.end
        value = shift = 0
        while True:
            need(at < end and shift < 63, f"number goes beyond {self.name}")
            byte = data[at]
            at += 1
            value |= (byte & 127) << shift
            if byte < 128:
                break
            shift += 7
        need(value < limit, f"number too large in {self.name}")
        self.at = at
        return value

    def count(self):
        return self.v(MAX_COUNT)

    def z(self):
        return unzigzag(self.v())

    def take(self, n):
        need(0 <= n <= self.end - self.at, f"reading beyond {self.name}")
        self.at += n
        return self.data[self.at - n:self.at]

    def u32(self):
        return struct.unpack("<I", self.take(4))[0]

    def until(self, byte):
        """bytes up to the given one, which is skipped"""
        stop = self.data.find(byte, self.at, self.end)
        need(stop >= 0, f"string without an end in {self.name}")
        text = self.data[self.at:stop]
        self.at = stop + 1
        return text

    def more(self):
        return self.at < self.end

    def finish(self):
        need(self.at == self.end, f"bytes left over in {self.name}")


def unzigzag(x):
    return x >> 1 if x & 1 == 0 else -(x >> 1) - 1


def all_numbers(data, name):
    """a whole column of v numbers at once"""
    out, value, shift = [], 0, 0
    for byte in data:
        if byte < 128:
            out.append(value | byte << shift)
            value = shift = 0
        else:
            value |= (byte & 127) << shift
            shift += 7
            need(shift < 63, f"number too long in {name}")
    need(shift == 0, f"number goes beyond {name}")
    return out


def columns(content, names):
    """part 4: the lengths of all columns, then the columns"""
    head = Column(content, name="column lengths")
    lengths = [head.count() for _ in names.split()]
    out, at = [], head.at
    for name, n in zip(names.split(), lengths):
        need(at + n <= len(content), f"column {name} goes beyond its frame")
        out.append(Column(content, at, at + n, "column " + name))
        at += n
    need(at == len(content), "bytes left over in a frame")
    return out


# ---------------------------------------------------------------- zstd

def unzstd(data, size=None, base=None):
    """One zstd frame with content size and checksum (part 4); base: content that stands before it (part 5)."""
    try:
        head = zstandard.get_frame_parameters(data)
        need(data[:4] == b"\x28\xb5\x2f\xfd", "not an ordinary zstd frame")
        need(head.has_checksum, "zstd frame without a checksum")
        need(head.content_size != zstandard.CONTENTSIZE_UNKNOWN, "zstd frame without a content size")
        need(head.dict_id == 0, "zstd frame with a dictionary ID")
        need(size is None or head.content_size == size, "zstd frame of a wrong content size")
        before = None
        if base is not None and len(base):
            before = zstandard.ZstdCompressionDict(base, dict_type=zstandard.DICT_TYPE_RAWCONTENT)
        reader = zstandard.ZstdDecompressor(dict_data=before, max_window_size=1 << 31)
        content = reader.decompress(data, allow_extra_data=False)
    except zstandard.ZstdError as e:
        raise Damaged(f"zstd: {e}") from None
    need(len(content) == head.content_size, "zstd content of a wrong length")
    return content


class Cache:
    """The values used last, up to a sum of weights."""

    def __init__(self, limit):
        self.limit, self.sum, self.items = limit, 0, OrderedDict()

    def get(self, key):
        item = self.items.get(key)
        if item is None:
            return None
        self.items.move_to_end(key)
        return item[0]

    def put(self, key, value, weight=1):
        old = self.items.pop(key, None)
        if old:
            self.sum -= old[1]
        self.items[key] = (value, weight)
        self.sum += weight
        while self.sum > self.limit and len(self.items) > 1:
            self.sum -= self.items.popitem(last=False)[1][1]
        return value


# ---------------------------------------------------------------- preflate-rs, part 12.4 item 4

class Recompress:
    class Piece(ctypes.Structure):
        _fields_ = [("plain", ctypes.c_void_p), ("plain_len", ctypes.c_size_t),
                    ("corr", ctypes.c_void_p), ("corr_len", ctypes.c_size_t)]

    SINK = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_int32, ctypes.c_void_p, ctypes.c_size_t)

    def __init__(self, path):
        self.lib = ctypes.CDLL(os.path.abspath(path))
        self.lib.rc_quiet()
        self.lib.rc_join.argtypes = [ctypes.POINTER(self.Piece), ctypes.c_size_t, self.SINK, ctypes.c_void_p]
        self.lib.rc_join.restype = ctypes.c_int32

    def join(self, text, parts):
        """parts: (length of the text or None for the rest, corrections)"""
        text = bytes(text)
        start = ctypes.cast(ctypes.c_char_p(text), ctypes.c_void_p).value
        pieces, at = (self.Piece * len(parts))(), 0
        for piece, (n, corrections) in zip(pieces, parts):
            n = len(text) - at if n is None else n
            need(at + n <= len(text), "parts of a stream are longer than its text")
            piece.plain, piece.plain_len = start + at, n
            piece.corr = ctypes.cast(ctypes.c_char_p(corrections), ctypes.c_void_p).value
            piece.corr_len = len(corrections)
            at += n
        out = []

        def sink(_ctx, what, data, n):
            if what == 2:
                out.append(ctypes.string_at(data, n))

        ok = self.lib.rc_join(pieces, len(parts), self.SINK(sink), None)
        need(ok == 1, "the library cannot repeat a deflate stream")
        return b"".join(out)


# ---------------------------------------------------------------- the archive

class Frame:
    __slots__ = ("first", "n", "place", "length", "end")

    def __init__(self, first, n, place, length, end):
        self.first, self.n, self.place, self.length, self.end = first, n, place, length, end


class Archive:
    def __init__(self, path, recompress):
        self.file = open(path, "rb")
        fcntl.flock(self.file, fcntl.LOCK_SH)  # part 2
        self.size = os.fstat(self.file.fileno()).st_size
        need(self.size >= 72, "file too short")  # part 2
        self.map = mmap.mmap(self.file.fileno(), 0, access=mmap.ACCESS_READ)
        self.recompress = recompress
        self.spaces = Cache(1 << 29)     # frames of the text space, bytes
        self.contents = Cache(3 << 29)   # contents of files and originals inside, bytes
        self.parsed = Cache(256)         # frames of lists 0-3
        self.layouts = Cache(1 << 22)    # edited texts, stretches
        self.trees = Cache(1 << 22)      # trees, entries
        self.releases = Cache(1 << 21)   # files of a release
        self.recipes = Cache(1 << 29)    # frames of recipes, bytes
        self.by_sha = {}
        self.read_start()
        self.read_root()
        self.read_pages()
        self.read_originals()

    # ---- parts 2, 3, 13: state record, root, seal

    def read_start(self):
        mark = self.map[:8]
        need(mark in (b"DVA7\r\n\x1a\n", b"DVA6\r\n\x1a\n"), "not a DVA7 or DVA6 archive")
        records = []
        for at in (8, 40):
            raw = self.map[at:at + 32]
            generation, place, length, crc, own, zero = struct.unpack("<QQIIII", raw)
            if own == zlib.crc32(raw[:24]) and zero == 0 and generation > 0:
                records.append((generation, place, length, crc, raw))
        need(records, "no valid state record")
        need(len({r[0] for r in records}) == len(records), "two state records of one generation")
        self.generation, self.root_place, length, crc, self.record = max(records)
        self.other_record = 40 if self.map[8:40] == self.record else 8
        if len(records) == 1 and any(self.map[self.other_record:self.other_record + 32]):
            print("NOTE one state record is neither valid nor empty: torn by an addition that was cut off, or damaged. "
                  "If damaged, this may be an older state of the archive", file=sys.stderr)
        self.root_end = self.root_place + length
        need(72 <= self.root_place and self.root_end <= self.size, "root outside the file")
        self.root = self.map[self.root_place:self.root_end]
        need(zlib.crc32(self.root) == crc, "CRC of the root is wrong")
        self.hole = (0, 0)

    def piece(self, place, length):
        """bytes of the file; everything lies in the parts the seal covers (part 2)"""
        need(place >= 72 and length >= 0 and place + length <= self.root_end, "reference outside the data")
        need(place + length <= self.hole[0] or place >= self.hole[1] or not length or self.hole[0] == self.hole[1],
             "reference into the part between T and T + J")
        return self.map[place:place + length]

    def read_root(self):
        r = Column(self.root, name="the root")
        first = r.v()
        self.old = first >= 72  # part 13
        if self.old:
            self.P = r.count()
            self.Q = None
        else:
            need(first == 7, f"version {first} is not known")
            self.T, self.J = r.v(), r.v()
            need(72 <= self.T and self.T + self.J <= self.root_place, "T or J is wrong")
            self.hole = (self.T, self.T + self.J)
            need(r.v() in (0, 1, 2, 3), "a later version of the format")
            self.P, self.Q = r.count(), r.count()
            r.take(32)  # part 11, a note
        self.last_end = 0

        def reference():
            place = self.last_end + r.z()
            length = r.v()
            self.last_end = place + length
            return place, length, r.u32()

        self.pages = [[], [], [], [], []]
        for which, pages in enumerate(self.pages):
            at = 0
            for _ in range(r.count()):
                begin = at + r.v()
                at = begin + r.v()
                need(at <= (MAX_TEXT if which == SPACE else MAX_COUNT), "a page with numbers that are too large")
                pages.append((begin, at, reference()))
        if self.old:
            need(not self.pages[EDITS], "list 3 is not empty")
            need(reference()[1:] == (0, 0), "names are not empty")
        self.originals_reference = reference()
        r.finish()

    def check_seal(self):
        h = hashlib.sha256()

        def feed(a, b):
            for at in range(a, b, 1 << 24):
                h.update(self.map[at:min(b, at + (1 << 24))])

        seal = self.root_end  # bytes behind the seal are no error
        if self.old:  # part 13
            need(self.map[seal:seal + 8] == b"DVA6END\n", "the mark of the seal is wrong")
            seal += 8
            feed(0, self.other_record)
            h.update(bytes(32))
            feed(self.other_record + 32, seal)
        else:  # part 2
            feed(72, self.T)
            feed(self.T + self.J, self.root_end)
            h.update(self.record)
        need(h.digest() == self.map[seal:seal + 32], "the seal is wrong")

    def checked(self, reference):
        place, length, crc = reference
        data = self.piece(place, length)
        need(zlib.crc32(data) == crc, "a CRC in the root does not match")
        return data

    def read_pages(self):
        self.frames = []
        for which, pages in enumerate(self.pages):
            frames = []
            for begin, end, reference in pages:
                c = Column(self.checked(reference), name=f"a page of list {which}")
                need(c.more(), "empty page")
                at, place, start = begin, 0, True
                while c.more():
                    gap = c.v()
                    need(gap == 0 or not start, "a page does not begin where the root says")
                    start = False
                    at += gap
                    n, length = c.count(), c.v()
                    need(n > 0, "a frame without objects")
                    place += c.z()
                    if which == SPACE:  # part 4a
                        need(length <= n, "a frame of the text space is longer than its text")
                        stop = place + length + (4 if length == n else 0)
                    else:
                        stop = place + length + 20 * n
                    self.piece(place, stop - place)
                    frames.append(Frame(at, n, place, length, stop))
                    if which == WOVEN and at + n > self.P:
                        need(at >= self.P and n == 1, "a frame of list 2 on both sides of P")
                    at, place = at + n, stop
                need(at == end, "a page does not end where the root says")
                if which == EDITS:
                    need(begin >= self.P, "an edited text with a number below P")
            self.frames.append(frames)
        self.starts = [[f.first for f in frames] for frames in self.frames]

    def find(self, which, number):
        i = bisect_right(self.starts[which], number) - 1
        if i >= 0:
            f = self.frames[which][i]
            if number < f.first + f.n:
                return f
        return None

    def frame_of(self, kind, number):
        """(list, frame) of an object"""
        f = self.find(kind, number)
        if f:
            return kind, f
        if kind == BLOB:
            f = self.find(EDITS, number)
            if f:
                return EDITS, f
        raise Damaged(f"{KIND_NAME[kind].decode()} {number} does not exist")

    def sha(self, kind, number):
        _, f = self.frame_of(kind, number)
        at = f.place + f.length + 20 * (number - f.first)
        return self.map[at:at + 20]

    def number_of(self, kind, sha):
        """number by SHA-1, only for objects that are kept as they are (parts 6, 7)"""
        if kind not in self.by_sha:
            index = self.by_sha[kind] = {}
            for which in ((WOVEN, EDITS) if kind == BLOB else (kind,)):
                for f in self.frames[which]:
                    at = f.place + f.length
                    for i in range(f.n):
                        index.setdefault(self.map[at + 20 * i:at + 20 * i + 20], f.first + i)
        need(sha in self.by_sha[kind], f"no {KIND_NAME[kind].decode()} {sha.hex()}")
        return self.by_sha[kind][sha]

    def frame_objects(self, which, f, parse):
        """the parsed objects of a frame of lists 0-3, part 4"""
        got = self.parsed.get((which, f.first))
        if got is None:
            got = parse(f, unzstd(self.piece(f.place, f.length)))
            self.parsed.put((which, f.first), got)
        return got

    def verified(self, kind, number, content):
        """part 9: SHA-1 of the object"""
        h = hashlib.sha1(b"%s %d\0" % (KIND_NAME[kind], len(content)))
        h.update(content)
        need(h.digest() == self.sha(kind, number), f"SHA-1 of {KIND_NAME[kind].decode()} {number} is wrong")
        return content

    # ---- part 4a: the text space

    def space_frame(self, f):
        got = self.spaces.get(f.first)
        if got is None:
            data = self.piece(f.place, f.end - f.place)
            if f.length < f.n:
                got = unzstd(data, f.n)
            else:
                got = data[:f.n]
                need(zlib.crc32(got) == struct.unpack("<I", data[f.n:])[0], "CRC of text is wrong")
            self.spaces.put(f.first, got, f.n)
        return got

    def space_find(self, place):
        f = self.find(SPACE, place)
        need(f, f"place {place} of the text space does not exist")
        return f

    def space_text(self, layout):
        """bytes of a list of stretches (place, length)"""
        out = []
        for place, length in layout:
            while length:
                f = self.space_find(place)
                at = place - f.first
                n = min(length, f.n - at)
                out.append(self.space_frame(f)[at:at + n])
                place += n
                length -= n
        return b"".join(out)

    # ---- part 5a: woven texts. A layout = the stretches of the space that make the text

    def parse_woven(self, f, content):
        BASE, FAM, PART, SET, RUN, LEN = columns(content, "BASE FAM PART SET RUN LEN")
        group_at, place = [], 0
        while BASE.more():
            place += BASE.v()
            group_at.append(place)  # moves on family by family
        layouts = []
        while FAM.more():
            m, q, s, set_bytes, run_bytes, len_bytes = (FAM.count() for _ in range(6))
            need(m > 0, "a family without versions")
            at, stop, g = [], [], -1
            for _ in range(q):
                g += PART.count() + 1
                b = PART.v()
                need(g < len(group_at), "a family in a group that does not exist")
                at.append(group_at[g])
                group_at[g] += b
                stop.append(group_at[g])
            sets_column = Column(SET.take(set_bytes), name="SET of a family")
            sets = [self.parse_set(sets_column, m, q) for _ in range(s)]
            sets_column.finish()
            runs = all_numbers(RUN.take(run_bytes), "RUN of a family")
            lengths = all_numbers(LEN.take(len_bytes), "LEN of a family")
            need(len(runs) == len(lengths), "RUN and LEN of a family differ")
            versions = [[] for _ in range(m)]
            low, high = [0] * q, [0] * q  # frame of the space where the last block of a group was
            for number, length in zip(runs, lengths):
                need(number < s and length > 0, "a wrong block")
                group, ranges = sets[number]
                place = at[group]
                end = at[group] = place + length
                if not (low[group] <= place and end <= high[group]):
                    frame = self.space_find(place)
                    low[group], high[group] = frame.first, frame.first + frame.n
                    need(end <= high[group], "a block in two frames of the text space")
                for a, b in ranges:
                    for t in range(a, b):
                        add_stretch(versions[t], place, length)
            need(at == stop, "the blocks of a family do not fill its pieces")
            layouts += versions
        for c in (PART, SET, RUN, LEN):
            c.finish()
        need(len(layouts) == f.n, "the families do not hold all objects of the frame")
        return layouts

    @staticmethod
    def parse_set(c, m, q):
        group = c.count()
        need(group < q, "a set in a group that does not exist")
        a, ranges = c.count(), []
        while True:
            need(a < m, "a set with a version that does not exist")
            k = c.count()
            if k == 0:
                ranges.append((a, m))
                break
            need(a + k <= m, "a set with a version that does not exist")
            ranges.append((a, a + k))
            w = c.count()
            if w == 0:
                break
            a += k + w
        return group, ranges

    # ---- part 5b: edits

    def parse_edits(self, f, content):
        HEAD, KEEP, DEL, INS, START = columns(content, "HEAD KEEP DEL INS START")
        place, objects = START.v(MAX_TEXT), []
        for _ in range(f.n):
            d, count = HEAD.count(), HEAD.count()
            edits = []
            for _ in range(count):
                k, m, i = KEEP.count(), DEL.count(), INS.count()
                edits.append((k, m, place, i))
                place += i
            objects.append((d, edits))
        for c in (HEAD, KEEP, DEL, INS, START):
            c.finish()
        return objects

    def layout(self, number):
        """stretches of a woven or edited text; the chain of bases is walked without recursion"""
        chain = []
        while True:
            got = self.layouts.get(number)
            if got is not None:
                break
            which, f = self.frame_of(BLOB, number)
            if which == WOVEN:
                need(number < self.P, "the base of an edited text is a binary file")
                got = self.frame_objects(WOVEN, f, self.parse_woven)[number - f.first]
                break
            d, edits = self.frame_objects(EDITS, f, self.parse_edits)[number - f.first]
            chain.append((number, edits))
            if d == 0:
                got = []
                break
            number -= d
        for number, edits in reversed(chain):
            got = apply_edits(got, edits)
            self.layouts.put(number, got, len(got) + 1)
        return got

    # ---- files, parts 5, 5a, 5b

    def blob(self, number):
        got = self.contents.get(number)
        if got is None:
            which, f = self.frame_of(BLOB, number)
            if which == EDITS or number < self.P:
                got = self.space_text(self.layout(number))
            else:
                got = self.binary(number, f)
            self.verified(BLOB, number, got)
            self.contents.put(number, got, len(got) + 100)
        return got

    def binary_head(self, f):
        """d and the rest of the data of a binary file"""
        data = self.piece(f.place, f.length)
        c = Column(data, name="a binary file")
        return c.count(), c

    def binary(self, number, f):
        """part 5"""
        d, c = self.binary_head(f)
        need(c.more(), "a binary file without data")
        case = c.data[c.at]
        if case == 1 and not self.old:
            need(d == 0, "an original inside with a base")
            c.take(1)
            original = c.count()
            c.finish()
            need(original < len(self.originals) and self.originals[original].inside, "not an original inside")
            return self.original(original)
        base = None
        if d:
            need(d <= number, "a base with a number below 0")
            if self.old:
                need(number - d >= self.P, "the base is not a binary file")
            base = self.blob(number - d)
        if case == 0x28:
            return unzstd(c.take(c.end - c.at), base=base)
        need(case == 0 and not self.old, "a binary file of a kind that is not known")
        c.take(1)
        parts = [(c.v(), c.v(), c.v(), c.v()) for _ in range(c.count())]
        need(parts, "a binary file with no parts")
        out = []
        for length, n, f_, g in parts:
            before = None
            if base is None:
                need(f_ == 0 and g == 0, "a part with a piece of a base that does not exist")
            else:
                need(f_ + g <= len(base), "a part goes beyond its base")
                before = memoryview(base)[f_:f_ + g]
            out.append(unzstd(c.take(length), n, before))
        c.finish()
        return b"".join(out)

    # ---- part 6: trees

    def parse_trees(self, f, content):
        """for each tree its bytes, or (d, edits); edit = (copy, type, entry or change)"""
        HEAD, OP, REF, NAME = columns(content, "HEAD OP REF NAME")
        inserted = {TREE: 0, BLOB: 0}  # last numbers
        objects = []

        def insertion(number):
            mode = NAME.until(b" ")
            name = NAME.until(b"\0")
            kind = target(mode)
            if kind == COMMIT:
                return mode, name, kind, NAME.take(20)
            inserted[kind] = number(kind)
            return mode, name, kind, inserted[kind]

        def first_way(kind):
            return inserted[kind] + REF.z()

        def later_way(kind):
            return inserted[kind] + REF.z() + 1

        for i in range(f.n):
            d, c = HEAD.count(), HEAD.count()
            if c & 1:
                need(d == 0, "a tree kept as it is with a base")
                objects.append(NAME.take(c >> 1))
                continue
            edits = []
            later = self.Q is not None and f.first + i >= self.Q
            for _ in range(c >> 1):
                x = OP.count()
                if not later:
                    copy, what = divmod(x, 3)
                    if what == 0:
                        edits.append((copy, "change", REF.z()))
                    elif what == 1:
                        edits.append((copy, "skip", None))
                    else:
                        edits.append((copy, "insert", insertion(first_way)))
                else:
                    copy, what = divmod(x, 4)
                    if what == 1:
                        edits.append((copy, "skip", None))
                    elif what == 2:
                        edits.append((copy, "insert", insertion(later_way)))
                    else:
                        kind = BLOB if what == 0 else TREE
                        inserted[kind] = later_way(kind)
                        edits.append((copy, "new", (kind, inserted[kind])))
            objects.append((d, edits))
        for c in (HEAD, OP, REF, NAME):
            c.finish()
        return objects

    def tree_object(self, number):
        f = self.find(TREE, number)
        need(f, f"tree {number} does not exist")
        return self.frame_objects(TREE, f, self.parse_trees)[number - f.first]

    def tree(self, number):
        """entries (mode, name, kind, number or SHA-1 of a submodule)"""
        chain, start = [], number
        while True:
            got = self.trees.get(number)
            if got is not None:
                break
            what = self.tree_object(number)
            if isinstance(what, bytes):
                need(number == start, "the base is a tree kept as it is")
                got = self.trees.put(number, self.raw_entries(what), 100)
                break
            chain.append((number, what[1]))
            if what[0] == 0:
                got = []
                break
            number -= what[0]
        for number, edits in reversed(chain):
            got = self.edit_tree(got, edits)
            self.trees.put(number, got, len(got) + 1)
        return got

    @staticmethod
    def edit_tree(old, edits):
        out, at = [], 0
        for copy, what, value in edits:
            need(at + copy <= len(old), "an edit beyond the end of a tree")
            out += old[at:at + copy]
            at += copy
            if what == "insert":
                out.append(value)
                continue
            need(at < len(old), "an edit beyond the end of a tree")
            mode, name, kind, number = old[at]
            at += 1
            if what == "change":
                need(kind != COMMIT, "a submodule with a change of its number")
                out.append((mode, name, kind, number + value))
            elif what == "new":
                need(kind == value[0], "an entry of another sort than its edit says")
                out.append((mode, name, kind, value[1]))
        return out + old[at:]

    def raw_entries(self, content):
        c, out = Column(content, name="a tree kept as it is"), []
        while c.more():
            mode, name = c.until(b" "), c.until(b"\0")
            sha, kind = c.take(20), target(mode)
            out.append((mode, name, kind, sha if kind == COMMIT else self.number_of(kind, sha)))
        return out

    def tree_bytes(self, number):
        what = self.tree_object(number)
        if isinstance(what, bytes):
            return what
        return b"".join(b"%s %s\0%s" % (mode, name, ref if kind == COMMIT else self.sha(kind, ref))
                        for mode, name, kind, ref in self.tree(number))

    # ---- part 7: commits

    def parse_commits(self, f, content):
        """for each commit its bytes, or (tree, parents, author, committer, rest)"""
        HEAD, TREES, PARENT, WHO, TIME, PEOPLE, TEXT = columns(content, "HEAD TREE PARENT WHO TIME PEOPLE TEXT")
        tree, time, people, objects = 0, 0, [], []

        def person():
            w = WHO.count()
            if w == 0:
                people.append(PEOPLE.until(b"\n"))
                return people[-1]
            need(w <= len(people), "a person that does not exist")
            return people[w - 1]

        for i in range(f.n):
            head = HEAD.v()
            if head & 1:
                objects.append(TEXT.take(head >> 1))
                continue
            tree += TREES.z()
            parents = [f.first + i - PARENT.count() for _ in range(head >> 2)]
            who = person()
            time += TIME.z()
            author = committer = (who, time, TIME.z())
            if not head & 2:
                who = person()
                when = time + TIME.z()
                committer = (who, when, TIME.z())
            objects.append((tree, parents, author, committer, TEXT.until(b"\0")))
        for c in (HEAD, TREES, PARENT, WHO, TIME, PEOPLE, TEXT):
            c.finish()
        return objects

    def commit_object(self, number):
        f = self.find(COMMIT, number)
        need(f, f"commit {number} does not exist")
        return self.frame_objects(COMMIT, f, self.parse_commits)[number - f.first]

    def commit_bytes(self, number):
        what = self.commit_object(number)
        if isinstance(what, bytes):
            return what
        tree, parents, author, committer, rest = what
        lines = [b"tree " + self.sha(TREE, tree).hex().encode()]
        lines += [b"parent " + self.sha(COMMIT, p).hex().encode() for p in parents]
        for word, (who, when, zone) in ((b"author", author), (b"committer", committer)):
            lines.append(b"%s %s %d %s%04d" % (word, who, when, b"-" if zone < 0 else b"+", abs(zone)))
        return b"\n".join(lines) + b"\n" + rest

    def commit_tree(self, number):
        what = self.commit_object(number)
        if not isinstance(what, bytes):
            return what[0]
        need(what[:5] == b"tree " and what[45:46] == b"\n", "a commit without a tree")
        try:
            sha = bytes.fromhex(what[5:45].decode())
        except ValueError:
            raise Damaged("a commit without a tree") from None
        return self.number_of(TREE, sha)

    def release(self, commit):
        """part 12.5: the files (path, number) of a release in the order of the walk"""
        got = self.releases.get(commit)
        if got is None:
            got = []
            todo = [iter([(None, b"", TREE, self.commit_tree(commit))])]
            paths = [b""]
            while todo:
                entry = next(todo[-1], None)
                if entry is None:
                    todo.pop()
                    paths.pop()
                    continue
                _, name, kind, number = entry
                path = paths[-1] + name
                if kind == TREE:
                    todo.append(iter(self.tree(number)))
                    paths.append(path + b"/" if path else b"")
                elif kind == BLOB:
                    got.append((path, number))
            self.releases.put(commit, got, len(got) + 1)
        return got

    # ---- part 12.1: the list of original files

    def read_originals(self):
        c = Column(unzstd(self.checked(self.originals_reference)), name="the list of originals")
        n, frames, separate = c.count(), c.count(), c.count()
        end = c.v() if self.old else 0  # part 13: place of the first frame of recipes
        self.originals, self.recipe_frames, self.separate = [], [], []
        expected = 0
        for i in range(n):
            o = Original()
            o.name = c.until(b"\0")
            x = c.v()
            o.inside, o.commit = False, None
            if x and self.old:
                o.commit = x - 1
            elif x:
                o.inside = bool((x - 1) & 1)
                o.commit = unzigzag((x - 1) >> 1) + expected
                expected = o.commit + 1
            self.originals.append(o)
        at = 0
        for i in range(frames):
            count = c.count()
            need(count > 0, "a frame of recipes without files")
            place = end if self.old else end + c.z()
            length = c.v()
            end = place + length
            self.piece(place, length)
            self.recipe_frames.append((at, count, place, length))
            for o in self.originals[at:at + count]:
                o.frame = i
            at += count
        need(at == n, "the frames of recipes do not hold all files")
        for _ in range(separate):
            place = end if self.old else end + c.z()
            length, real = c.v(), c.v()
            need(length <= real, "a separate content is longer than its real length")
            end = place + length
            self.piece(place, length)
            self.separate.append((place, length, real, c.u32()))
        c.finish()

    def bad_names(self):
        """names of the files of the folder, part 12.1"""
        seen = set()
        for o in self.originals:
            if not o.inside:
                if o.name in seen:
                    yield f"name {shown(o.name)} repeats"
                seen.add(o.name)
                if not safe_name(o.name):
                    yield f"name {shown(o.name)} is not allowed"

    def separate_content(self, number):
        need(number < len(self.separate), "a separate content that does not exist")
        place, length, real, crc = self.separate[number]
        data = self.piece(place, length)
        if length < real:
            data = unzstd(data, real)
        need(zlib.crc32(data) == crc, f"CRC of separate content {number} is wrong")
        return data

    # ---- part 12.2: recipes

    def recipe(self, number):
        i = self.originals[number].frame
        got = self.recipes.get(i)
        if got is None:
            first, count, place, length = self.recipe_frames[i]
            c = Column(unzstd(self.piece(place, length)), name="a frame of recipes")
            heads = [[c.v(MAX_FILE)] + [c.count() for _ in range(5)] for _ in range(count)]
            parts = [[c.take(head[column]) for head in heads] for column in (2, 3, 4)]
            got = []
            for j, head in enumerate(heads):
                sha = c.take(32)
                got.append(Recipe(head[0], sha, head[1], parts[0][j], parts[1][j], parts[2][j], c.take(head[5])))
            c.finish()
            self.recipes.put(i, got, len(c.data))
        return got[number - self.recipe_frames[i][0]]

    def original(self, number):
        """the bytes of an original file, checked"""
        o = self.originals[number]
        if o.inside:
            got = self.contents.get(("inside", number))
            if got is not None:
                return got
        r = self.recipe(number)
        content = Builder(self, o, r).build()
        need(len(content) == r.length, "wrong length of an original file")
        need(hashlib.sha256(content).digest() == r.sha, "wrong SHA-256 of an original file")
        if o.inside:
            self.contents.put(("inside", number), content, len(content) + 100)
        return content

    # ---- part 10: checks of everything but the original files

    def check_objects(self, problem):
        try:
            self.check_seal()
        except Damaged as e:
            problem(str(e))
        for f in self.frames[EDITS]:
            i = bisect_right(self.starts[WOVEN], f.first + f.n - 1) - 1
            if i >= 0 and self.frames[WOVEN][i].first + self.frames[WOVEN][i].n > f.first:
                problem(f"numbers from {f.first} are in the lists 2 and 3")
        for f in self.frames[SPACE]:
            guard(problem, f"text space from {f.first}", self.space_frame, f)
        for which, kind, get in ((0, COMMIT, self.commit_bytes), (1, TREE, self.tree_bytes),
                                 (WOVEN, BLOB, self.blob), (EDITS, BLOB, self.blob)):
            for f in self.frames[which]:
                for number in range(f.first, f.first + f.n):
                    what = f"{KIND_NAME[kind].decode()} {number}"
                    if kind == BLOB:
                        guard(problem, what, get, number)
                    else:
                        guard(problem, what, lambda n: self.verified(kind, n, get(n)), number)
        for i in range(len(self.separate)):
            guard(problem, f"separate content {i}", self.separate_content, i)
        count = 0
        for i, o in enumerate(self.originals):  # part 12.2: number of the first separate content
            try:
                first = self.recipe(i).first
            except Damaged:
                return  # is reported with the file itself
            if first < count:
                problem(f"separate contents of file {i} begin before those of the file before it")
            count = first
        if count > len(self.separate):
            problem("a file whose separate contents do not exist")


class Original:
    __slots__ = ("name", "commit", "inside", "frame")


class Recipe:
    def __init__(self, length, sha, first, num, head, text, bin_):
        self.length, self.sha, self.first = length, sha, first
        self.num, self.head, self.text, self.bin = num, head, text, bin_


def guard(problem, what, action, *args):
    """runs a check; a problem becomes a line"""
    try:
        return action(*args)
    except Damaged as e:
        problem(f"{what}: {e}")
    except (MemoryError, RecursionError) as e:
        problem(f"{what}: {type(e).__name__}")
    return None


def target(mode):
    """part 6: where an entry points to"""
    try:
        value = int(mode, 8) if mode.isdigit() else None
    except ValueError:
        value = None
    need(value is not None, "a mode that is not octal")
    return {0o40000: TREE, 0o160000: COMMIT}.get(value, BLOB)


def add_stretch(layout, place, length):
    if layout and layout[-1][0] + layout[-1][1] == place:
        layout[-1] = (layout[-1][0], layout[-1][1] + length)
    elif length:
        layout.append((place, length))


def apply_edits(old, edits):
    """part 5b, on stretches instead of bytes"""
    out, i, used = [], 0, 0  # pointer: stretch i, used bytes of it

    def move(n, copy):
        nonlocal i, used
        while n:
            need(i < len(old), "an edit beyond the end of the old text")
            place, length = old[i]
            step = min(n, length - used)
            if copy:
                add_stretch(out, place + used, step)
            n -= step
            used += step
            if used == length:
                i, used = i + 1, 0

    for keep, skip, place, new in edits:
        move(keep, True)
        move(skip, False)
        add_stretch(out, place, new)
    if used:
        move(old[i][1] - used, True)
    for place, length in old[i:]:
        add_stretch(out, place, length)
    return out


# ---------------------------------------------------------------- parts 12.3-12.5a: recipes

class Builder:
    def __init__(self, archive, original, recipe):
        self.a, self.o, self.r = archive, original, recipe
        self.num = Column(recipe.num, name="NUM")
        self.head = Column(recipe.head, name="HEAD")
        self.text = Column(recipe.text, name="TEXT")
        self.bin = Column(recipe.bin, name="BIN")

    def build(self):
        content = self.node(1)
        for c in (self.num, self.head, self.text, self.bin):
            c.finish()
        return content

    def node(self, depth):
        need(depth <= 4, "nodes are nested too deep")
        kind = self.num.v()
        if kind == 0:
            return self.text.take(self.num.v())
        if kind == 1:
            return self.gzip(depth)
        if kind == 2:
            return self.tar(depth)
        if kind == 3:
            return self.a.separate_content(self.r.first + self.num.count())
        if kind == 4:
            return self.bin.take(self.num.v())
        if kind == 5:
            return self.zip(depth)
        raise Damaged("a node of a kind that is not known")

    def release_file(self, number):
        need(self.o.commit is not None, "a file of a release, but there is no release")
        files = self.a.release(self.o.commit)
        need(0 <= number < len(files), "a file that the release does not have")
        path, blob = files[number]
        if self.o.inside:  # part 5: such originals do not contain originals
            which, f = self.a.frame_of(BLOB, blob)
            if which == WOVEN and blob >= self.a.P:
                c = self.a.binary_head(f)[1]
                need(not c.more() or c.data[c.at] != 1, "an original inside another one")
        return path, self.a.blob(blob)

    # part 12.4

    def stream_parts(self):
        m = self.num.count()
        need(m > 0, "a stream without parts")
        parts = []
        for i in range(m):
            n = self.num.v() if i < m - 1 else None
            parts.append((n, self.bin.take(self.num.v())))
        return parts

    def gzip(self, depth):
        header = self.head.take(self.num.v())
        parts = self.stream_parts()
        text = self.node(depth + 1)
        stream = self.a.recompress.join(text, parts)
        x = self.num.v()
        tail = struct.pack("<II", zlib.crc32(text), len(text) & 0xFFFFFFFF) if x & 1 else b""
        return b"".join((header, stream, tail, self.bin.take(x >> 1)))

    # part 12.5

    def tar(self, depth):
        num, out = self.num, bytearray()
        sample, start, following = bytearray(512), b"", 0
        while True:
            e = num.v()
            kind = e & 3
            need(e <= 7 and (kind or e == 0), "a wrong record of a tar")
            if kind == 0:
                break
            body, path = b"", None
            if kind == 1:
                j = following + num.z()
                following = j + 1
                path, body = self.release_file(j)
                length = len(body)
            else:
                length = num.v() if kind == 2 else 0
            sample, start = self.tar_header(sample, start, path, length)
            out += sample
            if kind == 2:
                body = self.node(depth + 1)
                need(len(body) == length, "a body of a wrong length")
            out += body
            padding = -length % 512
            out += self.bin.take(padding) if e & 4 else bytes(padding)
        zeros, tail = num.v(1 << 40), num.v()
        need(len(out) + zeros <= max(self.r.length, 1 << 32), "too many zeros")
        out += bytes(zeros)
        out += self.bin.take(tail)
        return bytes(out)

    def tar_header(self, sample, start, path, length):
        h = bytearray(sample)
        if path is not None:
            full = start + path
            h[0:100] = bytes(100)
            if h[345]:
                h[345:500] = bytes(155)
            if len(full) > 100:
                slash = full.find(b"/", len(full) - 101)
                if 1 <= slash <= 155:
                    h[345:345 + slash] = full[:slash]
                    full = full[slash + 1:]
            full = full[:100]
            h[0:len(full)] = full
        write_octal(h, 124, 12, length)
        write_octal(h, 148, 8, header_sum(h))
        k, at = self.num.v(), 0
        for _ in range(k >> 1):
            at += self.num.v()
            n = self.num.v()
            need(at + n <= 512, "a correction beyond a tar header")
            h[at:at + n] = self.head.take(n)
            at += n
        if k & 1:
            h[148:156] = self.head.take(8)
        else:
            write_octal(h, 148, 8, header_sum(h))
        if path is not None:
            name = bytes(h[0:100]).split(b"\0")[0]
            if h[257:263] == b"ustar\0" and h[345]:
                name = bytes(h[345:500]).split(b"\0")[0] + b"/" + name
            if name.endswith(path):
                start = name[:len(name) - len(path)]
        return h, start

    # part 12.5a

    def zip(self, depth):
        num, out, records, following = self.num, bytearray(), [], 0
        for _ in range(num.count()):
            e = num.v()
            need(e < 16 and e & 3 in (1, 2), "a wrong record of a zip")
            before = num.v()
            out += self.head.take(before)
            header = None
            if e & 8:
                n = num.v()
                need(30 <= n <= before, "a wrong length of a local header")
                header = len(out) - n
            parts = self.stream_parts() if e & 4 else None
            if e & 3 == 1:
                j = following + num.z()
                following = j + 1
                _, content = self.release_file(j)
            else:
                content = self.node(depth + 1)
            data = self.a.recompress.join(content, parts) if parts else content
            if header is None:
                records.append(None)
            else:
                numbers = struct.pack("<III", zlib.crc32(content), len(data) & 0xFFFFFFFF, len(content) & 0xFFFFFFFF)
                out[header + 14:header + 26] = numbers
                records.append((numbers, struct.pack("<I", header & 0xFFFFFFFF)))
            out += data
        tail, place = bytearray(self.head.take(num.v())), 0
        for record in records:
            k = num.v()
            if k == 0:
                continue
            need(record is not None, "a central entry for a record without numbers")
            place += k - 1
            need(place + 46 <= len(tail), "a central entry beyond the end of the zip")
            tail[place + 16:place + 28] = record[0]
            tail[place + 42:place + 46] = record[1]
        return bytes(out + tail)


def header_sum(h):
    return sum(h) - sum(h[148:156]) + 8 * 32


def write_octal(h, at, n, x):
    """part 12.5: write the number x into the field of n bytes at the place at"""
    field = h[at:at + n]
    d = 0
    while d < n and field[d] in b" 01234567":
        d += 1
    while d and field[d - 1] == 32:
        d -= 1
    if d == 0:
        if n == 8:
            d = 6
            field[6:8] = b"\0 "
        else:
            d = 11
            field[11] = 0
    fill = b" " if field[0] == 32 else b"0"
    field[:d] = (b"%o" % x).rjust(d, fill)[-d:]
    h[at:at + n] = field


# ---------------------------------------------------------------- command line

def shown(name):
    """control characters and the backslash as \\xNN"""
    escaped = b"".join(b"\\x%02x" % b if b < 32 or b in (92, 127) else bytes([b]) for b in name)
    return escaped.decode("utf-8", "surrogateescape")


def say(line):
    sys.stdout.buffer.write(line.encode("utf-8", "surrogateescape") + b"\n")
    sys.stdout.buffer.flush()


def safe_name(name):
    return all(part not in (b"", b".", b"..") for part in name.split(b"/"))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("archive")
    p.add_argument("--lib", required=True, help="librecompress.so")
    p.add_argument("--list", action="store_true", help="only print name, bytes and SHA-256 of every original")
    p.add_argument("--out", help="write the originals into this directory")
    p.add_argument("--only", help="only this original, name as --list prints it")
    p.add_argument("--memory", type=float, default=8, help="limit of memory in GiB")
    args = p.parse_args()
    limit = int(args.memory * (1 << 30))  # part 12.4, "Careful"
    resource.setrlimit(resource.RLIMIT_AS, (limit, limit))

    errors = 0

    def problem(line):
        nonlocal errors
        errors += 1
        say("ERROR " + line)

    a = guard(problem, args.archive, Archive, args.archive, Recompress(args.lib))
    if a is None:
        say(f"files 0, right 0, errors {errors}")
        return 1
    if args.list:
        for i, o in enumerate(a.originals):
            if not o.inside:
                r = guard(problem, shown(o.name), a.recipe, i)
                if r:
                    say(f"{shown(o.name)}\t{r.length}\t{r.sha.hex()}")
        return 1 if errors else 0

    for line in a.bad_names():
        problem(line)
    if args.only is None:
        a.check_objects(problem)
    files = right = 0
    for i, o in enumerate(a.originals):
        if args.only is not None and (o.inside or shown(o.name) != args.only):
            continue
        what = "original inside " if o.inside else ""
        content = guard(problem, what + shown(o.name), a.original, i)
        if o.inside:
            continue
        files += 1
        if content is None:
            continue
        right += 1
        if args.out and safe_name(o.name):
            path = os.path.join(os.fsencode(args.out), o.name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(content)
    if args.only is not None and not files:
        problem(f"no file {args.only}")
    say(f"files {files}, right {right}, errors {errors}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
