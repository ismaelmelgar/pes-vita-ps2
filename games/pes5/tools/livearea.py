#!/usr/bin/env python3
"""Write the pes5-vita VPKs' LiveArea assets: pes6-vita's tools/livearea.py (our own drawing of a pitch, no game art) with a
blue PES5 palette, so the PES5 and PES6 bubbles differ on the LiveArea. Reproducible byte for byte.

usage: livearea.py OUT_DIR      (livearea.py --test checks itself)
Reads the repository root's tools/livearea.py (or PES6_VITA=PATH) read-only; vita/boot/build.sh and vita/live/build.sh pack the result.
"""
import importlib.util
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CORE = Path(os.environ.get("PES6_VITA", ROOT.parents[1]))   # the repository root
PALETTE = [(16, 44, 88), (26, 66, 124), (240, 240, 240), (8, 18, 38)]   # dark and light stripes, lines, border

spec = importlib.util.spec_from_file_location("pes6_livearea", CORE / "tools/livearea.py")
livearea = importlib.util.module_from_spec(spec)
spec.loader.exec_module(livearea)
livearea.PALETTE = PALETTE
livearea.ART = ROOT / "art"   # games/pes5/art/: the user's own PES5 pictures, never PES6's art/

if __name__ == "__main__":
    if sys.argv[1:] == ["--test"]:
        assert bytes(v for rgb in PALETTE for v in rgb) in livearea.assets()["bg.png"]   # PLTE holds the PES5 palette
    livearea.main()
