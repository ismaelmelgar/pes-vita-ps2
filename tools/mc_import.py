#!/usr/bin/env python3
"""Copies the files of a PS2 memory card image (PCSX2 .ps2, 8 MB, with or without ECC) into the folder format of
runtime/card.c (one host folder per card: mc0/BESLES-.../files).

usage: mc_import.py CARD.ps2 DESTINATION [SAVE ...]   (mc_import.py --test checks it on a synthetic card)
DESTINATION is the card folder, e.g. build/boot/mc0 or a copy of ux0:data/pes6vita/mc0. With SAVE names (top-level
directories such as BESLES-54362PES6OPT) only those are copied. Existing files with the same name are overwritten.
Written from the public description of the card file system: superblock, indirect FAT and 512-byte directory entries.
"""
import os, struct, sys
from pathlib import Path

MAGIC = b"Sony PS2 Memory Card Format "
EXISTS, DIR, FILE = 0x8000, 0x20, 0x10


class Card:
    def __init__(self, raw):
        if not raw.startswith(MAGIC): raise SystemExit("not a PS2 memory card image")
        self.page, ppc = struct.unpack_from("<HH", raw, 0x28)
        clusters, = struct.unpack_from("<I", raw, 0x30)
        stride = self.page + 16 if len(raw) == clusters * ppc * (self.page + 16) else self.page
        # Pages without their ECC bytes (PCSX2 keeps 16 per 512-byte page)
        self.data = b"".join(raw[i:i + self.page] for i in range(0, len(raw), stride))
        self.cluster = self.page * ppc
        self.alloc, = struct.unpack_from("<I", raw, 0x34)
        self.root, = struct.unpack_from("<I", raw, 0x3C)
        self.ifc = struct.unpack_from("<32I", raw, 0x50)

    def read_cluster(self, absolute):
        return self.data[absolute * self.cluster:(absolute + 1) * self.cluster]

    def fat(self, n):
        per = self.cluster // 4
        indirect = self.read_cluster(self.ifc[n // per // per])
        table = self.read_cluster(struct.unpack_from("<I", indirect, (n // per % per) * 4)[0])
        return struct.unpack_from("<I", table, n % per * 4)[0]

    def chain(self, first, size):
        out, n = bytearray(), first
        while len(out) < size:
            out += self.read_cluster(self.alloc + n)
            entry = self.fat(n)
            if not entry & 0x80000000 or entry & 0x7FFFFFFF == 0x7FFFFFFF: break
            n = entry & 0x7FFFFFFF
        return bytes(out[:size])

    def entries(self, first, count):
        raw = self.chain(first, count * 512)
        for i in range(count):
            e = raw[i * 512:(i + 1) * 512]
            mode, length = struct.unpack_from("<HxxI", e, 0)
            cluster, = struct.unpack_from("<I", e, 0x10)
            name = e[0x40:0x60].split(b"\0")[0].decode("ascii", "replace")
            if mode & EXISTS and name not in (".", ".."): yield mode, length, cluster, name

    def root_entries(self):
        # The root's own "." entry holds the number of entries in the root directory.
        count, = struct.unpack_from("<I", self.chain(self.root, 512), 4)
        return self.entries(self.root, count)


def copy(card, entries, to, only=None):
    for mode, length, cluster, name in entries:
        if only is not None and name not in only: continue
        if "/" in name or name in ("", ".", ".."): continue
        target = to / name
        if mode & DIR:
            target.mkdir(parents=True, exist_ok=True)
            copy(card, card.entries(cluster, length), target)
        elif mode & FILE:
            target.write_bytes(card.chain(cluster, length))
            print(f"{target} {length}")


def self_test():
    """A 16-cluster card with /BESDIR/DATA (1500 bytes over two clusters), with and without ECC bytes."""
    import tempfile
    img = bytearray(b"\xff" * 16 * 1024)
    img[:len(MAGIC)] = MAGIC
    struct.pack_into("<HHHHIIII", img, 0x28, 512, 2, 16, 0, 16, 4, 16, 0)   # page, pages per cluster, ..., root cluster
    struct.pack_into("<I", img, 0x50, 1)                          # ifc_list[0]: indirect FAT in cluster 1
    struct.pack_into("<I", img, 1024, 2)                          # indirect FAT -> FAT in cluster 2
    end = 0xFFFFFFFF
    struct.pack_into("<6I", img, 2048, 0x80000001, end, 0x80000003, end, 0x80000005, end)
    def entry(cluster, i, mode, length, first, name):
        at = (4 + cluster) * 1024 + i * 512
        img[at:at + 512] = bytes(512)
        struct.pack_into("<HxxI", img, at, mode, length)
        struct.pack_into("<I", img, at + 0x10, first)
        img[at + 0x40:at + 0x40 + len(name)] = name
    entry(0, 0, EXISTS | DIR, 3, 0, b"."); entry(0, 1, EXISTS | DIR, 0, 0, b".."); entry(1, 0, EXISTS | DIR, 3, 2, b"BESDIR")
    entry(2, 0, EXISTS | DIR, 3, 2, b"."); entry(2, 1, EXISTS | DIR, 0, 0, b".."); entry(3, 0, EXISTS | FILE, 1500, 4, b"DATA")
    payload = bytes(i % 251 for i in range(1500))
    img[8 * 1024:8 * 1024 + 1500] = payload
    ecc = b"".join(img[i:i + 512] + bytes(16) for i in range(0, len(img), 512))
    for raw in (bytes(img), ecc):
        with tempfile.TemporaryDirectory() as d:
            card = Card(raw)
            copy(card, card.root_entries(), Path(d))
            assert (Path(d) / "BESDIR/DATA").read_bytes() == payload
    print("self-test passed")


def main():
    if sys.argv[1:] == ["--test"]: return self_test()
    if len(sys.argv) < 3: raise SystemExit(__doc__)
    card = Card(Path(sys.argv[1]).read_bytes())
    to = Path(sys.argv[2])
    to.mkdir(parents=True, exist_ok=True)
    copy(card, card.root_entries(), to, set(sys.argv[3:]) or None)


if __name__ == "__main__":
    main()
