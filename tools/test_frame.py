#!/usr/bin/env python3
"""Compare Scene_Dispatch or Task_RunFrame in C and the interpreter from PCSX2 saves.

usage: test_frame.py [--trace] GUARDADO.p2s [...]
--entry task runs Task_RunFrame (default: Scene_Dispatch).
--trace locates the first differing instruction, including differences within tolerance.
--diagnose also reruns differing cases, correcting only FPU results from
the reference to check whether they explain all differences (the verdict is unchanged).
Does not use targets observed in build/cobertura: C is generated from the disc.
"""
import argparse, concurrent.futures, ctypes, hashlib, re, statistics, struct, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.append(str(ROOT / "research/pes6decomp/tools"))
import recomp
try:
    import r5900sim
except ImportError:   # research/ is not in Git: only the interpreter comparisons need it, not --code-only builds
    r5900sim = None

TASK, DMA_HANDLER = 0x120E80, 0x145020
ENTRY, STACK = 0x17A3C0, 0x1FFF000


class CPU(ctypes.Structure):
    _fields_ = [("r", ctypes.c_uint32 * 32),
                ("ram", ctypes.c_void_p), ("spr", ctypes.c_void_p),
                ("f", ctypes.c_uint32 * 32), ("acc", ctypes.c_uint32), ("fcc", ctypes.c_int),
                ("q", ctypes.c_uint32), ("vi", ctypes.c_uint32),
                ("clip", ctypes.c_uint32), ("acc_of", ctypes.c_int),
                ("vf", (ctypes.c_uint32 * 4) * 32), ("vacc", ctypes.c_uint32 * 4),
                ("dummy", ctypes.c_uint32 * 4),
                ("r_hi", ctypes.c_uint32 * 32), ("r_qhi", ctypes.c_uint64 * 32),
                ("hi", ctypes.c_uint64), ("lo", ctypes.c_uint64),
                ("hi1", ctypes.c_uint64), ("lo1", ctypes.c_uint64),
                ("cop0", ctypes.c_uint32 * 32), ("pc", ctypes.c_uint32),
                ("trace", ctypes.c_void_p), ("host_io", ctypes.c_int),
                ("io", ctypes.c_void_p), ("dma_spin", ctypes.c_uint32),
                ("mmio", ctypes.c_void_p), ("syscall", ctypes.c_void_p),
                ("vu_int", ctypes.c_uint16 * 16), ("vu_status", ctypes.c_uint32),
                ("vu_mac", ctypes.c_uint32), ("vu_r", ctypes.c_uint32), ("vu_p", ctypes.c_uint32)]


HOOK = ctypes.CFUNCTYPE(None, ctypes.POINTER(CPU), ctypes.c_uint32)


