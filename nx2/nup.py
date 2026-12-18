"""Read a .nup package (a decrypted Switch 2 dump: titles, each with an exefs/ and a romfs/ tree) and extract it.

    python -I nx2/nup.py <file.nup>                      list the titles and their trees
    python -I nx2/nup.py <file.nup> --verify            read-only hashes/extents and expected game .zs headers
    python -I nx2/nup.py <file.nup> --extract <dir> [--title <n|version|wonder>] [--only exefs|romfs]

A direct-read game folder holds an index instead of a copy of the romfs (write_index; host/romfs_index.c reads it, and
IndexedRomfs here for the builder's own later steps). The .nup is only ever opened for reading.

The layout (worked out from the file; little-endian):
    0x000  "NUP\\x01" header, u64 file size at +0x40
    0x080  "TOC\\x01", u32 titles, u64 dirs, u64 files, u64 strings offset (from 0x80), u64 strings size
    0x0b0  titles, 0x40 each: u64 title id, u32 root dir, u32 exefs dir, u32 romfs dir, u32 version, ...,
           u64 offset + u64 size of the title's metadata blob at +0x20
    then   dirs, 24 bytes each: u32 name offset, u32 name length, u32 first child, u32 children, u64 0
    then   files, 80 bytes each: u32 name offset, u32 name length, u64 size, u64 data offset, u64 stored size,
           32-byte hash, u8 codec (0 raw, 1 zstd), u8 flags, u16 reserved, 12 bytes reserved
    then   the child list, u32 each: a node index; below the dir count a dir, else (index - dirs) a file
    then   the name strings (not 0-terminated)
The data of a file is stored as is at its data offset, or, in .nup files from newer dumpers, as a zstd frame whose content is the
file: its size field is then the size of the file, not of the frame (seen on rtld: 10524 bytes in the listing, frame content 10524).
A file that is itself zstd in the game (the romfs .zs files) is not one of those: its frame's content is larger than the file.
"""
import argparse
from contextlib import suppress
import errno
import hashlib
import os
import re
import shutil
import stat
import struct
import sys
from time import monotonic
if os.path.dirname(os.path.abspath(__file__)) not in sys.path:   # (python -I leaves the script folder off)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import long_paths  # noqa: E402
long_paths.install()   # (paths past 260 characters on Windows, before anything reads a file)


ZSTD = b"\x28\xb5\x2f\xfd"
WINDOWS_DEVICES = {"CON", "CONIN$", "CONOUT$", "PRN", "AUX", "NUL"} | {p + n for p in ("COM", "LPT") for n in "123456789¹²³"}


def frame_content_size(head):
    """The content size a zstd frame header states, None when it states none"""
    if head[:4] != ZSTD or len(head) < 18:
        return None
    fhd = head[4]
    single = (fhd >> 5) & 1
    at = 5 + (0 if single else 1) + (0, 1, 2, 4)[fhd & 3]
    n = (1 if single else 0, 2, 4, 8)[fhd >> 6]
    if not n:
        return None
    size = int.from_bytes(head[at:at + n], "little")
    return size + 256 if n == 2 else size


# (Windows) a read refused because another program holds part of the file: ERROR_SHARING_VIOLATION, ERROR_LOCK_VIOLATION
LOCKED = {32, 33}
# (Windows) a drive that cannot give back what it holds
DRIVE_ERRORS = {21: "the drive is not ready (unplugged, or asleep)", 23: "a read failed its data check",
                27: "the drive could not find a sector", 30: "the drive could not read", 31: "the drive stopped responding",
                1117: "the drive reported an I/O error", 1392: "the file is corrupted and unreadable"}


# (Windows) the C runtime's _get_doserrno, found now: importing ctypes after a failed read runs file calls of its own, which
# replace the error it holds
_get_doserrno = None
if os.name == "nt":
    try:
        import ctypes
        _get_doserrno = ctypes.CDLL("ucrtbase")._get_doserrno
    except (ImportError, OSError, AttributeError):
        pass


def windows_error(error):
    """The Windows error behind an OSError, or None. A file object's read goes through the C runtime, which turns every
    Windows error from 19 to 36 (a lock, a sharing violation, a bad sector, a drive gone) into errno 13 and keeps the error
    itself apart (its _doserrno): read straight after the failure, before anything else can fail and replace it"""
    code = getattr(error, "winerror", None)
    if code is None and _get_doserrno is not None and error.errno == errno.EACCES:
        value = ctypes.c_ulong()
        if _get_doserrno(ctypes.byref(value)) == 0 and value.value:
            code = value.value
    return code


def unreadable(path, at, size, error, code=None):
    """What to say when the .nup could not be read at byte at, in plain words with what to do. code: the Windows error
    (windows_error), else read from error"""
    code = code if code is not None else windows_error(error)
    name = os.path.basename(path)
    where = "%s at %d of %d MB" % (name, at >> 20, size >> 20) if size else "%s at %d MB" % (name, at >> 20)
    said = " (Windows error %d)" % code if code is not None else " (%s)" % (error.strerror or error)
    if code in LOCKED:
        return ("Windows would not let the build read %s: another program has that part of the file locked%s. A backup "
                "or sync program, or a virus scan, can do this. Close it and build again, or copy the .nup to another "
                "folder and build from the copy." % (where, said))
    if code in DRIVE_ERRORS or code is None and error.errno == errno.EIO:
        return ("Your drive could not read %s: %s%s. Copy the .nup to another drive and build from the copy. If Windows "
                "cannot copy it either, that part of the drive is damaged: check the drive for errors, or dump the game "
                "again onto another drive." % (where, DRIVE_ERRORS.get(code, "the drive reported an I/O error"), said))
    return ("The build could not read %s%s. Close any program that may be using the file and build again, or copy the "
            ".nup to another drive and build from the copy." % (where, said))


