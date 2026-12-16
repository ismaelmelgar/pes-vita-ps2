#!/usr/bin/env python3
"""Profile-driven PES5 live match translator and macOS host runner.

Reuses the repository root's tools/recomp.py and the game-agnostic live runtime modules of
the shared core (disc.c, copies.c, transition.c, split.c, lhilos.c, lists.c, sfx.c, voz.c)
together with the profile-driven live.c / mac.c in this repository.

Usage:
  tools/live.py SAVE.p2s [FRAMES] --iso PATH.iso [--images 1,50,150,200]
                [--output DIR] [--wav OUT.wav] [--hz 50|60] [--press FROM-TO:HEX ...]
  tools/live.py STATE_DIR [FRAMES] --iso PATH.iso ...
  tools/live.py --code-only [--iso PATH.iso]
  tools/live.py --build-only [--reuse-code] [--iso PATH.iso]
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PES6_ROOT = Path(os.environ.get("PES6_VITA", ROOT.parents[1])).resolve()   # the repository root
DEFAULT_PROFILE = ROOT / "profiles/pes5.json"
DEFAULT_ISO = ROOT.parents[1] / "ps2-rom/PES 5 (Europe) (En,Fr,De,Es).iso"
LIVE_DIR = ROOT / "build/live"

sys.path.insert(0, str(ROOT / "tools"))
from boot import INLINE_UNIT, FUNC_BODY, configure_recomp as boot_configure_recomp, hex_int, inline_hooks, inline_natives, iso_extract, native_step_hooks, prepare_split, split_hooks, stale_pose_hooks, swap_hooks, wide_hook  # noqa: E402

FLAGS = [
    *(["-DEE_FAST_FPU"] if os.environ.get("LIVE_FAST_FPU") else []),  # natives on the Mac too, as on the Vita (to measure)
    *(["-DEE_NO_NATIVE"] if os.environ.get("LIVE_NO_NATIVE") else []),  # the same without natives, to compare
    "-O2", "-w", "-DEE_HOST",
    "-ffp-contract=off", "-frounding-math", "-fno-strict-aliasing",
]

# LIVE_CHECKS="-DNATIVE_LOGIC_CHECK -DLRU_MISS_CHECK": pes6-vita's native equality checks, only in the runtime sources (not the parts)
CHECKS = os.environ.get("LIVE_CHECKS", "").split()
# LIVE_PROFILE=FROM:TO: calls and inclusive time per EE function on the Mac (vita/live/mac.c, runtime/profile_mac.c)
PROFILE = ["-finstrument-functions-after-inlining"] if os.environ.get("LIVE_PROFILE") else []

HOOKS_H = (
    "int live_pad(EE *c, int read);\n"
    "int live_service(EE *c, u32 address);\n"
    "int live_crowd(EE *c);\n"
    "u32 live_lod_bias(void);\n"
    "void live_pose(u32 iteration, u32 node, u32 posed);\n"
    "void live_pose_frame(void);\n"
    "int live_stale(EE *c, u32 model);\n"
    "void live_spin(EE *c);"
)


def load_profile(path: Path) -> dict:
    return json.loads(path.read_text())


def configure_recomp(prof: dict, extracted_dir: Path):
    """Point pes6-vita's recomp.py at PES5 extracted binaries, boundaries, and DMA handler."""
    recomp = boot_configure_recomp(PES6_ROOT, prof, extracted_dir)
    dma_handler = hex_int(prof["matched_live"]["dma_handler"])

    def _pes5_dma_handler_set(cfgs):
        seen, todo = set(), [(0, dma_handler)] if (0, dma_handler) in cfgs else []
        while todo:
            k = todo.pop()
            if k in seen:
                continue
            seen.add(k)
            for node in cfgs[k].values():
                if node[0] in ("jal", "tail") and node[4] in cfgs:
                    todo.append(node[4])
        return seen

    recomp.dma_handler_set = _pes5_dma_handler_set
    return recomp


def write_profile_header(prof: dict, out_path: Path):
    """Generate build/live/patched/game_profile.h for live.c, mac.c, and Vita main.c."""
    lines = [
        f"/* Auto-generated from profiles/{prof['game']}.json by tools/live.py. Do not edit. */",
        "#ifndef GAME_PROFILE_H",
        "#define GAME_PROFILE_H",
        f'#define PROF_GAME "{prof["game"]}"',
        f'#define PROF_TITLE "{prof["title"]}"',
        f'#define PROF_ELF "{prof["elf"]}"',
        f"#define PROF_START_GP 0x{hex_int(prof['start']['gp']):x}u",
    ]
    for k, v in prof["boot_hooks"].items():
        lines.append(f"#define PROF_HOOK_{k.upper()} 0x{hex_int(v):x}u")
    for k, v in prof["boot_entries"].items():
        lines.append(f"#define PROF_ENTRY_{k.upper()} 0x{hex_int(v):x}u")
    for k, v in prof["globals"].items():
        lines.append(f"#define PROF_{k.upper()} 0x{hex_int(v):x}u")
    for k, v in prof["matched_live"].items():
        if isinstance(v, list):
            continue
        lines.append(f"#define PROF_LIVE_{k.upper()} 0x{hex_int(v):x}u")
    sfx = prof["sfx_banks"]
    for i, mid in enumerate(sfx["sdt"]):
        lines.append(f"#define PROF_SFX_SDT{i} {int(mid)}u")
    for i, mid in enumerate(sfx["hd"]):
        lines.append(f"#define PROF_SFX_HD{i} {int(mid)}u")
    for i, (mid, addr) in enumerate(sfx["bd"]):
        lines.append(f"#define PROF_SFX_BD{i}_ID {int(mid)}u")
        lines.append(f"#define PROF_SFX_BD{i}_ADDR 0x{hex_int(addr):x}u")
    lines.append("#endif")
    text = "\n".join(lines) + "\n"
    out_path.parent.mkdir(parents=True, exist_ok=True)
    if not out_path.exists() or out_path.read_text() != text:
        out_path.write_text(text)


