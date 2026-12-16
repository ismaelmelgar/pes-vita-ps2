#!/usr/bin/env python3
"""Compare the C ADX decoder (vita/audio/adx.c) against tools/audio_afs.py on 4 disc clips.
usage: test_adx.py ISO   (assemble a small AFS in build/ with the clips; no disc data is copied outside build/)"""
import struct, subprocess, sys
from pathlib import Path
root = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(root / "tools"))
import audio_afs as A

iso = sys.argv[1] if len(sys.argv) > 1 else str(root / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso")
out = root / "build/adx_test"
out.mkdir(parents=True, exist_ok=True)
exe = out / "adx_test"
subprocess.run(["cc", "-O2", "-Wall", "-o", exe, root / "vita/audio/adx.c", root / "vita/audio/adx_test.c", "-lm"], check=True)
for name, ids in (("S_SOUND.AFS", (2000, 4000)), ("0_SOUND.AFS", (0, 8))):
    src = A.Afs(iso, name)
    ents = [src.entry(i) for i in ids]
    hdr, pos = b"AFS\0" + struct.pack("<I", len(ents)), 8 + 8 * len(ents) + 8
    for e in ents:
        hdr += struct.pack("<II", pos, len(e)); pos += len(e)
    mini = out / name
    mini.write_bytes(hdr + bytes(8) + b"".join(ents))
    for k, i in enumerate(ids):
        ch, rate, chans = A.adx_decode(ents[k])
        want = bytearray()
        for j in range(min(map(len, chans))):
            for c in chans:
                want += struct.pack("<h", c[j])
        got = subprocess.run([exe, mini, str(k)], capture_output=True, check=True).stdout
        assert got == bytes(want), f"{name} {i}: distinto"
        print(f"{name} {i}: {ch}ch {rate} Hz {len(got) // 2 // ch} identical samples")
