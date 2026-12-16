#!/usr/bin/env python3
"""Inventory OVER.AFS modules (MWo3 overlays) and the game module table from disc/.

usage: modules.py [GUARDADO.p2s ...]
With PCSX2 saves, also report which module occupies each memory region (game region table and
MWo3 header in RAM). Print metadata only: names, sizes and addresses, never game code.
"""
import struct, subprocess, sys
from pathlib import Path

DISC = Path(__file__).resolve().parent.parent / "disc"
MODULE_TABLE, MODULE_COUNT = 0x3A88A0, 38      # {resource 0x40000|OVER.AFS member, region} per game module
REGION_BASES, REGION_NEXT = 0x3E7300, 0x3D3F20  # 14 bases and next region (determines size)
REGION_PTR = 0x533030                          # in RAM: region count, pointer to {base, size, module, state}


def elf_word(elf, va, n=1):
    return struct.unpack_from(f"<{n}I", elf, va - 0x100000 + 0x800)


def members():
    """[(member, MWo3 id, name, address, loaded bytes, BSS)] from OVER.AFS."""
    afs, out = (DISC / "OVER.AFS").read_bytes(), []
    for i in range(struct.unpack_from("<I", afs, 4)[0]):
        off, size = struct.unpack_from("<II", afs, 8 + 8 * i)
        magic, ident, va, text, data, bss = struct.unpack_from("<4s5I", afs, off)
        assert magic == b"MWo3", f"member {i} has no MWo3 header"
        name = afs[off + 32:off + 0x80].split(b"\0")[0].decode()
        out.append((i, ident, name, va, text + data, bss))
    return out


def main():
    elf = next(DISC.glob("SLES_*")).read_bytes()
    mods = members()
    by_member = {m[0]: m for m in mods}
    # each MWo3 id matches the ELF PT_LOAD segment with the same index (memory reservation, no bytes)
    phoff = struct.unpack_from("<I", elf, 28)[0]
    for i, ident, name, va, _, _ in mods:
        _, _, pva, _, filesz, memsz, _, _ = struct.unpack_from("<8I", elf, phoff + 32 * ident)
        assert pva == va and filesz == 0, f"{name}: does not match ELF segment {ident}"
    bases = elf_word(elf, REGION_BASES, 14)
    nxt = struct.unpack_from("<14i", elf, REGION_NEXT - 0x100000 + 0x800)
    print("game module | region | member | MWo3 id | name | address | loaded | BSS | end")
    seen = set()
    for mod in range(MODULE_COUNT):
        res, region = elf_word(elf, MODULE_TABLE + 8 * mod, 2)
        if res >> 16 != 4:
            print(f"{mod:>3} | {region:>2} | - (resource {res:#x})"); continue
        i, ident, name, va, size, bss = by_member[res & 0xFFFF]
        seen.add(i)
        assert va == bases[region], f"{name}: region {region} starts at {bases[region]:#x}"
        print(f"{mod:>3} | {region:>2} | {i:>2} | {ident:>2} | {name} | {va:#09x} | {size:>9,} | {bss:>9,} | {va + size + bss:#09x}")
    for i, ident, name, va, size, bss in mods:
        if i not in seen: print(f"  no game module: member {i} {name} (id {ident}) at {va:#x}")
    print("\nregions:", ", ".join(f"{r}={b:#x}" + (f"..{bases[n]:#x}" if n >= 0 else "") for r, (b, n) in enumerate(zip(bases, nxt))))
    for path in sys.argv[1:]:
        ram = subprocess.run(["7zz", "e", "-so", path, "eeMemory.bin"], capture_output=True, check=True).stdout
        count, table = struct.unpack_from("<II", ram, REGION_PTR)
        print(f"\n{Path(path).name}:")
        for r in range(count):
            base, size, mod, state = struct.unpack_from("<IIiI", ram, table + 16 * r)
            head = struct.unpack_from("<4sI", ram, base) if base < len(ram) - 8 else (b"", 0)
            loaded = f"MWo3 header id {head[1]}" if head[0] == b"MWo3" else "no header"
            if state & 0xFF == 2 or head[0] == b"MWo3":
                print(f"  region {r:>2} {base:#09x}: module {mod}, state {state & 0xFF}, {loaded}")


if __name__ == "__main__":
    main()