def prepare_ee_h(prof: dict, out_path: Path):
    """Patch pes6-vita/runtime/ee.h with PES5 DMA wait spin PCs for ee_dma_tick()."""
    ml = prof["matched_live"]
    src = (PES6_ROOT / "runtime/ee.h").read_text()
    old = (
        "    if (pc == 0x144A90u || pc == 0x1391A0u) c->dma_spin = 0;\n"
        "    if (__builtin_expect(++c->dma_spin > 400 && (pc == 0x1391C8u || (pc >= 0x144A90u && pc < 0x144B50u)), 0))"
    )
    new = (
        f"    if (pc == 0x{hex_int(ml['dma_wait_spin']):x}u || pc == 0x{hex_int(ml['alloc_wait_spin']):x}u) c->dma_spin = 0;\n"
        # dma_wait_retry: the wait loop's backward branch (r3 set: a slot was busy) fires at once instead of after 400 ticks
        # when a slot is still busy and the SignalSema calls it skips would do nothing (live.c live_spin_idle): the same RAM
        f"    int live_spin_idle(void);\n"
        f"    if (__builtin_expect((++c->dma_spin > 400 || (pc == 0x{hex_int(ml['dma_wait_retry']):x}u && c->r[3] && live_spin_idle())) && (pc == 0x{hex_int(ml['alloc_wait_spin_pc']):x}u || "
        f"(pc >= 0x{hex_int(ml['dma_wait_spin']):x}u && pc < 0x{hex_int(ml['dma_wait_spin_end']):x}u)), 0))"
    )
    if old not in src:
        raise SystemExit("ee.h layout changed; cannot patch ee_dma_tick PCs")
    patched = src.replace(old, new, 1)
    # Mac only (EE_HOST): scratchpad inline as on the Vita, the same mapping as ee_ptr_slow's first test. Its ~7,000 calls per
    # frame (packets built in scratchpad) were a fifth of the Mac's game frame and hid the costs the console has.
    host_old = "    if (__builtin_expect(a < 0x2000000u, 1)) return ram + a;\n    return ee_ptr_slow(c, a);\n"
    host_new = ("    if (__builtin_expect(a < 0x2000000u, 1)) return ram + a;\n"
                "    if ((a >> 28) == 7) return c->spr + (a & 0x3FFF);\n    return ee_ptr_slow(c, a);\n")
    if host_old not in patched:
        raise SystemExit("ee.h layout changed; cannot patch the EE_HOST scratchpad path")
    patched = patched.replace(host_old, host_new, 1)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    if not out_path.exists() or out_path.read_text() != patched:
        out_path.write_text(patched)


NATIVE_SOURCES = ("native.c", "native_stadium.c", "native_tex.c", "native_logic.c")

# PES5 writes its stands and texture packets through the uncached aliases 0x20000000-0x3FFFFFFF (0x1038E8 alone made
# 2,400 ee_ptr_slow calls per frame in the goal state); the natives' at() resolves them inline, as ee_ptr_slow does.
AT_UNCACHED_FILES = ("native_stadium.c", "native_tex.c")
AT_SLOW = "    if ((a >> 28) == 7) return c->spr + (a & 0x3FFFu);\n    return ee_ptr_slow(c, a);\n"
AT_UNCACHED = (
    "    if ((a >> 28) == 7) return c->spr + (a & 0x3FFFu);\n"
    "    if ((a >> 29) == 1 && (a & 0x0FFFFFFFu) < 0x2000000u) return c->ram + (a & 0x0FFFFFFFu);\n"
    "    return ee_ptr_slow(c, a);\n"
)
# native.c (sceVu0MulMatrix 0x103BB8 above all: 8 loads and 4 stores per call, matrices in scratchpad, ~800 calls per
# frame) reached ee_ptr_slow for every scratchpad access: ~10,000 calls per frame, the top self cost of core 0 on the Mac.
# Its ee_ptr becomes the same inline mapping as at() above.
NATIVE_INCLUDE = '#include "native.h"\n'
NATIVE_PTR = NATIVE_INCLUDE + (
    "static inline __attribute__((always_inline)) u8 *alias_ptr(EE *restrict c, u32 a) {\n"
    "    if (__builtin_expect(a < 0x2000000u, 1)) return c->ram + a;\n"
    + AT_UNCACHED + "}\n#define ee_ptr(c, a) alias_ptr(c, a)\n"
)
NEAR = 0x40     # a constant this close above a mapped address is a field of the same global (0x50ADA8 = 0x50AD90 + 0x18)
NATIVE_FN = re.compile(r"^void native_([0-9a-f]{8})\(EE \*restrict c\) \{(?:\n.*?^\}| [^\n]*\})\n", re.M | re.S)


