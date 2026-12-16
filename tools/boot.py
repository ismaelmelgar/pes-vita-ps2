#!/usr/bin/env python3
"""Boot C-translated PES6 on the Mac from the ELF, draw menus and navigate with simulated button presses.

usage: boot.py --iso RUTA [--frames 1400] [--images 320,1000,1200] [--press DESDE-HASTA:BOTONES] [--compare] [--runs 1]
Translate the resident, menu and match modules to build/boot/, add boot hooks, ei/di and
virtual time (runtime/kernel.h) to recomp.py output, compile build/boot/boot and run it. --compare also runs boot_trace.py
and compares scenes, loaded modules and disc requests (interpreter requests against the start of C requests, without requiring cross-thread order).
--runs N repeats C boot and requires N identical results, including read order.
"""
import argparse, concurrent.futures, hashlib, os, re, shutil, struct, subprocess, sys
from pathlib import Path
import recomp
from live import (CROWD_DRAW, FRAME_START, LOD_TABLE, STALE_DRAW, NATIVE, NATIVE_INT, SPLIT, WIDE, SCREEN_EDGE,
                  INLINE_UNIT, FUNC_BODY, screen_edge, wide_hook, native_head, transition_hooks, audio_hooks, split_hooks,
                  inline_specs, inline_natives, inline_hooks)

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "build/boot"
RUNTIME = ROOT / "runtime"
FLAGS = ["-O2", "-w", "-DEE_HOST", "-ffp-contract=off", "-frounding-math", "-fno-strict-aliasing", f"-I{RUNTIME}"]
# Modules for each menu: Edit, result and end, leagues and cups, training. Exclude network modules (netlib, lobby, connect, https)
# nor mc_conv (probably the PES5 data import in Options, untranslated).
MODULES = ("menu,match,enter,edit,result,ending,league_common,leaguecup,masterleague,"
           "training_explanation,training_challenge,training_situation,training_common")
# Functions replaced or monitored by runtime/boot.c (boot_hook): libsif, printf, controller, DelayThread, module loading,
# kernel-mode writes, loop step and, in scene 2, the intro video (boot_trace.py --press).
# The memory card is not skipped: runtime/card.c answers MCSERV.
HOOKS = [0x108920, 0x1090C8, 0x1092A8, 0x1094A8, 0x10E338, 0x10EA90, 0x1086A8, 0x109580, 0x1094E8, 0x108048,
         0x111F70, 0x111EF8, 0x1063D8, 0x1FCBE0, 0x153E20, 0x2D6860, 0x10FC90,
         0x120E80, 0x1210E0, 0x139150, 0x17A3C0, 0x120450]   # measured phases, undrawn frames (draw and send) and DMA submission release: wait for copies
# Direct calls from boot.c and game-created thread functions
ENTRIES = [0x10F6D8, 0x1055E0, 0x1201B0, 0x145120, 0x15F450, 0x15F540, 0x15F648, 0x15F738, 0x180120, 0x17FEF0, 0x1812D0,
           0x106060, 0x116CC0, 0x1B4570]
LINE = re.compile(r"^  L([0-9a-f]{8}): (.*)$", re.M)
GOTO = re.compile(r"goto L([0-9a-f]{8})")
# Frame limiter 0x13E310 (end of the main loop): three busy-waits on the vblank counter (read by 0x14AAA0, one line). Nothing
# they read changes until an interrupt, so EE_SPIN (runtime/kernel.h) adds at once the whole turns left before the next tick:
# same clock, same instructions and the same tick as turning one by one. Live has no virtual clock and never spins there.
# Backward branch -> (loop condition, lines per turn, checked against the translation in patch).
SPIN = {0x13E620: ("R(16) == R(2)", 7), 0x13E648: ("R(2) != 0u", 9), 0x13E678: ("R(2) != 0u", 9)}
SPIN_CALLS = {"f_0014aaa0(c)": 1}     # calls inside those loops and their lines