class Nup:
    def __init__(self, path, *, strict=False):
        self.path = path
        self.f = open(path, "rb")
        h = self.f.read(0x80)
        if strict and len(h) != 0x80:
            self.f.close()
            raise ValueError("truncated NUP header")
        if h[:4] != b"NUP\x01":
            raise SystemExit("%s: not a NUP package (magic %r)" % (path, h[:4]))
        self.file_size = struct.unpack_from("<Q", h, 0x40)[0]
        self.toc_offset, self.toc_size = struct.unpack_from("<QQ", h, 8)
        self.toc_sha256 = h[24:56]
        self.blob_offset = struct.unpack_from("<Q", h, 0x38)[0]
        # (a package that ends early (a download or copy that did not finish) failed 30 minutes in as "short read in the
        # package": said now, with the sizes)
        have = os.fstat(self.f.fileno()).st_size
        if strict:
            try:
                self._verify_toc()   # check metadata hash/bounds before parsing records
            except (ValueError, OSError, struct.error):
                self.f.close()
                raise
            self.f.seek(0x80)
        if self.file_size and have < self.file_size:
            raise SystemExit("the .nup file is incomplete: it is %d MB, its header says %d MB. Download or copy it again "
                             "(wait for the download to finish) and check that the drive had room" % (have >> 20, self.file_size >> 20))
        t = self.f.read(0x30)
        if t[:4] != b"TOC\x01":
            raise SystemExit("%s: no TOC at 0x80" % path)
        nt, nd, nf, soff, ssz = struct.unpack_from("<IQQQQ", t, 4)
        self.nd, self.nf = nd, nf
        dirs_at = 0x80 + 0x30 + 0x40 * nt
        files_at = dirs_at + 24 * nd
        kids_at = files_at + 80 * nf
        strings_at = 0x80 + soff
        self.f.seek(0)
        meta = self.f.read(strings_at + ssz)
        self.strings = meta[strings_at:strings_at + ssz]
        self.titles = []
        for i in range(nt):
            o = 0xb0 + 0x40 * i
            tid, root, exefs, romfs, ver = struct.unpack_from("<QIIII", meta, o)
            self.titles.append(dict(index=i, id=tid, root=root, exefs=exefs, romfs=romfs, version=ver))
        self.dirs = [struct.unpack_from("<4I", meta, dirs_at + 24 * i) for i in range(nd)]
        self.files = []
        self.file_details = []   # hash, codec flags and reserved bytes; keep files tuples compatible
        for i in range(nf):
            no, nl, size, off, size2 = struct.unpack_from("<IIQQQ", meta, files_at + 80 * i)
            self.files.append((no, nl, size, off, size2, meta[files_at + 80 * i + 64]))
            at = files_at + 80 * i
            self.file_details.append((meta[at + 32:at + 64], meta[at + 65], meta[at + 66:at + 80]))
        nk = (strings_at - kids_at) // 4
        self.kids = struct.unpack_from("<%dI" % nk, meta, kids_at)
        if strict:
            try:
                self._verify_tree()
            except ValueError:
                self.f.close()
                raise

    def _verify_toc(self):
        """Check parsed metadata bounds and the complete TOC hash."""
        self.f.seek(0)
        h = self.f.read(0x80)
        physical = os.fstat(self.f.fileno()).st_size
        if (len(h) != 0x80 or self.file_size != physical or self.toc_offset != 0x80 or
                self.toc_size < 0x30 or self.toc_offset + self.toc_size > self.blob_offset or
                self.blob_offset > physical or self.blob_offset % 16):
            raise ValueError("invalid declared file/TOC/blob bounds")
        self.f.seek(self.toc_offset)
        t = self.f.read(0x30)
        if len(t) != 0x30 or t[:4] != b"TOC\x01":
            raise ValueError("invalid TOC header")
        nt, nd, nf, soff, ssz = struct.unpack_from("<IQQQQ", t, 4)
        tables_end = 0x30 + 64 * nt + 24 * nd + 80 * nf
        if (not nt or tables_end > soff or (soff - tables_end) % 4 or
                soff + ssz > self.toc_size):
            raise ValueError("parsed title/directory/file/child/string tables exceed declared TOC")
        self.f.seek(self.toc_offset)
        left, digest = self.toc_size, hashlib.sha256()
        while left:
            block = self.f.read(min(left, 8 << 20))
            if not block:
                raise ValueError("truncated TOC")
            left -= len(block)
            digest.update(block)
        if digest.digest() != self.toc_sha256:
            raise ValueError("TOC SHA-256 mismatch")

    def _verify_tree(self):
        """Validate ranges/reachability and reject cycles without recursive traversal."""
        for no, nl, first, count in self.dirs:
            if no + nl > len(self.strings) or first + count > len(self.kids):
                raise ValueError("directory name/child range outside table")
            self.name(no, nl)
        for record in self.files:
            if record[0] + record[1] > len(self.strings):
                raise ValueError("file name outside string table")
            self.name(record[0], record[1])
        if any(child >= self.nd + self.nf for child in self.kids):
            raise ValueError("child index outside directory/file tables")
        reached_dirs, reached_files = set(), set()
        for title in self.titles:
            if title["root"] >= self.nd or any(title[part] != 0xffffffff and title[part] >= self.nd
                                                 for part in ("exefs", "romfs")):
                raise ValueError("title %d has an invalid directory index" % title["index"])
            seen, active, pending = set(), set(), [(title["root"], False)]
            while pending:
                directory, leaving = pending.pop()
                if leaving:
                    active.remove(directory)
                    seen.add(directory)
                    continue
                if directory in active:
                    raise ValueError("directory cycle in title %d" % title["index"])
                if directory in seen:
                    continue
                active.add(directory)
                pending.append((directory, True))
                _, _, first, count = self.dirs[directory]
                for child in self.kids[first:first + count]:
                    if child < self.nd:
                        pending.append((child, False))
                    else:
                        reached_files.add(child - self.nd)
            if any(title[part] != 0xffffffff and title[part] not in seen for part in ("exefs", "romfs")):
                raise ValueError("title subtree is not reachable from its root")
            reached_dirs.update(seen)
        if len(reached_dirs) != self.nd or len(reached_files) != self.nf:
            raise ValueError("orphan directory/file records are not reachable from title roots")

    def verify_walk(self, directory):
        """Already validated nodes, iteratively (including data/ and deep trees)."""
        pending = [(directory, "")]
        while pending:
            node, prefix = pending.pop()
            if node < self.nd:
                no, nl, first, count = self.dirs[node]
                for child in reversed(self.kids[first:first + count]):
                    path = prefix + self.name(*self.dirs[child][:2]) + "/" if child < self.nd else prefix
                    pending.append((child, path))
            else:
                record = self.files[node - self.nd]
                yield prefix + self.name(record[0], record[1]), record

    def name(self, off, n):
        return self.strings[off:off + n].decode("utf-8")

    def walk(self, d, prefix=""):
        """(relative path, file record) for every file under dir d. A title with no such part (a DLC has no exefs: 0xffffffff) has none."""
        if d == 0xffffffff:
            return
        no, nl, first, n = self.dirs[d]
        for k in self.kids[first:first + n]:
            if k < self.nd:
                cno, cnl = self.dirs[k][:2]
                yield from self.walk(k, prefix + self.name(cno, cnl) + "/")
            else:
                r = self.files[k - self.nd]
                yield prefix + self.name(r[0], r[1]), r

    def _data(self, n):
        """Up to n bytes of the package from where it stands. A read the system refuses partway through the file (another
        program's lock on that part of it, a drive that cannot read it back) stops with what that means and what to do, not
        as a bare PermissionError ("[Errno 13] Permission denied")"""
        at = self.f.tell()
        try:
            return self.f.read(n)
        except OSError as error:
            code = windows_error(error)   # (first: a later call that fails would replace the error it reads)
            try:
                size = os.fstat(self.f.fileno()).st_size
            except OSError:
                size = None
            raise SystemExit(unreadable(self.path, at, size, error, code)) from error

    def inner_is_zstd(self, r):
        """Whether what this frame holds is itself a zstd frame"""
        import zstandard
        self.f.seek(r[3])
        try:
            return zstandard.ZstdDecompressor().decompressobj().decompress(self._data(min(r[2], 1 << 20)))[:4] == ZSTD
        except zstandard.ZstdError:   # (made with one of the game's dictionaries: the game's own file)
            return False

    def is_packed(self, r, name=""):
        """A file the package keeps compressed. A frame that states no size is tried: it is the file when it unpacks to the listed size.
        A .zs file is zstd in the game too, and three of them happen to hold exactly as much as they take: that one is packed only if
        what it holds is zstd again"""
        if r[5] == 1:   # The TOC explicitly marks outer compression, even for a non-Zstd .zs payload.
            return True
        if not name:
            name = self.name(r[0], r[1])
        self.f.seek(r[3])
        head = self._data(18)
        if head[:4] != ZSTD:
            return False
        size = frame_content_size(head)
        if name.endswith(".zs") and (size is None or size == r[2]):
            return size == r[2] and self.inner_is_zstd(r)
        if size is not None:
            return size == r[2]
        import zstandard
        self.f.seek(r[3])
        d = zstandard.ZstdDecompressor().decompressobj()
        got = 0
        left = r[2]
        try:
            while left and got <= r[2] and not d.eof:
                b = self._data(min(left, 1 << 20))
                if not b:
                    break
                left -= len(b)
                got += len(d.decompress(b))
        except zstandard.ZstdError:
            return False
        return got == r[2]

    def copy_to(self, r, g, name="", *, packed=None):
        """The file, as itself, into the open file g"""
        exact = packed is not None
        if packed is None:
            packed = self.is_packed(r, name)
        self.f.seek(r[3])
        left = r[2]
        if packed:
            left = r[4] if r[5] == 1 else left + (1 << 16)   # explicit extents must not read the next member
            import zstandard
            d = zstandard.ZstdDecompressor().decompressobj()
            got = 0
            while left and not getattr(d, "eof", False):
                b = self._data(min(left, 8 << 20))
                if not b:
                    break
                left -= len(b)
                try:
                    out = d.decompress(b)
                except zstandard.ZstdError:   # (the end of the frame, and the next file's bytes after it)
                    break
                got += len(out)
                if got > r[2]:
                    raise SystemExit("a compressed file expanded past its declared size of %d bytes" % r[2])
                g.write(out)
            if exact and (left or d.unused_data):
                raise SystemExit("a compressed extent has trailing bytes")
            if r[5] == 1 and not d.eof:
                raise SystemExit("a compressed file ends before its frame completes")
            if got != r[2]:
                raise SystemExit("a compressed file came out as %d bytes, %d expected" % (got, r[2]))
            return
        while left:
            b = self._data(min(left, 8 << 20))
            if not b:
                raise SystemExit("the .nup file ends early (short read at %d of %d MB): it is incomplete. Download or copy it again"
                                 % (self.f.tell() >> 20, os.fstat(self.f.fileno()).st_size >> 20))
            g.write(b)
            left -= len(b)

    def head(self, r, n, name=""):
        """The first n bytes of a file as itself, without unpacking the rest of it"""
        n = min(n, r[2])
        packed = self.is_packed(r, name)   # (it reads to find out: seek after it)
        self.f.seek(r[3])
        if not packed:
            return self._data(n)
        import zstandard
        d = zstandard.ZstdDecompressor().decompressobj()
        out = b""
        while len(out) < n and not d.eof:
            block = self._data(1 << 16)
            if not block:
                break
            out += d.decompress(block)
        return out[:n]

    def read(self, r, n=None):
        import io
        b = io.BytesIO()
        self.copy_to(r, b)
        return b.getvalue() if n is None else b.getvalue()[:n]


