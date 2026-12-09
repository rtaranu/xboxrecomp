#!/usr/bin/env python3
"""Read one file from an xemu hard-disk image (qcow2, FATX), read-only.

    python hdd_read.py <xbox_hdd.qcow2> [path on E:] [-o out] [--ls]

The default path is the kernel_threads title's results file. Needs nothing but
Python. Close xemu first, or the image may not hold the file's last writes.
"""
import argparse
import struct
import sys
import zlib

DEFAULT_PATH = r"TDATA\kernel-threads\results.txt"

# The retail disk layout: where the data partition (E:) starts and its size.
E_OFFSET = 0xABE80000
E_SIZE = 0x1312D6000


class Qcow2:
    """The guest's view of a qcow2 image: read(offset, length)."""

    def __init__(self, path):
        self.f = open(path, "rb")
        h = self.f.read(112)
        magic, version = struct.unpack(">4sI", h[:8])
        if magic != b"QFI\xfb" or version not in (2, 3):
            sys.exit("not a qcow2 image (version 2 or 3)")
        (backing_off, _bs, self.cluster_bits, self.size, crypt, l1_size,
         l1_off) = struct.unpack(">QIIQIIQ", h[8:48])
        if backing_off or crypt:
            sys.exit("backing files and encryption are not supported")
        if version == 3:
            incompatible = struct.unpack(">Q", h[72:80])[0]
            header_len = struct.unpack(">I", h[100:104])[0]
            if incompatible & ~0x3:      # beyond dirty / corrupt
                sys.exit("qcow2 feature bits 0x%x are not supported" % incompatible)
            if header_len > 104 and h[104] != 0:
                sys.exit("only zlib-compressed clusters are supported")
        self.cluster = 1 << self.cluster_bits
        self.l2_entries = self.cluster // 8
        self.f.seek(l1_off)
        self.l1 = struct.unpack(">%dQ" % l1_size, self.f.read(8 * l1_size))
        self.l2_cache = {}
        self.last = (None, None)

    def _l2(self, l1_index):
        if l1_index >= len(self.l1):
            return None
        off = self.l1[l1_index] & 0x00FFFFFFFFFFFE00
        if not off:
            return None
        t = self.l2_cache.get(off)
        if t is None:
            self.f.seek(off)
            t = struct.unpack(">%dQ" % self.l2_entries, self.f.read(self.cluster))
            self.l2_cache[off] = t
        return t

    def _cluster(self, index):
        if self.last[0] == index:
            return self.last[1]
        l2 = self._l2(index // self.l2_entries)
        entry = l2[index % self.l2_entries] if l2 else 0
        if entry & (1 << 62):            # compressed
            x = 62 - (self.cluster_bits - 8)
            off = entry & ((1 << x) - 1)
            sectors = ((entry >> x) & ((1 << (self.cluster_bits - 8)) - 1)) + 1
            self.f.seek(off)
            raw = self.f.read(sectors * 512 - (off & 511))
            data = zlib.decompressobj(-15).decompress(raw, self.cluster)
        else:
            off = entry & 0x00FFFFFFFFFFFE00
            if not off or (entry & 1):   # unallocated, or reads as zeros
                data = bytes(self.cluster)
            else:
                self.f.seek(off)
                data = self.f.read(self.cluster)
        data = data.ljust(self.cluster, b"\0")
        self.last = (index, data)
        return data

    def read(self, offset, length):
        out = bytearray()
        while length > 0:
            index, within = divmod(offset, self.cluster)
            n = min(length, self.cluster - within)
            out += self._cluster(index)[within:within + n]
            offset += n
            length -= n
        return bytes(out)


class Fatx:
    def __init__(self, disk, offset, size):
        self.disk, self.base = disk, offset
        magic, _vol, spc, self.root = struct.unpack("<4sIII", disk.read(offset, 16))
        if magic != b"FATX":
            sys.exit("no FATX volume at 0x%x (found %r)" % (offset, magic))
        self.cluster = spc * 512
        clusters = size // self.cluster
        self.wide = clusters >= 0xFFF0
        fat_bytes = clusters * (4 if self.wide else 2)
        self.fat = offset + 0x1000
        self.data = self.fat + ((fat_bytes + 0xFFF) & ~0xFFF)

    def _next(self, c):
        if self.wide:
            n = struct.unpack("<I", self.disk.read(self.fat + 4 * c, 4))[0]
            return None if n >= 0xFFFFFFF0 else n
        n = struct.unpack("<H", self.disk.read(self.fat + 2 * c, 2))[0]
        return None if n >= 0xFFF0 else n

    def chain(self, first, size=None):
        out, c, seen = bytearray(), first, 0
        while c and (size is None or len(out) < size):
            out += self.disk.read(self.data + (c - 1) * self.cluster, self.cluster)
            c = self._next(c)
            seen += 1
            if seen > 1 << 20:
                sys.exit("cluster chain does not end")
        return bytes(out if size is None else out[:size])

    def entries(self, first):
        """(name, is_dir, first cluster, size) for each live entry."""
        raw = self.chain(first)
        for i in range(0, len(raw), 64):
            n, attr = raw[i], raw[i + 1]
            if n in (0x00, 0xFF):
                break
            if n == 0xE5 or n > 42:
                continue
            name = raw[i + 2:i + 2 + n].decode("ascii", "replace")
            cluster, size = struct.unpack("<II", raw[i + 44:i + 52])
            yield name, bool(attr & 0x10), cluster, size

    def find(self, path):
        cluster, found = self.root, None
        parts = [p for p in path.replace("/", "\\").split("\\") if p]
        for k, part in enumerate(parts):
            found = None
            for e in self.entries(cluster):
                if e[0].lower() == part.lower():
                    found = e
                    break
            if found is None:
                sys.exit("not found: %s (at '%s')" % (path, part))
            if k < len(parts) - 1 and not found[1]:
                sys.exit("not a directory: %s" % part)
            cluster = found[2]
        return found or ("", True, self.root, 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("image")
    ap.add_argument("path", nargs="?", default=DEFAULT_PATH)
    ap.add_argument("-o", "--out", help="write here instead of standard output")
    ap.add_argument("--ls", action="store_true", help="list the directory at path")
    a = ap.parse_args()

    fs = Fatx(Qcow2(a.image), E_OFFSET, E_SIZE)
    name, is_dir, cluster, size = fs.find(a.path)
    if a.ls:
        if not is_dir:
            sys.exit("not a directory: %s" % a.path)
        for n, d, _c, s in fs.entries(cluster):
            print("%10s  %s" % ("<dir>" if d else s, n))
        return
    if is_dir:
        sys.exit("%s is a directory (use --ls)" % a.path)
    data = fs.chain(cluster, size) if size else b""
    if a.out:
        with open(a.out, "wb") as f:
            f.write(data)
        print("%d bytes -> %s" % (len(data), a.out))
    else:
        sys.stdout.buffer.write(data)


if __name__ == "__main__":
    main()
