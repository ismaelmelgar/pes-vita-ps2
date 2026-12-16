#!/usr/bin/env python3
"""Live match on the Mac: translated code advances from a PCSX2 save and its submissions are drawn.

usage: live.py GUARDADO.p2s [FRAMES] --iso DISCO.iso [--images 1,10,50,200] [--wav [SALIDA.wav]] [--compare N] [--press DESDE-HASTA:BOTONES ...] [--hz 60]
Export ram.bin, spr.bin and vram.bin to build/live/NN/ (also the Vita application data: ux0:data/pes6vita/),
translate code to build/live/parts/, compile vita/live/mac.c and run it. Images go to build/live/NN/frame-K.bmp.
--compare N runs N frames using the same interpreter protocol and compares RAM and submissions frame by frame.
--code-only only translates (used by vita/live/build.sh). --hz 60 sets the match to 60 frames per second, like hz=60 in debug.txt.
--tandas K splits transitions into batches of K steps, like tandas=K in debug.txt (0: all at once).
--pausas MS holds inside long setups once the frame slice exceeds MS, like pausas= in debug.txt (0: no pauses).
"""
import argparse, concurrent.futures, copy, hashlib, os, re, struct, subprocess, sys
from pathlib import Path
import test_frame
from test_frame import recomp, r5900sim

ROOT = test_frame.ROOT
LIVE = ROOT / "build/live"
# Main loop (0x1201B0): memory, logic, drawing, submission and counters; screen refresh and DMA completion
STEPS = 0x153E20, 0x17A3C0, 0x120E80, 0x1210E0, 0x120450
VBLANK, FRAME_SKIP, FRAME_VBLANKS, LOGIC_OFF = 0x14AA30, 0x4FDC12, 0x4FDC11, 0x3F77A4
MATCH_FPS = 0x591BE4                # match frames per second: 50 or 60 (live_hz in vita/live/live.c)
PAD = {0x111F70: 0, 0x111EF8: 1}    # scePadGetState and scePadRead
# Release callback: starts after a tail jump, not after jr ra.
ENTRIES = [*STEPS, VBLANK, test_frame.DMA_HANDLER, 0x14AE70]
# Address and register holding horizontal game clipping scale (4:3): multiply by 3/4 to draw the 16:9 sides too
# 0x142CD8 (before 0x142CDC) scales both 0x4FE030 (submesh clipping: grass/stadium) and 0x4FDFF0 (model clipping).
# Both cull matrices equal the projection (1430/256 px), so the 16:9 view needs 4/3*544/960 = 0.756 and 3/4 covers it. Camera cull A
# (0x12A5B4) gets 0.7 (bits 0x3F333333): it also drops the long floodlight shadows of players just outside the view, which reach in.
WIDE = {0x12A5B4: (4, 0x3F333333), 0x142CD8: (2, 0x3F400000)}
# Per-triangle visibility 0x1D4C20 (stands and 0x1D3260 strips, e.g. the replay offside line) hides triangles outside the 4:3 x edges
# 0x52AB50/54 (2048 +- 256 in 12.4): at its loop head (0x1D4C64) both registers are reloaded through aspect_edge (vita/aspect.c), 4/3 as wide.
SCREEN_EDGE = {0x1D4C64: "{ extern int aspect_wide; unsigned aspect_edge(unsigned); if (aspect_wide) { R(10) = aspect_edge(LD(u32, 0x52AB50u)); R(9) = aspect_edge(LD(u32, 0x52AB54u)); } } "}
# publico=0 and lod=N (vita/live/live.c), off by default: the stadium part group for the crowd (0x181AF0 with 5)
# and the player LOD selector threshold table (0x1AADC0, R6 at 0x1AAE50), shifted back N entries, capped at level 2 (0x1AAED8).
CROWD_DRAW = 0x181AF0
LOD_TABLE = {0x1AAE50: "R(6) = (u32)(R(6) - live_lod_bias()); ", 0x1AAED8: "live_lod_cap(c); "}
# Frame limiter 0x13E310 busy-waits (boot.py SPIN): in live the vblank only comes between frames, so once the game leaves the match
# for the menus (Quit match, or its end) they never end; live_spin (vita/live/live.c) turns that into a trap at 0x13E310.
LIMITER = {a: "live_spin(c); " for a in (0x13E620, 0x13E648, 0x13E678)}
# Models whose pose 0x27AB50 skipped this frame (one-frame-late visibility, mostly at replay camera cuts) count as culled by
# model cull B (0x1420F0) in the body (0x142ED0) and shadow (0x1428B0) draws (vita/live/detail.c). The loop records each
# iteration (s4 counts down) at its two pose gates (beq a0, v1: skip) and at 0x27AD50 (posed).
STALE_DRAW = {0x27ABEC: "if (R(4) == R(3)) live_pose(R(20), R(16), 0); ", 0x27AD04: "if (R(4) == R(3)) live_pose(R(20), R(16), 0); ",
              0x27AD50: "live_pose(R(20), R(16), 1); ", **{a: "R(2) |= (u32)live_stale(c, R(19)); " for a in (0x142FA0, 0x142980)}}
FRAME_START = 0x153E20              # first main loop step: live_pose_frame forgets the previous frame's record
LABELS = (*WIDE, *SCREEN_EDGE, *LOD_TABLE, *LIMITER, *STALE_DRAW)
HOOKS_H = "int live_pad(EE *c, int read);\nint live_service(EE *c, u32 address);\nint live_crowd(EE *c);\nu32 live_lod_bias(void);\nvoid live_lod_cap(EE *c);\nvoid live_pose(u32 iteration, u32 node, u32 posed);\nvoid live_pose_frame(void);\nint live_stale(EE *c, u32 model);\nvoid live_spin(EE *c);"
SERVICES = (0x17FA50, 0x17FCA0, 0x17FD00, 0x1090C8, 0x1092A8, 0x1094A8)
# No IOP: sceSifBindRpc always connects, and the pause USB keyboard (client 0x3FB6A0) returns zeros to sceSifCallRpc
IOP = {0x1090C8: "{ u32 server = 1; memcpy(ee_ptr(c, (u32)R(4) + 36), &server, 4); ee_w32sx(c, 2, 0); return; }",
       0x1092A8: "if ((u32)R(4) == 0x3FB6A0u) { memset(ee_ptr(c, (u32)R(9)), 0, (u32)R(10)); ee_w32sx(c, 2, 0); return; }"}