class VerifySink:
    """A streamed digest and just enough prefix for the inner game-file header."""
    def __init__(self):
        self.size, self.prefix, self.hash = 0, b"", hashlib.sha256()

    def write(self, data):
        self.size += len(data)
        self.hash.update(data)
        self.prefix += data[:max(0, 18 - len(self.prefix))]


def verify(nup, titles=None, only=None):
    """Read-only container checks plus expected .zs headers, not full inner decoding/authenticity."""
    import zstandard
    bad = checked = 0
    cache = {}
    physical = os.fstat(nup.f.fileno()).st_size
    try:
        nup._verify_toc()
        nup._verify_tree()
    except (ValueError, OSError, struct.error) as error:
        print("BAD package: %s" % error)
        return dict(checked_records=0, decoded_extents=0, bad=1)
    indices = {id(record): i for i, record in enumerate(nup.files)}
    for title in nup.titles if titles is None else titles:
        parts = [(only, title[only])] if only else [("", title["root"])]
        for part, directory in parts:
            if directory == 0xffffffff:
                continue
            for name, record in nup.verify_walk(directory):
                checked += 1
                expected, flags, reserved = nup.file_details[indices[id(record)]]
                size, off, stored, codec = record[2:]
                reasons = []
                if codec not in (0, 1) or flags or any(reserved):
                    reasons.append("unsupported codec/flags/reserved bytes")
                if (size == 0 and (off or stored or codec)) or (size and (
                        not stored or off < nup.blob_offset or off % 16 or off > physical or stored > physical - off)):
                    reasons.append("invalid extent bounds")
                if codec == 0 and stored != size:
                    reasons.append("raw extent length differs from member length")
                key = (off, stored, codec, size)
                if not reasons:
                    if key not in cache:
                        sink, error = VerifySink(), None
                        try:
                            # Honor the explicit codec; leave legacy extraction heuristics unchanged.
                            nup.copy_to(record, sink, name, packed=codec == 1)
                        except (OSError, SystemExit, zstandard.ZstdError) as failure:
                            error = str(failure)
                        cache[key] = (sink.size, sink.hash.digest(), sink.prefix, error)
                    count, digest, prefix, error = cache[key]
                    if error:
                        reasons.append("member decode failed: " + error)
                    if count != size:
                        reasons.append("decoded length differs from member length")
                    if digest != expected:
                        reasons.append("member SHA-256 mismatch")
                    if name.endswith(".zs"):
                        try:
                            if prefix[:4] != ZSTD:
                                raise ValueError("missing magic")
                            zstandard.get_frame_parameters(prefix)
                        except (ValueError, zstandard.ZstdError):
                            reasons.append(".zs member lacks the expected game Zstd header")
                if reasons:
                    bad += 1
                    print("BAD title %d %016x v%d %s/%s: %s" % (
                        title["index"], title["id"], title["version"], part, name, "; ".join(reasons)))
    print("verified %d records, %d unique extents: %d bad; game .zs headers only (not inner decode/authenticity)" % (
        checked, len(cache), bad))
    return dict(checked_records=checked, decoded_extents=len(cache), bad=bad)