def native_maps(prof: dict):
    """Per PES6 native: (addresses incl. lui values, gp offsets, function addresses); plus text edits and the functions of all."""
    per, funcs, edits = {}, {}, []
    for pes5, pes6 in prof.get("natives", {}).items():
        if not pes5.startswith("_"):
            per[hex_int(pes6)] = ({}, {}, {})
            funcs[hex_int(pes6)] = hex_int(pes5)
    for pes6, m in prof.get("natives_ported", {}).items():
        if pes6.startswith("_"):
            continue
        calls = {hex_int(k): hex_int(v) for k, v in m["calls"].items()}
        absolute = {hex_int(k): hex_int(v) for d in (m["abs"], m.get("lui", {})) for k, v in d.items()}
        per[hex_int(pes6)] = (absolute, {int(k): int(v) for k, v in m["gp"].items()}, calls)
        funcs[hex_int(pes6)] = hex_int(m["pes5"])
        edits += m.get("text", [])
    for _, _, calls in per.values():
        for k, v in calls.items():
            if funcs.setdefault(k, v) != v:
                raise SystemExit(f"natives: function 0x{k:X} maps to 0x{funcs[k]:X} and 0x{v:X}")
    return per, funcs, edits


def remap_native(text: str, absolute: dict, gp: dict, funcs: dict, where: str) -> str:
    """Comments keep their PES6 addresses (they explain the PES6 code); only the code between them is rewritten."""
    parts = re.split(r"(/\*.*?\*/|//[^\n]*)", text, flags=re.S)
    return "".join(p if i % 2 else remap_code(p, absolute, gp, funcs, where) for i, p in enumerate(parts))


def remap_code(text: str, absolute: dict, gp: dict, funcs: dict, where: str) -> str:
    """Rewrite PES6 constants: function names and addresses, global addresses (and fields just above them), gp offsets.
    absolute maps an address to a set of PES5 addresses; more than one (helpers shared by natives) is an error if used."""
    text = re.sub(r"\bf_([0-9a-f]{8})\b", lambda m: f"f_{funcs[int(m[1], 16)]:08x}" if int(m[1], 16) in funcs else m[0], text)

    def one(v, targets):
        if len(targets) != 1:
            raise SystemExit(f"natives ({where}): PES6 constant 0x{v:X} maps to {sorted(map(hex, targets))}")
        return next(iter(targets))

    def address(m):
        v = int(m[1], 16)
        if not 0x100000 <= v < 0x2000000:
            return m[0]
        if v in funcs:
            return f"0x{funcs[v]:X}{m[2]}"
        if v in absolute:
            return f"0x{one(v, absolute[v]):X}{m[2]}"
        base = max((k for k in absolute if 0 < v - k <= NEAR), default=None)
        if base is None:
            raise SystemExit(f"natives ({where}): PES6 constant 0x{v:X} has no PES5 mapping")
        return f"0x{one(base, absolute[base]) + v - base:X}{m[2]}"

    text = re.sub(r"\b0x([0-9A-Fa-f]{5,8})(u?)\b", address, text)

    def offset(m):
        k = -int(m[3]) if m[2] == "-" else int(m[3])
        if k not in gp:
            raise SystemExit(f"natives ({where}): gp offset {k} has no PES5 mapping")
        v = one(k, gp[k])
        return f"{m[1]} {'-' if v < 0 else '+'} {abs(v)}u"

    return re.sub(r"\b(gp|R\(28\)) ([-+]) (\d+)u?\b", offset, text)     # native_logic.c writes R(28) - 23412 without u


# PES5's archives: pes6-vita disc.c only knows PES6's Spanish set (0_SOUND, S_SOUND, 0_TEXT, S_TEXT, OVER). PES5 in another
# language reads its own (E_TEXT.AFS in English: the 0x17FE30 trap at the players' walk-out); the first five stay required.
DISC_ARCHIVES = ["0_SOUND.AFS", "S_SOUND.AFS", "0_TEXT.AFS", "S_TEXT.AFS", "OVER.AFS",
                 "E_SOUND.AFS", "E_TEXT.AFS", "F_SOUND.AFS", "F_TEXT.AFS", "G_SOUND.AFS", "G_TEXT.AFS"]