# Native implementations (vita/live/native.c), only with EE_FAST_FPU: rounding differs from the EE
NATIVE = (0x103BB8, 0x134120, 0x1493F0, 0x1440E0, 0x144920, 0x1435B0, 0x143EA0, 0x140F40, 0x208210, 0xBDB730, 0xBDB8B0, 0x146CF0, 0x149530, 0x145D70, 0x1454C0, 0x146E90, 0x1EEDA0, 0x1EEE60, 0x1C48E8,
          0x1038E8, 0x1D2F90, 0x1D4C20,      # native_stadium.c: stands (0x185BB0) and 16 B tags
          0x11D5C8,                          # native_load.c: pow of the main menu's colour gamma (0x244E30)
          0x187800)                          # native.c: the ball against a goal collision quad, a third of each corner-fade step
# Translated functions that may edit the 0x1493F0 lists (0x50ADA8 + kind·32 + i·68: head +8, node links +8/+12, key +28)
# bump a counter on entry and exit (vita/live/native.c lru_writer), so the key index of those lists is rebuilt after
# any of them ran: every function that names the list block 0x50AD90, 0x148D20 (clears a node key), 0x147010 (stores
# a +12 link). The other callers of 0x1493F0 (0x147CE0, 0x147D10, 0x147D40, 0x147D70, 0x147E60) only read the node.
LRU_WRITERS = (0x147010, 0x147040, 0x147050, 0x1473A0, 0x147610, 0x147BF0, 0x1484F0, 0x1485A0, 0x148690, 0x148800,
               0x148AE0, 0x148D20, 0x148E50, 0x149260)
# Integer natives (vita/live/native_logic.c): no floating point, also used with the Mac exact FPU
# native_load.c: zlib uncompress (0x14AD60, runtime/ee_inflate.c) and calloc (0x12C020) of the scene loads
NATIVE_INT = (0xC12FD0, 0x14AD60, 0x12C020, 0x1424E0)   # native_logic.c: 0x1424E0 part packet copy
# Translated roots whose direct translated callees are inlined into one body (native_inline.c). This only removes
# host call overhead: the C operations and their order are unchanged. LIVE_NATIVE_CHECK / BOOT_NATIVE_CHECK compares
# the complete EE, RAM and scratchpad with the original root on the Mac (runtime/native_inline_check.c).
INLINE = {0x1316F0: "closure"}       # per-bone pose interpolation (player update and pose loop), with atan2 0x152EA0
# Transition batches (vita/live/transition.c): 0xBEA590, at the start of each loop step
TRANSITION_HEAD, TRANSITION_STEP = "void f_17_00bea590(EE *restrict c) {", "L00bea5c0: "
# Pauses in long setups (transition.c): at the start of every turn of the loops in 0x93FD30 (22 players), 0x1AB5E0 (models) and
# 0x1AC5A0 (model animations)
PAUSES = {"void f_17_0093fd30(EE *restrict c) {": (0x93FD90,), "void f_001ab5e0(EE *restrict c) {": (0x1AB5F8,),
          "void f_001ac5a0(EE *restrict c) {": (0x1AC5B8,)}
# Cross-core split (vita/live/split.c): loop, iteration start and end labels, where the iteration handled by the other core jumps
SPLIT = {0x27AB50: (0, 0x27ABA0, 0x27ACC0), 0x17C0F0: (1, 0x17C130, 0x17C1E8)}
SPLIT_SERIAL = (0x151D80,)          # visual random state 0x376A9C: in order
MODULES = [*recomp.MATCH, "select1", "formation"]      # these two are loaded by pause menus
# LIVE_FAST_FPU=1: the Vita's fast FPU and its float natives on the Mac too (to measure them; LIVE_NATIVE_CHECK=1 checks 0x187800)
FLAGS = ["-O2", "-w", "-DEE_HOST", "-ffp-contract=off", "-frounding-math", "-fno-strict-aliasing", *(["-DEE_FAST_FPU"] if os.environ.get("LIVE_FAST_FPU") else [])]
DEFAULT_TRANSLATION = "compact"


def wide_hook(address):
    # Block-local extern keeps shared translation headers unchanged (only the two cull units need rebuilding).
    # Skip multiplication entirely in 4:3 to preserve the original EE input, including nonfinite values.
    f, _ = WIDE[address]
    factor = f"aspect_cull[{list(WIDE).index(address)}]"
    return f"{{ extern float aspect_cull[2]; if ({factor} != 1.0f) c->f[{f}] = ee_mul(c->f[{f}], {factor}); }} "


def screen_edge(m):
    """SCREEN_EDGE in the interpreter: the same values as aspect_edge (C division truncates toward zero)."""
    for reg, address in ((10, 0x52AB50), (9, 0x52AB54)):
        half = m.r32(address) - 0x8000
        m.gpr[reg] = 0x8000 + int(half * 4 / 3)


def native_head(address):
    # Game overlay addresses include their module to avoid collisions.
    prefix = "17_" if address in (0xBDB730, 0xBDB8B0, 0xC12FD0) else ""
    return f"void f_{prefix}{address:08x}(EE *restrict c) {{"


FUNC_BODY = re.compile(r"^void (f_(?:\d+_)?[0-9a-f]{8})\(EE \*restrict c\) \{(.*?)^\}\n", re.M | re.S)
CALLS = re.compile(r"\b(f_(?:\d+_)?[0-9a-f]{8})\(c\)")
INLINE_UNIT = "native_inline"


def inline_specs(bodies=None):
    """Root name -> root and its inlined callees. A closure follows direct calls in the final hooked translation."""
    out = {}
    for address, mode in INLINE.items():
        root = f"f_{address:08x}"
        members, todo = [root], [root]
        if mode != "closure": raise ValueError(f"unknown inline mode for {root}: {mode}")
        while bodies is not None and todo:
            for callee in sorted(set(CALLS.findall(bodies.get(todo.pop(), "")))):
                if callee in bodies and callee not in members:
                    members.append(callee)
                    todo.append(callee)
        out[root] = members
    return out