def pick_title(nup, want):
    if want is None:
        # (the newest: the update over the base; of the titles that have an exefs, a DLC's newer version is not the game)
        return max(nup.titles, key=lambda t: (t["exefs"] != 0xffffffff, t["version"]))
    for t in nup.titles:
        if str(t["index"]) == want or str(t["version"]) == want or "%016x" % t["id"] == want.lower():
            return t
    raise SystemExit("no title %s" % want)


# ---- which titles of a package are Super Mario Bros. Wonder - Nintendo Switch 2 Edition ----
WONDER_PROGRAM = "040015100b514"           # (the Switch 2 program's title id, but its last three digits)
WONDER_ADDON = 0x010015100B515001          # (Meetup in Bellabel Park, with the Rosalina content: a romfs, no exefs)
NONE = 0xffffffff


def wonder_titles(nup):
    """(the game's title, the add-on's title or None), or None when the package has no Switch 2 Edition program. The one
    choice the builder's check, its extraction and its index all use: the newest of each"""
    game = [t for t in nup.titles if ("%016x" % t["id"]).startswith(WONDER_PROGRAM) and t["exefs"] != NONE and t["romfs"] != NONE]
    if not game:
        return None
    addon = [t for t in nup.titles if t["id"] == WONDER_ADDON and t["romfs"] != NONE]
    newest = lambda titles: max(titles, key=lambda t: t["version"])
    return newest(game), newest(addon) if addon else None


# ---- the index of a direct-read game folder (host/romfs_index.c; longshot v4.0.0's format, "LSRI" version 1) ----
#   0x00 "LSRI", u32 version 1, u32 entries, u32 0, u64 the .nup's size, [32] its TOC's SHA-256,
#        u32 the path's length, u32 the names' size
#   0x40 the .nup's path (UTF-8; relative, from the index's folder, when the .nup is inside it), zeros to a multiple of 8
#   then entries of 32 bytes sorted by name (byte order): u64 offset, u64 size, u64 stored size, u32 name offset,
#        u16 name length, u8 codec (0 as is, 1 one zstd frame of the stored size), u8 0
#   then the names ("/" between parts, not 0-terminated)
INDEX_HEADER = struct.Struct("<4sIIIQ32sII")
INDEX_ENTRY = struct.Struct("<QQQIHBB")
INDEX_MAX_PATH = 1023
INDEX_MAX_PACKED = 1 << 30
ROMFS_INDEX, DLC_INDEX = "wondershot_romfs.idx", "wondershot_dlc.idx"


def frame_length(nup, r):
    """The length of the zstd frame at r's offset, for a package that keeps a file compressed without saying how long"""
    import zstandard
    nup.f.seek(r[3])
    d = zstandard.ZstdDecompressor().decompressobj()
    fed = 0
    while not d.eof and fed < r[2] + (1 << 16):
        block = nup._data(min(1 << 20, r[2] + (1 << 16) - fed))
        if not block:
            break
        fed += len(block)
        d.decompress(block)
    if not d.eof:
        raise SystemExit("a compressed file ends before its frame completes: the .nup is damaged")
    return fed - len(d.unused_data)


def index_entries(nup, title):
    """{name: (offset, size, stored, codec)} of a title's romfs: where each file is in the .nup and how it is stored"""
    out = {}
    # (in the .nup's order: each file's first bytes read one after the other, not all over the drive)
    for name, r in sorted(nup.walk(title["romfs"]), key=lambda item: item[1][3]):
        package_parts(name)
        size = r[2]
        if r[5] not in (0, 1):
            raise SystemExit("the .nup stores %s in a way this builder does not know (codec %d)" % (name, r[5]))
        if not size:
            codec, stored = 0, 0
        elif r[5] == 1:
            codec, stored = 1, r[4]
        elif nup.is_packed(r, name):
            codec, stored = 1, frame_length(nup, r)
        else:
            codec, stored = 0, size
        out[name] = (r[3], size, stored, codec)
    return out


def index_nup_path(nup_path, folder):
    """How an index in folder names the .nup: relative when the .nup is inside the folder (the folder can then be moved)"""
    real = os.path.realpath(nup_path)
    inside = os.path.realpath(folder)
    try:
        common = os.path.commonpath((os.path.normcase(real), os.path.normcase(inside)))
    except ValueError:   # (another drive)
        common = ""
    if common == os.path.normcase(inside):
        return os.path.relpath(real, inside).replace(os.sep, "/")
    whole = os.path.abspath(nup_path)
    if whole.startswith("\\\\?\\UNC\\"):
        return "\\\\" + whole[8:]
    return whole[4:] if whole.startswith("\\\\?\\") else whole


def encode_index(nup, stored_path, entries):
    """The index's bytes, refused here when host/romfs_index.c would refuse them at the game's start"""
    path = stored_path.encode("utf-8")
    if len(path) > INDEX_MAX_PATH:
        raise SystemExit("the .nup's path is too long for the game: move it to a folder with a shorter path")
    physical = os.fstat(nup.f.fileno()).st_size
    table, names, at_offset = [], bytearray(), {}
    for name, key in sorted((name, name.encode("utf-8")) for name in entries):
        offset, size, stored, codec = entries[name]
        extent = stored if codec else size
        if (len(key) > 0xffff or extent > physical or offset > physical - extent
                or codec and (size > INDEX_MAX_PACKED or stored > size + (size >> 15) + 64)
                or size and at_offset.setdefault(offset, (size, stored, codec)) != (size, stored, codec)):
            raise SystemExit("the .nup lists %s in a way the game cannot read: dump the game again" % name)
        table.append((key, INDEX_ENTRY.pack(offset, size, stored, len(names), len(key), codec, 0)))
        names += key
    head = INDEX_HEADER.pack(b"LSRI", 1, len(table), 0, physical, nup.toc_sha256, len(path), len(names))
    head += path + bytes(-len(path) % 8)
    return head + b"".join(row for _, row in table) + bytes(names)