# EE functions boot runs every match frame that are not hot in live (recomp.HOT_RANK, from live's profile): system calls,
# interrupt handlers, threads 6/7 and the frame limiter. Calls counted with -finstrument-functions over 20 frames of the same
# match scene (parity round 3), at least one per frame, most called first. Cold, they are -Os and scattered over boot's
# ~30 MB of code: on the Vita's small caches and TLB each visit misses (threads 6/7 ran at ~40 ns per EE line there, twice the
# main thread). boot ranks them after live's hot set, so they join .text.hot and -O2 units; the Mac's trace does not change.
BOOT_HOT = (
    "1032b0 105260 1051f0 105250 145020 145050 1ef900 c897c0 1ef860 15f208 15f290 1794c0 179520 1795b0 1795c8 1eee60 c89490 "
    "1ef370 c89590 154250 154290 1542d0 154310 1ee5d0 1eeda0 c89450 c896e0 1052d0 15fa68 15fa00 1bb3e0 1ebbb0 1ebf50 1efea0 "
    "c77020 1ee4f0 c76f80 c76fa0 c76ff0 c89600 c8adb0 159eb8 159ec0 251be0 b273e0 c76cf0 c89690 162cf8 162d10 162d40 162d48 "
    "1763f8 176410 163cb8 165a58 165a90 1efdd0 2d5870 c8b210 1454a0 1454b0 154190 1541c0 1541f0 154220 154640 1551d0 1bced0 "
    "1bcf10 1bcf50 1bcfc0 1ee790 1ee890 c89510 c89550 163470 1634a8 16da08 177268 17a220 139150 1bbd70 158930 159e88 159ea0 "
    "1624e8 163890 169bb0 169c30 169cc8 169cf8 16b2a0 16e570 16eab8 16f358 1723c8 175bb0 102ff8 1393b0 1e5410 179e98 172cf8 "
    "c72100 16dd70 178008 178050 1053d0 12a750 12ad50 12ade0 17eca0 17fd00 1c4730 1e60f0 2d55b0 c76bc0 105270 105280 1052a0 "
    "106228 1585a0 158648 158658 158ed0 159020 15f948 15f9e8 15fea0 161928 161e78 162438 162a68 162a98 162d28 163e98 163ec0 "
    "163f40 163f68 169578 16b240 16d138 16e950 16eb80 172f58 1772b8 177318 177688 1776d8 292f30 99d850 15f1d0 15feb0 b20c40 "
    "c23970 1030c8 111f70 120450 1210e0 153e20 17fc80 1b97c0 1df420 24f280 292d80 2d5850 2d58a0 b27400 c72290 c72620 c72940 "
    "c72d00 c73390 c76c90 c76ed0 c76f60 c76f90 c7f590 c8b370 c93860 910d80 983550 91a380 2794b0 1053c0 12ac50 14aa30 155d00 "
    "15d9f0 15da18 15e370 15e388 15e3a0 15e3c8 15e5a0 15e5c0 15f020 1606d0 1607f8 1608b0 160e60 161478 162820 167190 1671b8 "
    "16dd78 175d70 176360 176378 179148 179ff8 17a028 17a058 1800e0 253750 b23230 1bc540 1ee630 afbb00 afcbf0 905270 a98d40 "
    "ab3870 98d350 aa33c0 9176c0 102fd8 103050 103160 1031f0 103208 111ef8 119020 11d5f8 121310 121490 121560 13b7e0 13e310 "
    "13efb0 13f3b0 13f8a0 154110 154530 154550 1554c0 155a90 15e580 15ef40 15ef68 15ef90 160810 172368 17a070 17a370 17e5f0 "
    "17fd60 17ffa0 1814c0 1b5990 1b5c40 1b6070 1b9250 1bad60 1bbca0 1bc7f0 1bc8d0 1bdb10 1cdb60 1cdbc0 1d7d60 21d120 21d2d0 "
    "21d3d0 24edd0 24f830 24ff10 250740 250830 251b60 251d60 252000 252880 253180 2534e0 253b80 254590 254c20 26b9f0 26bed0 "
    "26c860 26e950 2cde30 2ce1c0 2f9370 2fb2b0 2fc6c0 3032a0 3063c0 919920 91a970 991f40 99ff80 9dcc40 a0a070 a0d4f0 a194a0 "
    "a250a0 a46820 a51130 a52900 a533a0 ae6f90 b24130 b242f0 b244f0 b245d0 b24830 b24b20 b24b70 b24bb0 b24c80 b25060 b25190 "
    "b251c0 b251f0 b255d0 b25680 b257a0 b25950 b25980 b259c0 b25a20 b25a50 b25aa0 b25ad0 b25ba0 b25c20 b25cc0 b25e20 b25e70 "
    "b25ea0 b260f0 b26140 b26250 b262d0 b262f0 b263f0 b265b0 b26760 b268b0 b268f0 b26950 b269b0 b26a30 b26ad0 b26b90 b26c70 "
    "b26d20 b26dd0 b26f20 b27110 b27420 bbb1a0 bda260 bda3e0 c6e140 c6e200 c6f390 c6ff60 c6ffa0 c707a0 c70810 c70a50 c724a0 "
    "c76850 c76890 c76900 c76950 c76a40 c76ae0 c76b40 c76c10 c76e60 c76e80 c787c0 c788b0 c7baa0 c7bc70 c7bff0 c7c440 c7cf30 "
    "c7d110 c7d880 c7da60 c7f450 c80500 c80670 c81bf0 c820d0 c82290 c82300 c82db0 c83110 c83450 c85480 c855f0 c85950 c87170 "
    "c87770 c877a0 c88390 c894d0 c8ac90 c8afd0 c8b1c0 c8b570 c8bd70 c8c9a0 c90910 c90b10 c90be0 c91020 c916b0 c92930 c936b0 "
    # the loops of threads 6/7 (CRI adxm_vsync_proc and adxm_fs_proc): entered once, so -finstrument-functions missed them
    "15f540 15f648 "
)
for _a in "".join(BOOT_HOT).split(): recomp.HOT_RANK.setdefault(int(_a, 16), len(recomp.HOT_RANK))