def inline_natives(bodies, includes):
    """Generate one C unit containing each root and its translated callees as always-inline functions.

    The original root remains available for the checker. The byte-for-byte checks run only for roots without MMIO.
    """
    specs = inline_specs(bodies)
    names = sorted({name for members in specs.values() for name in members})
    missing = [name for name in names if name not in bodies]
    if missing: raise SystemExit(f"inline natives: {missing} not in the translated code")
    out = [includes, "int native_inline_check(EE *c, u32 address, void (*fast)(EE *restrict), void (*slow)(EE *restrict));\n"]
    out += [f"static inline __attribute__((always_inline)) void i_{name}(EE *restrict c);\n" for name in names]
    for name in names:
        body = bodies[name]
        for callee in set(CALLS.findall(body)) & set(names):
            body = re.sub(rf"\b{callee}\(c\)", f"i_{callee}(c)", body)
        out.append(f"static inline __attribute__((always_inline)) void i_{name}(EE *restrict c) {{{body}}}\n")
    for root, members in specs.items():
        calls = {name: set(CALLS.findall(bodies[name])) for name in members}
        reach, todo = {root}, [root]
        while todo:
            for callee in calls[todo.pop()] & set(members) - reach:
                reach.add(callee)
                todo.append(callee)
        if reach != set(members): raise SystemExit(f"inline natives {root}: {sorted(set(members) - reach)} not called")
        address = root[-8:]
        out.append(f"static __attribute__((noinline)) void run_{address}(EE *restrict c) {{ i_{root}(c); }}\n"
                   f"void native_inline_{address}(EE *restrict c) {{\n#ifndef __vita__\n"
                   f"    if (native_inline_check(c, 0x{address}u, run_{address}, {root})) return;\n#endif\n"
                   f"    i_{root}(c);\n}}\n")
    return "".join(out)


def lru_hooks(source, partial=False):
    """Wrap each LRU_WRITERS function in lru_writer calls (its body becomes f_X_lru)."""
    for address in LRU_WRITERS:
        head = f"void f_{address:08x}(EE *restrict c) {{"
        if head not in source:
            if partial: continue
            raise SystemExit(f"missing {address:x} in translated code")
        source = source.replace(head, f"{head} void f_{address:08x}_lru(EE *restrict); lru_writer(0x{address:x}u, 1); "
                                      f"f_{address:08x}_lru(c); lru_writer(0x{address:x}u, -1); }}\nvoid f_{address:08x}_lru(EE *restrict c) {{", 1)
    return source


def inline_hooks(source, partial=False):
    """Route each original root through its merged body unless the checker requests translated code."""
    for root in inline_specs():
        head, address = f"void {root}(EE *restrict c) {{", root[-8:]
        if head not in source:
            if partial: continue
            raise SystemExit(f"missing inline native root {root}")
        source = source.replace(head, f"{head}\n#ifndef EE_NO_NATIVE\n  {{ extern int native_inline_translated; "
                                      f"void native_inline_{address}(EE *restrict); if (!native_inline_translated) "
                                      f"{{ native_inline_{address}(c); return; }} }}\n#endif", 1)
    return source


def audio_hooks(source):
    """Use the mixer clock for ADXT time queries in both applications."""
    for address, virtual_time in ((0x165B78, 0), (0x165C90, 0), (0x165E28, 1)):
        head = f"void f_{address:08x}(EE *restrict c) {{"
        hook = (" int adxt_time(u8 *, u32, u32, u32, int);"
                f" if (adxt_time(c->ram, R(4), R(5), R(6), {virtual_time})) return;")
        source = source.replace(head, head + hook)
    return source


def transition_hooks(source):
    """Hooks live_transition into the 0xBEA590 step and live_pause into the PAUSES loops; functions not in this text are skipped.
    Declared inside the block so game.h stays unchanged and the parts are not all recompiled."""
    hooks = [(TRANSITION_HEAD, TRANSITION_STEP, "live_transition")]
    hooks += [(head, f"L{label:08x}: ", "live_pause") for head, labels in PAUSES.items() for label in labels]
    for head, label, call in hooks:
        start = source.find(head)
        if start < 0: continue
        end = source.index("\n}\n", start)
        body = source[start:end]
        if body.count(label) != 1: raise SystemExit(f"missing {label.strip()} for {call}")
        body = body.replace(label, label + f"{{ void {call}(EE *); {call}(c); }} ")
        source = source[:start] + body + source[end:]
    return source


def function_starts():
    """Functions called by pointer that code_pointers misses: not 16-byte aligned (0x15F208, 0x1774B8) or starting
    with an unexpected instruction (0x34FE30). They follow `jr ra` and padding, with a prologue or something pointing to them."""
    code = recomp.Code(recomp.segments(MODULES))
    segs = [(va, [w for w, in struct.iter_unpack("<I", b[:len(b) & ~3])]) for va, b in code.segs]
    pointed, out = {w for _, words in segs for w in words}, []
    for _, words in segs:                  # addresses constructed with lui/addiu (0xC92DD0)
        for i, w in enumerate(words):
            if w >> 26 == 15:
                pointed |= {((w & 0xFFFF) << 16) + recomp.simm(v) for v in words[i + 1:i + 17]
                            if v >> 26 == 9 and v >> 21 & 31 == w >> 16 & 31}
    for va, words in segs:
        for i in range(8, len(words)):
            a, w, k = va + 4 * i, words[i], i - 1
            if not (w >> 16 == 0x27BD and w & 0x8000 or w and a in pointed) or not code.executable(a): continue
            while k > i - 6 and not words[k]: k -= 1
            if 0x03E00008 in words[k - 1:min(k + 1, i - 1)]: out.append(a)
    return out


