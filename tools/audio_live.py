#!/usr/bin/env python3
"""Live match sound commands: translated code from tools/live.py advances from a save and records each
sceSifCallRpc to server 0x770 (audio.irx), which returns immediately here without an IOP.

usage: audio_live.py GUARDADO.p2s [FRAMES=1500] [-o build/sfx/ordenes-NN.txt]
Output: one line per command, "frame cmd a b c" in hexadecimal (16 bytes, as sent by the EE).
"""
import argparse, concurrent.futures, subprocess, sys
from pathlib import Path
import live

CALL_RPC, CHECK_RPC, CLIENT = 0x1092A8, 0x1094A8, 0x58C690
MAIN = r"""
#include <stdio.h>
#include <stdlib.h>
#include "live.h"
static unsigned frame;
/* sceSifCallRpc(client, fno, mode, send, size, ...): returns immediately without IOP; sceSifCheckStatRpc: never busy */
int audio_rpc(EE *c, int check) {
    if (!check && (u32)R(4) == 0x58C690u)
        for (u32 i = 0; i + 16 <= (u32)R(8); i += 16) {
            u32 *w = (u32 *)ee_ptr(c, (u32)R(7) + i);
            printf("%u %08x %08x %08x %08x\n", frame, w[0], w[1], w[2], w[3]);
        }
    R(2) = 0;
    return 1;
}
static void *load(const char *dir, const char *name, size_t size) {
    char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb"); void *d = calloc(1, size + 16);
    if (!f || fread(d, 1, size, f) != size) { fprintf(stderr, "missing %s\n", p); exit(1); }
    fclose(f); return d;
}
int main(int argc, char **argv) {
    u8 *ram = load(argv[1], "ram.bin", 32 << 20), *spr = load(argv[1], "spr.bin", 0x4000);
    Lists l = {0};
    live_init(ram, spr);
    for (int n = atoi(argv[2]); frame < (unsigned)n; frame++) {
        u32 t = live_frame(&l);
        if (t) { fprintf(stderr, "trap at %08x (frame %u)\n", t, frame); return 1; }
    }
    return 0;
}
"""


def build():
    live.translate()
    parts, out = live.LIVE / "parts", live.LIVE / "audio"
    out.mkdir(exist_ok=True)
    for path in parts.glob("*.c"):       # the hook, as with live_pad in tools/live.py
        text = path.read_text()
        new = text
        for addr, check in ((CALL_RPC, 0), (CHECK_RPC, 1)):
            head = f"void f_{addr:08x}(EE *restrict c) {{"
            new = new.replace(head, f"int audio_rpc(EE *c, int check);\n{head} if (audio_rpc(c, {check})) return;", 1)
        if new != text: path.write_text(new)
    def unit(path):
        obj = out / (path.stem + ".o")
        if not obj.exists() or obj.stat().st_mtime < path.stat().st_mtime:
            subprocess.run(["cc", *live.FLAGS, f"-I{live.ROOT / 'runtime'}", "-c", str(path), "-o", str(obj)], check=True)
        return str(obj)
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        objs = list(pool.map(unit, sorted(parts.glob("*.c"))))
    (out / "main.c").write_text(MAIN)
    exe = out / "audio-live"
    subprocess.run(["cc", *live.FLAGS, "-DGL_SILENCE_DEPRECATION", f"-I{live.ROOT / 'runtime'}", f"-I{live.ROOT / 'vita/live'}",
                    str(out / "main.c"), str(live.ROOT / "vita/live/live.c"), str(live.ROOT / "vita/gfx/lists.c"), str(live.ROOT / "vita/aspect.c"), *objs,
                    "-framework", "OpenGL", "-lm", "-o", str(exe)], check=True)
    return exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("save")
    ap.add_argument("frames", nargs="?", type=int, default=1500)
    ap.add_argument("-o", "--out")
    args = ap.parse_args()
    exe = build()
    data, _, _ = live.export(Path(args.save).expanduser())
    out = Path(args.out or live.ROOT / f"build/sfx/ordenes-{data.name}.txt")
    out.parent.mkdir(parents=True, exist_ok=True)
    with open(out, "w") as f:
        r = subprocess.run([str(exe), str(data), str(args.frames)], stdout=f)
    print(f"{sum(1 for _ in open(out))} commands in {args.frames} frames -> {out}")
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())