def prepare_disc_c(patched: Path) -> Path:
    """pes6-vita/vita/live/disc.c with PES5's language archives (DISC_ARCHIVES)."""
    text = (PES6_ROOT / "vita/live/disc.c").read_text()
    n = len(DISC_ARCHIVES)
    for old, new in [
        ('#include "../resume_io.h"', '#include "resume_io.h"'),
        ("static u32 afs[5], lengths[5];", f"static u32 afs[{n}], lengths[{n}];"),
        ('static const char *names[] = {"0_SOUND.AFS", "S_SOUND.AFS", "0_TEXT.AFS", "S_TEXT.AFS", "OVER.AFS"};',
         "static const char *names[] = {" + ", ".join(f'"{a}"' for a in DISC_ARCHIVES) + "};"),
        ("for (int j = 0; j < 5; j++) if (!strcmp(name, names[j]))", f"for (int j = 0; j < {n}; j++) if (!strcmp(name, names[j]))"),
        ("while (file < 5 && strcmp(archive, names[file])) file++;", f"while (file < {n} && strcmp(archive, names[file])) file++;"),
        ("if (file >= 5 || !live_disc_read(", f"if (file >= {n} || !afs[file] || !live_disc_read("),
    ]:
        if text.count(old) != 1:
            raise SystemExit(f"unexpected pes6-vita/vita/live/disc.c: {old}")
        text = text.replace(old, new, 1)
    out = patched / "disc.c"
    if not out.exists() or out.read_text() != text:
        out.write_text(text)
    return out


def prepare_natives(prof: dict, patched: Path) -> list[Path]:
    """Copy pes6-vita/vita/live/native*.c keeping only the natives the profile maps (others call PES6-only functions),
    with their PES6 constants rewritten for this game (natives_ported, tools/native_map.py)."""
    per, funcs, edits = native_maps(prof)
    wanted = {f"{a:08x}" for a in per}
    shared_abs, shared_gp = {}, {}
    for absolute, gp, _ in per.values():
        for k, v in absolute.items():
            shared_abs.setdefault(k, set()).add(v)
        for k, v in gp.items():
            shared_gp.setdefault(k, set()).add(v)
    out, found, used = [], set(), set()
    for name in NATIVE_SOURCES:
        src = (PES6_ROOT / "vita/live" / name).read_text()
        text = NATIVE_FN.sub(lambda m: m[0] if m[1] in wanted else "", src)
        text = drop_unused_statics(text)      # the unused helpers still name PES6-only globals and functions
        if name in AT_UNCACHED_FILES and AT_UNCACHED not in text:     # pes6-vita has it since its EEPTR6
            if text.count(AT_SLOW) != 1:
                raise SystemExit(f"unexpected pes6-vita/vita/live/{name}: at() changed")
            text = text.replace(AT_SLOW, AT_UNCACHED, 1)
        if name == "native.c" and "#define ee_ptr(c, a) native_ptr(c, a)" not in text:   # pes6-vita's own since EEPTR6
            if text.count(NATIVE_INCLUDE) != 1:
                raise SystemExit("unexpected pes6-vita/vita/live/native.c: its include changed")
            text = text.replace(NATIVE_INCLUDE, NATIVE_PTR, 1)
        for old, new in edits:
            if old in text:
                text, used = text.replace(old, new), used | {old}
        # Each function gets the map of the natives that reach it; a key they do not have comes from the map of all.
        funcs_in = list(re.finditer(r"^(?:static [^\n;{]*?\b(\w+)|void native_([0-9a-f]{8}))\([^()\n]*\) \{(?:\n.*?^\}| [^\n]*\})\n",
                                    text, re.M | re.S))
        name_of = {m[1] or f"native_{m[2]}": m for m in funcs_in}
        owners = {n: set() for n in name_of}
        for n in name_of:
            if re.fullmatch(r"native_[0-9a-f]{8}", n):
                todo = [n]
                while todo:
                    cur = todo.pop()
                    if int(n[7:], 16) in owners[cur]:
                        continue
                    owners[cur].add(int(n[7:], 16))
                    todo += [o for o in name_of if o != cur and re.search(rf"\b{o}\(", name_of[cur][0])]
        pieces, at = [], 0
        for m in funcs_in:
            n = m[1] or f"native_{m[2]}"
            if m[2]:
                found.add(m[2])
            own_abs, own_gp = {}, {}
            for a in owners[n]:
                for k, v in per[a][0].items():
                    own_abs.setdefault(k, set()).add(v)
                for k, v in per[a][1].items():
                    own_gp.setdefault(k, set()).add(v)
            pieces.append(remap_native(text[at:m.start()], shared_abs, shared_gp, funcs, name))
            pieces.append(remap_native(m[0], {**shared_abs, **own_abs}, {**shared_gp, **own_gp}, funcs, n))
            at = m.end()
        pieces.append(remap_native(text[at:], shared_abs, shared_gp, funcs, name))
        text = "".join(pieces)
        path = patched / name
        if not path.exists() or path.read_text() != text:
            path.write_text(text)
        out.append(path)
    if found != wanted:
        raise SystemExit(f"natives not found in pes6-vita: {sorted(f'0x{int(x, 16):X}' for x in wanted - found)}")
    if used != {old for old, _ in edits}:
        raise SystemExit(f"natives: text edits not applied: {sorted({old for old, _ in edits} - used)}")
    return out