def interrupt_switches(modules=MODULES):
    """{address: C} for translated ei and di; recomp.py leaves them empty."""
    out = {}
    for segs in [recomp.resident_segments()] + [[(m.va, m.data)] for m in recomp.resolve_modules(modules)]:
        code = recomp.Code(segs)
        for va, b in segs:
            for i, (w,) in enumerate(struct.iter_unpack("<I", b[:len(b) & ~3])):
                if w in (0x42000038, 0x42000039) and code.executable(va + 4 * i):
                    out[va + 4 * i] = "EE_EI(c);" if w == 0x42000038 else "EE_DI(c);"
    return out


def patch(text, switches):
    """Time per basic block (its instructions, at entry), interrupts at backward jumps, ei/di,
    boot.c hooks, native implementations (vita/live/native.c) and widescreen clipping (live.py WIDE).
    Per-instruction counting cost one memory addition per instruction; the total is almost the same."""
    # PES6 memorycard's two usage meters divide (8192 - free_KB) by 8192.
    # Larger cards otherwise create negative widths and sign-extended XYZ packets.
    card_meters = "void f_1_" in text
    card_meter_sites = 0
    # Edit (module 25, 0xBE8380) starts its juggling player only after table[video mode] * 5 idle frames (0x3C54C0 = {60, 50}:
    # 5 s); on the Vita that read as a stall. The counter check always passes, so it starts once loaded, as PES5's.
    edit_idle = "void f_25_00be8380(" in text
    targets = {int(t, 16) for t in GOTO.findall(text)}
    out, lines = [], text.split("\n")
    i = 0
    while i < len(lines):
        if not LINE.match(lines[i]):
            out.append(lines[i]); i += 1; continue
        j = i
        while j < len(lines) and LINE.match(lines[j]): j += 1
        body = [LINE.match(l) for l in lines[i:j]]       # instructions of a function
        pcs = [int(m[1], 16) for m in body]
        size = [1] * len(body)          # one unit per line (jump and delay slot together), as before
        heads = [k == 0 or pcs[k] in targets or "goto" in body[k - 1][2] or "return" in body[k - 1][2] for k in range(len(body))]
        counts = [0] * len(body)
        for k in range(len(body)):
            if heads[k]:
                counts[k] = size[k]
                for e in range(k + 1, len(body)):
                    if heads[e]: break
                    counts[k] += size[e]
        for k, m in enumerate(body):
            pc, code = pcs[k], m[2]
            if card_meters and pc in (0x62D54C, 0x635704):
                if code.strip() != "R(2) = (u32)(1174405120u);":
                    raise SystemExit(f"Card meter {pc:x}: the translation changed")
                code = "R(2) = ee_bits((float)card_capacity_kb());"
                card_meter_sites += 1
            if edit_idle and pc == 0xBE83EC:
                if code.strip() != "R(2) = (u32)((s32)R(3) < (s32)R(2));":
                    raise SystemExit("Edit idle timer 0xBE83EC: the translation changed")
                code, edit_idle = "R(2) = 0u;", False
            back = any(int(t, 16) <= pc for t in GOTO.findall(code))
            if pc in switches and code.strip() == ";": code = switches[pc]
            if pc in WIDE: code = wide_hook(pc) + code
            if pc in SCREEN_EDGE: code = SCREEN_EDGE[pc] + code
            if pc in LOD_TABLE: code = f"{{ u32 live_lod_bias(void); void live_lod_cap(EE *c); {LOD_TABLE[pc]}}} {code}"     # lod= (vita/live/detail.c)
            if pc in STALE_DRAW: code = f"{{ void live_pose(u32, u32, u32); int live_stale(EE *, u32); {STALE_DRAW[pc]}}} {code}"
            n = counts[k]
            tick = f"EE_TICK(c, {n}); " if back else f"ee_delta += {n}; " if n else ""
            if pc in SPIN:
                cond, turn = SPIN[pc]
                start = int(GOTO.findall(code)[0], 16)
                loop = [e for e in range(len(body)) if start <= pcs[e] <= pc]
                per_turn = sum(counts[e] for e in loop) + sum(body[e][2].count(f) * v for e in loop for f, v in SPIN_CALLS.items())
                if not back or f"int t = {cond};" not in code or per_turn != turn or n:
                    raise SystemExit(f"SPIN {pc:x}: the translation changed ({per_turn} lines per turn)")
                tick = f"if ({cond}) EE_SPIN({turn}); {tick}"
            out.append(f"  L{m[1]}: {tick}{code}")
        i = j
    if edit_idle: raise SystemExit("Edit idle timer 0xBE83EC: not found")
    text = "\n".join(out)
    if card_meter_sites:
        text = '#include "card.h"\n' + text
    # The hash table has {0,NULL} gaps; a null callback must produce a diagnosable trap.
    text = text.replace("if (__builtin_expect(k == a, 1))", "if (__builtin_expect(k && k == a, 1))")
    for a in HOOKS:
        text = text.replace(f"void f_{a:08x}(EE *restrict c) {{", f"void f_{a:08x}(EE *restrict c) {{ if (boot_hook(c, 0x{a:08x}u)) return;")
    head = f"void f_{CROWD_DRAW:08x}(EE *restrict c) {{"                 # publico=0 (vita/live/detail.c)
    text = text.replace(head, f"{head} {{ int live_crowd(EE *); if (live_crowd(c)) return; }}")
    head = f"void f_{FRAME_START:08x}(EE *restrict c) {{"                # stale poses (vita/live/detail.c)
    text = text.replace(head, f"{head} {{ void live_pose_frame(void); live_pose_frame(); }}")
    for a in NATIVE:
        text = text.replace(native_head(a), f"{native_head(a)} EE_NATIVE(native_{a:08x});")
    for a in NATIVE_INT:
        text = text.replace(native_head(a), f"{native_head(a)} EE_NATIVE_INT(native_{a:08x});")
    return split_boot(audio_hooks(transition_hooks(text)))