def write_index(nup, entries, nup_path, index_file):
    """index_file written whole (or not at all) for these entries of the .nup at nup_path"""
    data = encode_index(nup, index_nup_path(nup_path, os.path.dirname(os.path.abspath(index_file))), entries)
    part = index_file + ".part"
    with open(long_path(part), "wb") as f:
        f.write(data)
    os.replace(long_path(part), long_path(index_file))


class BadIndex(Exception):
    """An index or its .nup cannot be used"""


class IndexedRomfs:
    """A direct-read folder's files, as the game reads them: for the builder's own steps and the tests"""

    def __init__(self, index_file):
        import zstandard
        self.zstd = zstandard.ZstdDecompressor()
        with open(long_path(index_file), "rb") as f:
            raw = f.read()
        if len(raw) < INDEX_HEADER.size:
            raise BadIndex("%s is not a game files index" % index_file)
        magic, version, count, _, size, toc, path_n, names_n = INDEX_HEADER.unpack_from(raw)
        table = INDEX_HEADER.size + (path_n + 7) // 8 * 8
        names = table + count * INDEX_ENTRY.size
        if magic != b"LSRI" or version != 1 or names + names_n != len(raw):
            raise BadIndex("%s is not a game files index of this version" % index_file)
        stored_path = raw[INDEX_HEADER.size:INDEX_HEADER.size + path_n].decode("utf-8")
        self.stored_path = stored_path
        self.nup = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(index_file)), stored_path))
        self.entries = {}
        for i in range(count):
            offset, file_size, stored, at, n, codec, _ = INDEX_ENTRY.unpack_from(raw, table + i * INDEX_ENTRY.size)
            self.entries[raw[names + at:names + at + n].decode("utf-8")] = (offset, file_size, stored, codec)
        try:
            self.f = open(long_path(self.nup), "rb")
        except OSError as error:
            raise BadIndex("the .nup %s cannot be opened (%s)" % (self.nup, error.strerror or error)) from error
        head = self.f.read(0x80)
        if os.fstat(self.f.fileno()).st_size != size or head[:4] != b"NUP\x01" or head[24:56] != toc:
            self.f.close()
            raise BadIndex("%s is not the .nup this game folder was built from" % self.nup)

    def close(self):
        self.f.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def size(self, name):
        return self.entries[name][1]

    def listdir(self, folder):
        """(name, is a folder) of what folder holds ("" the root)"""
        prefix = folder.strip("/") + "/" if folder.strip("/") else ""
        found = {}
        for name in self.entries:
            if name.startswith(prefix):
                part, slash, _ = name[len(prefix):].partition("/")
                found[part] = bool(slash)
        return sorted(found.items())

    def read(self, name, offset=0, n=None):
        """Up to n bytes of a file from offset, as the game gets them"""
        at, size, stored, codec = self.entries[name]
        n = size - offset if n is None else min(n, size - offset)
        if n <= 0:
            return b""
        if codec:
            self.f.seek(at)
            data = self.zstd.decompress(self.f.read(stored), max_output_size=size)
            if len(data) != size:
                raise BadIndex("%s came out as %d bytes, %d expected" % (name, len(data), size))
            return data[offset:offset + n]
        self.f.seek(at + offset)
        data = self.f.read(n)
        if len(data) != n:
            raise BadIndex("the .nup ends early reading %s" % name)
        return data


# ---- the .nup an index names: found again inside a moved install, or linked to the one the player chooses ----
# An index names its .nup relative to its own folder when the .nup is inside it, else by an absolute path. An absolute path goes
# stale when the folder or the .nup moves. The .nup an index was made from is known without reading its 25 GB: its size and the
# SHA-256 of its table of contents (which holds every file's own SHA-256), exactly what the game checks at its start. A .nup
# is taken for another one only when it has both. host/romfs_index.c (find_in_folder) does the same search with the same limits.
SCAN_SKIP = frozenset(("romfs", "dlc", "wide_ui", "cache", "cache.hdr-aside", "shader_overrides", "build-workspace",
                       "logs", "user", "prompts", "mods"))   # (the install's own folders: the top of the install only)
SCAN_DEPTH, SCAN_ENTRIES = 8, 50000


def read_index_head(index_file):
    """(the .nup's path as the index spells it, the .nup's size, its TOC's SHA-256) from an index's first bytes"""
    try:
        with open(long_path(index_file), "rb") as f:
            head = f.read(INDEX_HEADER.size)
            if len(head) < INDEX_HEADER.size:
                raise BadIndex("%s is not a game files index" % index_file)
            magic, version, _, _, size, toc, path_n, _ = INDEX_HEADER.unpack(head)
            if magic != b"LSRI" or version != 1 or path_n > INDEX_MAX_PATH:
                raise BadIndex("%s is not a game files index of this version" % index_file)
            raw = f.read(path_n)
    except OSError as error:
        raise BadIndex("%s cannot be read (%s)" % (index_file, error.strerror or error)) from error
    try:
        return raw.decode("utf-8"), size, toc
    except UnicodeDecodeError as error:
        raise BadIndex("%s is damaged" % index_file) from error


def index_nup_file(index_file, stored=None):
    """Where the index's .nup is now: its stored path, from the index's own folder (not the working directory) when relative"""
    if stored is None:
        stored = read_index_head(index_file)[0]
    return os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(index_file)), stored))


def nup_matches(path, size, toc):
    """Whether the file at path is the .nup an index was made from: a package of that size with that TOC hash"""
    try:
        with open(long_path(path), "rb") as f:
            head = f.read(0x80)
            return len(head) == 0x80 and head[:4] == b"NUP\x01" and head[24:56] == toc and os.fstat(f.fileno()).st_size == size
    except OSError:
        return False