def split_hooks(source, partial=False):
    """split.c hooks. Temporaries 0x3FB788 (base 0x400000) and 0xCB5280 (at 0x93FE50, game overlay) are moved to the
    worker page on the worker. With partial (module translation), each file contains only some of them."""
    for address, (loop, begin, end) in SPLIT.items():
        head = f"void f_{address:08x}(EE *restrict c) {{"
        if head not in source and partial: continue
        b, e = f"L{begin:08x}: ", f"L{end:08x}: "
        if head not in source or b not in source or e not in source: raise SystemExit(f"missing loop {address:x} for split.c")
        source = source.replace(head, f"{head} SPLIT_RUN(c, f_{address:08x}, {loop});", 1)
        source = source.replace(b, f"{b}if (split_skip(c)) goto L{end:08x}; ", 1)
    for address in SPLIT_SERIAL:
        head = f"void f_{address:08x}(EE *restrict c) {{"
        if head not in source and partial: continue
        if head not in source: raise SystemExit(f"missing {address:x} for split.c")
        source = source.replace(head, f"{head} split_serial(c);", 1)
    def bias(m):
        k = m[2]
        if not source.startswith(f"R({k}) = (u32)(4194304u);", source.rfind(f"R({k}) = ", 0, source.rfind("\n", 0, m.start()))):
            raise SystemExit("0x3FB788 has a different base: review split_hooks")
        return f"{m[0]} + SPLIT_BIAS(c, 0, 0x3FB000u)"
    source, n = re.subn(r"(LD\(s32, |ST\(u32, )R\((\d+)\) \+ -185(?:52|48)", bias, source)
    if not n and not partial: raise SystemExit("missing accesses to 0x3FB788")
    head = "void f_17_0093fe50(EE *restrict c) {"
    if head in source:
        start = source.index(head)
        stop = source.index("\n}\n", start)
        body = source[start:stop].replace("13303808u)", "13303808u + SPLIT_BIAS(c, 1, 0xCB5000u))")
        source = source[:start] + body + source[stop:]
    elif not partial: raise SystemExit("missing 0x93FE50 for split.c")
    return source


def translate_compact():
    """build/live/parts/*.c; the whole file is not retained (183 MB)."""
    parts = LIVE / "parts"
    parts.mkdir(parents=True, exist_ok=True)
    whole = LIVE / "game.c"
    recomp.main(whole, ENTRIES + function_starts(), indirect=True, modules=MODULES, keep_labels=LABELS)
    source = whole.read_text()
    whole.unlink()
    for address, read in PAD.items():      # controller without IOP: vita/live/live.c
        head = f"void f_{address:08x}(EE *restrict c) {{"
        source = source.replace(head, f"{head} if (live_pad(c, {read})) return;", 1)
    for address in SERVICES:
        head = f"void f_{address:08x}(EE *restrict c) {{"
        source = source.replace(head, f"{head} if (live_service(c, 0x{address:x})) return; {IOP.get(address, '')}", 1)
    for address in NATIVE:
        head = native_head(address)
        if head not in source: raise SystemExit(f"missing {address:x} in translated code")
        source = source.replace(head, f"{head} EE_NATIVE(native_{address:08x});", 1)
    for address in NATIVE_INT:
        head = native_head(address)
        if head not in source: raise SystemExit(f"missing {address:x} in translated code")
        source = source.replace(head, f"{head} EE_NATIVE_INT(native_{address:08x});", 1)
    source = lru_hooks(source)
    for address in WIDE:
        label = f"L{address:08x}: "
        if label not in source: raise SystemExit(f"missing {address:x} in translated code")
        source = source.replace(label, label + wide_hook(address))
    if TRANSITION_HEAD not in source: raise SystemExit("missing 0xBEA590 in translated code")
    source = audio_hooks(transition_hooks(source))
    source = split_hooks(source)
    for address, hook in {**SCREEN_EDGE, **LOD_TABLE, **LIMITER, **STALE_DRAW}.items():
        label = f"L{address:08x}: "
        if label not in source: raise SystemExit(f"missing {address:x} in translated code")
        source = source.replace(label, label + hook)
    head = f"void f_{CROWD_DRAW:08x}(EE *restrict c) {{"
    if head not in source: raise SystemExit(f"missing {CROWD_DRAW:x} in translated code")
    source = source.replace(head, f"{head} if (live_crowd(c)) return;", 1)
    head = f"void f_{FRAME_START:08x}(EE *restrict c) {{"
    if head not in source: raise SystemExit(f"missing {FRAME_START:x} in translated code")
    source = source.replace(head, f"{head} live_pose_frame();", 1)
    source = source.replace('#include "ee.h"', '#include "ee.h"\n#include "native.h"\n#include "split.h"\n' + HOOKS_H, 1)
    source = re.sub(r"EE_STEP\(c, 0x[0-9a-f]{8}u\); ?", "", source)      # no traces here; they account for half the size
    bodies = dict(FUNC_BODY.findall(source))
    inline_c = inline_natives(bodies, '#include "game.h"\n')
    source = inline_hooks(source)
    funcs = list(re.finditer(r"^void f_(?:\d+_)?[0-9a-f]{8}\(EE \*(?:restrict )?c\) \{", source, re.M))
    end, header = source.index("/* EE_DISPATCH */"), '#include "game.h"\n'
    units = {"game.h": source[:funcs[0].start()], "dispatch.c": header + source[end:], f"{INLINE_UNIT}.c": inline_c}
    for i in range(0, len(funcs), 128):
        units[f"{i // 128}.c"] = header + source[funcs[i].start():funcs[i + 128].start() if i + 128 < len(funcs) else end]
    for path in parts.glob("*.c"):
        if path.name not in units and not path.stem.startswith("prof_"): path.unlink()
    for name, text in units.items():
        path = parts / name
        normal = re.sub(r"  EE_PROFILE_SCOPE\([^;]+;\n", "", text)
        if not path.exists() or path.read_text() != normal: path.write_text(normal)   # preserve the timestamp: avoid recompilation
    for path in parts.glob("*.h"):
        if path.name not in units and path.name not in ("profile_rename.h", "profile_meta.h"): path.unlink()
    return {parts / name: text for name, text in units.items() if name.endswith(".c")}


def translate(translation=DEFAULT_TRANSLATION):
    previous = recomp.PROFILE_MARKS
    recomp.PROFILE_MARKS = True
    try:
        return translate_profiled(translation)
    finally:
        recomp.PROFILE_MARKS = previous