def split_boot(text):
    """split.c hooks as in live.py, through boot_split (vita/boot/boot_split.c), which keeps the virtual clock exact: the worker's
    owned iterations are counted from their first block (SPLIT_BODY) to their end label (SPLIT_TAIL)."""
    text = split_hooks(text, partial=True)
    if "split_" not in text and "SPLIT_" not in text: return text
    for address, (loop, begin, end) in SPLIT.items():
        run = f"SPLIT_RUN(c, f_{address:08x}, {loop});"
        if run not in text: continue
        skip, tail = f"if (split_skip(c)) goto L{end:08x}; ", f"  L{end:08x}: "
        if text.count(skip) != 1 or text.count(tail) != 1: raise SystemExit(f"split loop {address:x}: the translation changed")
        text = text.replace(run, f"if (boot_split(c, {loop})) return;").replace(skip, f"{skip}SPLIT_BODY(c); ").replace(tail, f"{tail}SPLIT_TAIL(c); ")
    return '#include "boot_split.h"\n' + text


def compilation_plan(src):
    """-O2 for units with hot match functions (recomp.HOT_RANK, resident or match modules,
    recomp.MATCH, as live: module 15's 54 hot functions were -Os here and -O2 in live), -Os for the rest:
    -O2 everywhere would not fit (with -O0 the app would not open). Leave NAME.opt next to each unit for vita/boot/build.sh, and link.txt:
    the hot units first, by their hottest function, as vita/live (live.py, compilation_plan), so the hot code stays together."""
    order = []
    for path in src.glob("*.c"):
        ranks = [recomp.HOT_RANK[int(a, 16)] for m, a in re.findall(r"^void f_(?:(\d+)_)?([0-9a-f]{8})\(", path.read_text(), re.M)
                 if int(m or 0) in {0, *recomp.MATCH} and int(a, 16) in recomp.HOT_RANK]
        rank = -1 if path.stem in ("dispatch", INLINE_UNIT) else min(ranks, default=1 << 30)
        flag = "-O2" if rank < 1 << 30 else "-Os"
        opt = path.with_suffix(".opt")
        if not opt.exists() or opt.read_text() != flag: opt.write_text(flag)
        order.append((rank, path.stem))
    plan = "".join(f"{name}\n" for _, name in sorted(order))
    link = src / "link.txt"
    if not link.exists() or link.read_text() != plan: link.write_text(plan)


