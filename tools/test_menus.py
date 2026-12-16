#!/usr/bin/env python3
"""Test C menu modules against the R5900 interpreter.

Translate the resident and 8 menu modules separately (bootset, defaultdataset, title,
memorycard, select, select1, formation and ime), compile one shared library and
check all RAM (bit by bit):
- Execution of real functions in all 8 menu modules.
- Dynamic dispatch at shared addresses (0x00930080 and 0x009301f0 in defaultdataset vs select).
- Direct resident `jal` dispatch to overlays sharing a region (select1 and formation).
- Clean trap when calling an address in an unloaded overlay.
"""
import concurrent.futures, ctypes, hashlib, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.append(str(ROOT / "research/pes6decomp/tools"))
import recomp
import test_frame
import r5900sim

# (module loaded in RAM, entry address, description)
CASES = [
    ("bootset",        0x008f7370, "bootset: internal routine"),
    ("bootset",        0x008f7540, "bootset: RAM write"),
    ("title",          0x008f6080, "title: region entry 5"),
    ("title",          0x008f6b60, "title: internal routine"),
    ("defaultdataset", 0x00930080, "defaultdataset: shared address 0x930080"),
    ("select",         0x00930080, "select: shared address 0x930080"),
    ("defaultdataset", 0x009301f0, "defaultdataset: shared address 0x9301f0"),
    ("select",         0x009301f0, "select: shared address 0x9301f0"),
    ("memorycard",     0x0061f950, "memorycard: internal routine"),
    ("select1",        0x008b2880, "select1: region entry 4"),
    ("select1",        0x002459d0, "resident -> direct jal to select1"),
    ("formation",      0x008b2c70, "formation: internal routine"),
    ("formation",      0x0036d200, "resident -> direct jal to formation"),
    ("ime",            0x00d09fb0, "ime: internal routine"),
]


def build():
    out_dir = ROOT / "build/menu-modules"
    obj_dir = ROOT / "build/menu-modules-obj"
    lib = ROOT / "build/menu-modules.dylib"
    stats = recomp.translate_modules(out_dir, "menu", trace=False, include_resident=True)
    flags = ["cc", "-O2", "-w", "-fPIC", "-DEE_HOST", "-ffp-contract=off", "-frounding-math",
             "-fno-strict-aliasing", f"-I{ROOT / 'runtime'}"]
    ee_bytes = (ROOT / "runtime/ee.h").read_bytes()
    frame_bytes = (ROOT / "runtime/frame.c").read_bytes()
    hdr_bytes = b"".join(p.read_bytes() for p in sorted(out_dir.glob("*.h")))
    base_sig = ee_bytes + hdr_bytes + repr(flags).encode()

    obj_dir.mkdir(parents=True, exist_ok=True)
    units = sorted(out_dir.glob("*.c")) + [ROOT / "runtime/frame.c"]

    def compile_unit(path):
        obj = obj_dir / (path.stem + ".o")
        stamp = obj.with_suffix(".sha")
        sig = hashlib.sha256(path.read_bytes() + base_sig).hexdigest()
        if not obj.exists() or not stamp.exists() or stamp.read_text() != sig:
            subprocess.run(flags + ["-c", str(path), "-o", str(obj)], check=True)
            stamp.write_text(sig)
        return str(obj)

    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
        objs = list(pool.map(compile_unit, units))

    link_sig = hashlib.sha256(b"".join(Path(o).with_suffix(".sha").read_bytes() for o in objs) + frame_bytes).hexdigest()
    lib_stamp = lib.with_suffix(".sha")
    if not lib.exists() or not lib_stamp.exists() or lib_stamp.read_text() != link_sig:
        subprocess.run(["cc", "-shared", *objs, "-lm", "-o", str(lib)], check=True)
        lib_stamp.write_text(link_sig)

    run = ctypes.CDLL(str(lib)).run_frame
    run.argtypes, run.restype = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, test_frame.HOOK], ctypes.c_uint64
    return run, stats


def main():
    run, stats = build()
    ovl_total = sum(nf for mid, _, nf, _, _ in stats if mid > 0)
    ovl_unsup = sum(nu for mid, _, _, nu, _ in stats if mid > 0)
    print(f"built 8 menu modules + resident ({ovl_total} menu functions, {ovl_unsup} unsupported)")

    base_ram = bytearray(32 << 20)
    for va, data in recomp.resident_segments():
        base_ram[va:va + len(data)] = data
    by_name = {m.name: m for m in recomp.overlays().values()}
    spr = bytes(0x4000)

    failed = False
    shared_ram = {}
    for mod_name, entry, desc in CASES:
        mod = by_name[mod_name]
        ram = bytearray(base_ram)
        ram[mod.va:mod.va + len(mod.data)] = mod.data

        m = test_frame.machine(ram, spr, entry)
        steps = 0
        while m.pc != r5900sim.SENTINEL and steps < 500_000:
            m.step()
            steps += 1
        if m.pc != r5900sim.SENTINEL:
            print(f"FAIL {desc}: interpreter did not finish (pc {m.pc:08x})")
            failed = True
            continue

        buf = (ctypes.c_uint8 * len(ram)).from_buffer_copy(ram)
        trap = run(buf, spr, entry, test_frame.HOOK())
        if trap:
            print(f"FAIL {desc}: C trap at {trap & 0xFFFFFFFF:08x}")
            failed = True
            continue

        got_ram = bytes(buf)
        wrong, close, worst = test_frame.compare(got_ram, m.mem)
        changed = sum(1 for a in range(0, test_frame.STACK - 0x10000, 4) if got_ram[a:a + 4] != ram[a:a + 4])
        status = "OK" if not wrong and not close else "DIFFERENT"
        print(f"  {status:8s} {desc:48s} | {steps:6,} inst | {changed:5,} changed RAM words | {len(wrong)} different, {close} rounding")
        if wrong or close:
            failed = True
        if entry in (0x00930080, 0x009301f0):
            shared_ram[(mod_name, entry)] = got_ram

    # Check shared addresses actually execute different functions
    for addr in (0x00930080, 0x009301f0):
        same = shared_ram.get(("defaultdataset", addr)) == shared_ram.get(("select", addr))
        print(f"  {'FAIL' if same else 'OK':8s} shared address {addr:08x}: defaultdataset != select -> {'IDENTICAL' if same else 'different'}")
        failed |= same

    # Check for a clean trap without a module loaded at 0x930000
    buf = (ctypes.c_uint8 * len(base_ram)).from_buffer_copy(base_ram)
    trap = run(buf, spr, 0x00930080, test_frame.HOOK())
    trapped_ok = bool(trap >> 32) and (trap & 0xFFFFFFFF) == 0x00930080
    print(f"  {'OK' if trapped_ok else 'FAIL':8s} no overlay at 0x930000: expected trap -> {trap & 0xFFFFFFFF:08x}")
    failed |= not trapped_ok

    return failed


if __name__ == "__main__":
    sys.exit(bool(main()))
