#!/usr/bin/env python3
"""Match sound effects with vita/audio/sfx.c on the Mac.

usage: audio_sfx.py [ORDENES.txt ...] [--check GUARDADO.p2s ...] [--iso ISO]
  Extract loaded match banks (the same in all 5 saves) from the ISO to build/sfx/, compile
  vita/audio/sfx_test.c and, for each command list (from tools/audio_live.py), write build/sfx/partido-NN.wav and a WAV for each
  distinct sound (build/sfx/sonido-ID-CMD.wav: the command alone, then its stop after 4 s).
  --check compares standalone note voices playing in each save (IOP RAM) against those computed by sfx.c.
"""
import argparse, struct, subprocess, sys
from pathlib import Path
import audio_afs as A

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "build/sfx"
# 0_TEXT.AFS entries loaded during the match (found byte by byte in save IOP and SPU2 RAM)
BANKS = {"sdt0": 6832, "sdt1": 6833, "sdt2": 6834, "sdt3": 6838, "hd0": 6841, "hd1": 6845, "bd0": 6840, "bd1": 6844}
VOICE = 0x142528                   # state of the 48 audio.irx voices (0x7C bytes each) in iopMemory.bin


def extract(iso):
    OUT.mkdir(parents=True, exist_ok=True)
    afs = A.Afs(iso, "0_TEXT.AFS")
    for name, i in BANKS.items():
        d = afs.entry(i)
        magic, size, _, off = struct.unpack_from("<4s3I", d, 0x40)   # aPDT: first dPDT subentry
        assert d[:4] == b"aPDT" and magic == b"dPDT", (name, i)
        (OUT / f"{name}.bin").write_bytes(d[off:off + size])


def build():
    exe = OUT / "sfx_test"
    src = [ROOT / "vita/audio/sfx.c", ROOT / "vita/audio/sfx_test.c"]
    subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-o", exe, *src, "-lm"], check=True)
    return exe


def voices(exe, cmd, a, b):
    r = subprocess.run([exe, OUT, "-v", f"{cmd:x}", f"{a:x}", f"{b:x}"], capture_output=True, text=True, check=True)
    return [[int(x, 16) for x in l.split()[1:]] for l in r.stdout.splitlines()]


def check(exe, saves):
    """Standalone notes (no sequence) from each save: pitch, L, R, start and ADSR must match. a and b are not saved:
    try volume 0x7E-0x7F, pan 0-127 and pitch -2..+2, accepting the first matching combination."""
    ok = bad = 0
    for path in saves:
        iop = subprocess.run(["7zz", "e", "-so", path, "iopMemory.bin"], capture_output=True, check=True).stdout
        for v in range(48):
            b = VOICE + 0x7C * v
            st, = struct.unpack_from("<B", iop, b + 4)
            cmd, = struct.unpack_from("<I", iop, b + 0x30)
            if st != 1 or 2 <= (cmd >> 25 & 15) <= 5:          # types 2-5: within a sequence, time-dependent
                continue
            want = [cmd, *struct.unpack_from("<I", iop, b + 0x48), *struct.unpack_from("<2I", iop, b + 0x40),
                    *struct.unpack_from("<I", iop, b + 0x50), *struct.unpack_from("<2I", iop, b + 0x38)]
            found = None
            for vol in (0x7F, 0x7E):
                for pan in [0x40, *range(128)]:
                    for semi in (0, -1, 1, -2, 2):
                        if want in voices(exe, cmd, vol << 16 | pan, (semi & 0xFFFF) << 16 | 1):
                            found = (vol, pan, semi); break
                    if found: break
                if found: break
            ok, bad = ok + bool(found), bad + (not found)
            print(f"  {Path(path).name} voice {v}: cmd {cmd:08x} " + (f"identical with a={found[0]:#x}<<16|{found[1]:#x}, pitch {found[2]}"
                                                                    if found else f"DIFFERENT, expected {[hex(x) for x in want]}"))
    print(f"check: {ok} identical voices, {bad} different")
    return bad


def render(exe, orders):
    cmds = {}
    for path in orders:
        lines = [l.split() for l in open(path) if l.strip()]
        secs = int(lines[-1][0]) // 50 + 4 if lines else 4
        wav = OUT / f"partido-{Path(path).stem.split('-')[-1]}.wav"
        full = OUT / "partido.txt"      # crowd murmur (sequence 101) was already playing in all 5 saves: start it at frame 0
        full.write_text("0 86081065 007f0040 00000001 0\n" + open(path).read())
        r = subprocess.run([exe, OUT, full, wav, str(secs)], capture_output=True, text=True, check=True)
        full.unlink()
        print(f"{wav}: {len(lines)} commands, {r.stdout.strip()}")
        for _, c, a, b, _ in lines:
            if 2 <= int(c, 16) >> 25 & 15 <= 9: cmds.setdefault(c, (a, b))
    for c, (a, b) in sorted(cmds.items(), key=lambda x: int(x[0], 16) & 0x3FF):
        one = OUT / f"orden-{c}.txt"
        one.write_text(f"0 {c} {a} {b} 0\n200 82000008 {c} 0 0\n")
        wav = OUT / f"sonido-{int(c, 16) & 0x3FF}-{c}.wav"
        r = subprocess.run([exe, OUT, one, wav, "6"], capture_output=True, text=True, check=True)
        one.unlink()
        print(f"{wav.name}: a={a} b={b}, {r.stdout.strip()}")
    for name, orders in NAMED.items():
        one = OUT / f"{name}.txt"
        one.write_text(orders)
        r = subprocess.run([exe, OUT, one, OUT / f"{name}.wav", "12"], capture_output=True, text=True, check=True)
        print(f"{OUT / name}.wav: {r.stdout.strip()}")


# Identified sounds (docs/AUDIO.md), with commands and parameters observed in logs. 50 Hz frames.
NAMED = {
    "silbato": "0 8405001f 007f0040 00000001 0\n150 84050021 007f0040 00000001 0\n",           # long and short
    "balon": "".join(f"{50 * i} 8c0700{x} 007f0040 00000001 0\n" for i, x in enumerate(("14", "15", "16", "1d"))),
    # background murmur (sequences 101 and 112, already playing in saves), stereo swell 145, a shout and a reaction
    "publico": "0 86081065 007f0040 00000001 0\n0 84084c70 007f0040 00000001 0\n50 8c080091 007f0040 00000001 0\n"
               "150 841c7934 007e0010 ffff0001 0\n250 8c1c014f 007e006d fffe0001 0\n300 84087889 007f0040 00000001 0\n"
               "450 82000008 84087889 0 0\n",
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("orders", nargs="*")
    ap.add_argument("--check", nargs="*", default=[])
    ap.add_argument("--iso", default=str(ROOT / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso"))
    args = ap.parse_args()
    extract(args.iso)
    exe = build()
    render(exe, args.orders)
    return check(exe, args.check) if args.check else 0


if __name__ == "__main__":
    sys.exit(main())