def build(graphics=False, reuse=False, modules=MODULES, code_only=False):
    flags = FLAGS
    gen, src, obj = OUT / "gen", OUT / "src", OUT / "obj"
    for d in (gen, src, obj): d.mkdir(parents=True, exist_ok=True)
    if not reuse:
        recomp.translate_modules(gen, modules, trace=False, extra_entries=HOOKS + ENTRIES, keep_labels=True)
    elif not (gen / "dispatch.c").exists():
        raise SystemExit("--reuse: previous translation missing")
    switches, units = interrupt_switches(modules), []
    names = {p.name for p in gen.iterdir()}
    names.add(f"{INLINE_UNIT}.c")
    for p in src.iterdir():
        if p.name not in names and not (p.suffix == ".opt" and p.with_suffix(".c").name in names): p.unlink()
    texts = {}
    for p in sorted(gen.iterdir()):
        text = p.read_text()
        if p.suffix == ".c": text = patch(text, switches)
        texts[p] = text
    bodies = {name: body for text in texts.values() for name, body in FUNC_BODY.findall(text)}
    includes = "".join(f'#include "{p.name}"\n' for p in sorted(texts) if p.suffix == ".h")
    inline_c = inline_natives(bodies, includes)
    texts = {p: inline_hooks(text, partial=True) if p.suffix == ".c" else text for p, text in texts.items()}
    texts[gen / f"{INLINE_UNIT}.c"] = inline_c
    for p, text in texts.items():
        out = src / p.name
        if not out.exists() or out.read_text() != text: out.write_text(text)
        if p.suffix == ".c": units.append(out)
    found = (src / "mod_00_resident.h").read_text()
    missing = [f"{a:08x}" for a in HOOKS + ENTRIES if f"f_{a:08x}(" not in found]
    if missing: raise SystemExit(f"untranslated: {missing}")
    text = "".join(p.read_text() for p in units)
    if text.count("if (boot_split(c, ") != len(SPLIT) or "SPLIT_BIAS(c, 1," not in text: raise SystemExit("missing the split.c hooks")
    if "live_transition(c)" not in text: raise SystemExit("missing 0xBEA590 step (transition batches)")
    if "live_pause(c)" not in text: raise SystemExit("missing the setup pauses (PAUSES in live.py)")
    if "live_crowd(c)" not in text or text.count("live_lod_bias()") + text.count("live_lod_cap(c)") != len(LOD_TABLE) or text.count("live_stale(c, ") + text.count("live_pose(R(20)") != len(STALE_DRAW) or "live_pose_frame();" not in text: raise SystemExit("missing the publico=, lod= or stale-pose hooks")
    lost = [f"{a:08x}" for a in WIDE if f"c->f[{WIDE[a][0]}] = ee_mul" not in text] + [f"{a:08x}" for a in SCREEN_EDGE if SCREEN_EDGE[a] not in text] + [f"{a:08x}" for a in (*NATIVE, *NATIVE_INT) if f"native_{a:08x}" not in text]
    if lost: raise SystemExit(f"missing widescreen clipping or native implementations: {lost}")
    if text.count("if (!native_inline_translated)") != len(inline_specs()): raise SystemExit("missing inline native hooks")
    compilation_plan(src)
    if code_only: return src
    headers = b"".join(p.read_bytes() for p in sorted(src.glob("*.h"))) + b"".join(
        (RUNTIME / n).read_bytes() for n in ("ee.h", "kernel.h", "boot.h", "card.h")) + repr(flags).encode() + \
        (ROOT / "vita/live/split.h").read_bytes() + (ROOT / "vita/boot/boot_split.h").read_bytes()

    def compile_unit(path, extra=()):
        o = obj / (path.stem + ".o")
        stamp = o.with_suffix(".sha")
        dependencies = []
        if path.name in ("aspect.c", "draw.c", "lists.c"):
            dependencies.append(ROOT / "vita/aspect.h")
        if graphics and path.name in ("boot.c", "draw.c", "sound.c"):
            dependencies += [ROOT / "vita/boot/draw.h", ROOT / "vita/boot/sound.h"]
        if path.name in ("sound.c", "adxt.c", "sfx.c", "voz.c", "draw.c"):
            dependencies += [ROOT / f"vita/audio/{n}" for n in ("sfx.h", "voz.h", "adxt.h")]
        if path.name in ("transition.c", "draw.c"):
            dependencies.append(ROOT / "vita/live/transition.h")
        if path.name in ("detail.c", "draw.c"):
            dependencies.append(ROOT / "vita/live/detail.h")
        if path.name in ("draw.c", "lists.c"):
            dependencies.append(ROOT / "vita/gfx/lists.h")
        if path.name == "draw.c": dependencies += [ROOT / "vita/gfx/scene.h", ROOT / "vita/live/copies.h"]
        sig = hashlib.sha256(path.read_bytes() + headers + b"".join(p.read_bytes() for p in dependencies) + repr(extra).encode()).hexdigest()
        if not o.exists() or not stamp.exists() or stamp.read_text() != sig:
            subprocess.run(["cc", *flags, *extra, "-c", str(path), "-o", str(o)], check=True)
            stamp.write_text(sig)
        return str(o)

    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        objs = list(pool.map(lambda p: compile_unit(p, ("-include", str(RUNTIME / "boot.h"), "-include", str(ROOT / "vita/live/native.h"),
                                                         f"-I{ROOT / 'vita/live'}", f"-I{ROOT / 'vita/boot'}")), units))
        objs += list(pool.map(compile_unit, [RUNTIME / n for n in ("kernel.c", "os.c", "card.c")]))
        objs.append(compile_unit(ROOT / "vita/live/transition.c"))
        objs.append(compile_unit(ROOT / "vita/live/detail.c"))
        objs.append(compile_unit(ROOT / "vita/aspect.c"))
        objs.append(compile_unit(ROOT / "vita/live/split.c"))
        objs.append(compile_unit(ROOT / "vita/boot/boot_split.c", (f"-I{ROOT / 'vita/live'}",)))
        objs.append(compile_unit(ROOT / "vita/live/native_logic.c", (f"-I{RUNTIME}",)))   # NATIVE_INT: also with the exact FPU
        objs.append(compile_unit(ROOT / "vita/live/native_load.c", (f"-I{RUNTIME}", "-DBOOT_NATIVE_CHECK_BUILD")))   # BOOT_NATIVE_CHECK=1
        objs.append(compile_unit(RUNTIME / "native_inline_check.c"))
        objs.append(compile_unit(RUNTIME / "ee_inflate.c"))
        objs.append(compile_unit(RUNTIME / "boot.c", ("-DBOOT_GFX",) if graphics else ()))
        objs += list(pool.map(compile_unit, [ROOT / "vita/audio/voz.c", ROOT / "vita/audio/adxt.c"]))
        if graphics:
            objs += list(pool.map(lambda p: compile_unit(p, ("-DGL_SILENCE_DEPRECATION", f"-I{ROOT / 'vita/live'}")),
                                  [ROOT / "vita/boot/draw.c", ROOT / "vita/gfx/lists.c", ROOT / "vita/live/copies.c",
                                   ROOT / "vita/boot/sound.c", ROOT / "vita/audio/sfx.c"]))
    exe = OUT / "boot"
    subprocess.run(["cc", *objs, "-lm", "-lpthread", *(["-framework", "OpenGL"] if graphics else []), "-o", str(exe)], check=True)
    return exe