def translate_profiled(translation):
    """Independent modules and MWo3 dispatch; compact keeps the previous partitioning for cost comparison."""
    if translation == "compact":
        profile_parts(translate_compact())
        return compilation_plan()
    gen, parts = LIVE / "generated", LIVE / "parts"
    parts.mkdir(parents=True, exist_ok=True)
    recomp.translate_modules(gen, MODULES, trace=False, extra_entries=ENTRIES + function_starts(), keep_labels=LABELS)
    names = {p.name for p in gen.iterdir()}
    names.add(f"{INLINE_UNIT}.c")
    for path in parts.iterdir():
        if (path.suffix in (".c", ".h") and path.name not in names
                and not path.stem.startswith("prof_") and path.name not in ("profile_rename.h", "profile_meta.h")): path.unlink()
    found, sources, split_found, lru_found = set(), {}, 0, 0
    for path in gen.iterdir():
        source = path.read_text()
        if path.name == "mod_00_resident.h":
            source += "\n#include \"native.h\"\n#include \"split.h\"\n" + HOOKS_H + "\n"
        for address, read in PAD.items():
            head = f"void f_{address:08x}(EE *restrict c) {{"
            source = source.replace(head, f"{head} if (live_pad(c, {read})) return;", 1)
        for address in SERVICES:
            head = f"void f_{address:08x}(EE *restrict c) {{"
            source = source.replace(head, f"{head} if (live_service(c, 0x{address:x})) return; {IOP.get(address, '')}", 1)
        for address in NATIVE:
            head = native_head(address)
            source = source.replace(head, f"{head} EE_NATIVE(native_{address:08x});", 1)
        for address in NATIVE_INT:
            source = source.replace(native_head(address), f"{native_head(address)} EE_NATIVE_INT(native_{address:08x});", 1)
        source = lru_hooks(source, partial=True)
        lru_found += source.count("lru_writer(0x") // 2
        source = audio_hooks(transition_hooks(source))
        source = split_hooks(source, partial=True)
        split_found += source.count("SPLIT_RUN(c, ")
        for address in WIDE:
            label = f"L{address:08x}: "
            if label in source:
                found.add(address)
                source = source.replace(label, label + wide_hook(address))
        for address, hook in {**SCREEN_EDGE, **LOD_TABLE, **LIMITER, **STALE_DRAW}.items():
            label = f"L{address:08x}: "
            if label in source:
                found.add(address)
                source = source.replace(label, label + hook)
        head = f"void f_{CROWD_DRAW:08x}(EE *restrict c) {{"
        if head in source:
            found.add(CROWD_DRAW)
            source = source.replace(head, f"{head} if (live_crowd(c)) return;", 1)
        head = f"void f_{FRAME_START:08x}(EE *restrict c) {{"
        if head in source:
            found.add(FRAME_START)
            source = source.replace(head, f"{head} live_pose_frame();", 1)
        dest = parts / path.name
        if path.suffix == ".c": sources[dest] = source
        elif not dest.exists() or dest.read_text() != source: dest.write_text(source)
    bodies = {name: body for source in sources.values() for name, body in FUNC_BODY.findall(source)}
    includes = "".join(f'#include "{path.name}"\n' for path in sorted(gen.glob("*.h")))
    inline_c = inline_natives(bodies, includes)
    sources = {path: inline_hooks(source, partial=True) for path, source in sources.items()}
    sources[parts / f"{INLINE_UNIT}.c"] = inline_c
    for dest, source in sources.items():
        normal = re.sub(r"  EE_PROFILE_SCOPE\([^;]+;\n", "", source)
        if not dest.exists() or dest.read_text() != normal: dest.write_text(normal)
    if found != {*LABELS, CROWD_DRAW, FRAME_START}: raise SystemExit(f"missing hooks: {({*LABELS, CROWD_DRAW, FRAME_START}) - found}")
    if split_found != len(SPLIT): raise SystemExit("missing split.c loops")
    if lru_found != len(LRU_WRITERS): raise SystemExit("missing LRU_WRITERS in translated code")
    profile_parts(sources)
    compilation_plan()


def profile_parts(sources):
    """Two copies: the normal copy removes marks; the diagnostic copy has its own symbols.
    Selecting the dispatcher once at startup avoids per-call branches with profile=0.
    Address/name metadata only, without disc instructions or data.
    """
    parts = LIVE / "parts"
    functions = sorted({(int(m), int(a, 16)) for s in sources.values()
                        for m, a in re.findall(r"EE_PROFILE_SCOPE\((\d+), 0x([0-9a-f]+)u\)", s)})
    ids = {key: i + 1 for i, key in enumerate(functions)}
    symbols = set()
    for s in sources.values():
        symbols.update(re.findall(r"^(?:void |u8 \*)(\w+)\(", s, re.M))
        symbols.update(re.findall(r"(?:extern )?const EEEntry (\w+)\[", s))
    renames = "\n".join(f"#define {s} prof_{s}" for s in sorted(symbols))
    # Header before ee.h renames declarations as well as definitions and table references.
    rename_path = parts / "profile_rename.h"
    content = renames + '\n#include "profile.h"\n'
    if not rename_path.exists() or rename_path.read_text() != content: rename_path.write_text(content)
    for p, s in sources.items():
        prof = re.sub(r"EE_PROFILE_SCOPE\((\d+), 0x([0-9a-f]+)u\);",
                      lambda m: f"PROFILE_SCOPE({ids[int(m[1]), int(m[2], 16)]});", s)
        # Hooks may return at entry: the mark must precede them.
        prof = re.sub(r"(^void f_[^\n]+?\{)([^\n]+)\n  (PROFILE_SCOPE\(\d+\);)",
                      r"\1 \3\2\n", prof, flags=re.M)
        dest = p.with_name("prof_" + p.name)
        content = '#include "profile_rename.h"\n' + prof
        if not dest.exists() or dest.read_text() != content: dest.write_text(content)
    expected = {"prof_" + p.name for p in sources}
    for path in parts.glob("prof_*.c"):
        if path.name not in expected: path.unlink()
    symbols = ROOT / "research/pes6decomp/config/symbol_addrs.txt"   # not in Git: without it, profiles show no names
    names = {int(a, 16): name for name, a in re.findall(r"^(\w+)\s*=\s*0x([0-9A-Fa-f]+);[^\n]*type:func",
             symbols.read_text() if symbols.is_file() else "", re.M)}
    modules = {m.ident: m.name for m in recomp.resolve_modules(MODULES)}
    rows = ['{0, 0, "host", "nativo / entre funciones"},']
    rows += [f'{{0x{a:08x}, {m}, "{modules.get(m, "resident")}", "{names.get(a, "")}"}},' for m, a in functions]
    meta = parts / "profile_meta.h"
    content = '\n'.join(rows) + '\n'
    if not meta.exists() or meta.read_text() != content: meta.write_text(content)