def find_nups(folder, size, toc):
    """(the .nups inside folder that are the one an index was made from, whether every file was looked at). Links are not
    followed (a game folder may hold a junction to a whole dump), and the install's own folders are not entered."""
    found, seen = [], 0
    stack = [(os.path.abspath(folder), 0)]
    while stack:
        here, depth = stack.pop()
        try:
            with os.scandir(long_path(here)) as entries:
                entries = sorted(entries, key=lambda e: e.name)
        except OSError:
            continue
        for entry in entries:
            seen += 1
            if seen > SCAN_ENTRIES:
                return found, False
            try:
                info = entry.stat(follow_symlinks=False)
            except OSError:
                continue
            if is_link(info):
                continue
            if stat.S_ISDIR(info.st_mode):
                if depth < SCAN_DEPTH and not (depth == 0 and entry.name.lower() in SCAN_SKIP):
                    stack.append((os.path.join(here, entry.name), depth + 1))
            elif (entry.name.lower().endswith(".nup") and stat.S_ISREG(info.st_mode) and info.st_size == size
                  and nup_matches(os.path.join(here, entry.name), size, toc)):
                found.append(os.path.join(here, entry.name))
    return sorted(found), True


def relink_index(index_file, nup_path):
    """index_file made to name nup_path, with every other byte as it was: nothing is read from the .nup but its header, and
    nothing is built again. Refused unless nup_path is the .nup the index was made from. Returns the path now stored."""
    _, size, toc = read_index_head(index_file)
    if not nup_matches(nup_path, size, toc):
        raise BadIndex("%s is not the .nup this game folder was built from" % nup_path)
    stored = index_nup_path(nup_path, os.path.dirname(os.path.abspath(index_file)))
    raw_path = stored.encode("utf-8")
    if len(raw_path) > INDEX_MAX_PATH:
        raise BadIndex("the .nup's path is too long for the game: move it to a folder with a shorter path")
    with open(long_path(index_file), "rb") as f:
        raw = f.read()
    old_n = struct.unpack_from("<I", raw, 0x38)[0]
    head = bytearray(raw[:INDEX_HEADER.size])
    struct.pack_into("<I", head, 0x38, len(raw_path))
    data = bytes(head) + raw_path + bytes(-len(raw_path) % 8) + raw[INDEX_HEADER.size + (old_n + 7) // 8 * 8:]
    part = index_file + ".part"
    with open(long_path(part), "wb") as f:
        f.write(data)
    os.replace(long_path(part), long_path(index_file))
    return stored


def long_path(p):
    """(Windows) p as an extended-length path (\\\\?\\...), so a game folder whose deepest file passes 260 characters (MAX_PATH)
    still unpacks, links and is read (a 262-character path in Event\\EventSetting otherwise stops the build with
    FileNotFoundError). Python takes these everywhere, without Windows' long-paths setting. Elsewhere, or one already: as is."""
    if os.name != "nt" or not p:
        return p
    p = os.path.abspath(p)
    if p.startswith("\\\\?\\"):
        return p
    if p.startswith("\\\\"):   # (a share: \\server\share -> \\?\UNC\server\share)
        return "\\\\?\\UNC\\" + p[2:]
    return "\\\\?\\" + p


def package_parts(rel):
    parts = rel.split("/")
    if (not rel or "\\" in rel or any(not p or p in (".", "..") or p[-1] in " ." or
            any(c in '<>:"|?*' or ord(c) < 32 for c in p) or p.split(".")[0].rstrip(" ").upper() in WINDOWS_DEVICES
            for p in parts)):
        raise SystemExit("unsafe path in the package: %r" % rel)
    return parts


def is_link(info):
    return stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)


class Destination:
    """extraction_path over a whole extraction: the output resolved once, each folder checked or made once"""
    def __init__(self, out):
        self.root = long_path(os.path.realpath(os.path.abspath(out)))
        self.folders = set()

    def folder(self, path):
        if path not in self.folders:
            try:
                info = os.lstat(path)
            except FileNotFoundError:
                os.makedirs(path, exist_ok=True)
            else:
                if is_link(info):
                    raise SystemExit("extraction path is a link or reparse point: %s" % path)
            self.folders.add(path)

    def path(self, part, rel):
        parts = package_parts(rel)
        at = self.root
        self.folder(at)
        for name in (part, *parts[:-1]):
            at = os.path.join(at, name)
            self.folder(at)
        return os.path.join(at, parts[-1])


def extraction_path(out, part, rel, temporary_suffix=".part"):
    """A package path stays under its part, without following existing output links."""
    parts = package_parts(rel)
    root = long_path(os.path.realpath(os.path.abspath(out)))
    base = os.path.join(root, part)
    dst = os.path.join(base, *parts)
    if os.path.commonpath((os.path.normcase(base), os.path.normcase(os.path.abspath(dst)))) != os.path.normcase(base):
        raise SystemExit("path leaves the extraction folder: %r" % rel)
    at = root
    paths = [at]
    for p in (part, *parts):
        at = os.path.join(at, p)
        paths.append(at)
    temporary = dst + temporary_suffix
    paths.append(temporary)
    for path in paths:
        try:
            info = os.lstat(path)
        except FileNotFoundError:
            continue
        if is_link(info):
            raise SystemExit("extraction path is a link or reparse point: %s" % path)
        if path == temporary and info.st_nlink > 1:
            raise SystemExit("extraction temporary file has other hard links: %s" % path)
    return dst


class ProgressSink:
    """Report successful writes without changing the package reader's copy interface."""
    def __init__(self, output, report):
        self.output = output
        self.report = report

    def write(self, data):
        count = self.output.write(data)
        self.report(count)
        return count


class HeadSink:
    """Check the Zstd prefix and available member digest during extraction, without reopening the file."""
    def __init__(self, output, expected):
        self.output = output
        self.expected = expected
        self.digest = hashlib.sha256() if expected is not None else None
        self.head = b""

    def write(self, data):
        if len(self.head) < 4:
            self.head += bytes(data[:4 - len(self.head)])
        if self.digest is not None:
            self.digest.update(data)
        return self.output.write(data)

    def damaged(self):
        return not zstd_start(self.head) or (self.digest is not None and self.digest.digest() != self.expected)

# Damaged romfs .zs files found while extracting, beside
# the extracted romfs: its first line HEADS_MAGIC, then one path under romfs a line, with "/"
HEADS_NAME = "romfs_zstd_heads.txt"
HEADS_MAGIC = "longshot romfs zstd heads 1"


def file_system(path):
    """The file system of the volume path is on (NTFS, exFAT, FAT32, ReFS): Windows only, None elsewhere"""
    if os.name != "nt":
        return None
    import ctypes
    k = ctypes.WinDLL("kernel32")
    root, name = ctypes.create_unicode_buffer(261), ctypes.create_unicode_buffer(261)
    if not k.GetVolumePathNameW(path, root, 261) or not k.GetVolumeInformationW(root, None, 0, None, None, None, name, 261):
        return None
    return name.value