def summary(scenes, modules, reads):
    return {"scenes": scenes, "modules": modules, "reads": reads}


def run_c(exe, iso, frames):
    result = subprocess.run([str(exe), iso, str(frames)], capture_output=True, text=True)
    out = result.stdout
    if result.returncode:
        print(out, end="")
        raise SystemExit(f"boot failed ({result.returncode}): {result.stderr}")
    # Match the runtime/boot.c event contract documented in docs/LOG_FORMAT.md.
    scenes = [(int(s), int(f)) for s, f in re.findall(r"^scene (\d+) lap (\d+)$", out, re.M)]
    modules = [int(n) for n in re.findall(r"^module (\d+)$", out, re.M)]
    reads = [(int(a), int(b)) for a, b in re.findall(r"^read (\d+) (\d+)$", out, re.M)]
    if os.getenv("VOZ_TRACE"):
        print(result.stderr, end="", file=sys.stderr)
    return out, summary(scenes, modules, reads)


def run_reference(iso, frames):
    import boot_trace
    class Reference(boot_trace.Boot):
        def step(self):
            # Same shortcut as boot.c: preserve the setup that accompanied the video.
            if self.press and self.m.pc == 0x2D6860:
                self.m.pc, self.m.npc = 0x1B4570, 0x1B4574
            if self.m.pc in WIDE and os.environ.get("PES_ASPECT") != "4:3":  # same clipping as C
                f, k = WIDE[self.m.pc]
                self.m.fpr[f] = int(boot_trace.r5900sim.F.mul(self.m.fpr[f], k))
            if self.m.pc in SCREEN_EDGE and os.environ.get("PES_ASPECT") != "4:3": screen_edge(self.m)
            return super().step()
    b = Reference(boot_trace.Iso(iso), True)
    end = b.run(600_000_000, frames + 1)
    scenes = [(int(s), int(f)) for f, s in (re.search(r" f(\d+) .* SCENE (\d+)", l).groups() for l in b.log if "SCENE" in l)]
    modules = [int(re.search(r"Load\((0x[0-9a-f]+)", l)[1], 16) for l in b.log if "Pes6Module_Load" in l]
    return end, summary(scenes, modules, [(lsn, n) for lsn, n, _ in b.reads])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--iso")
    p.add_argument("--frames", type=int, default=1400)
    p.add_argument("--runs", type=int, default=1)
    p.add_argument("--compare", action="store_true")
    p.add_argument("--images", help="comma-separated laps to save; enable VIF1/GIF and OpenGL")
    p.add_argument("--output", type=Path, default=ROOT / "build/menus-dibujo")
    p.add_argument("--press", action="append", help="FROM-TO:BUTTONS hex; replace automatic button presses")
    p.add_argument("--reuse", action="store_true", help="reuse gen/; only if the translator and modules have not changed")
    p.add_argument("--modules", default=MODULES, help="translated modules (default menu,match,enter)")
    p.add_argument("--card", type=Path, default=OUT, help="folder with the memory card folders mc0 and mc1 (default build/boot)")
    p.add_argument("--keep-card", action="store_true", help="keep mc0 between runs; by default each run starts with an empty card")
    p.add_argument("--code-only", action="store_true", help="prepare build/boot/src for a Vita build")
    args = p.parse_args()
    if args.images is not None:
        os.environ["BOOT_IMAGES"] = args.images
        args.output.mkdir(parents=True, exist_ok=True)
        os.environ["BOOT_OUTPUT"] = str(args.output)
    if args.press is not None: os.environ["BOOT_PRESS"] = ",".join(args.press)
    if not args.iso and not args.code_only: p.error("missing --iso")
    exe = build(graphics=args.images is not None or args.press is not None, reuse=args.reuse, modules=args.modules, code_only=args.code_only)
    if args.code_only: return 0
    results = []
    os.environ["BOOT_CARD"] = str(args.card)
    for i in range(args.runs):
        if not args.keep_card: shutil.rmtree(args.card / "mc0", ignore_errors=True)
        out, got = run_c(exe, args.iso, args.frames)
        results.append(got)
        print(out if i == 0 else "", end="")
        print(f"run {i + 1}: scenes {got['scenes']}, modules {got['modules']}, {len(got['reads'])} reads")
    same = all(r == results[0] for r in results)
    print(f"{args.runs} runs {'identical' if same else 'DIFFERENT'}")
    ok = same and any(s == 4 for s, _ in results[0]["scenes"])
    if args.compare:
        end, ref = run_reference(args.iso, args.frames)
        print(f"interpreter ({end}): scenes {ref['scenes']}, modules {ref['modules']}, {len(ref['reads'])} reads")
        for key in ("scenes", "modules", "reads"):
            a, b = results[0][key], ref[key]
            if key == "scenes": a, b = [s for s, _ in a], [s for s, _ in b]
            if key == "reads":
                # C reaches the menu earlier and has already read more. Scheduling
                # of file threads may swap two requests;
                # preserve their sizes and multiplicity by sorting both lists.
                a, b = sorted(a[:len(b)]), sorted(b)
            print(f"  {key}: {'identical' if a == b else 'DIFFERENT'}")
            ok &= a == b
    return not ok


if __name__ == "__main__":
    sys.exit(main())
