#!/usr/bin/env python3
"""Compare vita/gfx/lists.c images against tools/export_scene.py, frame by frame, in the Mac preview.

usage: test_lists.py GUARDADO.p2s [...]
Save lists (export_lists.py), reference scenes and images in build/lists/. See docs/GRAPHICS.md.
"""
import struct, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT, FRAMES = ROOT / "build/lists", 3


def sh(*args):
    return subprocess.run([str(a) for a in args], check=True, capture_output=True, text=True, cwd=ROOT).stdout


def pixels(path):
    return path.read_bytes()[54:]


if len(sys.argv) < 2:
    raise SystemExit(__doc__)
OUT.mkdir(parents=True, exist_ok=True)
sh("cc", "-O2", "-Wall", "-DGL_SILENCE_DEPRECATION", "vita/gfx/preview.c", "vita/gfx/lists.c", "vita/aspect.c", "-framework", "OpenGL", "-o", "build/preview")
failed = 0
for save in sys.argv[1:]:
    name = Path(save).name.split(".")[-2]
    lists = OUT / f"{name}.bin"
    sh(sys.executable, "tools/export_lists.py", save, lists, FRAMES)
    # Match the renderer warning contract in docs/LOG_FORMAT.md.
    warnings = [line for line in sh("build/preview", lists, OUT / f"c-{name}-%d.bmp").splitlines() if line.startswith("Warning")]
    for frame in range(1, FRAMES + 1):
        sh(sys.executable, "tools/export_scene.py", save, OUT / f"py-{name}-{frame}.bin", frame)
        sh("build/preview", OUT / f"py-{name}-{frame}.bin", OUT / f"py-{name}-{frame}.bmp")
        a, b = pixels(OUT / f"c-{name}-{frame}.bmp"), pixels(OUT / f"py-{name}-{frame}.bmp")
        diff = [abs(x - y) for x, y in zip(a, b) if x != y]
        print(f"{name}, frame {frame}: {len(diff)} differing values out of {len(a):,}, maximum {max(diff, default=0)}")
        failed |= bool(diff)
    print(*warnings or ["no warnings"], sep="\n")
    failed |= bool(warnings)

# Unsupported drawing: an unknown VU1 program (MSCAL 0x30) midway through frame 1, then a triangle with an unsupported
# GS blend (ALPHA=0x58) at the end. Both must produce warnings and the rest must still be drawn.
data, records, at = lists.read_bytes(), [], 8 + (4 << 20)
while len(records) < 2 or records[-1][0] != 2:
    channel, size = struct.unpack_from("<2I", data, at)
    records.append((channel, at))
    at += 8 + size
mscal = struct.pack("<3I", 0, 4, 0x14000030)
regs = [(0x42, 0x58), (0, 0x54), (5, 0x70007000), (5, 0x70107000), (5, 0x70007010), (0x42, 0x44)]
triangle = struct.pack("<2I2Q", 1, 16 + 16 * len(regs), len(regs) | 1 << 15 | 1 << 60, 0xE)
triangle += b"".join(struct.pack("<2Q", value, reg) for reg, value in regs)
middle, end = records[len(records) // 2][1], records[-1][1]
(OUT / "bad.bin").write_bytes(data[:middle] + mscal + data[middle:end] + triangle + data[end:])
out = sh("build/preview", OUT / "bad.bin", OUT / "bad-%d.bmp")
a, b = pixels(OUT / "bad-1.bmp"), pixels(OUT / f"c-{name}-1.bmp")
print(*[line for line in out.splitlines() if line.startswith("Warning")], sep="\n")
print(f"with those data: {sum(x != y for x, y in zip(a, b)):,} differing values in frame 1")
# Both injected unsupported states must retain their documented warning values.
failed |= "unsupported VU1 program: 30" not in out or "unsupported blend (ALPHA): 58" not in out
sys.exit(failed)