def drop_unused_statics(text: str) -> str:
    """Remove static functions (and repeat) that nothing else in the file names."""
    pattern = re.compile(r"^static [^\n;{]*?\b(\w+)\([^()\n]*\) \{(?:\n.*?^\}| [^\n]*\})\n|^#define (\w+) [^\n]*\n", re.M | re.S)
    while True:
        code = re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)     # names in comments do not keep a helper alive
        dead = [m for m in pattern.finditer(text) if len(re.findall(rf"\b{m[1] or m[2]}\b", code)) == 1]
        if not dead:
            return text
        for m in reversed(dead):
            text = text[:m.start()] + text[m.end():]


def function_starts(recomp, modules):
    """Discover indirect function entry points missed by code_pointers (same heuristic as pes6-vita/tools/live.py)."""
    code = recomp.Code(recomp.segments(modules))
    segs = [(va, [w for w, in struct.iter_unpack("<I", b[:len(b) & ~3])]) for va, b in code.segs]
    pointed, out = {w for _, words in segs for w in words}, []
    for _, words in segs:
        for i, w in enumerate(words):
            if w >> 26 == 15:
                pointed |= {
                    ((w & 0xFFFF) << 16) + recomp.simm(v)
                    for v in words[i + 1:i + 17]
                    if v >> 26 == 9 and (v >> 21 & 31) == (w >> 16 & 31)
                }
    for va, words in segs:
        for i in range(8, len(words)):
            a, w, k = va + 4 * i, words[i], i - 1
            if not (w >> 16 == 0x27BD and w & 0x8000 or w and a in pointed) or not code.executable(a):
                continue
            while k > i - 6 and not words[k]:
                k -= 1
            if 0x03E00008 in words[k - 1:min(k + 1, i - 1)]:
                out.append(a)
    return out