def build(trace, opt, fast_fpu=False, modules="match"):
    (ROOT / "build").mkdir(exist_ok=True)
    out = ROOT / "build/frame.c"
    recomp.main(out, [ENTRY, TASK, DMA_HANDLER], indirect=True, modules=modules, exact_hi=trace)
    mod_tag = "" if modules == "match" else f"-{modules.replace(',', '_')}"
    mode = f"{opt}-{'trace' if trace else 'fast'}{'-fastfpu' if fast_fpu else ''}{mod_tag}"
    lib = ROOT / f"build/frame-{mode}.dylib"
    flags = ["cc", f"-O{opt}", "-w", "-fPIC", "-DEE_HOST", "-ffp-contract=off", "-frounding-math",
             "-fno-strict-aliasing", *(["-DEE_TRACE"] if trace else []), *(["-DEE_FAST_FPU"] if fast_fpu else []), f"-I{ROOT / 'runtime'}"]
    signature = hashlib.sha256(out.read_bytes() + (ROOT / "runtime/ee.h").read_bytes()
                               + (ROOT / "runtime/frame.c").read_bytes() + repr(flags).encode()).hexdigest()
    stamp = lib.with_suffix(".stamp")
    if not lib.exists() or not stamp.exists() or stamp.read_text() != signature:
        # Small units: clang need not hold the entire match in memory at once.
        source = out.read_text()
        funcs = list(re.finditer(r"^void f_(?:\d+_)?[0-9a-f]{8}\(EE \*(?:restrict )?c\) \{", source, re.M))
        header, end = source[:funcs[0].start()], source.index("/* EE_DISPATCH */")
        # Each mode keeps its objects: fast and trace can compile concurrently.
        parts = ROOT / f"build/frame-parts-{mode}"
        parts.mkdir(exist_ok=True)
        units = []
        keep = {"dispatch.c"}
        for i in range(0, len(funcs), 128):
            path = parts / f"{i // 128}.c"
            keep.add(path.name)
            path.write_text(header + source[funcs[i].start():funcs[i + 128].start() if i + 128 < len(funcs) else end])
            units.append(path)
        for p in parts.glob("*.c"):
            if p.name not in keep:
                p.unlink()
                p.with_suffix(".o").unlink(missing_ok=True)
        path = parts / "dispatch.c"
        path.write_text(header + source[end:])
        units += [path, ROOT / "runtime/frame.c"]
        def compile_unit(path):
            obj = parts / (path.stem + ".o")
            subprocess.run(flags + ["-c", str(path), "-o", str(obj)], check=True)
            return str(obj)
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            objects = list(pool.map(compile_unit, units))
        subprocess.run(["cc", "-shared", *objects, "-lm", "-o", str(lib)], check=True)
        stamp.write_text(signature)
    run = ctypes.CDLL(str(lib)).run_frame
    run.argtypes, run.restype = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, HOOK], ctypes.c_uint64
    return run


def machine(ram, spr, entry=ENTRY):
    m = r5900sim.Machine()
    m.mem, m.scratch, m.record_writes = bytearray(ram), bytearray(spr), False
    m.io_read, m.io_write, m.syscall_hook = lambda a, n: 0, lambda a, n, v: None, lambda mm, n: None
    m.gpr[28], m.gpr[29], m.gpr[31] = 0x3EF370, STACK, r5900sim.SENTINEL
    m.pc, m.npc = entry, entry + 4
    # One step per instruction, including jal/jalr (the original method executes the slot within the jump).
    def jump(target, pc, link):
        if link is not None: m.set64(link, pc + 8)
        m.npc = target & 0xFFFFFFFF
    m._jump = jump
    return m


def dma_tick(m):
    pc = m.pc
    if not (0x144A90 <= pc < 0x144B50 or 0x105380 <= pc < 0x1053B0):
        return
    if pc == 0x144A90: m.dma_spin = 0
    m.dma_spin = getattr(m, "dma_spin", 0) + 1
    if m.dma_spin <= 400 or not 0x144A90 <= pc < 0x144B50:
        return
    keep = list(m.gpr), m.hi, m.lo, list(m.fpr), m.pc, m.npc, [list(v) for v in m.vf]
    for channel in (1, 2):
        m.gpr[4], m.gpr[29] = channel, 0x1FE0000
        result = m.call(DMA_HANDLER, max_steps=100_000)
        if result.reason != "returned": raise RuntimeError("DMA did not finish")
        m.dma_steps = getattr(m, "dma_steps", 0) + result.steps
    m.gpr, m.hi, m.lo, m.fpr, m.pc, m.npc, m.vf = keep
    m.dma_spin = 0


