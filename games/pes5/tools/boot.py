#!/usr/bin/env python3
"""Boot a profiled PES PS2 game translated to C on macOS from its ISO, reusing pes6-vita core tools/runtime.

Usage:
  python3 tools/boot.py --iso "path/to/PES5.iso" [--frames 1400]
                        [--images 450,900] [--output build/boot-images] [--press FROM-TO:HEX]
                        [--modules menu] [--profile profiles/pes5.json] [--reuse] [--runs 1]

Reuses the repository root's (PES6, the shared core) tools/recomp.py (imported directly), runtime/{ee.h,kernel.h,boot.h,
card.h,os.c,card.c} and vita/{boot/draw.c,boot/sound.c,gfx/*,audio/*,live/copies.c,live/transition.c} without modifying
them. All generated C, objects, extracted ELF/OVER.AFS, and rendered BMPs stay under build/ (gitignored).
"""
import argparse
import concurrent.futures
import hashlib
import importlib.util
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_CORE = Path(os.environ.get("PES6_VITA", ROOT.parents[1])).resolve()   # the repository root
DEFAULT_PROFILE = ROOT / "profiles/pes5.json"
OUT = ROOT / "build/boot"

LINE = re.compile(r"^  L([0-9a-f]{8}): (.*)$", re.M)
GOTO = re.compile(r"goto L([0-9a-f]{8})")


def hex_int(v):
    return int(v, 0) if isinstance(v, str) else int(v)


def load_profile(path: Path) -> dict:
    return json.loads(path.read_text())