def translate_compact(recomp, prof: dict):
    """Translate PES5 match + pause overlays into build/live/parts/*.c with profile hooks."""
    parts = LIVE_DIR / "parts"
    parts.mkdir(parents=True, exist_ok=True)
    h = prof["boot_hooks"]
    ml = prof["matched_live"]
    g = prof["globals"]

    modules = [*recomp.MATCH, "select1", "formation", "result"]   # result: the half-time screen (0x26D500 loads it at 0x8B1000)
    steps = [
        hex_int(h["step0_frame"]),
        hex_int(h["step1_scene"]),
        hex_int(h["step2_draw"]),
        hex_int(h["step3_send"]),
        hex_int(h["step4_counters"]),
    ]
    entries = [
        *steps,
        hex_int(ml["vblank_handler"]),
        hex_int(ml["dma_handler"]),
        hex_int(ml["release_cb"]),
        hex_int(ml["dma_kick_next"]),
        hex_int(h["dma_release_buf"]),
        hex_int(ml["file_queue_set_state"]),
        hex_int(ml["file_queue_alloc"]),
    ]

    wide = {hex_int(addr): (v[0], hex_int(v[1])) for addr, v in prof["wide"].items() if not addr.startswith("_")}
    lod_pc = hex_int(ml["lod_table_pc"])
    crowd_draw = hex_int(ml["crowd_draw"])

    dma_wait_lo = hex_int(ml["dma_wait_spin"])
    dma_wait_hi = hex_int(ml["dma_wait_spin_end"])
    sig_sema = hex_int(ml["signal_sema"])
    alloc_wait = hex_int(ml["alloc_wait_spin"])
    alloc_wait_pc = hex_int(ml["alloc_wait_spin_pc"])
    dma_tick_pcs = (
        list(range(dma_wait_lo, dma_wait_hi, 4))
        + list(range(sig_sema, sig_sema + 0x30, 4))
        + [alloc_wait, alloc_wait_pc]
    )
    spins = [hex_int(a) for a in prof.get("boot_spin", {}).get("branches", {})]
    stale, frame_start = stale_pose_hooks(prof)
    keep_labels = tuple(dict.fromkeys([*wide.keys(), lod_pc, *dma_tick_pcs, *spins, *stale]))

    whole = LIVE_DIR / "game.c"
    recomp.main(whole, entries + function_starts(recomp, modules), indirect=True, modules=modules, keep_labels=keep_labels)
    source = whole.read_text()
    whole.unlink()

    # Replace PES6 hardcoded ee_dma_tick emissions with PES5 wait-spin PCs.
    source = re.sub(r"ee_dma_tick\(c, 0x[0-9a-f]{8}u\); ?", "", source)
    injected_ticks = 0
    for pc in dma_tick_pcs:
        label = f"L{pc:08x}: "
        if label in source:
            source = source.replace(label, f"{label}ee_dma_tick(c, 0x{pc:08x}u); ", 1)
            injected_ticks += 1
    if f"ee_dma_tick(c, 0x{alloc_wait_pc:08x}u);" not in source:
        raise SystemExit(f"missing alloc_wait_spin_pc 0x{alloc_wait_pc:x} in translated code")
    if f"ee_dma_tick(c, 0x{dma_wait_lo:08x}u);" not in source:
        raise SystemExit(f"missing dma_wait_spin 0x{dma_wait_lo:x} in translated code")
    print(f"live: injected {injected_ticks} ee_dma_tick points for PES5", flush=True)

    pad = {hex_int(h["pad_get_state"]): 0, hex_int(h["pad_read"]): 1}
    for address, read in pad.items():
        head = f"void f_{address:08x}(EE *restrict c) {{"
        if head not in source:
            raise SystemExit(f"missing pad function 0x{address:x} in translated code")
        source = source.replace(head, f"{head} if (live_pad(c, {read})) return;", 1)

    sif_bind = hex_int(h["sif_bind_rpc"])
    sif_call = hex_int(h["sif_call_rpc"])
    sif_stat = hex_int(h["sif_check_stat_rpc"])
    usb_kb = hex_int(g["usb_kb_client"])
    services = (
        hex_int(ml["file_service0"]),
        hex_int(ml["file_wait1"]),
        hex_int(ml["file_wait2"]),
        sif_bind,
        sif_call,
        sif_stat,
    )
    iop = {
        sif_bind: "{ u32 server = 1; memcpy(ee_ptr(c, (u32)R(4) + 36), &server, 4); ee_w32sx(c, 2, 0); return; }",
        sif_call: f"if ((u32)R(4) == 0x{usb_kb:x}u) {{ memset(ee_ptr(c, (u32)R(9)), 0, (u32)R(10)); ee_w32sx(c, 2, 0); return; }}",
    }
    for address in services:
        head = f"void f_{address:08x}(EE *restrict c) {{"
        if head not in source:
            raise SystemExit(f"missing service function 0x{address:x} in translated code")
        source = source.replace(
            head,
            f"{head} if (live_service(c, 0x{address:x})) return; {iop.get(address, '')}",
            1,
        )

    for address in wide:
        label = f"L{address:08x}: "
        if label not in source:
            raise SystemExit(f"missing wide label 0x{address:x} in translated code")
        source = source.replace(label, label + wide_hook(wide, address))

    lod_label = f"L{lod_pc:08x}: "
    if lod_label not in source:
        raise SystemExit(f"missing lod label 0x{lod_pc:x} in translated code")
    source = source.replace(lod_label, lod_label + "R(6) = (u32)(R(6) - live_lod_bias()); ")

    # Frame limiter busy-waits (profile boot_spin): in live the vblank only comes between frames, so outside the match (the menus,
    # which live does not run) they never end; live_spin turns that into a trap at matched_live.frame_limiter.
    for address in spins:
        label = f"L{address:08x}: "
        if source.count(label) != 1:
            raise SystemExit(f"missing frame limiter label {label.strip()} in translated code")
        source = source.replace(label, label + "live_spin(c); ", 1)

    # Pauses in long setups (transition.c, live_pause): loop heads of the 22-player, model and animation setups (PES6 PAUSES).
    for label in (f"L{hex_int(a):08x}: " for a in ml.get("pause_labels", [])):
        if source.count(label) != 1:
            raise SystemExit(f"missing pause label {label.strip()} in translated code")
        source = source.replace(label, label + "{ void live_pause(EE *); live_pause(c); } ", 1)

    # Transition batches (transition.c, live_transition): the step loop of the play-change transition, PES6 0xBEA590.
    # live_transition reads the steps done from R(17) as in PES6; PES5 keeps them in another register.
    for step in ml.get("transition_steps", []):
        label, reg = f"L{hex_int(step['label']):08x}: ", int(step["reg"])
        if source.count(label) != 1:
            raise SystemExit(f"missing transition label {label.strip()} in translated code")
        source = source.replace(label, label + f"{{ void live_transition(EE *); u32 s = R(17); R(17) = R({reg}); "
                                              f"live_transition(c); R(17) = s; }} ", 1)

    # split.c (draw preparation on two cores): loop, serial and temporary hooks (boot.split_hooks).
    source = split_hooks(source, prof)

    # Natives: PES5 functions byte-identical to a PES6 native (profile "natives") or equal but for their globals
    # (natives_ported, constants rewritten by prepare_natives); only active with EE_FAST_FPU.
    hooked = {k: v for k, v in prof.get("natives", {}).items() if not k.startswith("_")}
    hooked.update({m["pes5"]: k for k, m in prof.get("natives_ported", {}).items() if not k.startswith("_")})
    for pes5, pes6 in hooked.items():
        head = f"void f_{hex_int(pes5):08x}(EE *restrict c) {{"
        if head not in source:
            raise SystemExit(f"missing native target 0x{hex_int(pes5):x} in translated code")
        source = source.replace(head, f"{head} EE_NATIVE(native_{hex_int(pes6):08x});", 1)

    source = swap_hooks(native_step_hooks(source, prof), prof)

    # Stale poses (pes6-vita 3df0d5a): pose gates, posed label and the body/shadow draws after cull B (vita/live/live.c).
    for address, hook in stale.items():
        label = f"L{address:08x}: "
        if source.count(label) != 1:
            raise SystemExit(f"missing stale-pose label {label.strip()} in translated code")
        source = source.replace(label, label + hook, 1)
    head = f"void f_{frame_start:08x}(EE *restrict c) {{"
    if head not in source:
        raise SystemExit(f"missing frame_start 0x{frame_start:x} in translated code")
    source = source.replace(head, f"{head} live_pose_frame();", 1)

    crowd_head = f"void f_{crowd_draw:08x}(EE *restrict c) {{"
    if crowd_head not in source:
        raise SystemExit(f"missing crowd_draw 0x{crowd_draw:x} in translated code")
    source = source.replace(crowd_head, f"{crowd_head} if (live_crowd(c)) return;", 1)

    source = source.replace(
        '#include "ee.h"',
        '#include "ee.h"\n#include "native.h"\n#include "split.h"\n' + HOOKS_H,
        1,
    )
    source = re.sub(r"EE_STEP\(c, 0x[0-9a-f]{8}u\); ?", "", source)
    inline_c = inline_natives(dict(FUNC_BODY.findall(source)), prof, source, '#include "game.h"\n')
    source = inline_hooks(source, prof)

    funcs = list(re.finditer(r"^void f_(?:\d+_)?[0-9a-f]{8}\(EE \*(?:restrict )?c\) \{", source, re.M))
    end = source.index("/* EE_DISPATCH */")
    header = '#include "game.h"\n'
    units = {"game.h": source[:funcs[0].start()], "dispatch.c": header + source[end:], f"{INLINE_UNIT}.c": inline_c}
    for i in range(0, len(funcs), 128):
        stop = funcs[i + 128].start() if i + 128 < len(funcs) else end
        units[f"{i // 128}.c"] = header + source[funcs[i].start():stop]

    for path in parts.glob("*.c"):
        if path.name not in units:
            path.unlink()
    for name, text in units.items():
        path = parts / name
        if not path.exists() or path.read_text() != text:
            path.write_text(text)
    for path in parts.glob("*.h"):
        if path.name not in units:
            path.unlink()

    # Compilation plan, as pes6-vita live: -O2 for dispatch.c and the units with a hot match function (profile boot_hot, which
    # boot.configure_recomp makes recomp.HOT_RANK, so recomp.main writes those functions first), -Os for the rest (keeps the Vita
    # .text compact); the hot units are linked first (link.txt).
    order = []
    for path in sorted(parts.glob("*.c")):
        addresses = [int(a, 16) for a in re.findall(r"^void f_(?:\d+_)?([0-9a-f]{8})\(", path.read_text(), re.M)]
        rank = -1 if path.stem in ("dispatch", INLINE_UNIT) else min((recomp.HOT_RANK[a] for a in addresses if a in recomp.HOT_RANK), default=1 << 30)
        flag = "-O2\n" if rank < 1 << 30 else "-Os\n"
        opt = path.with_suffix(".opt")
        if not opt.exists() or opt.read_text() != flag:
            opt.write_text(flag)
        order.append((rank, path.stem))
    plan = "".join(f"{name}\n" for _, name in sorted(order))
    link_txt = parts / "link.txt"
    if not link_txt.exists() or link_txt.read_text() != plan:
        link_txt.write_text(plan)
    print(f"live: {len(funcs)} functions in {len(order)} units ({parts})", flush=True)


