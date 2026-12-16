#!/usr/bin/env python3
"""Save the drawing lists sent by the game to VIF1 and GIF from a PCSX2 save (.p2s).

usage: export_lists.py GUARDADO.p2s SALIDA [FRAMES]
Defaults to 3 frames. OUTPUT contains game data: keep it in build/, never in Git or the VPK.
Read by vita/gfx/replay.h: "PESL", frame count, initial video memory, and each submission with its channel (0 VIF1, 1 GIF,
2 end of frame) and size.
"""
import struct, sys
from measure_gfx import load, member

if __name__ == "__main__":
    if len(sys.argv) not in (3, 4):
        raise SystemExit(__doc__)
    frames = load(sys.argv[1], int((*sys.argv, 3)[3]))
    with open(sys.argv[2], "wb") as f:
        f.write(struct.pack("<4sI", b"PESL", len(frames)) + member(sys.argv[1], "GS.bin")[-84 - (4 << 20):-84])
        for packets in frames:
            for _, channel, data in packets:
                f.write(struct.pack("<2I", channel == "GIF", len(data)) + data)
            f.write(struct.pack("<2I", 2, 0))
        print(f"{len(frames)} frames, {f.tell():,} bytes")