def iso_extract(iso_path: Path, names: tuple[str, ...], dst_dir: Path) -> Path:
    """Extract required top-level ISO 9660 files (e.g. ELF and OVER.AFS) into dst_dir if missing."""
    dst_dir.mkdir(parents=True, exist_ok=True)
    needed = {n.upper(): dst_dir / n for n in names}
    if all(p.exists() and p.stat().st_size > 0 for p in needed.values()):
        return dst_dir
    with iso_path.open("rb") as f:
        f.seek(16 * 2048)
        pvd = f.read(2048)
        if pvd[1:6] != b"CD001":
            raise SystemExit(f"{iso_path}: not a valid ISO 9660 image")
        root_lsn, root_len = struct.unpack_from("<I", pvd, 158)[0], struct.unpack_from("<I", pvd, 166)[0]
        f.seek(root_lsn * 2048)
        dir_data = f.read(((root_len + 2047) // 2048) * 2048)
        found = {}
        for sec in range(0, len(dir_data), 2048):
            i = sec
            end = sec + 2048
            while i < end and dir_data[i]:
                rec_len = dir_data[i]
                if i + rec_len > end:
                    break
                name_len = dir_data[i + 32]
                raw_name = dir_data[i + 33:i + 33 + name_len].decode("latin1").split(";")[0].upper()
                if raw_name in needed:
                    lsn = struct.unpack_from("<I", dir_data, i + 2)[0]
                    size = struct.unpack_from("<I", dir_data, i + 10)[0]
                    found[raw_name] = (lsn, size)
                i += rec_len
        missing = [n for n in needed if n not in found]
        if missing:
            raise SystemExit(f"{iso_path}: missing required files: {missing}")
        for key, out_path in needed.items():
            if out_path.exists() and out_path.stat().st_size == found[key][1]:
                continue
            lsn, size = found[key]
            f.seek(lsn * 2048)
            out_path.write_bytes(f.read(size))
    return dst_dir


def generate_profile_header(profile: dict, out_path: Path) -> None:
    """Emit build/boot/game_profile.h from the JSON profile."""
    start = profile["start"]
    hooks = profile["boot_hooks"]
    entries = profile["boot_entries"]
    globs = profile["globals"]
    iop = profile["iop"]
    servers = iop["servers"]
    lines = [
        "/* Auto-generated from game profile JSON; do not edit manually. */",
        "#ifndef GAME_PROFILE_H",
        "#define GAME_PROFILE_H",
        "",
        f'#define PROF_GAME "{profile["game"]}"',
        f'#define PROF_ELF "{profile["elf"]}"',
        f'#define PROF_ENTRY 0x{hex_int(profile["entry"]):08x}u',
        "",
        "/* _start parameters */",
        f'#define PROF_START_GP 0x{hex_int(start["gp"]):08x}u',
        f'#define PROF_START_STACK 0x{hex_int(start["stack"]):08x}u',
        f'#define PROF_START_STACK_SIZE 0x{hex_int(start["stack_size"]):08x}u',
        f'#define PROF_START_ARGS 0x{hex_int(start["args"]):08x}u',
        f'#define PROF_START_ROOT_FUNC 0x{hex_int(start["root_func"]):08x}u',
        f'#define PROF_START_HEAP 0x{hex_int(start["heap"]):08x}u',
        f'#define PROF_START_HEAP_SIZE 0x{hex_int(start["heap_size"]):08x}u',
        f'#define PROF_START_CRT_INIT1 0x{hex_int(start["crt_init1"]):08x}u',
        f'#define PROF_START_CRT_INIT2 0x{hex_int(start["crt_init2"]):08x}u',
        f'#define PROF_START_MAIN 0x{hex_int(start["main"]):08x}u',
        "",
        "/* Kernel Sony alarm patch lookup address */",
        f'#define PROF_KERNEL_ALARM_PATCH_ADDR 0x{hex_int(profile["kernel"]["alarm_patch_addr"]):08x}u',
        "",
        "/* Boot hook addresses */",
    ]
    for k, v in hooks.items():
        lines.append(f"#define PROF_HOOK_{k.upper()} 0x{hex_int(v):08x}u")
    lines += ["", "/* Boot entry addresses */"]
    for k, v in entries.items():
        lines.append(f"#define PROF_ENTRY_{k.upper()} 0x{hex_int(v):08x}u")
    lines += [
        "",
        "/* Key EE RAM globals */",
        f'#define PROF_SCENE 0x{hex_int(globs["scene"]):08x}u',
        f'#define PROF_PAD_INIT_FLAG 0x{hex_int(globs["pad_init_flag"]):08x}u',
        f'#define PROF_ATTRACT 0x{hex_int(globs["attract"]):08x}u',
        f'#define PROF_PAD_READY 0x{hex_int(globs["pad_ready"]):08x}u',
        f'#define PROF_SIF_AUDIO_CLIENT 0x{hex_int(globs["sif_audio_client"]):08x}u',
        f'#define PROF_ADXT_TRACKS 0x{hex_int(globs["adxt_tracks"]):08x}u',
        f'#define PROF_DMA_ARENA 0x{hex_int(globs["dma_arena"]):08x}u',
        f'#define PROF_DMA_ARENA_LIST 0x{hex_int(globs["dma_arena_list"]):08x}u',
        f'#define PROF_ATTENDANCE 0x{hex_int(globs["attendance"]):08x}u',
        "",
        "/* Simulated IOP RPC servers */",
        f'#define PROF_IOP_FAKE_SERVER 0x{hex_int(iop["fake_server"]):08x}u',
    ]
    for k, v in servers.items():
        lines.append(f"#define PROF_IOP_{k.upper()} 0x{hex_int(v):08x}u")
    lines += ["", "#endif /* GAME_PROFILE_H */", ""]
    text = "\n".join(lines)
    if not out_path.exists() or out_path.read_text() != text:
        out_path.write_text(text)


def build_dispatch_ovl_c(profile: dict) -> str:
    """Generate ee_dispatch_ovl() and ee_dispatch() dynamically from profile overlay_regions."""
    rc = profile["recomp"]
    overlay_base = hex_int(rc["overlay_base"])
    regions = sorted(
        [(hex_int(r["base"]), hex_int(r["end"])) for r in rc["overlay_regions"]],
        key=lambda x: x[0],
        reverse=True,
    )
    checks = [
        f"    if (a >= 0x{base:08x}u && a < 0x{end:08x}u && (id = ee_mwo3_at(ram, 0x{base:08x}u, a))) goto hit;"
        for base, end in regions
    ]
    return (
        "void ee_dispatch_ovl(EE *restrict c, u32 a) {\n"
        "    const u8 *ram = c->ram;\n"
        "    u32 id = 0;\n"
        "    /* Highest base wins on overlapping regions (generated from profile overlay_regions). */\n"
        + "\n".join(checks) + "\n"
        "    ee_trap(c, a);\n"
        "hit:\n"
        "    ee_lookup(&ee_mods[id], c, a);\n"
        "}\n\n"
        "void ee_dispatch(EE *restrict c, u32 a) {\n"
        f"    if (__builtin_expect(a < 0x{overlay_base:08x}u, 1)) {{\n"
        "        ee_lookup(&ee_mods[0], c, a);\n"
        "        return;\n"
        "    }\n"
        "    ee_dispatch_ovl(c, a);\n"
        "}"
    )


def configure_recomp(core: Path, profile: dict, disc_dir: Path):
    """Import pes6-vita/tools/recomp.py and parameterize it for the target game profile."""
    tools_dir = str(core / "tools")
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    import recomp

    rc = profile["recomp"]
    elf_name = profile["elf"]
    recomp.DISC = disc_dir
    recomp.RESIDENT_LO = hex_int(rc["resident_lo"])
    recomp.RESIDENT_HI = hex_int(rc["resident_hi"])
    recomp.OVERLAY_BASE = hex_int(rc["overlay_base"])
    recomp.MATCH = set(rc["match_ids"])
    # Boot's hot set (profile boot_hot): grouped first in each module's units, EE_HOT, -O2 and linked first (compilation_plan)
    hot = [*profile.get("boot_hot", {}).get("functions", []), *profile.get("transition_hot", {}).get("functions", [])]
    recomp.HOT_RANK = {int(a, 16): i for i, a in enumerate(dict.fromkeys(" ".join(hot).split()))}

    # Filter executable PT_LOAD segments only (PES5 has an extra 12 KiB RW segment at 0x1D82000).
    def profile_resident_segments():
        elf = (recomp.DISC / elf_name).read_bytes()
        phoff, phnum = struct.unpack_from("<I", elf, 28)[0], struct.unpack_from("<H", elf, 44)[0]
        out = []
        for i in range(phnum):
            ptype, off, va, _, size, _, flags, _ = struct.unpack_from("<8I", elf, phoff + 32 * i)
            if ptype == 1 and size and (flags & 1):
                out.append((va, elf[off:off + size]))
        return out

    recomp.resident_segments = profile_resident_segments

    # Replace hardcoded PES6 DMA handler and PES6 overlay dispatcher in DISPATCH_BODY.
    dma_handler = hex_int(profile["matched_live"]["dma_handler"])
    body = recomp.DISPATCH_BODY.replace("0x145020u", f"0x{dma_handler:08x}u")
    idx = body.index("void ee_dispatch_ovl(")
    recomp.DISPATCH_BODY = body[:idx] + build_dispatch_ovl_c(profile)
    return recomp


def interrupt_switches(recomp, modules):
    """Map {pc: 'EE_EI(c);'|'EE_DI(c);'} for all ei/di instructions in resident + selected overlays."""
    out = {}
    for segs in [recomp.resident_segments()] + [[(m.va, m.data)] for m in recomp.resolve_modules(modules)]:
        code = recomp.Code(segs)
        for va, b in segs:
            for i, (w,) in enumerate(struct.iter_unpack("<I", b[:len(b) & ~3])):
                if w in (0x42000038, 0x42000039) and code.executable(va + 4 * i):
                    out[va + 4 * i] = "EE_EI(c);" if w == 0x42000038 else "EE_DI(c);"
    return out


ASPECT_BITS = (0x3F333333, 0x3F400000)      # pes6-vita vita/aspect.c aspect_cull in 16:9: camera cull A 0.7, model cull B 0.75


def wide_hook(wide: dict[int, tuple[int, int]], address: int) -> str:
    """pes6-vita f6257ab wide_hook: the cull factor comes from aspect_cull (16:9 or 4:3, vita/aspect.c); in 4:3 nothing is
    multiplied, so the EE input stays the original one. The profile's wide entries are cull A then cull B."""
    f, bits = wide[address]
    i = list(wide).index(address)
    if bits != ASPECT_BITS[i]:
        raise SystemExit(f"profile wide 0x{address:x}: 0x{bits:08X} is not aspect_cull[{i}] of pes6-vita vita/aspect.c")
    return f"{{ extern float aspect_cull[2]; if (aspect_cull[{i}] != 1.0f) c->f[{f}] = ee_mul(c->f[{f}], aspect_cull[{i}]); }} "


def patch_unit(text: str, switches: dict, hooks: list[int], wide: dict[int, tuple[int, int]], spin: dict | None = None) -> str:
    """Inject basic-block ee_clock/EE_TICK, ei/di, boot_hook intercepts, and widescreen hooks."""
    targets = {int(t, 16) for t in GOTO.findall(text)}
    out, lines = [], text.split("\n")
    i = 0
    while i < len(lines):
        if not LINE.match(lines[i]):
            out.append(lines[i])
            i += 1
            continue
        j = i
        while j < len(lines) and LINE.match(lines[j]):
            j += 1
        body = [LINE.match(l) for l in lines[i:j]]
        pcs = [int(m[1], 16) for m in body]
        heads = [
            k == 0 or pcs[k] in targets or "goto" in body[k - 1][2] or "return" in body[k - 1][2]
            for k in range(len(body))
        ]
        counts = [0] * len(body)
        for k in range(len(body)):
            if heads[k]:
                counts[k] = 1
                for e in range(k + 1, len(body)):
                    if heads[e]:
                        break
                    counts[k] += 1
        for k, m in enumerate(body):
            pc, code = pcs[k], m[2]
            back = any(int(t, 16) <= pc for t in GOTO.findall(code))
            if pc in switches and code.strip() == ";":
                code = switches[pc]
            if pc in wide:
                code = wide_hook(wide, pc) + code
            n = counts[k]
            tick = f"EE_TICK(c, {n}); " if back else f"ee_delta += {n}; " if n else ""
            branch = spin and spin["branches"].get(f"0x{pc:X}")
            if branch:   # frame limiter busy-wait (profile boot_spin): whole turns at once, as pes6-vita SPIN
                cond, turn = branch
                start = int(GOTO.findall(code)[0], 16)
                loop = [e for e in range(len(body)) if start <= pcs[e] <= pc]
                per_turn = sum(counts[e] for e in loop) + sum(body[e][2].count(f) * v for e in loop for f, v in spin["calls"].items())
                if not back or f"int t = {cond};" not in code or per_turn != turn or n:
                    raise SystemExit(f"boot_spin 0x{pc:x}: the translation changed ({per_turn} lines per turn)")
                tick = f"if ({cond}) EE_SPIN({turn}); {tick}"
            out.append(f"  L{m[1]}: {tick}{code}")
        i = j
    text = "\n".join(out)
    text = text.replace("if (__builtin_expect(k == a, 1))", "if (__builtin_expect(k && k == a, 1))")
    for a in hooks:
        text = text.replace(
            f"void f_{a:08x}(EE *restrict c) {{",
            f"void f_{a:08x}(EE *restrict c) {{ if (boot_hook(c, 0x{a:08x}u)) return;",
        )
    return text


def prepare_kernel_c(core: Path, out_path: Path) -> Path:
    """Reuse pes6-vita/runtime/kernel.c with three shared-core fixes:
    1. Parameterize the Sony alarm-patch address (0x10F540 -> PROF_KERNEL_ALARM_PATCH_ADDR).
    2. Report THS_SUSPEND (8) / THS_WAITSUSPEND (12) in ReferThreadStatus when t->suspended is set.
    3. Return -1 on syscalls referencing a freed/exited thread ID instead of panicking (ADXM_Shutdown
       calls WakeupThread/ReferThreadStatus after a CRI thread exits via ExitDeleteThread).
    """
    src = (core / "runtime/kernel.c").read_text()
    replacements = [
        (
            "case 0x83: v = d == 0x10F540 ?",
            "case 0x83: v = d == PROF_KERNEL_ALARM_PATCH_ADDR ?",
        ),
        (
            "if (id >= THREADS || !threads[id].state) kernel_stop(\"nonexistent thread\", id);",
            "if (id >= THREADS || !threads[id].state) return NULL;",
        ),
        (
            "    case 0x22:                                                         /* StartThread */\n"
            "        t = thread(a); v = a;\n"
            "        if (t->state != STOPPED) kernel_stop(\"thread already running\", a);",
            "    case 0x22:                                                         /* StartThread */\n"
            "        if (!(t = thread(a))) { v = ~0u; break; } v = a;\n"
            "        if (t->state != STOPPED) kernel_stop(\"thread already running\", a);",
        ),
        (
            "    case 0x21: thread(a)->state = FREE; v = a; break;                  /* DeleteThread */\n"
            "    case 0x25: thread(a)->state = STOPPED; v = a; break;               /* TerminateThread */",
            "    case 0x21: if ((t = thread(a))) t->state = FREE, v = a; else v = ~0u; break;\n"
            "    case 0x25: if ((t = thread(a))) t->state = STOPPED, v = a; else v = ~0u; break;",
        ),
        (
            "    case 0x29: case 0x2A:                                              /* ChangeThreadPriority */\n"
            "        t = thread(a); v = (u32)t->prio; t->prio = (int)b; resched = 1;",
            "    case 0x29: case 0x2A:                                              /* ChangeThreadPriority */\n"
            "        if (!(t = thread(a))) { v = ~0u; break; }\n"
            "        v = (u32)t->prio; t->prio = (int)b; resched = 1;",
        ),
        (
            "    case 0x30: case 0x31:                                              /* ReferThreadStatus */\n"
            "        t = thread(a);\n"
            "        v = t == cur ? 1 : t->state == STOPPED ? 0x10 : t->state == READY ? 2 : 4;",
            "    case 0x30: case 0x31:                                              /* ReferThreadStatus */\n"
            "        if (!(t = thread(a))) { v = ~0u; if (b) put(ee_ptr(c, b), 0); break; }\n"
            "        v = t == cur ? 1 : t->state == STOPPED ? 0x10 : t->suspended ? (t->state == READY ? 8 : 12) : t->state == READY ? 2 : 4;",
        ),
        (
            "    case 0x33: case 0x34:                                              /* WakeupThread */\n"
            "        t = thread(a); v = a;\n"
            "        if (t->state == SLEEP) wake(t); else t->wakeups++;\n"
            "        break;\n"
            "    case 0x35: case 0x36: t = thread(a); v = (u32)t->wakeups; t->wakeups = 0; break;\n"
            "    case 0x37: case 0x38: thread(a)->suspended = resched = 1; v = a; break;\n"
            "    case 0x39: case 0x3A: thread(a)->suspended = 0; resched = 1; v = a; break;",
            "    case 0x33: case 0x34:                                              /* WakeupThread */\n"
            "        if (!(t = thread(a))) { v = ~0u; break; } v = a;\n"
            "        if (t->state == SLEEP) wake(t); else t->wakeups++;\n"
            "        break;\n"
            "    case 0x35: case 0x36: if (!(t = thread(a))) { v = ~0u; break; } v = (u32)t->wakeups; t->wakeups = 0; break;\n"
            "    case 0x37: case 0x38: if (!(t = thread(a))) { v = ~0u; break; } t->suspended = resched = 1; v = a; break;\n"
            "    case 0x39: case 0x3A: if (!(t = thread(a))) { v = ~0u; break; } t->suspended = 0; resched = 1; v = a; break;",
        ),
    ]
    patched = '#include "game_profile.h"\n' + src
    for old, new in replacements:
        if old not in patched:
            raise SystemExit(f"unexpected pes6-vita/runtime/kernel.c: pattern not found:\n{old}")
        patched = patched.replace(old, new, 1)
    if not out_path.exists() or out_path.read_text() != patched:
        out_path.write_text(patched)
    return out_path


def prepare_adxt_c(core: Path, out_path: Path) -> Path:
    """Reuse pes6-vita/vita/audio/adxt.c with TRACKS parameterized from game_profile.h."""
    src = (core / "vita/audio/adxt.c").read_text()
    old = "#define TRACKS 0x583330u"
    if old not in src:
        raise SystemExit("unexpected pes6-vita/vita/audio/adxt.c: TRACKS macro not found")
    patched = '#include "game_profile.h"\n' + src.replace(old, "#define TRACKS PROF_ADXT_TRACKS", 1)
    if not out_path.exists() or out_path.read_text() != patched:
        out_path.write_text(patched)
    return out_path


# split_check by 4 KB blocks instead of a 32 MB copy (runtime/split_blocks.c), in both apps.
SPLIT_BLOCKS_EDITS = (
    ("void split_check_report(FILE *f) {\n", "@BLOCKS@\nvoid split_check_report(FILE *f) {\n"),
    ('    if (ck.no_memory) fputs("Split check: no memory for the 32 MB copy, not run\\n", f);\n',
     '    if (ck.no_memory) fputs("Split check: no memory for the 4 MB block copies, not run\\n", f);\n    blocks_report(f);\n'),
    ("    if (sample && !shadow && !(shadow = shadow_alloc())) sample = 0, ck.no_memory = 1;\n    EE pre;\n"
     "    if (sample) memcpy(shadow, c->ram, 32u << 20), memcpy(shadow_spr, c->spr, sizeof shadow_spr), pre = *c;\n",
     "    EE pre;\n    if (sample) sample = blocks_before(c, &pre);\n"),
    ("    if (sample) check(c, &pre, fn, loop);\n", "    if (sample) blocks_check(c, &pre, fn, loop);\n"),
    # split_check=1: a sample every 500 jobs (~10 s of match), not 50: each one stops core 0 for whole-RAM hash passes
    ("check_every = every == 1 ? 50 : every;", "check_every = every == 1 ? 500 : every;"),
)


def prepare_split(core: Path, prof: dict, patched: Path) -> Path:
    """patched/split.c: pes6-vita split.c with the PES5 addresses of profile split.edits (live and boot)."""
    text = (core / "vita/live/split.c").read_text()
    for old, new in prof["split"]["edits"]:
        if text.count(old) != 1:
            raise SystemExit(f"split.c changed: {old!r}")
        text = text.replace(old, new)
    for old, new in SPLIT_BLOCKS_EDITS:
        if text.count(old) != 1:
            raise SystemExit(f"split.c changed: {old!r}")
        text = text.replace(old, new.replace("@BLOCKS@", (ROOT / "runtime/split_blocks.c").read_text()))
    path = patched / "split.c"
    if not path.exists() or path.read_text() != text:
        path.write_text(text)
    return path


def split_hooks(source: str, prof: dict, partial=False, boot=False) -> str:
    """split.c hooks as PES6 split_hooks: loop heads and iteration labels (profile split.loops), the serial function and the
    temporary the iterations share, which the worker moves to its private page. partial: a unit may hold only some of them.
    boot: through boot_split (vita/boot/boot_split.c), which counts the worker's iterations from SPLIT_BODY to SPLIT_TAIL."""
    sp = prof.get("split")
    if not sp:
        return source
    for address, (loop, begin, end) in sp["loops"].items():
        head, b, e = f"void f_{hex_int(address):08x}(EE *restrict c) {{", f"L{hex_int(begin):08x}: ", f"L{hex_int(end):08x}: "
        if head not in source and partial:
            continue
        if source.count(head) != 1 or source.count(b) != 1 or source.count(e) != 1:
            raise SystemExit(f"missing split loop 0x{hex_int(address):x} in translated code")
        run = f"if (boot_split(c, {loop})) return;" if boot else f"SPLIT_RUN(c, f_{hex_int(address):08x}, {loop});"
        source = source.replace(head, f"{head} {run}", 1)
        source = source.replace(b, f"{b}if (split_skip(c)) goto L{hex_int(end):08x}; " + ("SPLIT_BODY(c); " if boot else ""), 1)
        if boot:
            source = source.replace(f"  {e}", f"  {e}SPLIT_TAIL(c); ", 1)
    for address in sp["serial"]:
        head = f"void f_{hex_int(address):08x}(EE *restrict c) {{"
        if head not in source and partial:
            continue
        if head not in source:
            raise SystemExit(f"missing split serial 0x{hex_int(address):x} in translated code")
        source = source.replace(head, f"{head} split_serial(c);", 1)
    t = sp["temp"]

    def bias(m):
        k = m[2]
        if not source.startswith(f"R({k}) = (u32)({t['base']}u);", source.rfind(f"R({k}) = ", 0, source.rfind("\n", 0, m.start()))):
            raise SystemExit("split temporary with another base: check the split profile")
        return f"{m[0]} + SPLIT_BIAS(c, 0, {t['page']}u)"
    offsets = "|".join(str(-o) for o in t["offsets"])
    source, n = re.subn(rf"(LD\(s32, |ST\(u32, )R\((\d+)\) \+ -(?:{offsets})\b", bias, source)
    if not n and not partial:
        raise SystemExit("missing the accesses to the split temporary")
    return source


def native_step_hooks(source: str, prof: dict, partial: bool = False) -> str:
    """runtime/native_step.c (profile natives_step): only with EE_FAST_FPU; native_step_translated runs the translated body (the check)."""
    for pes5 in (k for k in prof.get("natives_step", {}) if not k.startswith("_")):
        head, name = f"void f_{hex_int(pes5):08x}(EE *restrict c) {{", f"native_{hex_int(pes5):08x}"
        if head not in source:
            if partial:
                continue
            raise SystemExit(f"missing native target 0x{hex_int(pes5):x} in translated code")
        source = source.replace(head, f"{head}\n#if defined(EE_FAST_FPU) && !defined(EE_NO_NATIVE)\n  {{ extern int native_step_translated; "
                                      f"void {name}(EE *restrict); if (!native_step_translated) {{ {name}(c); return; }} }}\n#endif", 1)
    return source


FUNC_BODY = re.compile(r"^void (f_(?:\d+_)?[0-9a-f]{8})\(EE \*restrict c\) \{\n(.*?)^\}\n", re.M | re.S)
INLINE_UNIT = "native_inline"   # build/live/parts/native_inline.c, build/boot/src/native_inline.c: -O2, linked with the hot units


CALLS = re.compile(r"\b(f_(?:\d+_)?[0-9a-f]{8})\(c\)")


def inline_specs(prof: dict, bodies: dict | None = None) -> dict:
    """Profile natives_inline: root function -> the translated functions inlined into it (root first). "inline": "closure" takes
    every translated function the root reaches by direct calls."""
    specs = {f"f_{hex_int(k):08x}": v["inline"] for k, v in prof.get("natives_inline", {}).items() if not k.startswith("_")}
    out = {}
    for root, inline in specs.items():
        if inline != "closure":
            out[root] = [root] + [f"f_{hex_int(a):08x}" for a in inline]
            continue
        members, todo = [root], [root]
        while bodies is not None and todo:
            for callee in sorted(set(CALLS.findall(bodies.get(todo.pop(), "")))):
                if callee in bodies and callee not in members:
                    members.append(callee), todo.append(callee)
        out[root] = members
    return out


def inline_natives(bodies: dict, prof: dict, helpers_source: str, includes: str) -> str:
    """native_inline.c (profile natives_inline): each root runs as one function, its translated body with the listed translated
    callees (and the out-of-line ee_qmtc2/ee_qmfc2) inlined into it. It is the same C, so the same result with either FPU and the
    same instruction count in pes5boot; what goes is the calls, which on the Vita store and reload the EE registers each time.
    bodies: function name -> body text of the final (hooked) translation, taken before inline_hooks adds the roots' hooks."""
    specs = inline_specs(prof, bodies)
    names = sorted({n for members in specs.values() for n in members})
    missing = [n for n in names if n not in bodies]
    if missing:
        raise SystemExit(f"natives_inline: {missing} not in the translated code")
    helpers = []
    for name in ("ee_qmfc2", "ee_qmtc2"):
        m = re.search(rf"^void {name}\((.*?)\) \{{\n(.*?)^\}}\n", helpers_source, re.M | re.S)
        if not m:
            continue    # pes6-vita 0107a04 and later: already static inline in ee.h
        helpers.append(f"static inline __attribute__((always_inline)) void i_{name}({m[1]}) {{\n{m[2]}}}\n#define {name} i_{name}\n")
    out = [includes, "int native_inline_check(EE *c, u32 address, void (*fast)(EE *restrict), void (*slow)(EE *restrict));\n", *helpers]
    out += [f"static inline __attribute__((always_inline)) void i_{n}(EE *restrict c);\n" for n in names]
    for n in names:
        body = bodies[n]
        for callee in set(CALLS.findall(body)) & set(names):
            body = re.sub(rf"\b{callee}\(c\)", f"i_{callee}(c)", body)
        out.append(f"static inline __attribute__((always_inline)) void i_{n}(EE *restrict c) {{\n{body}}}\n")
    for root, members in specs.items():
        calls = {m: set(CALLS.findall(bodies[m])) for m in members}
        reach, todo = {root}, [root]
        while todo:
            for callee in calls[todo.pop()] & set(members) - reach:
                reach.add(callee), todo.append(callee)
        if reach != set(members):
            raise SystemExit(f"natives_inline {root}: {sorted(set(members) - reach)} not called (the translation changed)")
        a = root[-8:]
        out.append(f"static __attribute__((noinline)) void run_{a}(EE *restrict c) {{ i_{root}(c); }}\n"
                   f"void native_inline_{a}(EE *restrict c) {{\n#ifndef __vita__\n"
                   f"    if (native_inline_check(c, 0x{a}u, run_{a}, {root})) return;\n#endif\n    i_{root}(c);\n}}\n")
    return "".join(out)


def inline_hooks(source: str, prof: dict, partial: bool = False) -> str:
    """The roots of natives_inline call native_inline_X unless native_inline_translated (the check) is set; EE_NO_NATIVE drops it."""
    for root in inline_specs(prof):
        head, a = f"void {root}(EE *restrict c) {{\n", root[-8:]
        if head not in source:
            if partial:
                continue
            raise SystemExit(f"missing natives_inline root {root} in translated code")
        source = source.replace(head, f"{head}#ifndef EE_NO_NATIVE\n  {{ extern int native_inline_translated; void native_inline_{a}(EE *restrict); "
                                      f"if (!native_inline_translated) {{ native_inline_{a}(c); return; }} }}\n#endif\n", 1)
    return source


# A byte-swap loop of qsort: s8 load from A, 64-bit count N decremented, u8 load from B, stores crossed (runtime/native_step.c).
_STEP = r"(?:EE_STEP\(c, 0x[0-9a-f]{8}u\); ?)?"     # live.py drops these after the hooks
_LABEL = r"(?:L[0-9a-f]{8}: +)?"                     # boot labels every instruction
SWAP_LOOP = re.compile(rf"^  (L[0-9a-f]{{8}}): +{_STEP}R\(3\) = \(u32\)\(\(u32\)\(s32\)LD\(s8, R\((\d+)\)\)\);\n"
                       rf"  {_LABEL}{_STEP}ee_w64\(c, (\d+), ee_r64\(c, \3\) \+ \(u64\)\(s64\)-1\);\n"
                       rf"  {_LABEL}{_STEP}R\(2\) = \(u32\)\(LD\(u8, R\((\d+)\)\)\);\n", re.M)


def swap_hooks(source: str, prof: dict, partial: bool = False) -> str:
    """Profile swap_loops (pes5live only: pes5boot counts every instruction, ee_delta/EE_TICK, to time its interrupts): before each
    byte-swap loop of these functions, native_swap_head swaps all but the last byte at once."""
    for pes5, spec in ((k, v) for k, v in prof.get("swap_loops", {}).items() if not k.startswith("_")):
        head = f"void f_{hex_int(pes5):08x}(EE *restrict c) {{"
        start = source.find(head)
        if start < 0:
            if partial:
                continue
            raise SystemExit(f"missing swap_loops target 0x{hex_int(pes5):x} in translated code")
        end = source.index("\n}\n", start)
        body, n = SWAP_LOOP.subn(lambda m: "#ifndef EE_NO_NATIVE\n  { int native_swap_head(EE *restrict, int, int, int); "
                                 f"native_swap_head(c, {m[2]}, {m[4]}, {m[3]}); }}\n#endif\n{m[0]}", source[start:end])
        if n != spec["loops"]:
            raise SystemExit(f"swap_loops 0x{hex_int(pes5):x}: {n} byte-swap loops, expected {spec['loops']}")
        source = source[:start] + body + source[end:]
    return source


STALE_DECL = "void live_pose(u32, u32, u32); int live_stale(EE *, u32);"


def stale_pose_hooks(prof: dict) -> tuple[dict[int, str], int]:
    """Stale poses (pes6-vita 3df0d5a STALE_DRAW and FRAME_START; live_pose/live_stale/live_pose_frame in its vita/live/detail.c,
    and in vita/live/live.c for pes5live): label -> code, and the first main loop step, which forgets the record."""
    sp = prof["stale_pose"]
    labels = {hex_int(a): "if (R(4) == R(3)) live_pose(R(20), R(16), 0); " for a in sp["gates"]}
    labels[hex_int(sp["posed"])] = "live_pose(R(20), R(16), 1); "
    labels.update({hex_int(a): "R(2) |= (u32)live_stale(c, R(19)); " for a in sp["draws"]})
    return labels, hex_int(sp["frame_start"])


def live_hooks(source: str, prof: dict) -> str:
    """The pes5live optimisations in boot, as pes6-vita boot shares live's: natives (profile natives / natives_ported, active with
    EE_FAST_FPU), transition batches at matched_live.transition_steps and pauses at matched_live.pause_labels. Labels are only
    hooked inside resident or game.ovl functions: other overlays loaded at the same address have the same labels."""
    natives = {k: v for k, v in prof.get("natives", {}).items() if not k.startswith("_")}
    natives.update({m["pes5"]: k for k, m in prof.get("natives_ported", {}).items() if not k.startswith("_")})
    for pes5, pes6 in natives.items():
        head = f"void f_{hex_int(pes5):08x}(EE *restrict c) {{"
        source = source.replace(head, f"{head} EE_NATIVE(native_{hex_int(pes6):08x});", 1)
    for pes5 in (k for k in prof.get("natives_pes5", {}) if not k.startswith("_")):     # runtime/native_pes5.c
        head = f"void f_{hex_int(pes5):08x}(EE *restrict c) {{"
        source = source.replace(head, f"{head} {{ void native_{hex_int(pes5):08x}(EE *restrict); EE_NATIVE(native_{hex_int(pes5):08x}); }}", 1)
    for pes5 in (k for k in prof.get("natives_pes5_int", {}) if not k.startswith("_")):  # integer: also with the exact FPU
        head, name = f"void f_{hex_int(pes5):08x}(EE *restrict c) {{", f"native_{hex_int(pes5):08x}"
        source = source.replace(head, f"{head}\n#ifndef EE_NO_NATIVE\n  {{ extern int native_pes5_translated; void {name}(EE *restrict); "
                                      f"if (!native_pes5_translated) {{ {name}(c); return; }} }}\n#endif", 1)
    source = native_step_hooks(source, prof, partial=True)
    for site in (k for k in prof.get("card_meters", {}) if not k.startswith("_")):  # memorycard's usage meters (pes6-vita 34e117b)
        label = f"L{hex_int(site):08x}:  R(2) = (u32)(1174405120u);"            # 8192.0f, the 8 MB card in KB
        source = source.replace(label, f"L{hex_int(site):08x}:  {{ unsigned card_capacity_kb(void); R(2) = ee_bits((float)card_capacity_kb()); }}")
    ml = prof["matched_live"]
    # publico=0 and lod= of debug.txt (pes6-vita vita/live/detail.c, already linked): the crowd's draw and the model LOD table,
    # both resident, hooked as pes5live does (tools/live.py)
    head = f"void f_{hex_int(ml['crowd_draw']):08x}(EE *restrict c) {{"
    source = source.replace(head, f"{head} {{ int live_crowd(EE *); if (live_crowd(c)) return; }}", 1)
    labels = [(hex_int(ml["lod_table_pc"]), "{ u32 live_lod_bias(void); R(6) = (u32)(R(6) - live_lod_bias()); } ")]
    labels += [(hex_int(s["label"]), f"{{ void live_transition(EE *); u32 s = R(17); R(17) = R({int(s['reg'])}); live_transition(c); R(17) = s; }} ")
              for s in ml.get("transition_steps", [])]
    labels += [(hex_int(a), "{ void live_pause(EE *); live_pause(c); } ") for a in ml.get("pause_labels", [])]
    stale, frame_start = stale_pose_hooks(prof)
    labels += [(a, f"{{ {STALE_DECL} {code}}} ") for a, code in stale.items()]
    head = f"void f_{frame_start:08x}(EE *restrict c) {{"
    source = source.replace(head, f"{head} {{ void live_pose_frame(void); live_pose_frame(); }}", 1)
    for address, call in labels:
        label = f"  L{address:08x}: "
        at = source.find(label)
        while at >= 0:
            owner = source[source.rfind("\nvoid f_", 0, at) + 6:][:12]
            if owner.startswith("f_00") if address < 0x800000 else owner.startswith("f_18_"):
                source = source[:at] + label + call + source[at + len(label):]
                break
            at = source.find(label, at + 1)
    return source


def prepare_boot_split(core: Path, prof: dict, patched_dir: Path) -> Path:
    """patched/boot_split.c: pes6-vita vita/boot/boot_split.c calling the PES5 split loops."""
    text = (core / "vita/boot/boot_split.c").read_text()
    loops = sorted(prof["split"]["loops"].items(), key=lambda kv: kv[1][0])
    names = [f"f_{hex_int(a):08x}" for a, _ in loops]
    for old, new in [("void f_0027ab50(EE *restrict c);\nvoid f_0017c0f0(EE *restrict c);",
                      "".join(f"void {n}(EE *restrict c);\n" for n in names).rstrip("\n")),
                     ("{f_0027ab50, f_0017c0f0}", "{" + ", ".join(names) + "}")]:
        if text.count(old) != 1:
            raise SystemExit(f"boot_split.c changed: {old!r}")
        text = text.replace(old, new)
    path = patched_dir / "boot_split.c"
    if not path.exists() or path.read_text() != text:
        path.write_text(text)
    return path


def prepare_boot_patched(core: Path, patched_dir: Path) -> dict[str, Path]:
    """Patch pes6-vita/vita/{live/copies.{h,c},live/detail.c,boot/draw.c} for profile-driven arena/attendance."""
    def write_if_changed(path: Path, content: str) -> Path:
        if not path.exists() or path.read_text() != content:
            path.write_text(content)
        return path

    copies_h = (core / "vita/live/copies.h").read_text()
    old_arena = "#define COPIES_ARENA 0x3FC880u"
    if old_arena not in copies_h:
        raise SystemExit("unexpected pes6-vita/vita/live/copies.h: COPIES_ARENA not found")
    copies_h = '#include "game_profile.h"\n' + copies_h.replace(old_arena, "#define COPIES_ARENA PROF_DMA_ARENA", 1)

    copies_c = (core / "vita/live/copies.c").read_text()
    for old, new in [
        ("memcpy(&node, ram + 0x3FC850, 4);", "memcpy(&node, ram + PROF_DMA_ARENA_LIST, 4);"),
        ("node - 0x3FC000u < 0x850u", "node - (PROF_DMA_ARENA_LIST & ~0xFFFu) < (PROF_DMA_ARENA_LIST & 0xFFFu)"),
    ]:
        if old not in copies_c:
            raise SystemExit(f"unexpected pes6-vita/vita/live/copies.c: pattern not found: {old}")
        copies_c = copies_c.replace(old, new, 1)

    detail_c = (core / "vita/live/detail.c").read_text()
    for old, new in [
        ("#define ATTENDANCE 0x591BC4u", '#include "game_profile.h"\n#define ATTENDANCE PROF_ATTENDANCE'),
        (
            "ram[ATTENDANCE] = ram[ATTENDANCE + 1] = ram[STADIUM_ATTENDANCE] = ram[STADIUM_ATTENDANCE + 1] = (u8)publico;",
            "ram[ATTENDANCE] = ram[ATTENDANCE + 1] = (u8)publico;",
        ),
    ]:
        if old not in detail_c:
            raise SystemExit(f"unexpected pes6-vita/vita/live/detail.c: pattern not found: {old}")
        detail_c = detail_c.replace(old, new, 1)

    draw_c = (core / "vita/boot/draw.c").read_text()
    for old, new in [
        ('#include "../../runtime/kernel.h"', '#include "kernel.h"'),
        ('#include "../gfx/scene.h"', '#include "scene.h"'),
        ('#include "../live/copies.h"', '#include "copies.h"'),
        ('#include "../audio/voz.h"', '#include "voz.h"'),
        ("memcpy(&step, ram + 0x591DC4, 4);", "memcpy(&step, ram + 0x55D00Cu, 4);"),   # BOOT_TANDAS on the Mac: PES5 step counter
        # hz=60 (pes6-vita e73f087): PES5's frames-per-second table and 50/60 Hz setting (the non-sleeping hold is upstream now).
        ("#define FPS_TABLE 0x3C54C0u\n#define VIDEO_MODE 0x529AA8u\n", "#define FPS_TABLE 0x38F308u\n#define VIDEO_MODE 0x4EAA60u\n"),
        # PES5 draws the walk-out (scene 9) at 30 fps: every other frame sends no draws and the PS2 keeps showing the last
        # image; drawing that empty scene alternated the walk-out with black frames (docs/CORE_CHANGES.md).
        ("        scene_load(s);\n        scene_draw();\n",
         "        int keep = !s->draws && (b->scene == MATCH_SCENE || b->scene == ENTRY_SCENE);\n"
         "        if (!keep) scene_load(s), scene_draw();\n"),
        ("        vglSwapBuffers(GL_FALSE);\n", "        if (!keep) vglSwapBuffers(GL_FALSE);\n"),
        ("    scene_load(s);\n    note_frame(",
         "    if (s->draws || (scene != MATCH_SCENE && scene != ENTRY_SCENE)) scene_load(s);\n    note_frame("),
        # copiamin= (the small-copy threshold and its boot.txt line) is the core's own since 852ce18: nothing to patch.
        # log=0 in debug.txt (runtime/boot.c boot_log): no periodic timing lines from core 1 either
        ("        fputs(draw_log, stdout);", "        if (boot_log) fputs(draw_log, stdout);"),
        ("static char draw_log[2048];\n", "static char draw_log[2048];\nextern int boot_log;\n"),
    ]:
        if old not in draw_c:
            raise SystemExit(f"unexpected pes6-vita/vita/boot/draw.c: include not found: {old}")
        draw_c = draw_c.replace(old, new, 1)

    return {
        "copies_h": write_if_changed(patched_dir / "copies.h", copies_h),
        "copies_c": write_if_changed(patched_dir / "copies.c", copies_c),
        "detail_c": write_if_changed(patched_dir / "detail.c", detail_c),
        "draw_c": write_if_changed(patched_dir / "draw.c", draw_c),
    }


WIDEN_OLD = "        if (aspect_wide && (focus || fade)) wide = 1.5f;\n"
# PES5's walk-out (scene 9) lays an untextured gradient haze over the whole 512-point width; lists.c only widens solid
# colours to 16:9, so the haze stopped at the 4:3 edges. Gouraud full-width triangles widen too (docs/CORE_CHANGES.md).
WIDEN_NEW = "        if (aspect_wide && (focus || fade || (left && right && !(p & 0x10)))) wide = 1.5f;\n"


def boot_lists_text(core: Path) -> str:
    """pes6-vita/vita/gfx/lists.c with untextured full-width gradients widened to 16:9 (Vita and macOS boot)."""
    text = (core / "vita/gfx/lists.c").read_text()
    if text.count(WIDEN_OLD) != 1:
        raise SystemExit("unexpected pes6-vita/vita/gfx/lists.c: 16:9 widening not found")
    if text.count('#include "../aspect.h"') != 1:     # pes6-vita f6257ab: the 4:3 option (vita/aspect.c, linked by both builds)
        raise SystemExit("unexpected pes6-vita/vita/gfx/lists.c: aspect.h not found")
    return text.replace(WIDEN_OLD, WIDEN_NEW, 1).replace('#include "../aspect.h"', '#include "aspect.h"', 1)


def boot_lists_c(core: Path, patched_dir: Path) -> Path:
    """build/boot/patched/lists.c for the Vita build (vita/boot/build.sh)."""
    out = patched_dir / "lists.c"
    text = boot_lists_text(core)
    if not out.exists() or out.read_text() != text:
        out.write_text(text)
    return out


def mac_lists_c(core: Path, patched_dir: Path) -> Path:
    """boot_lists_text for the macOS boot with the GS memory visible as lists_vram (runtime/boot.c BOOT_STATE)."""
    text = boot_lists_text(core)
    old = "static u8 vram[4 << 20] __attribute__((aligned(16)));"
    if text.count(old) != 1:
        raise SystemExit("unexpected pes6-vita/vita/gfx/lists.c: vram not found")
    text = text.replace(old, "u8 lists_vram[4 << 20] __attribute__((aligned(16)));\n#define vram lists_vram", 1)
    text = text.replace('#include "lists.h"', f'#include "{core / "vita/gfx/lists.h"}"', 1)
    out = patched_dir / "lists_mac.c"
    if not out.exists() or out.read_text() != text:
        out.write_text(text)
    return out


def compilation_plan(recomp, src: Path, units: list[Path], match_ids) -> None:
    """Per-unit .opt flags for the Vita build: -O2 for dispatch and the units with hot match functions (recomp.HOT_RANK, resident or
    match modules), -Os for the rest (all -O2 would not fit, as in pes6-vita). And link.txt: the hot units first, by their hottest
    function, so the hot code stays together (pes6-vita tools/boot.py compilation_plan)."""
    modules = {""} | {str(m) for m in match_ids}
    order = []
    for path in units:
        ranks = [recomp.HOT_RANK[int(a, 16)] for m, a in re.findall(r"^void f_(?:(\d+)_)?([0-9a-f]{8})\(", path.read_text(), re.M)
                 if (m or "").lstrip("0") in modules and int(a, 16) in recomp.HOT_RANK]
        rank = -1 if path.stem in ("dispatch", INLINE_UNIT) else min(ranks, default=1 << 30)
        flag = "-O2" if rank < 1 << 30 else "-Os"
        opt = path.with_suffix(".opt")
        if not opt.exists() or opt.read_text() != flag:
            opt.write_text(flag)
        order.append((rank, path.stem))
    plan = "".join(f"{name}\n" for _, name in sorted(order))
    link = src / "link.txt"
    if not link.exists() or link.read_text() != plan:
        link.write_text(plan)


def build(core: Path, profile: dict, disc_dir: Path, graphics=False, reuse=False, modules=None, code_only=False):
    recomp = configure_recomp(core, profile, disc_dir)
    if modules is None:
        modules = profile["recomp"]["default_boot_modules"]

    hooks = [hex_int(v) for v in profile["boot_hooks"].values()]
    entries = [hex_int(v) for v in profile["boot_entries"].values()]
    wide = {hex_int(a): (v[0], hex_int(v[1])) for a, v in profile.get("wide", {}).items() if not a.startswith("_")}

    gen, src, patched_dir, obj = OUT / "gen", OUT / "src", OUT / "patched", OUT / "obj"
    for d in (gen, src, patched_dir, obj):
        d.mkdir(parents=True, exist_ok=True)
    profile_h = OUT / "game_profile.h"
    generate_profile_header(profile, profile_h)

    # The overlay set build/boot/gen/ was translated with: --reuse with another set would silently drop modules.
    gen_modules = OUT / "gen-modules.txt"
    if not reuse:
        gen_modules.unlink(missing_ok=True)
        stats = recomp.translate_modules(gen, modules, trace=False, extra_entries=hooks + entries, keep_labels=True)
        total_fn = sum(s[2] for s in stats)
        total_un = sum(s[3] for s in stats)
        print(f"translated {len(stats)} modules ({total_fn} functions, {total_un} unsupported instructions)")
        gen_modules.write_text(modules + "\n")
    elif not (gen / "dispatch.c").exists():
        raise SystemExit("--reuse: missing previous translation in build/boot/gen/")
    elif not gen_modules.exists() or gen_modules.read_text().strip() != modules:
        raise SystemExit(f"--reuse: build/boot/gen/ was not translated with --modules {modules}; build without --reuse")

    switches = interrupt_switches(recomp, modules)
    units = []
    names = {p.name for p in gen.iterdir()}
    names.add(f"{INLINE_UNIT}.c")
    for p in src.iterdir():
        if p.name not in names and not (p.suffix == ".opt" and p.with_suffix(".c").name in names):
            p.unlink()
    texts = {}
    for p in sorted(gen.iterdir()):
        text = p.read_text()
        if p.suffix == ".c":
            text = patch_unit(text, switches, hooks, wide, profile.get("boot_spin"))
            text = live_hooks(text, profile)
            hooked = split_hooks(text, profile, partial=True, boot=True)
            if hooked != text:
                text = '#include "boot_split.h"\n' + hooked
        texts[p] = text
    # natives_inline: generated from the hooked units, before their roots get the hook
    bodies = {n: b for p, t in texts.items() if p.suffix == ".c" for n, b in FUNC_BODY.findall(t)}
    includes = '#include "boot_split.h"\n' + "".join(f'#include "{p.name}"\n' for p in sorted(texts) if p.suffix == ".h")
    inline_c = inline_natives(bodies, profile, texts[gen / "dispatch.c"], includes)
    texts = {p: inline_hooks(t, profile, partial=True) if p.suffix == ".c" else t for p, t in texts.items()}
    texts[gen / f"{INLINE_UNIT}.c"] = inline_c
    for p, text in texts.items():
        out = src / p.name
        if not out.exists() or out.read_text() != text:
            out.write_text(text)
        if p.suffix == ".c":
            units.append(out)

    found = (src / "mod_00_resident.h").read_text()
    missing = [f"0x{a:08x}" for a in hooks + entries if f"f_{a:08x}(" not in found]
    if missing:
        raise SystemExit(f"untranslated resident hooks/entries: {missing}")

    all_c = "".join(p.read_text() for p in units)
    lost_wide = [f"0x{a:08x}" for a in wide if f"c->f[{wide[a][0]}] = ee_mul" not in all_c]
    if lost_wide:
        raise SystemExit(f"missing widescreen hook sites: {lost_wide}")

    if "boot_spin" in profile and all_c.count("EE_SPIN(") != len(profile["boot_spin"]["branches"]):
        raise SystemExit("missing the boot_spin hooks")
    if "split" in profile and (all_c.count("if (boot_split(c, ") != len(profile["split"]["loops"]) or "SPLIT_BIAS(c, 0," not in all_c):
        raise SystemExit("missing the split.c hooks")
    ml = profile["matched_live"]
    natives = [k for k in profile.get("natives", {}) if not k.startswith("_")] + \
              [m["pes5"] for k, m in profile.get("natives_ported", {}).items() if not k.startswith("_")] + \
              [k for k in profile.get("natives_pes5", {}) if not k.startswith("_")]
    natives_int = [k for k in profile.get("natives_pes5_int", {}) if not k.startswith("_")]
    if (all_c.count("live_transition(c)") != len(ml.get("transition_steps", [])) or all_c.count("live_pause(c)") != len(ml.get("pause_labels", []))
            or all_c.count("EE_NATIVE(native_") != len(natives) or all_c.count("if (!native_pes5_translated)") != len(natives_int)
            or all_c.count("if (live_crowd(c)) return;") != 1 or all_c.count("live_lod_bias()); }") != 1
            or all_c.count("live_stale(c, R(") + all_c.count("live_pose(R(20)") != len(stale_pose_hooks(profile)[0])
            or all_c.count("live_pose_frame(); }") != 1
            or all_c.count("if (!native_step_translated)") != len([k for k in profile.get("natives_step", {}) if not k.startswith("_")])
            or all_c.count("if (!native_inline_translated)") != len(inline_specs(profile))
            or all_c.count("R(2) = ee_bits((float)card_capacity_kb())") != len([k for k in profile.get("card_meters", {}) if not k.startswith("_")])):
        raise SystemExit("missing natives, card meters (the translation changed), transition batch, pause or stale-pose hooks (live_hooks)")
    compilation_plan(recomp, src, units, profile["recomp"]["match_ids"])
    split_c = prepare_split(core, profile, patched_dir)
    boot_split_c = prepare_boot_split(core, profile, patched_dir)
    kernel_c = prepare_kernel_c(core, patched_dir / "kernel.c")
    adxt_c = prepare_adxt_c(core, patched_dir / "adxt.c")
    patched = prepare_boot_patched(core, patched_dir)
    boot_lists_c(core, patched_dir)
    # tools/live.py imports this module, and the core's tools/live.py may come first in sys.path: loaded by path
    spec = importlib.util.spec_from_file_location("pes5_live", ROOT / "tools/live.py")
    live = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(live)
    native_c = live.prepare_natives(profile, patched_dir)
    if code_only:
        return src

    core_rt = core / "runtime"
    flags = [
        "-O2", "-w", "-DEE_HOST", "-ffp-contract=off", "-frounding-math", "-fno-strict-aliasing",
        f"-I{core_rt}", f"-I{OUT}",
        *(["-DEE_FAST_FPU"] if os.environ.get("BOOT_FAST_FPU") else []),   # the Vita's FPU, and with it the natives
        *(["-DEE_NO_NATIVE"] if os.environ.get("BOOT_NO_NATIVE") else []),
    ]
    headers = (
        b"".join(p.read_bytes() for p in sorted(src.glob("*.h")))
        + b"".join((core_rt / n).read_bytes() for n in ("ee.h", "kernel.h", "boot.h", "card.h"))
        + (core / "vita/live/split.h").read_bytes() + (core / "vita/boot/boot_split.h").read_bytes()
        + (core / "vita/live/native.h").read_bytes() + repr(flags).encode()
    )

    def compile_unit(path: Path, extra=()):
        o = obj / (path.stem + ".o")
        stamp = o.with_suffix(".sha")
        deps = []
        if path.name in ("boot.c", "kernel.c", "adxt.c", "copies.c", "detail.c", "draw.c"):
            deps.append(profile_h)
        if graphics and path.name in ("boot.c", "draw.c", "sound.c"):
            deps += [core / "vita/boot/draw.h", core / "vita/boot/sound.h"]
        if path.name in ("sound.c", "adxt.c", "sfx.c", "voz.c", "draw.c"):
            deps += [core / f"vita/audio/{n}" for n in ("sfx.h", "voz.h", "adxt.h")]
        if path.name in ("transition.c", "draw.c"):
            deps.append(core / "vita/live/transition.h")
        if path.name in ("detail.c", "draw.c"):
            deps.append(core / "vita/live/detail.h")
        if path.name in ("draw.c", "lists.c", "copies.c"):
            deps.append(core / "vita/gfx/lists.h")
        if path.name in ("draw.c", "copies.c"):
            deps.append(patched["copies_h"])
        if path.name == "draw.c":
            deps += [core / "vita/gfx/scene.h"]
        sig = hashlib.sha256(
            path.read_bytes() + headers + b"".join(p.read_bytes() for p in deps) + repr(extra).encode()
        ).hexdigest()
        if not o.exists() or not stamp.exists() or stamp.read_text() != sig:
            subprocess.run(["cc", *flags, *extra, "-c", str(path), "-o", str(o)], check=True)
            stamp.write_text(sig)
        return str(o)

    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        live_inc = (f"-I{core / 'vita/live'}", f"-I{core / 'vita/boot'}")
        # BOOT_PROFILE=FROM:TO: calls per EE function (runtime/profile_mac.c, boot-calls.txt; profile_calls reads it)
        instrument = ("-finstrument-functions-after-inlining",) if os.environ.get("BOOT_PROFILE") else ()
        objs = list(pool.map(lambda p: compile_unit(p, ("-include", str(core_rt / "boot.h"), "-include", str(core / "vita/live/native.h"),
                                                         *live_inc, *instrument)), units))
        objs.append(compile_unit(ROOT / "runtime/profile_mac.c"))
        objs += list(pool.map(lambda p: compile_unit(p, live_inc), native_c + [ROOT / "runtime/native_pes5.c", ROOT / "runtime/native_step.c", core_rt / "ee_inflate.c"]))
        objs += [compile_unit(split_c, live_inc), compile_unit(boot_split_c, live_inc)]
        objs += list(pool.map(compile_unit, [kernel_c, core_rt / "os.c", core_rt / "card.c"]))
        boot_extra = ("-DBOOT_GFX", f"-I{core / 'vita/boot'}") if graphics else ()
        objs.append(compile_unit(ROOT / "runtime/boot.c", boot_extra))
        if graphics:
            gfx_inc = (
                "-DGL_SILENCE_DEPRECATION",
                f"-I{patched_dir}",
                f"-I{core / 'vita/boot'}",
                f"-I{core / 'vita/live'}",
                f"-I{core / 'vita/gfx'}",
                f"-I{core / 'vita/audio'}",
                f"-I{core / 'vita'}",
            )
            objs.append(compile_unit(core / "vita/live/transition.c"))
            objs.append(compile_unit(core / "vita/aspect.c"))
            objs += list(
                pool.map(
                    lambda p: compile_unit(p, gfx_inc),
                    [
                        patched["draw_c"],
                        mac_lists_c(core, patched_dir),
                        patched["copies_c"],
                        patched["detail_c"],
                        core / "vita/boot/sound.c",
                        core / "vita/audio/sfx.c",
                        core / "vita/audio/voz.c",
                        adxt_c,
                    ],
                )
            )
    exe = OUT / "boot"
    subprocess.run(
        ["cc", *objs, "-lm", "-lpthread", *(["-framework", "OpenGL"] if graphics else []), "-o", str(exe)],
        check=True,
    )
    return exe


def run_c(exe: Path, iso: Path, frames: int):
    result = subprocess.run([str(exe), str(iso), str(frames)], capture_output=True, text=True)
    out = result.stdout
    if result.returncode:
        print(out, end="")
        if result.stderr:
            print(result.stderr, end="", file=sys.stderr)
        raise SystemExit(f"boot failed (exit {result.returncode})")
    scenes = [(int(s), int(f)) for s, f in re.findall(r"^scene (\d+) frame (\d+)$", out, re.M)]
    modules = [int(n) for n in re.findall(r"^module (\d+)$", out, re.M)]
    reads = [(int(a), int(b)) for a, b in re.findall(r"^read (\d+) (\d+)$", out, re.M)]
    return out, {"scenes": scenes, "modules": modules, "reads": reads}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--iso", type=Path, help="Path to PES5 ISO image")
    p.add_argument("--profile", type=Path, default=DEFAULT_PROFILE, help="Game profile JSON (default profiles/pes5.json)")
    p.add_argument("--core", type=Path, default=DEFAULT_CORE, help="Path to the shared core (default: the repository root)")
    p.add_argument("--frames", type=int, default=1400, help="Frames to execute")
    p.add_argument("--runs", type=int, default=1, help="Repeat runs and verify determinism")
    p.add_argument("--images", help="Comma-separated frame numbers to save as BMPs (enables OpenGL graphics)")
    p.add_argument("--output", type=Path, default=ROOT / "build/boot-images", help="Output folder for BMP screenshots")
    p.add_argument("--press", action="append", help="FROM-TO:HEX_BUTTONS (overrides automatic START/X presses)")
    p.add_argument("--reuse", action="store_true", help="Reuse build/boot/gen/ without re-translating")
    p.add_argument("--modules", help="Overlay spec (default from profile recomp.default_boot_modules)")
    p.add_argument("--card", type=Path, default=OUT, help="Folder for mc0/mc1 memory cards (default build/boot)")
    p.add_argument("--keep-card", action="store_true", help="Keep mc0 between runs")
    p.add_argument("--code-only", action="store_true", help="Generate and patch C sources only")
    args = p.parse_args()

    if not args.core.is_dir():
        raise SystemExit(f"pes6-vita core directory not found: {args.core}")
    if not args.iso and not args.code_only:
        p.error("--iso is required")
    profile = load_profile(args.profile)

    disc_dir = OUT / "disc"
    if args.iso:
        iso_extract(args.iso, (profile["elf"], "OVER.AFS"), disc_dir)
    elif not (disc_dir / profile["elf"]).exists():
        raise SystemExit("--code-only requires --iso or already extracted build/boot/disc/")

    if args.images is not None:
        os.environ["BOOT_IMAGES"] = args.images
        args.output.mkdir(parents=True, exist_ok=True)
        os.environ["BOOT_OUTPUT"] = str(args.output)
    if args.press is not None:
        os.environ["BOOT_PRESS"] = ",".join(args.press)

    exe = build(
        args.core,
        profile,
        disc_dir,
        graphics=args.images is not None or args.press is not None,
        reuse=args.reuse,
        modules=args.modules,
        code_only=args.code_only,
    )
    if args.code_only:
        return 0

    os.environ["BOOT_CARD"] = str(args.card)
    results = []
    for i in range(args.runs):
        if not args.keep_card:
            shutil.rmtree(args.card / "mc0", ignore_errors=True)
        out, got = run_c(exe, args.iso, args.frames)
        results.append(got)
        if i == 0:
            print(out, end="")
        print(f"run {i + 1}: scenes {got['scenes']}, modules {got['modules']}, {len(got['reads'])} reads")
    same = all(r == results[0] for r in results)
    if args.runs > 1:
        print(f"{args.runs} runs {'identical' if same else 'DIFFERENT'}")
    ok = same and any(s == 4 for s, _ in results[0]["scenes"])
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