def first_difference(run, ram, spr, repair=False, entry=ENTRY):
    m, previous, operands, found, corrections = machine(ram, spr, entry), None, [], [], [0]
    m.record_writes = True
    def hook(ptr, pc):
        nonlocal previous, operands
        if found: return
        dma_tick(m)
        c = ptr.contents
        pairs = [(f"r{i}", c.r[i] | (c.r_hi[i] << 32) | (c.r_qhi[i] << 64), m.gpr[i]) for i in range(32)]
        pairs += [(f"f{i}", c.f[i], m.fpr[i]) for i in range(32)]
        pairs += [(f"vf{i}.{k}", c.vf[i][k], m.vf[i][k]) for i in range(32) for k in range(4)]
        pairs += [("acc", c.acc, m.acc), ("q", c.q, m.q), ("i", c.vi, m.i), ("clip", c.clip, m.vu_clip)]
        pairs += [("acc_of", c.acc_of, m.acc_of)]
        pairs += [(f"vi{i}", c.vu_int[i], m.vi[i]) for i in range(16)]
        pairs += [("vu_status", c.vu_status, m.vu_status), ("vu_mac", c.vu_mac, m.vu_mac),
                  ("vu_r", c.vu_r | 0x3F800000, m.r), ("vu_p", c.vu_p, m.p)]
        pairs += [("hi", c.hi | c.hi1 << 64, m.hi), ("lo", c.lo | c.lo1 << 64, m.lo), ("fcc", c.fcc, bool(m.fcr31 & (1 << 23)))]
        pairs += [(f"vacc.{k}", c.vacc[k], m.vacc[k]) for k in range(4)]
        wrong = [(name, x, y) for name, x, y in pairs if x != y]
        if repair:
            # Floating-point results only: never correct integers, PC, memory or branches.
            floating = [(c.f, m.fpr), (c.vacc, m.vacc)] + [(c.vf[i], m.vf[i]) for i in range(32)]
            for dest, want in floating:
                for i, value in enumerate(want):
                    if dest[i] != value: dest[i] = value; corrections[0] += 1
            for name, value in (("acc", m.acc), ("acc_of", m.acc_of), ("q", m.q), ("vi", m.i)):
                if getattr(c, name) != value: setattr(c, name, value); corrections[0] += 1
            wrong = [(name, x, y) for name, x, y in wrong
                     if not (name.startswith("vf") or name.startswith("vacc") or name.startswith("f") and name != "fcc"
                             or name in ("acc", "acc_of", "q", "i"))]
        for a, size, value in m.writes:
            # An interrupt executes several instructions between two hooks.
            # If it rewrote an address, compare its final value.
            value = m.read(a, size)
            memory, offset = m._where(a, size)
            if memory is m.scratch:
                got = ctypes.string_at(c.spr + offset, size)
            elif memory is m.mem:
                got = ctypes.string_at(c.ram + offset, size)
            else:
                continue
            if int.from_bytes(got, "little") != value:
                wrong.append((f"mem[{a:08x}]", int.from_bytes(got, "little"), value))
        m.writes.clear()
        if pc != m.pc or wrong:
            found.append((previous, pc, m.pc, wrong[:4], operands))
            return
        previous = pc
        w = struct.unpack_from("<I", ram, pc)[0]
        op, rs, rt, rd, _, _ = recomp.fields(w)
        operands = [(f"f{i}", m.fpr[i]) for i in (rd, rt)] if op == 17 and rs == 16 else []
        m.step()
    buf = (ctypes.c_uint8 * len(ram)).from_buffer_copy(ram)
    trap = run(buf, spr, entry, HOOK(hook))
    if repair:
        wrong, close, _ = compare(bytes(buf), m.mem)
        print(f"  separate diagnostic: {corrections[0]} corrected FPU results; "
              f"{len(found)} remaining execution divergences; RAM {len(wrong)} different, {close} within tolerance; trap {trap & 0xFFFFFFFF:08x}")
        if found:
            prev, pc, refpc, differences, _ = found[0]
            print(f"  non-FPU divergence after {prev:08x}: C {pc:08x}, reference {refpc:08x}; {differences}")
        return
    if found:
        prev, pc, refpc, wrong, operands = found[0]
        w = struct.unpack_from("<I", ram, prev)[0] if prev is not None else 0
        print(f"  first divergence after {prev:08x} ({w:08x}); next C {pc:08x}, reference {refpc:08x}")
        for name, x, y in wrong:
            print(f"    {name}: C {x:08x}, reference {y:08x}")
        for name, value in operands:
            f = struct.unpack("<f", struct.pack("<I", value))[0]
            print(f"    operand {name}: {value:08x} ({f:.9g})")
    else:
        print("  trace: identical registers")