def build_mac(prof: dict):
    """Compile PES5 live-mac host executable."""
    parts = LIVE_DIR / "parts"
    patched = LIVE_DIR / "patched"
    objects = LIVE_DIR / "mac"
    out = LIVE_DIR / "live-mac"
    objects.mkdir(parents=True, exist_ok=True)

    headers = b"".join(p.read_bytes() for p in sorted(parts.glob("*.h")))
    ee_h_bytes = (patched / "ee.h").read_bytes()
    split_h_bytes = (PES6_ROOT / "vita/live/split.h").read_bytes()

    def compile_unit(path: Path):
        obj = objects / (path.stem + ".o")
        stamp = obj.with_suffix(".sha")
        sig = hashlib.sha256(
            path.read_bytes() + headers + ee_h_bytes + split_h_bytes + repr(FLAGS + PROFILE).encode()
        ).hexdigest()
        if not obj.exists() or not stamp.exists() or stamp.read_text() != sig:
            subprocess.run(
                [
                    "cc", *FLAGS, *PROFILE,
                    f"-I{patched}",
                    f"-I{PES6_ROOT / 'runtime'}",
                    f"-I{PES6_ROOT / 'vita/live'}",
                    "-c", str(path), "-o", str(obj),
                ],
                check=True,
            )
            stamp.write_text(sig)
        return str(obj)

    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
        objs = list(pool.map(compile_unit, sorted(parts.glob("*.c"))))

    c_sources = [
        ROOT / "vita/live/live.c",
        ROOT / "vita/live/mac.c",
        patched / "disc.c",
        PES6_ROOT / "vita/live/copies.c",
        PES6_ROOT / "vita/live/transition.c",
        patched / "split.c",
        PES6_ROOT / "vita/live/lhilos.c",
        PES6_ROOT / "vita/gfx/lists.c",
        PES6_ROOT / "vita/aspect.c",
        PES6_ROOT / "vita/audio/sfx.c",
        PES6_ROOT / "vita/audio/voz.c",
        *(patched / n for n in NATIVE_SOURCES),
        ROOT / "runtime/native_step.c",
        *([ROOT / "runtime/profile_mac.c"] if PROFILE else []),
    ]
    subprocess.run(
        [
            "cc", *FLAGS, *CHECKS, "-DGL_SILENCE_DEPRECATION",
            f"-I{patched}",
            f"-I{PES6_ROOT / 'runtime'}",
            f"-I{PES6_ROOT / 'vita/live'}",
            f"-I{PES6_ROOT / 'vita/gfx'}",
            f"-I{PES6_ROOT / 'vita/audio'}",
            f"-I{parts}",
            *map(str, c_sources),
            *objs,
            "-framework", "OpenGL", "-lm", "-o", str(out),
        ],
        check=True,
    )
    return out