def out_of_space(error, dst, part, rel, size):
    """A full drive said with the member being written and what its drive reports, to tell a full disk from a write the drive
    refused with room to spare (a drive can refuse with hundreds of GB free). None for any other error"""
    if not isinstance(error, OSError) or error.errno != errno.ENOSPC:
        return None
    folder = os.path.dirname(dst)
    try:
        free = "%.1f GB free there" % (shutil.disk_usage(folder).free / 1e9)
    except OSError:
        free = "free space unknown"
    kind = file_system(folder)
    return OSError(errno.ENOSPC, "No space left on device writing %s/%s (%d bytes): %s%s" % (
        part, rel, size, free, ", " + kind if kind else ""))


def extract(nup, t, out, only=None, quiet=False):
    total = n = written = 0
    digests = {}
    details = getattr(nup, "file_details", ())
    if only != "exefs" and details:
        digests = {id(record): expected for record, (expected, _, _) in zip(nup.files, details)
                   if expected != bytes(32)}
    interval = 2
    next_report = 0 if quiet else monotonic() + interval

    def progress(size):
        nonlocal written, next_report
        written += size
        now = monotonic()
        if now >= next_report:
            print("  %.1f MiB written (%d files completed)" % (written / (1 << 20), n), flush=True)
            next_report = now + interval

    where = Destination(out)
    stale = True
    for part in ("exefs", "romfs"):
        if only and part != only:
            continue
        damaged = [] if part == "romfs" else None
        for rel, r in nup.walk(t[part]):
            dst = where.path(part, rel)
            checked = damaged is not None and rel.endswith(".zs")
            expected = digests.get(id(r)) if checked else None
            try:
                info = os.lstat(dst)
            except FileNotFoundError:
                info = None
            if info is not None and is_link(info):
                raise SystemExit("extraction path is a link or reparse point: %s" % dst)
            # (an interrupted member is shorter than its size: written again)
            if info is not None and stat.S_ISREG(info.st_mode) and info.st_size == r[2]:
                if checked:
                    with open(dst, "rb") as f:
                        prefix = f.read(4)
                        if not zstd_start(prefix):
                            damaged.append(rel)
                        elif expected is not None:
                            digest = hashlib.sha256(prefix)
                            for block in iter(lambda: f.read(1 << 20), b""):
                                digest.update(block)
                            if digest.digest() != expected:
                                damaged.append(rel)
                continue
            # Written in place: a temporary and a rename per member took most of an extraction's time on Windows.
            # A stale file is unlinked, not truncated, so another hard link to it keeps its data.
            if info is not None:
                os.unlink(dst)
            if stale:   # (an interrupted builder that wrote through a temporary left it beside the first member still to write)
                stale = False
                with suppress(OSError):
                    os.unlink(dst + ".part")
            g = open(os.open(dst, os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0)), "wb")
            try:
                with g:
                    sink = HeadSink(g, expected) if checked else g
                    nup.copy_to(r, sink if quiet else ProgressSink(sink, progress), rel)
                if checked and sink.damaged():
                    damaged.append(rel)
            except BaseException as error:
                full = out_of_space(error, dst, part, rel, r[2])   # (measured before the member's space is freed)
                # Free the failed member's space without hiding the extraction error.
                with suppress(OSError):
                    os.unlink(dst)
                if full:
                    raise full from error
                raise
            total += r[2]
            n += 1
        if damaged is not None:   # (the whole romfs was walked: its answer is complete)
            heads = os.path.join(out, HEADS_NAME)
            with open(heads + ".part", "w", encoding="utf-8", newline="\n") as f:
                f.write(HEADS_MAGIC + "\n" + "".join(rel + "\n" for rel in damaged))
            os.replace(heads + ".part", heads)
    return n, total


def read_heads(path):
    """HEADS_NAME's list (paths under romfs, "/"), or None when the file is missing or not one of these"""
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().split("\n")
    except OSError:
        return None
    if not lines or lines[0] != HEADS_MAGIC:
        return None
    return read_heads_text("\n".join(lines[1:]))


def read_heads_text(text):
    """The paths of HEADS_NAME's list after its first line"""
    return [line for line in text.split("\n") if line]


def heal(nup, t, out, names):
    """An update's exefs need not hold every module whole: what is not an NSO there is taken from the package's other titles"""
    for m in names:
        p = extraction_path(out, "exefs", m)
        have = b""
        if os.path.exists(p):
            with open(p, "rb") as f:
                have = f.read(16)
        if have[:4] == b"NSO0":
            continue
        for other in reversed(nup.titles):
            if other["index"] == t["index"]:
                continue
            for rel, r in nup.walk(other["exefs"]):
                if rel == m and nup.read(r, 4) == b"NSO0":
                    with open(p + ".part", "wb") as g:
                        g.write(nup.read(r))
                    os.replace(p + ".part", p)
                    print("  %s: taken from title %d (v%d)" % (m, other["index"], other["version"]))
                    break
            else:
                continue
            break
        else:
            if have:
                print("  %s is not a game module in any title: it starts %s" % (m, have.hex()))


def zstd_start(head):
    """Whether a file starts as zstd data: a frame, or a skippable frame (magic 0x184D2A50 to 0x184D2A5F)"""
    return head == ZSTD or (len(head) == 4 and head[1:] == b"\x2a\x4d\x18" and head[0] & 0xf0 == 0x50)


def still_in_nup_frame(f, head):
    """Whether a .zs file that starts as zstd (head: its first 18 bytes) is the .nup's own frame round a damaged file, as
    older builders wrote them: a frame whose content is as large as the file, and that starts with zeros or
    does not decompress. Only those are decompressed, and only their start: a game .zs file's content is larger than the
    file, and most of them need the game's dictionary to decompress at all"""
    if frame_content_size(head) != os.fstat(f.fileno()).st_size:
        return False
    import zstandard
    f.seek(0)
    try:
        return not any(zstandard.ZstdDecompressor().stream_reader(f, read_size=1 << 14).read(16))
    except zstandard.ZstdError:
        return True


def damaged_game_files(romfs, progress=None):
    """The romfs .zs files that do not start as zstd: in the 23.3 GB dumps three of them begin with zeros (the complete
    dump is about 23.8 GB), and the game then leaves out every model that uses one: the Water Temple's walls and floors,
    the Great Fairy Fountain's floor. Also those still in the .nup's zstd frame (still_in_nup_frame).
    progress(done, total), when given, after each file: the files are listed first, then opened one by one (about
    100,000, minutes where a virus scanner looks at each one)"""
    root = long_path(romfs)   # (walked and read as long paths; the paths returned are under romfs as given)
    paths = []   # (the long path read, the path under romfs as given)
    for folder, dirs, files in os.walk(root):
        dirs.sort()
        rel = os.path.relpath(folder, root)
        paths += [(os.path.join(folder, name), os.path.normpath(os.path.join(romfs, rel, name)))
                  for name in sorted(files) if name.endswith(".zs")]
    found = []
    for i, (path, given) in enumerate(paths):
        with open(path, "rb") as f:
            head = f.read(18)
            if not zstd_start(head[:4]) or still_in_nup_frame(f, head):
                found.append(given)
        if progress:
            progress(i + 1, len(paths))
    return found


