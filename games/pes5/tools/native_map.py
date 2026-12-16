#!/usr/bin/env python3
"""Map the constants of pes6-vita natives (vita/live/native*.c) to PES5 by pairing each PES6 function with its PES5 twin.

The twins have the same instructions except for global addresses (lui + offset), gp offsets and call targets. Walking both
functions in step gives, per native, three maps: absolute address PES6 -> PES5, gp offset PES6 -> PES5 and callee PES6 -> PES5.
Every pair must agree (an address that maps to two places is an error), and any other instruction difference is an error.

Usage: tools/native_map.py [--pes6-disc ../../disc] [--pes5-disc build/boot/disc] 0x1493F0:0x148C70 ...
Prints JSON per native {"pes5", "abs", "lui", "gp", "calls"} for profiles/pes5.json "natives_ported".
"""
import argparse
import json
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def elf_segments(path):
    e = path.read_bytes()
    phoff, phnum = struct.unpack_from("<I", e, 28)[0], struct.unpack_from("<H", e, 44)[0]
    out = []
    for i in range(phnum):
        _, off, va, _, size = struct.unpack_from("<5I", e, phoff + 32 * i)
        if size:
            out.append((va, e[off:off + size]))
    return out


def overlay(path, ident):
    a = path.read_bytes()
    for m in range(struct.unpack_from("<I", a, 4)[0]):
        off, size = struct.unpack_from("<II", a, 8 + 8 * m)
        if struct.unpack_from("<I", a, off + 4)[0] == ident:
            return [(struct.unpack_from("<I", a, off + 8)[0], a[off:off + size])]
    return []


class Code:
    def __init__(self, segs):
        self.segs = segs

    def word(self, a):
        for va, b in self.segs:
            if va <= a < va + len(b) - 3:
                return struct.unpack_from("<I", b, a - va)[0]
        raise ValueError(f"no code at {a:08x}")

    def function(self, a):
        """Words up to the last `jr ra` + delay slot reachable before the next function prologue."""
        words, i, last = [], 0, None
        while i < 8192:
            w = self.word(a + 4 * i)
            if i and w >> 16 == 0x27BD and w & 0x8000:      # next prologue (addiu sp, sp, -n)
                break
            words.append(w)
            if w == 0x03E00008:
                last = i + 1
            i += 1
            if last is not None and i > last and (w == 0 or i - last > 64):
                break
        return words[:last + 1] if last is not None else words


def simm(w):
    return (w & 0xFFFF) - ((w >> 15 & 1) << 16)


def pair(c6, c5, a6, a5):
    w6, w5 = c6.function(a6), c5.function(a5)
    n = min(len(w6), len(w5))
    abs_map, gp_map, calls, lui = {}, {}, {}, {}
    hi6, hi5 = {}, {}

    def put(d, k, v, what, at):
        if d.setdefault(k, v) != v:
            raise SystemExit(f"{a6:x}: {what} {k:#x} maps to {d[k]:#x} and {v:#x} (at {at:x})")

    for k in range(n):
        x, y, at = w6[k], w5[k], a6 + 4 * k
        op, rs, rt = x >> 26, x >> 21 & 31, x >> 16 & 31
        if op == 3 or op == 2:
            if (y >> 26) != op:
                raise SystemExit(f"{at:x}: {x:08x} vs {y:08x}")
            put(calls, (at & 0xF0000000) | (x & 0x3FFFFFF) << 2, ((a5 + 4 * k) & 0xF0000000) | (y & 0x3FFFFFF) << 2, "call", at)
            continue
        if op == 15:                                         # lui
            if (x ^ y) & 0xFFFF0000:
                raise SystemExit(f"{at:x}: {x:08x} vs {y:08x}")
            hi6[rt], hi5[rt] = (x & 0xFFFF) << 16, (y & 0xFFFF) << 16
            put(lui, hi6[rt], hi5[rt], "lui", at)
            continue
        if op == 0 or op in (0x11, 0x12, 0x1C) or op in (4, 5, 6, 7, 1, 0x14, 0x15, 0x16, 0x17):
            if x != y:
                raise SystemExit(f"{at:x}: {x:08x} vs {y:08x} (not an address)")
            if op == 0 and (x >> 11 & 31) in hi6:            # register overwritten
                hi6.pop(x >> 11 & 31, None), hi5.pop(x >> 11 & 31, None)
            continue
        if (x ^ y) & 0xFFFF0000:
            raise SystemExit(f"{at:x}: {x:08x} vs {y:08x}")
        if rs == 28:
            if x != y:
                put(gp_map, simm(x), simm(y), "gp offset", at)
        elif rs in hi6:
            put(abs_map, (hi6[rs] + simm(x)) & 0xFFFFFFFF, (hi5[rs] + simm(y)) & 0xFFFFFFFF, "address", at)
        elif x != y:
            raise SystemExit(f"{at:x}: {x:08x} vs {y:08x} (offset without a known base)")
        if op in (9, 13) and rt != rs:                       # addiu/ori into another register: it now holds the address
            if rs in hi6:
                hi6[rt], hi5[rt] = (hi6[rs] + simm(x)) & 0xFFFFFFFF, (hi5[rs] + simm(y)) & 0xFFFFFFFF
            else:
                hi6.pop(rt, None), hi5.pop(rt, None)
        elif op in (0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37, 0x1A, 0x1B, 0x1E, 0xA, 0xB, 0x9, 0xC, 0xD, 0xE):
            hi6.pop(rt, None), hi5.pop(rt, None)
    if len(w6) != len(w5):
        raise SystemExit(f"{a6:x}: {len(w6)} words, PES5 {a5:x} has {len(w5)}")
    return abs_map, gp_map, calls, lui


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--pes6-disc", type=Path, default=ROOT.parents[1] / "disc")
    p.add_argument("--pes5-disc", type=Path, default=ROOT / "build/boot/disc")
    p.add_argument("--callees", action="store_true", help="also merge the maps of the functions they call")
    p.add_argument("pairs", nargs="+", help="PES6:PES5 function addresses")
    a = p.parse_args()
    c6 = Code(elf_segments(next(a.pes6_disc.glob("SLES_*"))) + overlay(a.pes6_disc / "OVER.AFS", 17))
    c5 = Code(elf_segments(a.pes5_disc / "SLES_535.44") + overlay(a.pes5_disc / "OVER.AFS", 18))
    out = {}
    for spec in a.pairs:
        a6, a5 = (int(x, 16) for x in spec.split(":"))
        ab, gp, calls, lui = pair(c6, c5, a6, a5)
        if a.callees:          # natives that inline their callees also use the callees' globals (0x132990 in 0x1435B0)
            for k6, k5 in sorted(calls.items()):
                try:
                    cab, cgp, _, _ = pair(c6, c5, k6, k5)
                except SystemExit:
                    continue
                for d, extra in ((ab, cab), (gp, cgp)):
                    for k, v in extra.items():
                        if d.setdefault(k, v) != v:
                            raise SystemExit(f"{a6:x}: callee {k6:x} maps {k:#x} to {v:#x}, the native to {d[k]:#x}")
        out[f"{a6:#x}"] = {"pes5": f"{a5:#x}",
                           "abs": {f"{k:#x}": f"{v:#x}" for k, v in sorted(ab.items())},
                           "lui": {f"{k:#x}": f"{v:#x}" for k, v in sorted(lui.items())},
                           "gp": {str(k): str(v) for k, v in sorted(gp.items())},
                           "calls": {f"{k:#x}": f"{v:#x}" for k, v in sorted(calls.items())}}
    print(json.dumps(out, indent=1))


if __name__ == "__main__":
    main()
