#!/usr/bin/env python3
"""Release check: a VPK and the Git repository must carry no game data.

usage: release_check.py [VPK ...] [--disc DIR ...] [--no-repo]   (release_check.py --test checks itself)

For each VPK: lists its entries; fails on ISO, PS2 ELF, AFS, PCSX2 save state or memory card bytes,
on generated C or images, on entries other than eboot.bin, sce_sys/ and sce_module/, and on a size out of range. The only images allowed are the
LiveArea placeholders, byte for byte as tools/livearea.py (PES6) or games/pes5/tools/livearea.py (PES5) writes them.
If the local disc copies are present (disc/ for PES6 and games/pes5/build/boot/disc/ for PES5: SLES_*, OVER.AFS,
read-only), it also looks for 64-byte windows of those files inside every entry. For the repository (tracked files only): no build/, disc/, ps2-rom/ or research/
paths, no game data by name, magic or window, no images, and a LICENSE file. Exit status 1 if anything fails.
"""

import argparse
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

import livearea

ROOT = Path(__file__).resolve().parent.parent
BAD_EXT = {".iso", ".bin", ".cue", ".chd", ".afs", ".irx", ".elf", ".p2s", ".ps2", ".mcd", ".bmp", ".png", ".jpg",
           ".jpeg", ".tga", ".gif", ".c", ".h", ".o", ".vpk", ".velf", ".self", ".wav", ".adx"}
BAD_PREFIX = ("build/", "disc/", "ps2-rom/", "research/", "games/pes5/build/", "games/pes5/ps2-rom/")
VPK_MIN, VPK_MAX = 1 << 20, 128 << 20   # an eboot under 1 MiB is not the game; the Vita refuses .text over 128 MiB
WINDOW, STRIDE = 64, 4096
PES5_DISC = ROOT / "games/pes5/build/boot/disc"


def placeholders(assets):
    return {("sce_sys/" if n == "icon0.png" else "sce_sys/livearea/contents/") + n: d for n, d in assets.items()}


