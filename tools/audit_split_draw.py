#!/usr/bin/env python3
"""Audit DrawModelList's native texture dependencies on the Mac (host only).

Use a checkpoint directory containing ram.bin/spr.bin/vram.bin, prepared with the
exact FPU before benchmarking with the Vita's fast FPU. Generated code is copied
and instrumented privately; production sources and the supplied cache are read-only.
--probe gives the suffix a private loop-entry texture state and replays its actual
binding keys, without changing the real execution. It tests resource independence,
not a parallel implementation. See docs/TWO_CORES.md.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess

import live

DECLARATIONS = '''#include "ee.h"
void draw_audit_begin(EE *, u32);
void draw_audit_model(EE *, u32);
void draw_audit_end(EE *);
void draw_audit_event(unsigned);
void draw_audit_read(EE *, u32, unsigned);
void draw_audit_write(EE *, u32, const void *, unsigned);
void draw_audit_bind(EE *, void (*)(EE *));
'''


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"Expected exactly one instrumentation site: {old}")
    return source.replace(old, new, 1)


def instrument(parts, output):
    path = parts / "0.c"
    source = path.read_text()
    for old, new in (
        ("void f_0017b6b0(EE *restrict c) {", "void f_0017b6b0(EE *restrict c) {\n  draw_audit_begin(c, R(4));"),
        ("L0017b748: R(3)", "L0017b748: draw_audit_model(c, R(19)); R(3)"),
        ("L0017bd18: R(19)", "L0017bd18: draw_audit_end(c); R(19)"),
        ("void f_001398b0(EE *restrict c) {", "void f_001398b0(EE *restrict c) {\n  draw_audit_event(1);"),
        ("void f_001424e0(EE *restrict c) {", "void f_001424e0(EE *restrict c) {\n  draw_audit_event(2);"),
    ):
        source = replace_once(source, old, new)
    path.write_text(DECLARATIONS + source)

    source = (live.ROOT / "vita/live/native_tex.c").read_text()
    # Exclude translated stack accesses. Native texture pointers use these typed helpers.
    for size in (2, 4, 8):
        old = f"memcpy(&v, at(c, a), {size}); return"
        new = f"memcpy(&v, at(c, a), {size}); draw_audit_read(c,a,{size}); return"
        if old not in source:
            raise ValueError(f"Missing native texture read helper of size {size}")
        source = source.replace(old, new)
    source = replace_once(source, "return *at(c, a);", "draw_audit_read(c,a,1); return *at(c, a);")
    for value, size in (("v", 4), ("v", 8), ("h", 2)):
        old = f"memcpy(at(c, a), &{value}, {size});"
        source = replace_once(source, old, f"draw_audit_write(c,a,&{value},{size}); {old}")
    source = replace_once(source, "void native_00146cf0(EE *restrict c) {",
                          "static void audit_bind_real(EE *restrict c) { draw_audit_event(0);")
    source = replace_once(source, "static void gif_upload(EE *restrict c) {",
                          "static void gif_upload(EE *restrict c) { draw_audit_event(3);")
    source += "\nvoid native_00146cf0(EE *restrict c) { draw_audit_bind(c,audit_bind_real); }\n"
    (output / "native_tex.c").write_text(DECLARATIONS + source)

    source = (live.ROOT / "vita/live/native.c").read_text()
    source = replace_once(source, "static inline u32 lru_word(const u8 *ram, u32 a) { u32 v;",
                          "static inline u32 lru_word(const u8 *ram, u32 a) { draw_audit_read(NULL,a,4); u32 v;")
    source = replace_once(source, "static inline void lru_put(u8 *ram, u32 a, u32 v) {",
                          "static inline void lru_put(u8 *ram, u32 a, u32 v) { draw_audit_write(NULL,a,&v,4);")
    (output / "native.c").write_text(DECLARATIONS + source)


def build(args):
    output = args.output.resolve()
    generated = args.generated.resolve()
    if output == generated or generated.is_relative_to(output) or output.is_relative_to(generated):
        raise ValueError("Output and generated-source directories must be separate")
    marker = output / ".split-draw-audit"
    if output.exists() and any(output.iterdir()) and not marker.exists():
        raise ValueError("Output is not an owned draw-audit directory; choose an empty directory")
    output.mkdir(parents=True, exist_ok=True)
    marker.write_text("Private generated draw-audit build\n")
    if (output / "parts").exists():
        shutil.rmtree(output / "parts")
    shutil.copytree(generated, output / "parts")
    (output / "mac").mkdir(exist_ok=True)
    if args.cache and args.cache.resolve() != output / "mac":
        for path in args.cache.resolve().iterdir():
            if path.suffix in (".sha", ".o"):
                try:
                    shutil.copy2(path, output / "mac" / path.name)
                except FileNotFoundError:  # an unrelated build may replace its cache
                    pass
    instrument(output / "parts", output)
    live.LIVE = output
    live.FLAGS += ["-DEE_FAST_FPU"]
    original = subprocess.run
    replacements = {str(live.ROOT / "vita/live" / name): str(output / name)
                    for name in ("native.c", "native_tex.c")}

    def compile_or_link(command, *pos, **kw):
        if str(live.ROOT / "vita/live/live.c") in command:
            command = [replacements.get(value, value) for value in command]
            command[-2:-2] = [f"-I{live.ROOT / 'vita/live'}",
                              str(live.ROOT / "tools/split_draw_audit.c")]
        return original(command, *pos, **kw)

    live.subprocess.run = compile_or_link
    try:
        return live.build_generated()
    finally:
        live.subprocess.run = original


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    parser.add_argument("--iso", type=Path, default=live.ROOT / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso")
    parser.add_argument("--generated", type=Path, default=live.LIVE / "parts")
    parser.add_argument("--cache", type=Path)
    parser.add_argument("--output", type=Path, default=live.ROOT / "build/split-draw-audit")
    parser.add_argument("--frames", type=int, default=40)
    parser.add_argument("--mid", type=int, default=12, help="suffix starts after this list iteration (including inactive nodes)")
    parser.add_argument("--probe", action="store_true")
    args = parser.parse_args()
    if args.frames < 1 or args.mid < 1:
        parser.error("--frames and --mid must be positive")
    exe = build(args)
    env = dict(os.environ, LIVE_SPLIT="0", LIVE_LOD="0", LIVE_LOD_MS="0", LIVE_LHILOS="0",
               DRAW_AUDIT_MID=str(args.mid))
    env.pop("DRAW_AUDIT_PROBE", None)
    if args.probe:
        env["DRAW_AUDIT_PROBE"] = "1"
    with (args.output / "audit.log").open("w") as log:
        subprocess.run([str(exe), str(args.data.resolve()), str(args.frames), "--iso", str(args.iso.resolve())],
                       env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    records = [json.loads(line[len("DRAW_AUDIT "):])
               for line in (args.output / "audit.log").read_text().splitlines()
               if line.startswith("DRAW_AUDIT ")]
    if not records:
        raise ValueError("No DrawModelList iterations were observed")
    totals = {key: sum(record[key] for record in records)
              for key in ("binds", "allocs", "flushes", "uploads", "raw_bytes", "probe_binds",
                          "tex0_diffs", "size_diffs", "packet_diffs")}
    totals["iterations"] = len(records)
    totals["dependent_iterations"] = sum(record["raw_bytes"] > 0 for record in records)
    totals["first_difference"] = next((record for record in records
                                      if record["tex0_diffs"] or record["packet_diffs"]), None)
    (args.output / "summary.json").write_text(json.dumps(totals, indent=2) + "\n")
    print(f"Audit log: {args.output / 'audit.log'}")
    print(json.dumps(totals))


if __name__ == "__main__":
    main()