def folder_listing(folder):
    """(name, size) of each file in folder, in the listing's order: one listing, whose entries carry the sizes on Windows"""
    with os.scandir(long_path(folder)) as entries:
        return [(entry.name, entry.stat().st_size) for entry in entries if entry.is_file()]


def stand_in_for(path, damaged=(), listings=None):
    """A whole file of the same kind beside a damaged one, to load in its place: the same last part of the name
    (_Nrm.bntx.zs: a normal map for a normal map), the longest common start of the name, then the nearest size. Never
    one of the damaged files, even one already given a stand-in. The files of its kind are ranked by name and size
    first, then opened in that order until a whole one: one or two opens, not one for each file of its kind
    (PreComputedCulling/RuntimeId holds about 35,000 .bcul.zs, too many to open for each damaged file).
    listings: folder -> folder_listing, kept across one pass's calls so a folder is listed once"""
    folder, name = os.path.split(path)
    suffix = re.search(r"(_[A-Za-z]+\d*)?(\.[^_]*)$", name).group(0)
    listing = None if listings is None else listings.get(folder)
    if listing is None:
        listing = folder_listing(folder)
        if listings is not None:
            listings[folder] = listing
    size = os.path.getsize(long_path(path))
    # (ties go to the first in the listing, as when each was opened in turn)
    ranked = sorted((-len(os.path.commonprefix((name, other))), abs(other_size - size), i, other)
                    for i, (other, other_size) in enumerate(listing)
                    if other != name and other.endswith(suffix) and os.path.join(folder, other) not in damaged)
    for *_, other in ranked:
        candidate = os.path.join(folder, other)
        with open(long_path(candidate), "rb") as f:
            if zstd_start(f.read(4)):
                return candidate
    return None


# An incomplete dump has a few damaged files (three textures in the 23.3 GB dumps). Past this many the dump is damaged
# throughout: no stand-in is looked for, and the build stops at once (rather than searching for hours)
MOST_STAND_INS = 100


def stand_in_damaged(romfs, progress=None, damaged=None):
    """Each damaged .zs file in an unpacked romfs replaced by a copy of its stand-in: (damaged, stand-in or None) each.
    Only for a romfs this tool unpacked: the player's own folder is never written to. progress: damaged_game_files'.
    damaged: the paths already known (the extraction's HEADS_NAME), so no file is opened to find them. More than
    MOST_STAND_INS damaged: none is given a stand-in (each is None) and nothing is written"""
    done = []
    if damaged is None:
        damaged = damaged_game_files(romfs, progress)
    if len(damaged) > MOST_STAND_INS:
        return [(path, None) for path in damaged]
    excluded = set(damaged)
    listings = {}
    for path in damaged:
        other = stand_in_for(path, excluded, listings)
        if other:
            shutil.copyfile(long_path(other), long_path(path + ".part"))
            os.replace(long_path(path + ".part"), long_path(path))
        done.append((path, other))
    return done


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("nup")
    ap.add_argument("--extract", metavar="DIR")
    ap.add_argument("--verify", action="store_true", help="read-only hashes/extents and expected game .zs headers; all titles unless --title")
    ap.add_argument("--title", help="index, version or title id, or wonder: the Switch 2 Edition's program "
                    "(extract default: newest; verify default: all)")
    ap.add_argument("--only", choices=("exefs", "romfs"))
    a = ap.parse_args()
    if a.verify and a.extract:
        ap.error("--verify does not extract; run extraction separately")
    try:
        nup = Nup(a.nup, strict=a.verify)
    except (OSError, ValueError, struct.error, IndexError, SystemExit) as error:
        if not a.verify:
            raise
        print("BAD package: %s" % error)
        return 1
    if a.verify:
        try:
            titles = None if a.title is None else [pick_title(nup, a.title)]
            return 1 if verify(nup, titles, a.only)["bad"] else 0
        finally:
            nup.f.close()
    print("%s: %.2f GB, %d titles, %d dirs, %d files" % (os.path.basename(a.nup), nup.file_size / 1e9,
                                                          len(nup.titles), nup.nd, nup.nf))
    for t in nup.titles:
        ex = list(nup.walk(t["exefs"]))
        ro = list(nup.walk(t["romfs"]))
        print("title %d: %016x v%d  exefs %d files (%s)  romfs %d files, %.2f GB" % (
            t["index"], t["id"], t["version"], len(ex), ", ".join("%s %d" % (p, r[2]) for p, r in ex),
            len(ro), sum(r[2] for _, r in ro) / 1e9))
        same = sum(1 for _, r in ro if r[2] != r[4])
        if same:
            print("  (%d romfs files with two different sizes)" % same)
    if a.extract:
        if a.title == "wonder":
            found = wonder_titles(nup)
            if not found:
                raise SystemExit("this .nup has no Super Mario Bros. Wonder - Nintendo Switch 2 Edition title")
            t = found[0]
        else:
            t = pick_title(nup, a.title)
        # Measure the destination volume, including an existing mount or junction.
        folder = os.path.realpath(a.extract)
        while not os.path.isdir(folder):
            parent = os.path.dirname(folder)
            if parent == folder:
                break
            folder = parent
        free = shutil.disk_usage(folder).free
        print("extracting title %d (v%d) to %s (%.0f GB free)" % (t["index"], t["version"], a.extract, free / 1e9))
        n, total = extract(nup, t, a.extract, a.only)
        print("done: %d files written, %.2f GB" % (n, total / 1e9))
        if a.only != "romfs":   # (main is ZBIC-compressed on firmware 22+: made a plain NSO for the tools)
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            import unpack
            heal(nup, t, a.extract, unpack.NAMES)
            for m in unpack.NAMES:
                p = extraction_path(a.extract, "exefs", m, temporary_suffix=".plain")
                if os.path.exists(p) and unpack.unpack_nso(p):
                    print("  %s: ZBIC -> plain NSO" % m)


if __name__ == "__main__":
    for stream in (sys.stdout, sys.stderr):   # (-I ignores PYTHONIOENCODING: a .nup's or a file's name in other letters crashed a print)
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass
    sys.exit(main())