def compilation_plan():
    """-O2 for hot units; -Os for cold units, linked in velocidad60 profile order."""
    parts, order = LIVE / "parts", []
    for path in parts.glob("*.c"):
        addresses = [int(a, 16) for a in re.findall(r"^void f_(?:\d+_)?([0-9a-f]{8})\(", path.read_text(), re.M)]
        rank = min((recomp.HOT_RANK[a] for a in addresses if a in recomp.HOT_RANK), default=1 << 30)
        if path.stem.removeprefix("prof_") in ("dispatch", INLINE_UNIT): rank = -1
        flag = "-O2\n" if rank < 1 << 30 else "-Os\n"
        opt = path.with_suffix(".opt")
        if not opt.exists() or opt.read_text() != flag: opt.write_text(flag)
        # The profiled copy follows the entire normal copy: without profiling, hot code stays as close together as before.
        order.append((path.stem.startswith("prof_"), rank, path.stem))
    plan = "".join(f"{name}\n" for *_, name in sorted(order))
    dest = parts / "link.txt"
    if not dest.exists() or dest.read_text() != plan: dest.write_text(plan)


def build(translation=DEFAULT_TRANSLATION):
    translate(translation)
    return build_generated()


def build_generated():
    """Compile the generated parts (also allows reusing VPK parts)."""
    objects, out = LIVE / "mac", LIVE / "live-mac"
    objects.mkdir(exist_ok=True)
    headers = b"".join(p.read_bytes() for p in sorted((LIVE / "parts").glob("*.h")))
    def compile_unit(path):
        obj = objects / (path.stem + ".o")
        stamp = obj.with_suffix(".sha")
        sig = hashlib.sha256(path.read_bytes() + headers + (ROOT / "runtime/ee.h").read_bytes()
                             + (ROOT / "vita/live/profile.h").read_bytes() + (ROOT / "vita/live/native.h").read_bytes() + (ROOT / "vita/live/split.h").read_bytes() + repr(FLAGS).encode()).hexdigest()
        if not obj.exists() or not stamp.exists() or stamp.read_text() != sig:
            subprocess.run(["cc", *FLAGS, f"-I{ROOT / 'runtime'}", f"-I{ROOT / 'vita/live'}", "-c", str(path), "-o", str(obj)], check=True)
            stamp.write_text(sig)
        return str(obj)
    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
        objs = list(pool.map(compile_unit, sorted((LIVE / "parts").glob("*.c"))))
    subprocess.run(["cc", *FLAGS, "-DGL_SILENCE_DEPRECATION", f"-I{ROOT / 'runtime'}", f"-I{LIVE / 'parts'}", *map(str, (ROOT / "vita/live/live.c", ROOT / "vita/live/profile.c",
                    ROOT / "vita/live/mac.c", ROOT / "vita/live/disc.c", ROOT / "vita/live/copies.c", ROOT / "vita/live/native.c", ROOT / "vita/live/native_tex.c", ROOT / "vita/live/native_stadium.c", ROOT / "vita/live/native_logic.c", ROOT / "vita/live/native_load.c", ROOT / "runtime/native_inline_check.c", ROOT / "runtime/ee_inflate.c", ROOT / "vita/live/transition.c", ROOT / "vita/live/detail.c", ROOT / "vita/live/split.c", ROOT / "vita/live/lhilos.c", ROOT / "vita/gfx/lists.c", ROOT / "vita/aspect.c", ROOT / "vita/audio/sfx.c", ROOT / "vita/audio/voz.c", ROOT / "vita/audio/adxt.c")), *objs, "-framework", "OpenGL", "-lm", "-o", str(out)], check=True)
    return out


def export(path):
    slot = re.search(r"\.(\d\d)\.p2s$", path.name)
    out = LIVE / (slot[1] if slot else path.stem)
    out.mkdir(parents=True, exist_ok=True)
    member = lambda name: subprocess.run(["7zz", "e", "-so", str(path), name], capture_output=True, check=True).stdout
    ram, spr, gs = member("eeMemory.bin"), member("Scratchpad.bin"), member("GS.bin")
    if len(ram) != 32 << 20 or len(spr) != 0x4000 or struct.unpack_from("<4sI", ram, 0x930000) != (b"MWo3", 17):
        raise SystemExit(f"{path}: not an in-match save")
    for name, data in (("ram", ram), ("spr", spr), ("vram", gs[-84 - (4 << 20):-84])):
        (out / f"{name}.bin").write_bytes(data)
    return out, ram, spr