def compare(a, b):
    wrong, close, worst = [], 0, 0.0
    # Only the temporary 64 KiB stack is excluded; RAM above it is also compared.
    for lo, hi in ((0, STACK - 0x10000), (STACK, len(a))):
        for p in range(lo, hi, 4096):
            end = min(p + 4096, hi)
            if a[p:end] == b[p:end]: continue
            for i in range(p, end, 4):
                if a[i:i + 4] == b[i:i + 4]: continue
                x, y = struct.unpack_from("<f", a, i)[0], struct.unpack_from("<f", b, i)[0]
                if abs(x - y) <= max(0.01, abs(y) * 1e-5):
                    close += 1; worst = max(worst, abs(x - y))
                else:
                    wrong.append((i, x, y, a[i:i + 4].hex(), b[i:i + 4].hex()))
    return wrong, close, worst


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--entry", choices=("scene", "task"), default="scene")
    parser.add_argument("--opt", choices=(0, 1, 2), type=int, default=2)
    parser.add_argument("--modules", default="match")
    parser.add_argument("--trace", action="store_true")
    parser.add_argument("--diagnose", action="store_true")
    parser.add_argument("paths", nargs="+")
    args = parser.parse_args()
    entry = TASK if args.entry == "task" else ENTRY
    args.trace |= args.diagnose
    run, failed = build(args.trace, args.opt, modules=args.modules), False
    for path in args.paths:
        ram, spr = (subprocess.run(["7zz", "e", "-so", str(Path(path).expanduser()), name],
                                  capture_output=True, check=True).stdout
                    for name in ("eeMemory.bin", "Scratchpad.bin"))
        if len(ram) != 32 << 20 or len(spr) != 0x4000 or struct.unpack_from("<4sI", ram, 0x930000) != (b"MWo3", 17):
            raise SystemExit(f"{path}: not an in-match save")
        m, steps, start = machine(ram, spr, entry), 0, time.perf_counter()
        while m.pc != r5900sim.SENTINEL and steps < 20_000_000:
            dma_tick(m)
            m.step(); steps += 1
        ref_seconds = time.perf_counter() - start
        if m.pc != r5900sim.SENTINEL: raise RuntimeError(f"reference did not finish: {m.pc:08x}")
        times = []
        for _ in range(5):
            buf = (ctypes.c_uint8 * len(ram)).from_buffer_copy(ram)
            start = time.perf_counter()
            trap = run(buf, spr, entry, HOOK())
            times.append(time.perf_counter() - start)
            if trap: break
        total = steps + getattr(m, "dma_steps", 0)
        print(f"{Path(path).name}: {total:,} instructions; C {statistics.median(times) * 1000:.3f} ms; interpreter {ref_seconds:.3f} s")
        if trap:
            failed = True; print(f"  unknown target/unsupported instruction: {trap & 0xFFFFFFFF:08x}")
        else:
            wrong, close, worst = compare(bytes(buf), m.mem)
            print(f"  {len(wrong)} differing words, {close} within tolerance; largest rounding difference {worst:g}")
            for a, x, y, xb, yb in wrong[:8]: print(f"    {a:08x}: {x:g} ({xb}) instead of {y:g} ({yb})")
            failed |= bool(wrong)
        if args.trace: first_difference(run, ram, spr, entry=entry)
        if args.diagnose and not trap and (wrong or close): first_difference(run, ram, spr, repair=True, entry=entry)
    return failed


if __name__ == "__main__":
    sys.exit(bool(main()))
