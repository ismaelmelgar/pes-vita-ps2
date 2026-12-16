#!/usr/bin/env python3
"""Compare ball physics against the interpreter across all RAM.

The default mode is exact; --fast-fpu tests the EE_FAST_FPU option.
"""
import argparse, ctypes, random, struct, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.append(str(ROOT / "research/pes6decomp/tools"))
import recomp
import r5900sim

BALL, DT_PTR, DT, STACK, OWNER = 0x5A0B90, 0x3E74CC, 0x1E00000, 0x1F00000, 0x58E5B0
ENTRY, GP = 0x285100, 0x3EF370


def build(fast_fpu=False):
    c, lib = ROOT / "build/ball.c", ROOT / "build/ball.dylib"
    recomp.main(str(c), [ENTRY])
    subprocess.run(["cc", "-O2", "-w", "-shared", "-fPIC", "-DEE_HOST", *(["-DEE_FAST_FPU"] if fast_fpu else []), "-ffp-contract=off", "-frounding-math", "-fno-strict-aliasing",
                    f"-I{ROOT / 'runtime'}", str(c), str(ROOT / "runtime/hostlib.c"), "-lm", "-o", str(lib)], check=True)
    f = ctypes.CDLL(str(lib)).run_ball
    f.argtypes, f.restype = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32), ctypes.c_float], ctypes.c_uint32
    return f


def diff(a, b, end):
    """(address, value in b) for each differing word."""
    return [(i, struct.unpack_from("<I", b, i)[0]) for p in range(0, end, 4096) if a[p:p + 4096] != b[p:p + 4096]
            for i in range(p, p + 4096, 4) if a[i:i + 4] != b[i:i + 4]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cases", type=int, nargs="?", default=200)
    parser.add_argument("--fast-fpu", action="store_true", help="test optional native arithmetic with rounding tolerance")
    args = parser.parse_args()
    N = args.cases
    run, rng = build(args.fast_fpu), random.Random(6)
    base = bytearray(32 << 20)
    for va, b in recomp.segments():
        base[va:va + len(b)] = b
    (ROOT / "build/ram.bin").write_bytes(base.rstrip(b"\0"))
    clean, cases = bytes(base), []              # cases for the Vita test
    struct.pack_into("<I", base, 0x3E7574, BALL)
    struct.pack_into("<I", base, DT_PTR, DT)
    struct.pack_into("<f", base, DT, 1.2)
    # air resistance and spin: the game writes these constants at startup
    struct.pack_into("<f", base, 0x591BF8, 4551266.0)
    struct.pack_into("<f", base, 0x591C00, 1400000.0)
    same = close = bad = skipped = moved = 0
    worst = 0.0
    reasons = {}
    for n in range(N):
        ram, state = bytearray(base), (1, 2)[n % 2]
        y = -28.0 if state == 2 else rng.uniform(-900, -28)
        struct.pack_into("<3f", ram, BALL + 0x10, rng.uniform(-12000, 12000), y, rng.uniform(-8000, 8000))
        struct.pack_into("<f", ram, BALL + 0x30, 0.0 if state == 2 else rng.uniform(-6000, 6000))
        struct.pack_into("<i", ram, BALL + 0x50, rng.randrange(0x100, 0x6000))
        struct.pack_into("<H", ram, BALL + 0x58, rng.randrange(0x10000))
        ram[BALL + 0x62] = state
        struct.pack_into("<H", ram, BALL + 0x6A, rng.choice((0, rng.randrange(1, 200))))
        struct.pack_into("<i", ram, BALL + 0x74, rng.randrange(-3000, 3000))
        struct.pack_into("<f", ram, BALL + 0xF8, 60.0)
        start = ram[BALL + 0x10:BALL + 0x1C]
        g = [0] * 32
        g[4:12] = [0, *(BALL + o for o in (0x62, 0x50, 0x30, 0x10, 0x14, 0x18, 0x58))]
        g[28], g[29], g[31] = GP, STACK, r5900sim.SENTINEL
        # arguments 9 and above: on the stack, 8 bytes apart
        for i, v in enumerate((BALL + 0x74, BALL + 0x6A, BALL + 0x6C, OWNER)):
            struct.pack_into("<Q", ram, STACK + 8 * i, v)

        before = bytes(ram)
        m = r5900sim.Machine()
        m.mem, m.record_writes = bytearray(ram), False
        for i, v in enumerate(g):
            m.gpr[i] = r5900sim.sx64(v)
        m.fpr[12] = struct.unpack("<I", struct.pack("<f", 1.2))[0]
        err = None
        try:
            r = m.call(ENTRY)
            err = None if r.reason == "returned" else r.reason
        except (r5900sim.Fault, r5900sim.Unimplemented) as e:
            err = str(e)
        buf = (ctypes.c_uint8 * len(ram)).from_buffer(ram)
        trap = run(ctypes.addressof(buf), (ctypes.c_uint32 * 32)(*g), 1.2)
        del buf
        if err or trap:
            skipped += 1
            k = f"reference: {err} / translated: {trap:08x}"
            reasons[k] = reasons.get(k, 0) + 1
            continue
        if len(cases) < 200:
            ins, outs = diff(clean, before, len(clean)), diff(before, m.mem, STACK - 0x10000)
            cases.append(struct.pack("<3I32If", r.steps, len(ins), len(outs), *g, 1.2)
                         + b"".join(struct.pack("<2I", *w) for w in ins + outs))
        moved += ram[BALL + 0x10:BALL + 0x1C] != start
        # the stack below STACK is temporary function storage
        if ram[:STACK - 0x10000] == m.mem[:STACK - 0x10000]:
            same += 1
            continue
        # same criterion as vita/main.c: any RAM word, with rounding tolerance for floats
        wrong = []
        for a, want in diff(ram, m.mem, STACK - 0x10000):
            x, y = struct.unpack_from("<f", ram, a)[0], struct.unpack("<f", struct.pack("<I", want))[0]
            if abs(x - y) <= max(0.01, abs(y) * 1e-5):
                worst = max(worst, abs(x - y))
            else:
                wrong.append(f"{a:x}: {x:g} instead of {y:g}")
        if not wrong:
            close += 1
        else:
            bad += 1
            if bad <= 5:
                print("case", n, "state", state, wrong[:5])
    (ROOT / "build/cases.bin").write_bytes(struct.pack("<I", len(cases)) + b"".join(cases))
    print(f"{N} cases: {same} identical across all RAM, {close} with rounding differences, {bad} different, {skipped} not compared; ball moves in {moved}; largest difference {worst:g}")
    for k, v in reasons.items():
        print(f"  {v} × {k}")
    return bad or skipped or moved < N


if __name__ == "__main__":
    sys.exit(bool(main()))