def interpreter(ram, spr, frames, iso=None):
    """Same interpreter protocol as vita/live/live.c. Return RAM and (submitted bytes, digest) per frame."""
    m = test_frame.machine(ram, spr)
    m.mem[FRAME_SKIP] = 3
    io, sent = {}, []
    vu0, vu0_top = bytearray(4096), 0

    def vif0(data):
        nonlocal vu0_top
        at = 0
        while at < len(data):
            code = struct.unpack_from("<I", data, at)[0]; at += 4
            cmd, num, imm = code >> 24 & 127, code >> 16 & 255 or 256, code & 0xFFFF
            if cmd == 4: vu0_top = imm
            elif cmd == 0x4A: at += num * 8
            elif cmd in (0x60, 0x69, 0x6D):
                parts, bits = (1, 32) if cmd == 0x60 else (3 if cmd == 0x69 else 4, 16)
                kind = "I" if bits == 32 else "H" if imm & 0x4000 else "h"
                values = struct.unpack_from(f"<{parts * num}{kind}", data, at)
                for i in range(num):
                    v = values[i * parts:(i + 1) * parts]
                    v = (v * 4)[:4] if parts == 1 else (*v, 0)[:4]
                    struct.pack_into("<4I", vu0, ((imm & 255) + i) * 16, *(x & 0xFFFFFFFF for x in v))
                at += (parts * bits * num + 31) // 32 * 4
            elif cmd == 0x14:
                if imm not in (0, 2): raise RuntimeError(f"VU0 desconocido: {imm:x}")
                scale = struct.unpack_from("<I", vu0, (vu0_top + 1) * 16)[0] if imm == 2 else 0
                for i in range(vu0_top + 1):
                    for j in range(3):
                        dest = i * 16 + j * 4
                        value = struct.unpack_from("<i", vu0, dest)[0] / 16
                        bits = struct.unpack("<I", struct.pack("<f", value))[0]
                        if imm == 2: bits = int(r5900sim.F.mul(bits, scale))
                        struct.pack_into("<I", vu0, dest, bits)
            elif cmd not in (0, 0x10, 0x11, 0x13): raise RuntimeError(f"VIF0 desconocido: {code:08x}")

    def read(a, n):
        if 0x11004000 <= a < 0x11005000: return bytes(vu0[a - 0x11004000:a - 0x11004000 + n])
        if a >> 31 or a >> 28 == 7: return bytes(m.scratch[a & 0x3FFF:(a & 0x3FFF) + n])
        return bytes(m.mem[a & 0x1FFFFFF:(a & 0x1FFFFFF) + n])

    def chain(tadr, tags):
        out, calls, kind = [], [], 1
        while kind not in (0, 7):
            tag, addr, a, b = struct.unpack("<4I", read(tadr, 16))
            size, kind = (tag & 0xFFFF) * 16, tag >> 28 & 7
            if tags: out.append(struct.pack("<2I", a, b))
            by_ref = kind in (0, 3, 4)
            out.append(read(addr if by_ref else tadr + 16, size))
            tadr += 16 if by_ref else 16 + size
            if kind == 2: tadr = addr
            elif kind == 5: calls.append(tadr); tadr = addr
            elif kind == 6:
                if not calls: break
                tadr = calls.pop()
        return b"".join(out)

    def write(a, n, v):
        io[a] = v
        if not (0x10008000 <= a < 0x1000E000 and a & 0xFF == 0 and v & 0x100): return
        io[a] = v & ~0x100
        madr, qwc, tadr, sadr = (io.get(a + o, 0) for o in (0x10, 0x20, 0x30, 0x80))
        qwc, sadr = qwc & 0xFFFF, sadr & 0x3FF0
        if a == 0x1000D000:
            n = min(qwc * 16, 0x4000 - sadr)
            m.mem[madr & 0x1FFFFFF:(madr & 0x1FFFFFF) + n] = m.scratch[sadr:sadr + n]
            return
        if a not in (0x10008000, 0x1000D400, 0x10009000, 0x1000A000): return
        data = chain(tadr, v >> 6 & 1) if v >> 2 & 3 else read(madr, qwc * 16)
        if a == 0x10008000:
            vif0(data)
        elif a == 0x1000D400:
            data = data[:0x4000 - sadr]
            m.scratch[sadr:sadr + len(data)] = data
        elif data:
            frame.append(struct.pack("<2I", a == 0x1000A000, len(data)) + data)

    m.io_read, m.io_write = lambda a, n: io.get(a, 0) & ((1 << 8 * n) - 1), write
    pumping = False
    dma_busy = False

    def dma_jobs():
        nonlocal dma_busy
        if dma_busy or not m.r32(0x502F8C): return
        from boot_trace import REGS
        saved = {k: copy.deepcopy(getattr(m, k)) for k in REGS}
        dma_busy = True
        for _ in range(4096):
            node = m.r32(0x502F8C)
            if not node: break
            release = m.r32(node + 8) if m.mem[node + 7] else 0
            m.mem[node + 7] = 0
            m.w32(0x502F8C, m.r32(node))
            if not m.r32(0x502F8C): m.w32(0x502F90, 0)
            m.w32(node, m.r32(0x503028)); m.w32(0x503028, node)
            if m.r32(0x502F8C): execute(0x145200, (0x502F8C,), 0x1FF4000)
            if release: execute(0x139150, (release,), 0x1FF4000)
        else: raise RuntimeError("cola DMA did not finish")
        for k, v in saved.items(): setattr(m, k, v)
        dma_busy = False

    def execute(entry, args=(), stack=test_frame.STACK):
        for i, a in enumerate(args): m.gpr[4 + i] = a
        m.gpr[28], m.gpr[29], m.gpr[31] = 0x3EF370, stack, r5900sim.SENTINEL
        m.pc, m.npc, steps = entry, entry + 4, 0
        while m.pc != r5900sim.SENTINEL:
            if iso and m.pc in (0x17FCA0, 0x17FD00):
                if not pumping: files()
                m.gpr[2], m.pc = 0, m.gpr[31] & 0xFFFFFFFF
                m.npc = m.pc + 4
                continue
            if m.pc in PAD and not (m.gpr[4] & 0xFFFFFFFF or m.gpr[5] & 0xFFFFFFFF):
                if PAD[m.pc]: m.load(m.gpr[6] & 0xFFFFFFFF, bytes([0, 0x79, 0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80]) + bytes(24))
                m.gpr[2], m.pc = 32 if PAD[m.pc] else 6, m.gpr[31] & 0xFFFFFFFF
                m.npc = m.pc + 4
                continue
            if m.pc in WIDE and os.environ.get("PES_ASPECT") != "4:3": wide_f, wide_k = WIDE[m.pc]; m.fpr[wide_f] = int(r5900sim.F.mul(m.fpr[wide_f], wide_k))
            if m.pc in SCREEN_EDGE and os.environ.get("PES_ASPECT") != "4:3": screen_edge(m)
            if m.pc == 0x1391A0: m.dma_spin = 0
            if m.pc == 0x1391C8:
                m.pc = 0x144AB0        # same IRQ when allocator buffers run out
                test_frame.dma_tick(m)
                m.pc = 0x1391C8
            else: test_frame.dma_tick(m)
            m.step(); steps += 1
            if steps > 20_000_000: raise RuntimeError(f"{entry:08x} no termina (pc {m.pc:08x})")

    def files():
        nonlocal pumping
        if not iso or pumping or not (m.r32(0x519E28) or m.r32(0x519E38) or m.r32(0x519E40)): return
        from boot_trace import REGS
        saved = {k: copy.deepcopy(getattr(m, k)) for k in REGS}
        pumping = True
        invoke = lambda entry, *args: execute(entry, args, 0x1FF0000)
        for _ in range(4096):
            req = m.r32(0x519E28)
            if req:
                invoke(0x17EDD0, req, 2, 0)
                if not m.mem[req + 134]:
                    resource = m.r32(req + 84)
                    archive = m.r32(0x3785D8 + (resource >> 16 & 7) * 4)
                    name = bytes(m.mem[archive + 16:archive + 272]).split(b"\0")[0].decode()
                    lsn, _ = iso.find(name)
                    iso.f.seek(lsn * 2048 + 8 + (resource & 0xFFFF) * 8)
                    offset, size = struct.unpack("<II", iso.f.read(8))
                    size = (size + 2047) & ~2047
                    invoke(0x17F560, req, 0, size)
                    dest = m.r32(req + 96)
                    iso.f.seek(lsn * 2048 + offset)
                    m.load(dest, iso.f.read(size))
                    m.mem[req + 133] = 0
                    print(f"  disco: recurso {resource:08x} {name}, {size} bytes -> {dest:08x}", flush=True)
                invoke(0x17EDD0, req, 0 if m.mem[req + 133] == 1 else 3, 0)
            elif (req := m.r32(0x519E38)):
                invoke(m.r32(req + 124), req, 0, 0)
                invoke(0x17EDD0, req, 4 if m.r32(req + 128) else 0, 0)
            elif (req := m.r32(0x519E40)):
                if m.r32(req + 128):
                    for src, dst in ((84, 72), (100, 76), (108, 80)): m.w32(req + dst, m.r32(req + src))
                    invoke(m.r32(req + 128), req + 8, 0, 0)
                invoke(0x17EDD0, req, 0, 0)
            else: break
        else: raise RuntimeError("file queue did not finish")
        for k, v in saved.items(): setattr(m, k, v)
        pumping = False

    def syscall(mm, code):                 # as with syscall() in live.c
        if mm.gpr[3] & 0xFF == 0x76: mm.gpr[2] |= (1 << 64) - 1
        if mm.gpr[3] & 0xFF == 0x42 and iso:
            if not pumping: files()
            dma_jobs()
    m.syscall_hook = syscall
    for _ in range(frames):
        frame = []
        entries = [VBLANK] * max(1, m.mem[FRAME_VBLANKS]) + [e for e in STEPS if e != 0x17A3C0 or not m.mem[LOGIC_OFF]]
        for entry in entries: execute(entry)
        files()
        if iso: dma_jobs()
        data = b"".join(frame) + struct.pack("<2I", 2, 0)
        h = 2166136261
        for w, in struct.iter_unpack("<I", data): h = (h ^ w) * 16777619 & 0xFFFFFFFF
        sent.append((len(data), h))
        print(f"  interpreter, frame {len(sent)}: {len(data):,} bytes, digest {h:08x}", flush=True)
    return bytes(m.mem), sent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("save", nargs="?")
    parser.add_argument("frames", nargs="?", type=int, default=200)
    parser.add_argument("--images", default="1,10,50,200")
    parser.add_argument("--compare", type=int, default=0)
    local_iso = ROOT / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso"
    parser.add_argument("--iso", default=str(local_iso) if local_iso.is_file() else None,
                        help="user ISO, opened read-only; defaults to the local ps2-rom/ copy")
    parser.add_argument("--code-only", action="store_true")
    parser.add_argument("--profile", action="store_true", help="inclusive sampling; write perfil.txt in build/live/NN")
    parser.add_argument("--translation", choices=("modules", "compact"), default=DEFAULT_TRANSLATION,
                        help="per-module units or previous compact partitioning, both with MWo3 dispatch")
    parser.add_argument("--hz", type=int, choices=(50, 60), default=50, help="match frames per second")
    parser.add_argument("--tandas", type=int, help="steps per transition batch (vita/live/transition.h); 0, all at once")
    parser.add_argument("--pausas", type=float, help="ms of a frame slice before a hold inside long setups; 0, no pauses")
    parser.add_argument("--wav", nargs="?", const="", default=None,
                        help="dump match audio to WAV (default: build/sonido/NN.wav)")
    parser.add_argument("--press", action="append", default=[], help="FROM-TO:BUTTONS, hexadecimal using docs/CONTROLS.md bits; only without --compare")
    args = parser.parse_args()
    if args.code_only: return translate(args.translation)
    if not args.save: parser.error("missing save")
    if not args.iso and (not args.compare or args.wav is not None): parser.error("missing --iso DISC.iso to serve game reads")
    exe = build(args.translation)
    data, ram, spr = export(Path(args.save).expanduser())
    frames = args.compare or args.frames
    images = ["-o", str(data / "frame-%d.bmp"), *args.images.split(",")]
    final = data / "final.bin"
    wav_args = []
    if args.wav is not None:
        wav_out = Path(args.wav) if args.wav else ROOT / "build/sonido" / f"{data.name}.wav"
        wav_out.parent.mkdir(parents=True, exist_ok=True)
        wav_args = ["--wav", str(wav_out)]
    run = subprocess.run([str(exe), str(data), str(frames), *(["--profile"] if args.profile else []), *(["--iso", args.iso] if args.iso else []), *wav_args, "--hz", str(args.hz), *(["--tandas", str(args.tandas)] if args.tandas is not None else []), *(["--pausas", str(args.pausas)] if args.pausas is not None else []), *[a for p in args.press for a in ("-p", p)], *(["-r", str(final)] if args.compare else images)], text=True, capture_output=True)
    print(run.stdout, run.stderr, sep="", end="")
    if not args.compare: return run.returncode
    from boot_trace import Iso
    if args.hz == 60: ram = ram[:MATCH_FPS] + b"\x3c" + ram[MATCH_FPS + 1:]
    reference, sent = interpreter(ram, spr, frames, Iso(args.iso) if args.iso else None)
    # Match the mac.c frame contract documented in docs/LOG_FORMAT.md.
    got = re.findall(r"frame (\d+): \d+ submissions, (\d+) bytes, digest ([0-9a-f]{8})", run.stdout)
    same = [(int(n), int(h, 16)) for _, n, h in got] == sent
    wrong, close, worst = test_frame.compare(final.read_bytes(), reference)
    final.unlink()
    final.with_suffix(final.suffix + ".spr").unlink(missing_ok=True)
    print(f"submissions {'identical' if same else 'DIFFERENT'}; RAM: {len(wrong)} differing words, {close} within tolerance")
    for a, x, y, xb, yb in wrong[:8]: print(f"    {a:08x}: {xb} instead of {yb}")
    return run.returncode or not same or bool(wrong)


if __name__ == "__main__":
    sys.exit(main())