def pes5_assets():
    spec = importlib.util.spec_from_file_location("pes5_livearea", ROOT / "games/pes5/tools/livearea.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.livearea.assets()


# name -> the accepted bytes: (PES6 placeholder, PES5 placeholder).
LIVEAREA = {n: (d, placeholders(pes5_assets())[n]) for n, d in placeholders(livearea.assets()).items()}


def magic(data):
    """Name the game-data format at the start of data (or None)."""
    if len(data) > 0x8006 and data[0x8001:0x8006] == b"CD001":
        return "ISO 9660 image"
    if data[:4] == b"\x7fELF" and len(data) > 20 and data[18:20] == b"\x08\x00":
        return "MIPS ELF (PS2 executable)"
    if data[:4] == b"AFS\x00":
        return "AFS archive"
    if data.startswith(b"Sony PS2 Memory Card Format"):
        return "PS2 memory card image"
    if data[:2] == b"PK" and b"eeMemory.bin" in data[:4096]:
        return "PCSX2 save state"
    return None


def windows(paths):
    """Distinctive 64-byte windows of the local game files, every 4 KiB (low-variety windows skipped)."""
    result = []
    for path in paths:
        data = path.read_bytes()
        for offset in range(0, len(data) - WINDOW, STRIDE):
            w = data[offset:offset + WINDOW]
            if len(set(w)) >= 16:
                result.append((path.name, offset, w))
    return result


def scan(name, data, wins, errors):
    kind = magic(data)
    if kind:
        errors.append(f"{name}: {kind}")
    for source, offset, w in wins:
        if w in data:
            errors.append(f"{name}: contains bytes of {source} at 0x{offset:X}")
            return


def check_vpk(path, wins):
    errors = []
    try:
        z = zipfile.ZipFile(path)
    except (OSError, zipfile.BadZipFile) as e:
        return [f"{path}: not a VPK ({e})"]
    total = 0
    print(f"{path} ({path.stat().st_size:,} bytes):")
    for info in z.infolist():
        print(f"  {info.file_size:>12,}  {info.filename}")
        total += info.file_size
        name = info.filename
        if not (name == "eboot.bin" or name.startswith(("sce_sys/", "sce_module/"))):
            errors.append(f"{name}: unexpected entry")
        if name in LIVEAREA:
            if z.read(info) not in LIVEAREA[name]:
                errors.append(f"{name}: not the tools/livearea.py placeholder")
        elif name != "eboot.bin" and Path(name).suffix.lower() in BAD_EXT:
            errors.append(f"{name}: forbidden file type")
        if not info.is_dir():
            scan(name, z.read(info), wins, errors)
    names = z.namelist()
    for required in ("eboot.bin", "sce_sys/param.sfo"):
        if required not in names:
            errors.append(f"{required}: missing")
    if not VPK_MIN <= total <= VPK_MAX:
        errors.append(f"uncompressed size {total:,} bytes outside {VPK_MIN:,}-{VPK_MAX:,}")
    return errors


def check_repo(root, wins):
    errors = []
    files = subprocess.run(["git", "-C", str(root), "ls-files", "-z"], capture_output=True, check=True).stdout
    files = [f for f in files.decode().split("\0") if f]
    for name in files:
        lower = name.lower()
        if lower.startswith(BAD_PREFIX):
            errors.append(f"{name}: tracked under an ignored data/build folder")
        base = lower.rsplit("/", 1)[-1]
        if Path(lower).suffix in BAD_EXT - {".c", ".h"} or base.startswith(("sles_", "slus_", "slpm_")):
            errors.append(f"{name}: forbidden file type")
        path = root / name
        if path.is_file():
            scan(name, path.read_bytes(), wins, errors)
    if not any((root / n).is_file() for n in ("LICENSE", "LICENSE.md", "LICENSE.txt", "COPYING")):
        errors.append("LICENSE: missing at the repository root")
    print(f"repository: {len(files)} tracked files")
    return errors


def report(title, errors):
    print(f"{title}: {'FAIL' if errors else 'PASS'}")
    for e in errors:
        print(f"  - {e}")
    return not errors


def self_test():
    elf = b"\x7fELF\x01\x01\x01" + bytes(11) + b"\x08\x00" + bytes(range(256)) * 40
    assert magic(elf) and magic(b"AFS\x00" + bytes(64)) and not magic(b"\x7fELF" + bytes(14) + b"\x28\x00")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "SLES_000.00").write_bytes(elf)
        wins = windows([tmp / "SLES_000.00"])
        assert wins
        good, bad = tmp / "good.vpk", tmp / "bad.vpk"
        with zipfile.ZipFile(good, "w") as z:
            z.writestr("eboot.bin", bytes(2 << 20))
            z.writestr("sce_sys/param.sfo", b"\0PSF")
            for n, d in LIVEAREA.items():
                z.writestr(n, d[1])
        with zipfile.ZipFile(bad, "w") as z:
            z.writestr("eboot.bin", bytes(2 << 20) + elf[4096:4096 + 200])
            z.writestr("sce_sys/param.sfo", b"\0PSF")
            z.writestr("data/pes6.iso", bytes(0x8001) + b"CD001" + bytes(8))
            z.writestr("sce_sys/icon0.png", b"\x89PNG screenshot")
            z.writestr("sce_sys/pic0.png", b"\x89PNG")
        assert check_vpk(good, wins) == []
        errors = check_vpk(bad, wins)
        assert any("contains bytes" in e for e in errors) and any("ISO" in e for e in errors), errors
        assert any("unexpected" in e for e in errors)
        assert any("placeholder" in e for e in errors) and any("pic0.png: forbidden" in e for e in errors), errors
    print("self-test OK")


def main():
    p = argparse.ArgumentParser(description="Check that VPKs and the repository carry no game data.")
    p.add_argument("vpk", nargs="*", type=Path)
    p.add_argument("--disc", type=Path, action="append", help="local game files to look for (read-only; repeatable; "
                   "default disc/ and games/pes5/build/boot/disc/)")
    p.add_argument("--no-repo", action="store_true", help="check only the VPKs")
    p.add_argument("--test", action="store_true")
    args = p.parse_args()
    if args.test:
        return self_test()
    sources = [f for d in args.disc or [ROOT / "disc", PES5_DISC] for f in sorted(d.glob("SLES_*")) + sorted(d.glob("OVER.AFS"))]
    wins = windows(sources)
    print(f"game byte windows: {len(wins)} from {', '.join(s.name for s in sources) or 'nothing (no local disc copy)'}")
    ok = all([report(str(v), check_vpk(v, wins)) for v in args.vpk])
    if not args.no_repo:
        ok = report("repository", check_repo(ROOT, wins)) and ok
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