def export_p2s(path: Path, prof: dict) -> Path:
    """Export eeMemory.bin, Scratchpad.bin, and GS.bin VRAM from a PCSX2 .p2s save state."""
    slot = re.search(r"\.(\d\d)\.p2s$", path.name)
    out = LIVE_DIR / (slot[1] if slot else path.stem)
    out.mkdir(parents=True, exist_ok=True)
    member = lambda name: subprocess.run(
        ["7zz", "e", "-so", str(path), name], capture_output=True, check=True
    ).stdout
    ram, spr, gs = member("eeMemory.bin"), member("Scratchpad.bin"), member("GS.bin")
    game_base = next(
        hex_int(reg["base"])
        for reg in prof["recomp"]["overlay_regions"]
        if "game" in reg["modules"]
    )
    magic, mod_id = struct.unpack_from("<4sI", ram, game_base)
    if len(ram) != 32 << 20 or len(spr) != 0x4000 or magic != b"MWo3" or mod_id not in prof["recomp"]["match_ids"]:
        raise SystemExit(
            f"{path}: not a {prof['game']} match save state "
            f"(at 0x{game_base:x}: magic={magic!r}, mod_id={mod_id})"
        )
    for name, data in (("live-ram.bin", ram), ("live-spr.bin", spr), ("live-vram.bin", gs[-84 - (4 << 20):-84])):
        (out / name).write_bytes(data)
    print(f"live: exported {path.name} (mod {mod_id} at 0x{game_base:x}) -> {out}", flush=True)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("save", nargs="?", help="PCSX2 .p2s save state or directory with live-{ram,spr,vram}.bin")
    parser.add_argument("frames", nargs="?", type=int, default=200)
    parser.add_argument("--profile", type=Path, default=DEFAULT_PROFILE)
    parser.add_argument("--iso", type=Path, default=DEFAULT_ISO if DEFAULT_ISO.is_file() else None)
    parser.add_argument("--images", default="1,50,150,200")
    parser.add_argument("--output", type=Path, help="Directory for rendered frame-N.bmp images")
    parser.add_argument("--wav", type=Path, help="Write match audio to WAV")
    parser.add_argument("--hz", type=int, choices=(50, 60), default=50)
    parser.add_argument("--press", action="append", default=[], help="FROM-TO:HEX buttons")
    parser.add_argument("--code-only", action="store_true", help="Translate and generate headers only (for vita/live/build.sh)")
    parser.add_argument("--build-only", action="store_true", help="Compile live-mac without running a save state")
    parser.add_argument("--reuse-code", action="store_true", help="Skip re-translating build/live/parts/")
    args = parser.parse_args()

    prof = load_profile(args.profile)
    patched = LIVE_DIR / "patched"
    write_profile_header(prof, patched / "game_profile.h")
    prepare_ee_h(prof, patched / "ee.h")
    prepare_natives(prof, patched)
    prepare_split(PES6_ROOT, prof, patched)
    prepare_disc_c(patched)

    if not args.reuse_code:
        if not args.iso or not args.iso.is_file():
            parser.error("need --iso PATH.iso to extract ELF and match overlays")
        extracted = LIVE_DIR / "extracted"
        iso_extract(args.iso, (prof["elf"], "OVER.AFS"), extracted)
        recomp = configure_recomp(prof, extracted)
        translate_compact(recomp, prof)

    if args.code_only:
        return 0

    exe = build_mac(prof)
    if args.build_only:
        print(f"live: compiled {exe}", flush=True)
        return 0

    if not args.save:
        parser.error("missing SAVE.p2s or STATE_DIR")
    save_path = Path(args.save).expanduser()
    if save_path.is_file():
        state_dir = export_p2s(save_path, prof)
        out_dir = args.output or state_dir
    else:
        state_dir = save_path
        out_dir = args.output or (LIVE_DIR / "images")
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = [str(exe), str(state_dir), str(args.frames), "--hz", str(args.hz)]
    if args.iso:
        cmd += ["--iso", str(args.iso)]
    if args.wav:
        args.wav.parent.mkdir(parents=True, exist_ok=True)
        cmd += ["--wav", str(args.wav)]
    for p in args.press:
        cmd += ["-p", p]
    if args.images:
        cmd += ["-o", str(out_dir / "frame-%d.bmp"), *args.images.split(",")]
    return subprocess.run(cmd).returncode


if __name__ == "__main__":
    sys.exit(main())
