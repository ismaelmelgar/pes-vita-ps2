#!/usr/bin/env python3
"""Write the VPK's LiveArea assets: our own placeholder drawing of a pitch (no game art), reproducible byte for byte.

usage: livearea.py OUT_DIR      (livearea.py --test checks itself)
Writes icon0.png (128x128), bg.png (840x500), startup.png (280x158), all 8-bit indexed PNGs as the Vita requires,
and template.xml. vita/boot/build.sh and vita/live/build.sh pack them; release_check.py accepts only these exact bytes.
Your own pictures: put icon0.*, bg.* and optionally startup.* (any format Pillow reads) in art/ at the repository
root, which Git ignores. Each one is cropped to fill its size and reduced to 256 colours; startup falls back to bg.
That needs Pillow (pip3 install pillow) and only affects your own VPK: never share it.
"""
import struct, sys, zlib
from pathlib import Path

PALETTE = [(18, 74, 38), (28, 104, 52), (240, 240, 240), (10, 30, 18)]   # dark grass, light grass, lines, border
SIZES = {"icon0.png": (128, 128), "bg.png": (840, 500), "startup.png": (280, 158)}
TEMPLATE = """<?xml version="1.0" encoding="utf-8"?>
<livearea style="a1" format-ver="01.00" content-rev="2">
  <livearea-background>
    <image>bg.png</image>
  </livearea-background>
  <gate>
    <startup-image>startup.png</startup-image>
  </gate>
</livearea>
"""


def pitch(w, h):
    """Palette indices of a striped pitch with touchlines, halfway line, centre circle and spot."""
    m = max(2, min(w, h) // 16)                # margin to the touchline
    t = max(1, min(w, h) // 64)                # line thickness
    cx, cy, r = w / 2, h / 2, min(w, h) / 5
    rows = []
    for y in range(h):
        row = bytearray()
        for x in range(w):
            c = 1 if (x * 8 // w) % 2 else 0
            inside = m <= x < w - m and m <= y < h - m
            if not inside:
                c = 3
            elif x < m + t or x >= w - m - t or y < m + t or y >= h - m - t or abs(x + 0.5 - cx) < t / 2 + 0.5:
                c = 2
            else:
                d = ((x + 0.5 - cx) ** 2 + (y + 0.5 - cy) ** 2) ** 0.5
                if abs(d - r) < t / 2 + 0.5 or d < t * 1.5:
                    c = 2
            row.append(c)
        rows.append(bytes(row))
    return rows


def png(w, h, rows, palette=None):
    palette = palette or bytes(v for rgb in PALETTE for v in rgb)   # read at call time: games/pes5 sets its own PALETTE
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    raw = b"".join(b"\0" + r for r in rows)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 3, 0, 0, 0))
            + chunk(b"PLTE", palette) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


ART = Path(__file__).resolve().parents[1] / "art"


def own_art(name, w, h):
    """The user's picture for name from art/, cropped to w x h and quantized; None if there is none."""
    stem = Path(name).stem
    found = sorted(ART.glob(stem + ".*")) or (sorted(ART.glob("bg.*")) if stem == "startup" else [])
    if not found:
        return None
    try:
        from PIL import Image, ImageOps
    except ImportError:
        sys.exit(f"{found[0]}: your own LiveArea pictures need Pillow: pip3 install pillow (or remove art/)")
    q = ImageOps.fit(Image.open(found[0]).convert("RGB"), (w, h), Image.Resampling.LANCZOS).quantize(256)
    data = q.tobytes()
    # Our own writer: the shell ignored a bg.png that Pillow had split into two IDAT chunks.
    return png(w, h, [data[y * w:(y + 1) * w] for y in range(h)], bytes(q.getpalette()[:768]))


def assets():
    """name -> bytes of every file this script writes."""
    files = {name: own_art(name, w, h) or png(w, h, pitch(w, h)) for name, (w, h) in SIZES.items()}
    files["template.xml"] = TEMPLATE.encode()
    return files


def main():
    if sys.argv[1:] == ["--test"]:
        a, b = assets(), assets()
        assert a == b
        for name, (w, h) in SIZES.items():
            d = a[name]
            assert d[12:16] == b"IHDR" and struct.unpack(">IIBB", d[16:26]) == (w, h, 8, 3), name
        print("self-test OK")
        return
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for name, data in assets().items():
        (out / name).write_bytes(data)


if __name__ == "__main__":
    main()
