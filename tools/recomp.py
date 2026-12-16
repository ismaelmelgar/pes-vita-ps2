#!/usr/bin/env python3
"""Translate R5900 functions from the local game copy (disc/) to C. Output goes to build/, never Git.

usage:
  recomp.py SALIDA.c ENTRADA_HEX [ENTRADA_HEX...]
  recomp.py --modules SPEC --out-dir DIR [--no-trace] [--chunk 128] [--no-resident]
"""
import argparse, re, struct, sys
from dataclasses import dataclass
from pathlib import Path

DISC = Path(__file__).resolve().parent.parent / "disc"
RESIDENT_LO, RESIDENT_HI, OVERLAY_BASE = 0x100000, 0x372AE0, 0x61F800
MATCH = {3, 15, 17, 33}  # OVER.AFS modules loaded during a match (verified in a PCSX2 save)
MENU_MODULES = ("bootset", "defaultdataset", "title", "memorycard", "select", "select1", "formation", "ime")
EE_MAX_MODS = 40
MMI = ((9, 14), (9, 31), (41, 14), (41, 27), (8, 18), (40, 18), (40, 24),
       (8, 0), (8, 1), (8, 4), (8, 5), (8, 8), (8, 9), (9, 18), (9, 19), (41, 18), (41, 19))

# Match profile (saves 01-05, Scene_Dispatch + Task_RunFrame):
# descending activity order to group hot functions in .text.hot.
HOT_MATCH = (
    "1493f0 285100 973ec0 1435b0 bdb730 103bb8 bdb8b0 afbfd0 208210 1cd6b0 930240 99dcb0 144920 105cf0 144a90 143ea0 "
    "134120 944a50 93cd10 284ea0 1398b0 9b4d70 1316f0 1440e0 144470 aa9f90 130a50 99d5e0 2b9280 152ea0 1530d0 acfab0 "
    "953400 a08020 105bb0 1eb380 1839a0 a99360 bbb4f0 9b30b0 152db0 142090 9c1230 1420f0 146cf0 973ca0 1ed030 97df20 "
    "1040a0 143040 149530 146e90 145d70 989920 1cd9e0 12bfe0 1432b0 12be80 1423d0 98ead0 1322c0 987210 a1b4a0 ad0720 "
    "1d2030 9b3070 c26720 1afdd0 1454c0 181af0 9b33a0 bbb990 1216f0 1326d0 1304e0 1024c8 936bc0 17b6b0 1d4c20 17c2c0 "
    "149e40 142320 1c48e8 1aadc0 1b3820 132500 bbb9c0 144200 144ca0 151d80 142030 1ecaa0 bbb260 101da0 9b3480 1a6b10 "
    "103ed8 1efbe0 2ae670 144100 12bf70 27a600 b79380 a14ec0 17b2c0 132f60 1038e8 1044a0 1053a0 105380 1ecc80 142ed0 "
    "1424e0 147da0 209830 138f00 b0b6b0 142040 9835c0 103e48 11d210 132c20 182600 279920 952420 278c30 140f40 a09950 "
    "1426c0 12bef0 139c70 147d70 c168d0 144880 131db0 1b36a0 181c90 139220 9e1c90 99f490 1ecbf0 27ab50 189900 338d00 "
    "9b37f0 11a6c8 147d40 288670 207ee0 997d60 103c48 129c60 c16e80 a07b40 146040 9513c0 99ede0 138c70 9b34c0 ad0a20 "
    "14a410 988e10 1824c0 146290 143410 270630 2953d0 1cf0a0 146ca0 1d2f90 98ed90 1ec650 27a2a0 9b3220 bc03a0 143290 "
    "1c6158 27adb0 154160 133c00 907230 130370 97cd90 91b030 1819a0 305f60 bbb8c0 270530 132a20 14a380 afb7c0 143550 "
    "11cd90 282f80 27d0b0 98ffa0 904af0 12a110 284380 a663b0 1440b0 144090 a1b990 141c90 142630 207be0 149c20 149a80 "
    "133560 103790 990590 103d80 9e20d0 186a60 c17eb0 2b82b0 98f7e0 997ef0 999150 9f4b70 9861c0 103850 1336d0 9c4e20 "
    "290c00 1034e0 9b36c0 103c88 1d3260 903010 118bf8 9f4dc0 c23aa0 1428b0 98f9b0 17c0f0 103f50 141c50 1193c0 98ec40 "
    "18e6f0 2955a0 133250 a22c50 181f20 9da300 97cf20 c552f0 967760 984e90 98ed30 a2e740 90ad50 355090 bbb780 aff630 "
    "97c490 9143d0 2dca30 a8c2b0 295540 96b4a0 120e80 129b60 103e38 311ba0 9bd8a0 a0d0f0 987eb0 273b90 146ce0 182620 "
    "103c20 1036f0 9b32d0 96f290 103ff8 1fdf00 1ec130 91ad70 132ae0 922120 a2c060 142020 139590 138c10 151fc0 9e02f0 "
    "130970 a17240 930080 97d840 a8aab0 912d50 1314f0 147d10 c23bf0 147ce0 103538 96d040 971720 a1db30 afbab0 181c00 "
    "a9e2c0 132990 12b770 10f420 ab38d0 a1c2a0 1a5f20 997eb0 983660 a19d40 208970 142e10 98f6c0 1463c0 990db0 208310 "
    "afba70 98f750 912530 908560 98f620 12bfc0 2b7f40 27aab0 a813a0 9975e0 129c20 14a550 1aa4d0 151fa0 9f42b0 2d70d0 "
    "18f6b0 1903c0 a9b270 1e63d0 134300 c1e010 189180 a73e20 b0fa80 a46ab0 10f470 1d3560 20f2f0 1ec350 141ad0 1443d0 "
    "1391a0 a0fc40 9041f0 103c00 ab4270 18ec00 1e6020 2802c0 142810 145fd0 143140 a15540 c565c0 96b070 1d9420 1eb280 "
    "a8a7b0 1342d0 c22e20 103748 104398 bc44f0 1ceab0 1ec390 131f10 105d98 190590 292f00 9a0270 906220 984ad0 aea150 "
    "97cc00 987bf0 273e70 18ee70 986de0 103698 a1a5c0 185da0 914890 141fe0 b13270 286a60 11c1b0 131a40 a09690 90b0a0 "
    "a9bb70 985350 a87e80 915660 afb490 12bf20 99e470 c10e10 983830 910cf0 207390 9acfe0 a21a90 9cd440 aba120 1917c0 "
    "2871c0 1e6360 aa2f80 1d47e0 ba74a0 142b80 18f350 a0f130 208330 a02250 131d40 119b38 1a4150 279770 bc60d0 a65280 "
    "131b90 987a90 119770 144080 a0a1b0 27a5f0 144450 a0b8a0 133a40 1e5460 983e90 13be40 9142f0 2d6b70 a01560 b00df0 "
    "9f4c40 997e60 aa3540 a98f80 aa1110 9b2b30 9bf770 141dc0 951cc0 11f538 2d6ac0 181eb0 a315b0 af8870 b17570 979270 "
    "bc6240 c12590 9f4d00 2955f0 1afd80 132a00 1329e0 1329c0 1329a0 a62290 9df1f0 af6a60 997e10 9a7240 27cf60 103778 "
    "aa7b70 1efb90 905590 182000 11f610 129be0 b0b4d0 271ba0 271080 302e20 ada160 aaba00 c1eff0 c1e6e0 99f3a0 990750 "
    "c18430 1cecc0 133210 a13e50 1f50a0 149e10 a0e1a0 c567f0 141e10 1e6310 aa1e10 975170 2d6fa0 27a890 952910 9229a0 "
    "951980 907960 270570 a1fe80 1d3ff0 1543e0 1543b0 154380 154350 983610 17cb90 20e3a0 182930 907d30 101190 c5eab0 "
    "c047d0 103b88 90b2f0 9d8d90 1859f0 339160 b03ae0 b04c10 c65990 2fd210 1427d0 186a30 141e90 12bbd0 105c58 1f5040 "
    "a26180 a18050 9842d0 c0fb30 a41280 aa32c0 181fe0 141ee0 185bb0 a06f90 acc100 aa74b0 27a5a0 27a510 27a540 27a530 "
    "a20dc0 983130 993a80 96fac0 992df0 210c10 129e00 103da8 290b80 151ea0 30dcc0 a5d280 12b610 905ae0 103eb0 129ad0 "
    "90b1e0 103cd0 ab4a60 9b9ae0 98f4a0 11d468 c119d0 920880 304f80 a00e70 992380 ab4370 aa3cf0 998290 bd9ca0 c20350 "
    "1cec70 133890 11f9f0 c2fe10 a11dd0 207920 914a70 143170 144460 143160 a2e100 20a9f0 bd9af0 17a3c0 9bfeb0 1a3ac0 "
    "343f30 9d7ed0 aa3210 99dff0 1d4260 c17220 18a380 9b3350 1cea60 aac150 970590 2c7d30 af71e0 181f60 18c090 1e5990 "
    "bd9570 a5dfc0 98f150 1314b0 2be490 32de80 905600 c6aca0 1d4600 1a3940 18ef00 141a60 a21680 952a90 c18ee0 c13f20 "
    "1038d0 207d10 141000 c32210 132970 132980 a64850 c301c0 b966a0 189b10 11b7f8 9dff20 c20600 90cfa0 a7ef60 30ebb0 "
    "1f8860 a07a50 1ceb90 300740 143280 970be0 c13cb0 185910 13ae70 c1f280 b17430 11d238 af8500 301850 997cc0 17e140 "
    "c11d40 bcbfa0 a34f80 914cf0 305cf0 182720 141360 1041c0 a09c00 aa8b90 18d510 a011a0 9c0220 990820 145200 31b900 "
    "a009e0 ba65e0 131b60 a10c50 c17e10 300520 132280 aa00c0 c163b0 333600 3052d0 976280 2875f0 11d610 983260 aac070 "
    "9f9150 302030 ae5920 9b13d0 1520f0 200080 962bc0 9e1dc0 c13ab0 a4fdc0 c17dc0 bc8db0 996190 bc2c10 2bd8c0 967560 "
    "292b10 a2da90 30fe30 182a10 a32210 9850d0 1520c0 30f080 142a60 1db6b0 13b0d0 30f590 a2d930 3021f0 141c70 aa5d60 "
    "a31d20 904d10 952a50 270c50 c189a0 303500 141ba0 a327e0 c5e780 a2d770 9a01d0 9b9ba0 301420 301120 2ff8a0 1a3c90 "
    "141f50 1ce7d0 144bd0 a7f570 a14020 991380 a356d0 c5a000 c243a0 141390 188e70 17b1b0 1eb320 31a840 aabd50 9b21e0 "
    "974510 bd9df0 bd9d90 300be0 33ff70 181c70 181fa0 a99f00 32e8d0 341910 1871e0 1897f0 189d30 2b88d0 c050e0 141c30 "
    "313100 ab3dc0 905180 27aa10 1a3530 145480 974b50 1034d0 b00970 9b2870 302c90 976510 918680 9e8460 b27440 9909d0 "
    "9b6b90 bdbd60 300270 332e70 144b50 2d48a0 30f240 a9e080 a09a50 2c7bf0 a07c60 141d70 141c80 99eae0 18bf30 2082c0 "
    "2928b0 300e70 349350 102228 1959e0 13b2a0 12a6d0 aa4a30 a56740 12bb50 11f6d0 9c6bc0 3432f0 182860 18bb80 1893a0 "
    "a2a010 141c60 3407b0 9a3520 271db0 c1fa80 9960c0 c17d50 bcc4e0 3208e0 204d90 141c40 a96a00 305d80 30e6c0 a9c670 "
    "c661a0 af6840 129ba0 a07850 b985a0 b97e60 301ba0 bd9f80 2fec10 3393e0 1f4200 11d5e0 90b990 2fcee0 142ec0 9ddcf0 "
    "11f248 a64bf0 3448f0 9983c0 12a0d0 337ff0 9b45f0 b970c0 c20f30 319540 9b6810 1a4af0 139e40 185d20 9b3500 a07a00 "
    "992220 1cec30 151cf0 253f60 9924b0 975950 2082f0 b98470 bc5ee0 2ffa50 20a5d0 20a570 105f10 105f78 9dd310 303e80 "
    "207ac0 a99850 a0dd50 2ff310 301670 1a55c0 1a54f0 18a480 1e1be0 18baf0 295300 13a1e0 139ea0 141b90 340c80 a97cd0 "
    "b04740 a0c8d0 bc2630 9b03c0 302790 272270 9193d0 bf08c0 a997c0 a32b30 960450 271e40 208280 a0cfa0 98b5b0 a17170 "
    "bc54e0 bd9830 320b60 3468c0 182020 20a950 147fe0 329d70 340d50 aca520 208750 26e1a0 970f70 343c90 207e20 98be90 "
    "2b8430 9051d0 30f330 181aa0 18e610 18e4a0 ab87a0 1a3810 31a660 a28a00 915ea0 996180 9b3440 2c7c40 9d8b80 ab4460 "
    "11d138 2ff160 3030b0 302ad0 302660 301e70 bd9c30 bda430 bd9e70 250e70 142a20 987a40 a974d0 bd9610 30dba0 11ef28 "
    "bc8bc0 c0f9f0 11fed8 340880 9a3210 ab9d30 9a3110 9a3020 303600 301a90 2fed80 9a2f50 141fa0 1bc080 1cebf0 183590 "
    "98f530 aeffc0 a0b160 a515a0 93c1c0 31a310 344ba0 11fdb8 920ed0 99e430 2feec0 c951c0 24ed10 1a5620 1a5550 18a190 "
    "142db0 185b60 1ec570 30e750 90b8b0 c1f8f0 34a710 300970 9637c0 349c70 31aeb0 319d50 2084c0 904820 ab5120 292aa0 "
    "292a30 2929c0 9a33b0 255ef0 bd9a40 bd97d0 992c20 2fe900 bd9770 2fea50 c74810 147050 2d48e0 189590 1a38c0 1e5420 "
    "1484f0 c32710 a513c0 b274b0 98f0c0 b075a0 2ff6d0 a427f0 a1b390 a1fea0 a11b40 18d640 90ba30 1314d0 1314e0 962990 "
    "c15050 bd96f0 c00fc0 1a5670 1864b0 189a50 17e110 1e5970 121500 11ff28 209540 a9b980 98ccf0 2d4970 99f400 91dc30 "
    "2c7d80 c201a0 30e710 120108 351640 c35550 303840 30eeb0 30ef30 30eef0 1864e0 103e08 182900 1bbc70 141e60 278610 "
    "1828d0 1e62e0 af7fc0 304160 9d9c50 ab5840 329b00 920260 963450 af83c0 2727c0 9155d0 9ab6d0 342570 30e540 c74a20 "
    "1901c0 1db970 153de0 152220 13b810 11f988 957640 1ce940 30ee60 209a00 916620 29a0a0 aa3740 b29cb0 30ef70 30f720 "
    "31b790 313880 bd9ed0 207d80 a07c00 a64070 b269e0 b25bd0 342090 1872a0 141f20 13dec0 1523a0 13e2e0 32d1c0 c11c80 "
    "a9ba00 c18d20 2ff570 bc8b60 11f930 9b3560 a9dff0 914390 288580 a98cb0 34a6c0 207360 c18f20 129eb0 144bc0 2d4840 "
    "147020 2ca180 2c7d00 2c7cd0 188fb0 914430 bd95c0 341480 a37d50 32c5c0 9979f0 9634b0 978910 255e70 303e10 afb600 "
    "b0f500 c18ec0 18d450 2d4870 129b00 a9c650 984160 2d75e0 9ecf00 991d80 303d90 27da80 251860 2630f0 341090 183d30 "
    "a16300 a5ba90 bc8d30 bf6280 9b4440 9a7200 17a670 bf6270 30f190 2727b0 1a54c0 1a54e0 129e70 129e50 144860 101e98 "
    "11d640 153e10 185790 184530 141d90 153df0 1e62c0 13e2c0 140520 98f220 11f4f8 11f468 98f290 340bf0 a0bac0 aabed0 "
    "340b00 a6d2e0 18c120 9f4330 90ba50 255e60 355010 c10410 993860 27d650 922fb0 a00960 3042a0 304210 344250 c11ac0 "
    "996160 27d440 9b43b0 1bb4d0 13b680 98f410 103df0 303df0 2fd0e0 270500 988c60 a28610 31eb20 a099c0 904240 9937c0 "
    "190620 937180 120080 256140 303e50 b96680 aadad0 c0f040 3008e0 918780 9b3f60 a6d390 1888a0 129dd0 105070 103e80 "
    "23a380 142e00 1bb370 140500 1404f0 1a3820 141df0 141e00 153e00 141d80 1050d0 105090 1050c0 2ff500 a80cf0 99e0c0 "
    "a07fc0 a19210 a3f850 30fac0 1cea10 c18710 332fa0 1cebd0 1cec60 341260 905170 ab3820 a99200 afbad0 9b33f0 c68b80 "
    "341c90 a9c660 987a80 2562b0 9617b0 ab3b70 2704d0 bc8cf0 c18720 18d500 255e50 9b43d0 30e830 9a2a70 9a2a80 9b4670 "
    "19f4a0 1cdaa0 1db5f0 1a5660 1a55a0 141d60 2d59a0 333370 186430 18c140 a97c60 30fc10 30fdd0 32cbc0 1c02f0 a9c640 "
    "c13aa0 2ff520 a97c10 335370 3387d0 30f380 27d330 30ee30 34a5f0 c997a0 209820 303680 3385a0 30f550 c99790 1e53b0 "
    "1aa480 27cf50 1a6b00 17c2b0 17cf70 2b88c0 11d670 1ec100 1ec120 14aaa0 1ec110 153cd0 3395b0 3405e0 32cc10 30fe10 "
    "90b980 b25d90 147040 27ada0 2fc6e0 132100 304150 138c00 bc8c80 965e50 9193c0 ab8ef0 a10250 19fd30 19fd20 "
)
HOT_RANK = {int(h, 16): i for i, h in enumerate(HOT_MATCH.split())}


@dataclass(frozen=True)
class Module:
    ident: int
    name: str
    va: int
    text_lo: int
    text_hi: int
    data: bytes
    ctors: tuple[int, int] = (0, 0)

    @property
    def has_code(self):
        # Data modules reserve 0x80/0xC0 padding bytes without functions.
        return self.text_hi - self.text_lo > 0xC0


def resident_segments():
    """(address, bytes) for loadable segments of the resident executable."""
    elf = next(DISC.glob("SLES_*")).read_bytes()
    phoff, phnum = struct.unpack_from("<I", elf, 28)[0], struct.unpack_from("<H", elf, 44)[0]
    out = []
    for i in range(phnum):
        _, off, va, _, size = struct.unpack_from("<5I", elf, phoff + 32 * i)
        if size:
            out.append((va, elf[off:off + size]))
    return out


def overlays():
    """{MWo3 id: Module} for all OVER.AFS members."""
    afs = (DISC / "OVER.AFS").read_bytes()
    out = {}
    for m in range(struct.unpack_from("<I", afs, 4)[0]):
        off, size = struct.unpack_from("<II", afs, 8 + 8 * m)
        magic, ident, va, text, _data, _bss, c0, c1 = struct.unpack_from("<4s7I", afs, off)
        assert magic == b"MWo3", f"member {m} has no MWo3 header"
        name = afs[off + 32:off + 0x80].split(b"\0")[0].decode().removesuffix(".ovl")
        out[ident] = Module(ident, name, va, va + 0x80, min(va + 0x80 + text, va + size), afs[off:off + size], (c0, c1))
    return out


def resolve_modules(spec, code_only=True):
    """Sorted Module list from names, ids or aliases ('match', 'menu', 'all')."""
    all_ovls = overlays()
    by_name = {m.name: m for m in all_ovls.values()}
    if spec is None:
        items = MATCH
    elif isinstance(spec, str):
        items = [s.strip() for s in spec.split(",") if s.strip()]
    else:
        items = list(spec)
    chosen = {}
    for item in items:
        if item == "all":
            for m in all_ovls.values():
                if not code_only or m.has_code:
                    chosen[m.ident] = m
        elif item == "match":
            for ident in MATCH:
                m = all_ovls[ident]
                if not code_only or m.has_code:
                    chosen[m.ident] = m
        elif item == "menu":
            for name in MENU_MODULES:
                m = by_name[name]
                if not code_only or m.has_code:
                    chosen[m.ident] = m
        elif isinstance(item, Module):
            if not code_only or item.has_code:
                chosen[item.ident] = item
        elif isinstance(item, int) or (isinstance(item, str) and item.isdigit()):
            m = all_ovls[int(item)]
            if not code_only or m.has_code:
                chosen[m.ident] = m
        elif item in by_name:
            m = by_name[item]
            if not code_only or m.has_code:
                chosen[m.ident] = m
        else:
            raise ValueError(f"unknown module: {item!r}")
    return [chosen[k] for k in sorted(chosen)]


def segments(modules=MATCH):
    """(address, bytes) for the resident and requested modules to load into PS2 RAM."""
    out = resident_segments()
    mods = resolve_modules(modules, code_only=False)
    for m in mods:
        out.append((m.va, m.data))
    if modules == MATCH:
        assert len(out) == 1 + len(MATCH), "match modules missing from OVER.AFS"
    return out


class Code:
    def __init__(self, segs):
        self.segs = segs
        # Resident SLES-543.62 text; overlays declare their boundary in MWo3.
        self.text = [(va + 0x80, min(va + 0x80 + struct.unpack_from("<I", b, 12)[0], va + len(b))) if b[:4] == b"MWo3"
                     else (va, RESIDENT_HI) for va, b in segs]

    def executable(self, a):
        return not a & 3 and any(lo <= a < hi for lo, hi in self.text)

    def word(self, a):
        for va, b in self.segs:
            if va <= a < va + len(b) - 3:
                return struct.unpack_from("<I", b, a - va)[0]
        raise ValueError(f"address has no code {a:08x}")


def fn_name(mod_id, a):
    return f"f_{a:08x}" if mod_id == 0 else f"f_{mod_id}_{a:08x}"


def fields(w):
    return w >> 26, w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 6 & 31, w & 63


def simm(w):
    return (w & 0xFFFF) - (w >> 15 & 1) * 0x10000


def reg32(n):
    """32-bit register; $zero is the constant 0u."""
    return f"R({n})" if n else "0u"


def reg64(n, wmask):
    """64-bit register value: read r_hi only if analysis marks it wide."""
    if not n:
        return "0ull"
    return f"ee_r64(c, {n})" if (wmask & (1 << n)) else f"(u64)(s64)(s32)R({n})"


def write32(r, expr, nh_out):
    """Write an sx32 result: update r_hi only if a later use needs it."""
    if not r:
        return ""
    return f"ee_w32sx(c, {r}, {expr});" if (nh_out & (1 << r)) else f"R({r}) = (u32)({expr});"


def write64(r, expr, nh_out):
    """Write a 64-bit result: update r_hi only if a later use needs it."""
    if not r:
        return ""
    return f"ee_w64(c, {r}, {expr});" if (nh_out & (1 << r)) else f"R({r}) = (u32)({expr});"


def branch(pc, w, wmask=0xFFFFFFFE):
    """(condition, target, likely, link register) for a conditional branch, or None."""
    op, rs, rt, *_ = fields(w)
    t = pc + 4 + simm(w) * 4
    if op in (4, 20):
        if wmask & ((1 << rs) | (1 << rt)):
            return f"{reg64(rs, wmask)} == {reg64(rt, wmask)}", t, op == 20, 0
        return f"{reg32(rs)} == {reg32(rt)}", t, op == 20, 0
    if op in (5, 21):
        if wmask & ((1 << rs) | (1 << rt)):
            return f"{reg64(rs, wmask)} != {reg64(rt, wmask)}", t, op == 21, 0
        return f"{reg32(rs)} != {reg32(rt)}", t, op == 21, 0
    if op in (6, 22):
        c = f"(s64){reg64(rs, wmask)} <= 0" if (wmask & (1 << rs)) else f"(s32){reg32(rs)} <= 0"
        return c, t, op == 22, 0
    if op in (7, 23):
        c = f"(s64){reg64(rs, wmask)} > 0" if (wmask & (1 << rs)) else f"(s32){reg32(rs)} > 0"
        return c, t, op == 23, 0
    if op == 1 and rt in (0, 1, 2, 3, 16, 17, 18, 19):
        cmp = ">=" if rt & 1 else "<"
        c = f"(s64){reg64(rs, wmask)} {cmp} 0" if (wmask & (1 << rs)) else f"(s32){reg32(rs)} {cmp} 0"
        return c, t, bool(rt & 2), 31 if rt & 16 else 0
    if op == 17 and rs == 8 and rt < 4:
        return ("c->fcc" if rt & 1 else "!c->fcc"), t, bool(rt & 2), 0


BC = "xyzw"
VOPS = {0: "ADD", 1: "SUB", 2: "MADD", 3: "MSUB", 4: "MAX", 5: "MINI", 6: "MUL"}
VFULL = {0: "ADD", 1: "MADD", 2: "MUL", 3: "MAX", 4: "SUB", 5: "MSUB", 7: "MINI"}


def vu(w, wmask=0xFFFFFFFE, nh_out=0xFFFFFFFE):
    """VU0 macro-mode instructions. Return C, or None if unsupported."""
    _, rs, ft, fs, fd, fn = fields(w)
    if not rs & 16:
        if rs == 1: return f"ee_qmfc2(c, {ft}, {fs});" if ft else ""       # qmfc2
        if rs == 5: return f"ee_qmtc2(c, {fs}, {ft}, {int(bool(wmask & (1 << ft)))});" if fs else ""  # qmtc2
        if rs in (2, 6):
            v = (f"c->vu_int[{fs}]" if 0 < fs < 16 else
                 {16: "c->vu_status", 17: "c->vu_mac", 18: "c->clip", 20: "(c->vu_r | 0x3F800000u)",
                  21: "ee_bits(c->vi)", 22: "ee_bits(c->q)", 23: "c->vu_p"}.get(fs, "0u"))
            if rs == 2: return write32(ft, v, nh_out)
            value = reg32(ft)
            if 0 < fs < 16: return f"c->vu_int[{fs}] = {value} & 0xFFFFu;"
            if fs == 16: return f"c->vu_status = {value} & 0xFC0u;"
            if fs == 18: return f"c->clip = {value} & 0xFFFFFFu;"
            if fs == 20: return f"c->vu_r = {value} & 0x7FFFFFu;"
            if fs in (21, 22): return f"c->{'vi' if fs == 21 else 'q'} = ee_float({value});"
            return ""  # FBRST/TPC: no concurrently running VU0 to reset.
        return None
    dest = rs & 15                                     # x=8, y=4, z=2, w=1
    b = f"c->vf[{ft}][{fn & 3}]"
    d = f"c->vf[{fd}]" if fd else "c->vdummy"
    if fn < 28: return f"V_BC({VOPS[fn >> 2]}, {d}, {dest}, {fs}, {b});"
    if fn == 28: return f"V_BC(MUL, {d}, {dest}, {fs}, c->q);"
    scalar = {29: ("MAX", "c->vi"), 30: ("MUL", "c->vi"), 31: ("MINI", "c->vi"),
              33: ("MADD", "c->q"), 34: ("ADD", "c->vi"), 35: ("MADD", "c->vi"),
              36: ("SUB", "c->q"), 37: ("MSUB", "c->q"), 38: ("SUB", "c->vi"), 39: ("MSUB", "c->vi")}
    if fn in scalar:
        op, v = scalar[fn]
        return f"V_BC({op}, {d}, {dest}, {fs}, {v});"
    if fn == 32: return f"V_BC(ADD, {d}, {dest}, {fs}, c->q);"
    if 40 <= fn < 48 and fn != 46: return f"V_FULL({VFULL[fn - 40]}, {d}, {dest}, {fs}, {ft});"
    if fn == 46: return f"V_OPMSUB({d}, {fs}, {ft});"
    if fn < 60: return None
    op2, t = w & 3 | w >> 4 & 0x7C, f"c->vf[{ft}]" if ft else "c->vdummy"
    if op2 < 16: return f"V_BC({VOPS[op2 >> 2]}, c->vacc, {dest}, {fs}, {b});"
    if op2 < 20: return f"V_ITOF({t}, {dest}, {fs}, {(0, 4, 12, 15)[op2 & 3]});"
    if op2 < 24: return f"V_FTOI({t}, {dest}, {fs}, {(0, 4, 12, 15)[op2 & 3]});"
    if op2 < 28: return f"V_BC(MUL, c->vacc, {dest}, {fs}, {b});"
    if op2 == 31: return f"ee_clip(c, {fs}, {ft});"
    if op2 in (40, 41, 42, 44, 45): return f"V_FULL({VFULL[op2 - 40]}, c->vacc, {dest}, {fs}, {ft});"
    if op2 == 46: return f"V_OPMULA({fs}, {ft});"
    if op2 == 47 or op2 == 59: return ""               # vnop, vwaitq
    if op2 == 48: return f"V_MOVE({t}, {dest}, {fs});"
    if op2 == 49: return f"V_MR32({t}, {dest}, {fs});"
    fsf, ftf = w >> 21 & 3, w >> 23 & 3
    if op2 == 56: return f"c->q = ee_div(c->vf[{fs}][{fsf}], c->vf[{ft}][{ftf}]);"
    if op2 == 57: return f"c->q = ee_sqrt(c->vf[{ft}][{ftf}]);"
    if op2 == 58: return f"c->q = ee_div(c->vf[{fs}][{fsf}], ee_sqrt(c->vf[{ft}][{ftf}]));"
    return None


LOADS = {32: "s8", 33: "s16", 35: "s32", 36: "u8", 37: "u16", 39: "u32", 55: "u64"}
UNALIGNED = {26: (8, 1, 0), 27: (8, 0, 0), 34: (4, 1, 0), 38: (4, 0, 0),    # bytes, izquierda, escritura
             42: (4, 1, 1), 46: (4, 0, 1), 44: (8, 1, 1), 45: (8, 0, 1)}
STORES = {40: "u8", 41: "u16", 43: "u32", 63: "u64"}


def plain(w, pc=0, wmask=0xFFFFFFFE, nh_out=0xFFFFFFFE, hilo_wide=True, ram_base=0):
    """C for a non-branching instruction, or None if unsupported."""
    if w == 0: return ""
    op, rs, rt, rd, sa, fn = fields(w)
    S, T, i = reg32(rs), reg32(rt), simm(w)
    ea = f"{S} + {i}" if i else S
    ldm = "LD_RAM" if (ram_base & (1 << rs)) else "LD"
    stm = "ST_RAM" if (ram_base & (1 << rs)) else "ST"
    if op == 0:
        if fn == 0:  return write32(rd, f"{T} << {sa}", nh_out)
        if fn == 2:  return write32(rd, f"{T} >> {sa}", nh_out)
        if fn == 3:  return write32(rd, f"(u32)((s32){T} >> {sa})", nh_out)
        if fn == 4:  return write32(rd, f"{T} << ({S} & 31)", nh_out)
        if fn == 6:  return write32(rd, f"{T} >> ({S} & 31)", nh_out)
        if fn == 7:  return write32(rd, f"(u32)((s32){T} >> ({S} & 31))", nh_out)
        if fn in (32, 33): return write32(rd, f"{S} + {T}", nh_out)
        if fn in (34, 35): return write32(rd, f"{S} - {T}", nh_out)
        if fn in (36, 37, 38, 39):
            if wmask & ((1 << rs) | (1 << rt)):
                S6, T6 = reg64(rs, wmask), reg64(rt, wmask)
                e = f"{S6} & {T6}" if fn == 36 else f"{S6} | {T6}" if fn == 37 else f"{S6} ^ {T6}" if fn == 38 else f"~({S6} | {T6})"
                return write64(rd, e, nh_out)
            e = f"{S} & {T}" if fn == 36 else f"{S} | {T}" if fn == 37 else f"{S} ^ {T}" if fn == 38 else f"~({S} | {T})"
            return write32(rd, e, nh_out)
        if fn == 42:
            if wmask & ((1 << rs) | (1 << rt)):
                return write32(rd, f"(s64){reg64(rs, wmask)} < (s64){reg64(rt, wmask)}", nh_out)
            return write32(rd, f"(s32){S} < (s32){T}", nh_out)
        if fn == 43:
            if wmask & ((1 << rs) | (1 << rt)):
                return write32(rd, f"{reg64(rs, wmask)} < {reg64(rt, wmask)}", nh_out)
            return write32(rd, f"{S} < {T}", nh_out)
        if fn == 45:
            if rs == 0 and not (wmask & (1 << rt)): return write32(rd, T, nh_out)
            if rt == 0 and not (wmask & (1 << rs)): return write32(rd, S, nh_out)
            return write64(rd, f"{reg64(rs, wmask)} + {reg64(rt, wmask)}", nh_out)
        if fn == 47:
            return write64(rd, f"{reg64(rs, wmask)} - {reg64(rt, wmask)}", nh_out)
        if fn in (20, 22, 23, 56, 58, 59):
            T6 = reg64(rt, wmask)
            sh = {20: f"{T6} << ({S} & 63)", 22: f"{T6} >> ({S} & 63)", 23: f"(u64)((s64){T6} >> ({S} & 63))",
                  56: f"{T6} << {sa}", 58: f"{T6} >> {sa}", 59: f"(u64)((s64){T6} >> {sa})"}[fn]
            return write64(rd, sh, nh_out)
        if fn == 60: return write64(rd, f"(u64){T} << {sa + 32}", nh_out)
        if fn == 62:
            T6 = reg64(rt, wmask)
            return write32(rd, f"(u32)({T6} >> {sa + 32})", nh_out) if sa > 0 else write64(rd, f"{T6} >> 32", nh_out)
        if fn == 63:
            if not (wmask & (1 << rt)): return write32(rd, f"(u32)((s32){T} >> 31)", nh_out)
            return write32(rd, f"(u32)((s64){reg64(rt, wmask)} >> {sa + 32})", nh_out)
        if fn in (16, 18):
            src = "c->hi" if fn == 16 else "c->lo"
            return write64(rd, src, nh_out) if hilo_wide else write32(rd, f"(u32){src}", nh_out)
        if fn in (10, 11):
            cond = reg64(rt, wmask) if (wmask & (1 << rt)) else T
            mv = write64(rd, reg64(rs, wmask), nh_out) if (wmask & (1 << rs)) else write32(rd, S, nh_out)
            return f"if ({'!' if fn == 10 else ''}{cond}) {mv or ';'}"
        if fn == 12: return f"ee_syscall(c, 0x{pc:08x}u);"
        if fn == 15: return ""                         # sync
        if fn == 17: return f"c->hi = {reg64(rs, wmask)};"
        if fn == 19: return f"c->lo = {reg64(rs, wmask)};"
        if fn in (24, 25): return f"ee_mult(c, {rd}, {S}, {T}, {int(fn == 25)}, {int(bool(nh_out & (1 << rd)))});"
        if fn in (26, 27): return f"ee_div32(c, {S}, {T}, {int(fn == 27)});"
        return None
    if op == 16:
        if rs == 0: return write32(rt, f"c->cop0[{rd}]", nh_out)
        if rs == 4: return f"c->cop0[{rd}] = {T};"
        if rs == 16 and fn in (56, 57): return ""  # EI/DI: no host interrupts
    if op == 28:
        if fn in (26, 27):
            return (f"{{ u64 h = c->hi, l = c->lo; ee_div32(c, {S}, {T}, {fn & 1}); "
                    f"c->hi1 = c->hi; c->lo1 = c->lo; c->hi = h; c->lo = l; }}")
        if fn in (24, 25): return f"ee_mult1(c, {rd}, {S}, {T}, {int(fn == 25)}, {int(bool(nh_out & (1 << rd)))});"
        if fn in (16, 18):
            src = "c->hi1" if fn == 16 else "c->lo1"
            return write64(rd, src, nh_out) if hilo_wide else write32(rd, f"(u32){src}", nh_out)
        if fn in (17, 19): return f"c->{'hi' if fn == 17 else 'lo'}1 = {reg64(rs, wmask)};"
        if (fn, sa) in MMI:
            return f"ee_mmi(c, {rd}, {rs}, {rt}, {fn}, {sa}, {int(bool(wmask & (1 << rs)))}, {int(bool(wmask & (1 << rt)))});"
    if op == 28 and fn in (0, 1): return f"ee_madd(c, {rd}, {S}, {T}, {fn}, {int(bool(nh_out & (1 << rd)))});"
    if op == 28 and fn in (32, 33): return f"ee_madd1(c, {rd}, {S}, {T}, {fn & 1}, {int(bool(nh_out & (1 << rd)))});"
    if op in (8, 9): return write32(rt, f"{S} + {i}" if i else S, nh_out)
    if op in (24, 25):
        if rs == 0: return write32(rt, f"(u32)(s32){i}", nh_out)
        return write64(rt, f"{reg64(rs, wmask)} + (u64)(s64){i}", nh_out)
    if op == 10:
        if wmask & (1 << rs): return write32(rt, f"(s64){reg64(rs, wmask)} < {i}", nh_out)
        return write32(rt, f"(s32){S} < {i}", nh_out)
    if op == 11:
        if wmask & (1 << rs): return write32(rt, f"{reg64(rs, wmask)} < (u64)(s64){i}", nh_out)
        return write32(rt, f"{S} < (u32)(s32){i}", nh_out)
    if op == 12: return write32(rt, f"{S} & {w & 0xFFFF}u", nh_out)
    if op in (13, 14):
        ch = "|^"[op - 13]
        if wmask & (1 << rs): return write64(rt, f"{reg64(rs, wmask)} {ch} {w & 0xFFFF}u", nh_out)
        return write32(rt, f"{S} {ch} {w & 0xFFFF}u", nh_out)
    if op == 15: return write32(rt, f"{(w & 0xFFFF) << 16}u", nh_out)
    if op in LOADS:
        if op == 39: return write64(rt, f"(u64){ldm}(u32, {ea})", nh_out)
        if op == 55: return write64(rt, f"{ldm}(u64, {ea})", nh_out)
        ty = LOADS[op]
        expr = f"(u32)(s32){ldm}({ty}, {ea})" if ty[0] == "s" else f"{ldm}({ty}, {ea})"
        return write32(rt, expr, nh_out)
    if op in STORES:
        if op == 63: return f"{stm}(u64, {ea}, {reg64(rt, wmask)});"
        return f"{stm}({STORES[op]}, {ea}, {T});"
    if op in UNALIGNED:
        n, left, store = UNALIGNED[op]
        if not (rt or store): return ""
        if n == 4:
            return f"ee_unaligned32(c, {rt}, {ea}, {left}, {store}, {int(bool(nh_out & (1 << rt)))});"
        return f"ee_unaligned64(c, {rt}, {ea}, {left}, {store}, {int(bool(wmask & (1 << rt)))});"
    if op == 30: return f"ee_lq(c, ram, {rt}, {ea});"
    if op == 31: return f"ee_sq(c, ram, {rt}, {ea}, {int(bool(wmask & (1 << rt)))});"
    if op == 49: return f"c->f[{rt}] = {ldm}(float, {ea});"
    if op == 57: return f"{stm}(float, {ea}, c->f[{rt}]);"
    if op == 54:
        p = f"ram + (({ea}) & ~15u)" if (ram_base & (1 << rs)) else f"ee_ptr_r(c, ram, ({ea}) & ~15u)"
        return f"ee_copy128({f'c->vf[{rt}]' if rt else 'c->vdummy'}, {p});"
    if op == 62:
        p = f"ram + (({ea}) & ~15u)" if (ram_base & (1 << rs)) else f"ee_ptr_r(c, ram, ({ea}) & ~15u)"
        return f"ee_copy128({p}, c->vf[{rt}]);"
    if op == 51 or op == 47: return ""                 # pref, cache
    if op == 18: return vu(w, wmask, nh_out)
    if op == 17:
        ft, fs, fd = rt, rd, sa
        A, B, D = f"c->f[{fs}]", f"c->f[{ft}]", f"c->f[{fd}]"
        if rs == 0: return write32(rt, f"ee_bits({A})", nh_out)
        if rs == 4: return f"{A} = ee_float({T});"
        if rs == 20 and fn == 32: return f"{D} = (float)(s32)ee_bits({A});"
        if rs != 16: return None
        e = {0: f"ee_add({A}, {B})", 1: f"ee_sub({A}, {B})", 2: f"ee_mul({A}, {B})", 3: f"ee_div({A}, {B})", 4: f"ee_sqrt({B})",
             5: f"ee_float(ee_bits({A}) & 0x7FFFFFFFu)", 6: A, 7: f"ee_float(ee_bits({A}) ^ 0x80000000u)",
             22: f"ee_div({A}, ee_sqrt({B}))", 28: f"ee_float((u32)ee_mac_result(c->acc, c->acc_of, {A}, {B}, 0))", 29: f"ee_float((u32)ee_mac_result(c->acc, c->acc_of, {A}, {B}, 1))",
             40: f"ee_max({A}, {B})", 41: f"ee_min({A}, {B})", 36: f"ee_float((u32)ee_ftoi({A}))"}
        if fn in e: return f"{D} = {e[fn]};"
        acc = {24: f"ee_add_result({A}, {B})", 25: f"ee_add_result({A}, ee_float(ee_bits({B}) ^ 0x80000000u))",
               26: f"ee_mul_result({A}, {B})", 30: f"ee_mac_result(c->acc, c->acc_of, {A}, {B}, 0)",
               31: f"ee_mac_result(c->acc, c->acc_of, {A}, {B}, 1)"}
        if fn in acc: return f"ee_acc_set(c, {acc[fn]});"
        cmp = {48: "0", 50: f"{A} == {B}", 52: f"{A} < {B}", 54: f"{A} <= {B}"}
        if fn in cmp: return f"c->fcc = {cmp[fn]};"
    return None


def jump_table(code, pc, entry):
    """Targets of a switch `jr` (lui/addiu/addu/lw/jr), or [] if the pattern does not match."""
    try:
        _, rs, *_ = fields(code.word(pc))
        op, base, rt, *_ = fields(code.word(pc - 4))
        addop, x, y, dst, _, fn = fields(code.word(pc - 8))
    except ValueError:
        return []
    if (op, rt) != (35, rs) or (addop, dst, fn) != (0, base, 33):
        return []
    offset = simm(code.word(pc - 4))

    def targets(table):
        out = []
        try:
            while pc - 0x10000 <= (t := code.word(table + 4 * len(out))) < pc + 0x10000 and not t & 3:
                out.append(t)
        except ValueError:                             # not a table
            pass
        return out

    # The base may be loaded once at function entry, far from the jump.
    for a in range(pc - 8, min(pc - 48, max(entry - 4, pc - 0x2000)), -4):
        try:
            w = code.word(a)
        except ValueError:
            break
        op, rs, rt, *_ = fields(w)
        if rt not in (x, y): continue
        if op == 15 and (out := targets(((w & 0xFFFF) << 16) + offset)): return out
        if op == 9:
            for b in range(a - 4, a - 0x100, -4):
                try:
                    v = code.word(b)
                except ValueError:
                    break
                if v >> 26 == 15 and v >> 16 & 31 == rs:
                    if out := targets(((v & 0xFFFF) << 16) + simm(w) + offset): return out
                    break
    return []


def _insn_rw(w):
    """(reads, possible_writes, definite_writes) for GPR 1..31."""
    if w == 0: return 0, 0, 0
    op, rs, rt, rd, sa, fn = fields(w)
    if op == 0:
        if fn in (0, 2, 3, 56, 58, 59, 60, 62, 63): return (1 << rt) & ~1, (1 << rd) & ~1, (1 << rd) & ~1
        if fn in (4, 6, 7, 20, 22, 23, 32, 33, 34, 35, 36, 37, 38, 39, 42, 43, 45, 47):
            return ((1 << rs) | (1 << rt)) & ~1, (1 << rd) & ~1, (1 << rd) & ~1
        if fn in (10, 11): return ((1 << rs) | (1 << rt) | (1 << rd)) & ~1, (1 << rd) & ~1, 0
        if fn in (16, 18): return 0, (1 << rd) & ~1, (1 << rd) & ~1
        if fn in (17, 19): return (1 << rs) & ~1, 0, 0
        if fn in (24, 25): return ((1 << rs) | (1 << rt)) & ~1, (1 << rd) & ~1, (1 << rd) & ~1
        if fn in (26, 27): return ((1 << rs) | (1 << rt)) & ~1, 0, 0
        if fn == 8: return (1 << rs) & ~1, 0, 0
        if fn == 9: return (1 << rs) & ~1, (1 << rd) & ~1, (1 << rd) & ~1
        if fn == 12: return 0xFE, 0x0C, 0
        return 0, 0, 0
    if op == 1: return (1 << rs) & ~1, (1 << 31 if rt in (16, 17, 18, 19) else 0), 0
    if op == 3: return 0, 1 << 31, 1 << 31
    if op in (4, 5, 20, 21): return ((1 << rs) | (1 << rt)) & ~1, 0, 0
    if op in (6, 7, 22, 23): return (1 << rs) & ~1, 0, 0
    if op in (8, 9, 10, 11, 12, 13, 14, 24, 25): return (1 << rs) & ~1, (1 << rt) & ~1, (1 << rt) & ~1
    if op == 15: return 0, (1 << rt) & ~1, (1 << rt) & ~1
    if op in (16, 17):
        return ((1 << rt) & ~1 if rs == 4 else 0), ((1 << rt) & ~1 if rs == 0 else 0), ((1 << rt) & ~1 if rs == 0 else 0)
    if op == 18 and not (rs & 16):
        if rs in (1, 2): return 0, (1 << rt) & ~1, (1 << rt) & ~1
        if rs in (5, 6): return (1 << rt) & ~1, 0, 0
        return 0, 0, 0
    if op == 28:
        if fn in (0, 1, 24, 25, 32, 33): return ((1 << rs) | (1 << rt)) & ~1, (1 << rd) & ~1, (1 << rd) & ~1
        if fn in (26, 27): return ((1 << rs) | (1 << rt)) & ~1, 0, 0
        if fn in (16, 18): return 0, (1 << rd) & ~1, (1 << rd) & ~1
        if fn in (17, 19): return (1 << rs) & ~1, 0, 0
        if (fn, sa) in MMI:
            return ((1 << rs) | (1 << rt)) & ~1, (1 << rd) & ~1, (1 << rd) & ~1
        return 0, 0, 0
    if op in (32, 33, 35, 36, 37, 39, 55, 30): return (1 << rs) & ~1, (1 << rt) & ~1, (1 << rt) & ~1
    if op in (26, 27, 34, 38): return ((1 << rs) | (1 << rt)) & ~1, (1 << rt) & ~1, 0
    if op in (40, 41, 42, 43, 44, 45, 46, 63, 31): return ((1 << rs) | (1 << rt)) & ~1, 0, 0
    if op in (49, 57, 54, 62): return (1 << rs) & ~1, 0, 0
    return 0, 0, 0


def _step_wide(w, wmask, entry_wide, sp_saved, hilo_wide):
    """Conservative transition over possibly non-sx32 registers: (new_wmask, hi_reads, kill)."""
    if w == 0: return wmask, 0, 0
    op, rs, rt, rd, sa, fn = fields(w)
    if op == 0:
        if fn in (0, 2, 3, 4, 6, 7, 32, 33, 34, 35, 24, 25):
            return wmask & ~(1 << rd), 0, (1 << rd) & ~1
        if fn in (26, 27): return wmask, 0, 0
        if fn in (16, 18):
            if hilo_wide: return (wmask | (1 << rd)) & ~1, 0, (1 << rd) & ~1
            return wmask & ~(1 << rd), 0, (1 << rd) & ~1
        if fn in (17, 19): return wmask, wmask & (1 << rs), 0
        if fn in (42, 43):
            hr = wmask & ((1 << rs) | (1 << rt))
            return wmask & ~(1 << rd), hr, (1 << rd) & ~1
        if fn in (36, 37, 38, 39):
            hr = wmask & ((1 << rs) | (1 << rt))
            nm = (wmask | (1 << rd)) & ~1 if hr else wmask & ~(1 << rd)
            return nm, hr, (1 << rd) & ~1
        if fn == 45:
            if rs == 0:
                hr = wmask & (1 << rt)
                return ((wmask | (1 << rd)) & ~1 if hr else wmask & ~(1 << rd)), hr, (1 << rd) & ~1
            if rt == 0:
                hr = wmask & (1 << rs)
                return ((wmask | (1 << rd)) & ~1 if hr else wmask & ~(1 << rd)), hr, (1 << rd) & ~1
            return (wmask | (1 << rd)) & ~1, wmask & ((1 << rs) | (1 << rt)), (1 << rd) & ~1
        if fn == 47:
            return (wmask | (1 << rd)) & ~1, wmask & ((1 << rs) | (1 << rt)), (1 << rd) & ~1
        if fn in (10, 11):
            hr = wmask & ((1 << rs) | (1 << rt))
            nm = (wmask | (1 << rd)) & ~1 if (wmask & ((1 << rs) | (1 << rd))) else wmask & ~(1 << rd)
            return nm, hr, 0
        if fn in (20, 22, 23, 56, 58, 59):
            return (wmask | (1 << rd)) & ~1, wmask & (1 << rt), (1 << rd) & ~1
        if fn == 60: return (wmask | (1 << rd)) & ~1, 0, (1 << rd) & ~1
        if fn == 63: return wmask & ~(1 << rd), wmask & (1 << rt), (1 << rd) & ~1
        if fn == 62:
            nm = wmask & ~(1 << rd) if sa > 0 else (wmask | (1 << rd)) & ~1
            return nm, wmask & (1 << rt), (1 << rd) & ~1
        if fn == 9: return wmask & ~(1 << rd), 0, (1 << rd) & ~1
        return wmask, 0, 0
    if op == 1: return wmask, wmask & (1 << rs), 0
    if op == 3: return wmask & ~(1 << 31), 0, 1 << 31
    if op in (4, 5, 20, 21): return wmask, wmask & ((1 << rs) | (1 << rt)), 0
    if op in (6, 7, 22, 23): return wmask, wmask & (1 << rs), 0
    if op in (8, 9, 12, 15, 32, 33, 35, 36, 37):
        return wmask & ~(1 << rt), 0, (1 << rt) & ~1
    if op in (34, 38):  # lwl/lwr: preserve the previous high bit if k != 0 in lwr
        return wmask & ~(1 << rt), 0, 0
    if op in (10, 11): return wmask & ~(1 << rt), wmask & (1 << rs), (1 << rt) & ~1
    if op in (13, 14):
        hr = wmask & (1 << rs)
        return ((wmask | (1 << rt)) & ~1 if hr else wmask & ~(1 << rt)), hr, (1 << rt) & ~1
    if op in (24, 25):
        if rs == 0: return wmask & ~(1 << rt), 0, (1 << rt) & ~1
        return (wmask | (1 << rt)) & ~1, wmask & (1 << rs), (1 << rt) & ~1
    if op in (26, 27): return (wmask | (1 << rt)) & ~1, wmask & (1 << rt), 0
    if op == 39: return (wmask | (1 << rt)) & ~1, 0, (1 << rt) & ~1
    if op in (55, 30):
        if rs == 29 and (rt, simm(w)) in sp_saved:
            nm = (wmask | (1 << rt)) & ~1 if (entry_wide & (1 << rt)) else wmask & ~(1 << rt)
            return nm, 0, (1 << rt) & ~1
        return (wmask | (1 << rt)) & ~1, 0, (1 << rt) & ~1
    if op in (44, 45, 63, 31): return wmask, wmask & (1 << rt), 0
    if op in (16, 17) and rs == 0: return wmask & ~(1 << rt), 0, (1 << rt) & ~1
    if op == 18 and not (rs & 16):
        if rs == 1: return (wmask | (1 << rt)) & ~1, 0, (1 << rt) & ~1
        if rs == 2: return wmask & ~(1 << rt), 0, (1 << rt) & ~1
        if rs == 5: return wmask, wmask & (1 << rt), 0
    if op == 28:
        if fn in (0, 1, 24, 25, 32, 33): return wmask & ~(1 << rd), 0, (1 << rd) & ~1
        if fn in (16, 18):
            if hilo_wide: return (wmask | (1 << rd)) & ~1, 0, (1 << rd) & ~1
            return wmask & ~(1 << rd), 0, (1 << rd) & ~1
        if fn in (17, 19): return wmask, wmask & (1 << rs), 0
        if (fn, sa) in MMI:
            return (wmask | (1 << rd)) & ~1, wmask & ((1 << rs) | (1 << rt)), (1 << rd) & ~1
    return wmask, 0, 0


def _build_cfg(code, entry, unsupported, mod_id=0, starts=None):
    """Build a function control-flow graph without emitting C yet."""
    if starts is None:
        starts = STARTS
    todo, body, calls = [entry], {}, set()

    def slot_word(pc):
        if not code.executable(pc + 4):
            return None
        w = code.word(pc + 4)
        if plain(w, pc + 4) is None:
            unsupported.add(pc + 4)
            return None
        return w

    def target_info(t):
        if RESIDENT_LO <= t < RESIDENT_HI and not t & 3:
            calls.add((0, t))
            return (0, t)
        if mod_id > 0 and code.executable(t):
            calls.add((mod_id, t))
            return (mod_id, t)
        if t >= OVERLAY_BASE and not t & 3:
            calls.add((-1, t))
            return (-1, t)
        return None

    while todo:
        pc = todo.pop()
        if pc in body:
            continue
        if not code.executable(pc):
            body[pc] = ("trap",)
            continue
        w = code.word(pc)
        op, rs, *_, rd, _, fn = fields(w)
        br = branch(pc, w)
        if br:
            _, t, likely, link = br
            if link:                                   # bltzal and related instructions: absent from compiled code
                unsupported.add(pc)
                body[pc] = ("trap",)
                continue
            todo += [t, pc + 8]
            body[pc] = ("br", w, slot_word(pc), t, likely)
        elif op in (2, 3):
            t = pc + 4 & 0xF0000000 | (w & 0x3FFFFFF) << 2
            sw = slot_word(pc)
            if op == 3:
                todo.append(pc + 8)
                body[pc] = ("jal", w, sw, t, target_info(t))
            elif code.executable(t) and entry <= t < entry + 0x4000 and t > pc - 0x4000 and t not in starts:
                todo.append(t)
                body[pc] = ("j", w, sw, t)
            else:
                body[pc] = ("tail", w, sw, t, target_info(t))
        elif op == 0 and fn == 8 and rs == 31:
            body[pc] = ("ret", w, slot_word(pc))
        elif op == 0 and fn == 8 and (table := jump_table(code, pc, entry)):
            todo += table
            body[pc] = ("switch", w, slot_word(pc), rs, sorted(set(table)))
        elif op == 0 and fn in (8, 9):
            if fn == 9: todo.append(pc + 8)
            body[pc] = ("ind", w, slot_word(pc), rs, rd, fn == 9)
        else:
            if plain(w, pc) is None:
                unsupported.add(pc)
                body[pc] = ("trap",)
            else:
                body[pc] = ("plain", w)
                todo.append(pc + 4)
    return body, calls


def _sp_saved_slots(body):
    """Nonoverlapping $sp slots (rt, imm) where the function saves $s0..$s7/$fp/$ra using sd/sq."""
    stores, other = set(), set()
    for node in body.values():
        words = (node[1],) if node[0] == "plain" else (node[1], node[2]) if len(node) > 2 else ()
        for w in words:
            if not w: continue
            op, rs, rt, *_ = fields(w)
            if rs == 29 and op in (40, 41, 42, 43, 44, 45, 46, 63, 31):
                imm = simm(w)
                if op in (63, 31) and rt in (16, 17, 18, 19, 20, 21, 22, 23, 30, 31):
                    stores.add((rt, imm, op))
                else:
                    other.add(imm)
    by_imm = {}
    for rt, imm, op in stores:
        by_imm.setdefault(imm, []).append((rt, op))
    ok = set()
    for imm, items in by_imm.items():
        if len(items) != 1: continue
        rt, op = items[0]
        sz = 16 if op == 31 else 8
        if not any(imm <= o < imm + sz for o in other):
            ok.add((rt, imm))
    return ok


def _analyze_wide64(cfgs, indirect_keys=None):
    """Conservative interprocedural analysis (forward may_wide + backward need_hi).
    Return ({key: {pc: (w_in, w_slot_in, nh_out, nh_slot_out, nh_link_out)}}, hilo_wide)."""
    if indirect_keys is None:
        indirect_keys = set(cfgs)
    else:
        indirect_keys = set(indirect_keys) & set(cfgs)
    sp_saved = {}
    may_write = {}
    must_write = {}
    reads_in = {}
    callers = {k: set() for k in cfgs}
    ind_callers = set()
    mfhi_fns = set()
    preds_map = {}

    for k, (entry, body) in cfgs.items():
        sp_saved[k] = _sp_saved_slots(body)
        mw = 0
        preds = {pc: [] for pc in body}
        for pc, node in body.items():
            kind = node[0]
            words = (node[1],) if kind == "plain" else (node[1], node[2]) if len(node) > 2 else ()
            for w in words:
                if not w: continue
                mw |= _insn_rw(w)[1]
                op, _, _, _, _, fn = fields(w)
                if op in (0, 28) and fn in (16, 18): mfhi_fns.add(k)
            if kind == "plain":
                if pc + 4 in preds: preds[pc + 4].append(pc)
            elif kind == "br":
                for nxt in (node[3], pc + 8):
                    if nxt in preds: preds[nxt].append(pc)
            elif kind == "j":
                if node[3] in preds: preds[node[3]].append(pc)
            elif kind == "switch":
                for nxt in node[4]:
                    if nxt in preds: preds[nxt].append(pc)
            elif kind == "jal":
                if pc + 8 in preds: preds[pc + 8].append(pc)
                tk = node[4]
                if tk in callers: callers[tk].add(k)
                elif tk is not None: ind_callers.add(k)
            elif kind == "tail":
                tk = node[4]
                if tk in callers: callers[tk].add(k)
                elif tk is not None: ind_callers.add(k)
            elif kind == "ind":
                if node[5] and pc + 8 in preds: preds[pc + 8].append(pc)
                ind_callers.add(k)
        may_write[k] = mw & ~1
        preds_map[k] = preds

        # Registers k must overwrite on every path to return (local must_write)
        m_out = {pc: 0xFFFFFFFE for pc in body}
        wl = list(reversed(sorted(body)))
        in_wl = set(wl)
        while wl:
            pc = wl.pop(); in_wl.discard(pc)
            node = body[pc]
            kind = node[0]
            if kind == "trap": nm = 0xFFFFFFFE
            elif kind == "plain":
                _, _, kw1 = _insn_rw(node[1])
                nm = (m_out.get(pc + 4, 0) | kw1) & ~1
            elif kind == "br":
                _, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                mt, mf = m_out.get(node[3], 0), m_out.get(pc + 8, 0)
                nm = (((mt | kw2) & mf) if node[4] else ((mt & mf) | kw2)) & ~1
            elif kind == "j":
                _, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                nm = (m_out.get(node[3], 0) | kw2) & ~1
            elif kind == "switch":
                _, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                acc = 0xFFFFFFFE
                for nxt in node[4]: acc &= m_out.get(nxt, 0)
                nm = (acc | kw2) & ~1
            elif kind == "ret":
                _, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                nm = kw2 & ~1
            elif kind == "jal":
                _, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                nm = (m_out.get(pc + 8, 0) | kw2 | (1 << 31)) & ~1
            elif kind == "tail":
                _, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                nm = kw2 & ~1
            elif kind == "ind":
                _, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                lk = (1 << node[4]) if (node[5] and node[4]) else 0
                nm = ((m_out.get(pc + 8, 0) if node[5] else 0) | kw2 | lk) & ~1
            else:
                nm = 0
            if nm != m_out[pc]:
                m_out[pc] = nm
                for p in preds[pc]:
                    if p not in in_wl: wl.append(p); in_wl.add(p)
        must_write[k] = m_out.get(entry, 0) & ~1
        reads_in[k] = 0

    # Transitive closure of may_write (one pass over calls)
    dirty_rw = list(cfgs)
    in_rw = set(dirty_rw)
    while dirty_rw:
        k = dirty_rw.pop(); in_rw.discard(k)
        _, body = cfgs[k]
        mw = may_write[k]
        for node in body.values():
            if node[0] in ("jal", "tail"):
                tk = node[4]
                if tk in may_write: mw |= may_write[tk]
            elif node[0] == "ind":
                mw = 0xFFFFFFFE
        if mw != may_write[k]:
            may_write[k] = mw
            for c in callers[k]:
                if c not in in_rw: dirty_rw.append(c); in_rw.add(c)

    # Interprocedural reads_in liveness in rounds (converges in 2-4 passes without repeating the queue)
    ind_reads_in = 0
    dirty_ri = set(cfgs)
    while dirty_ri:
        cur = dirty_ri
        dirty_ri = set()
        new_ind_ri = ind_reads_in
        for k in cur:
            entry, body = cfgs[k]
            preds = preds_map[k]
            live = {pc: 0 for pc in body}
            wl = list(reversed(sorted(body)))
            in_wl = set(wl)
            while wl:
                pc = wl.pop(); in_wl.discard(pc)
                node = body[pc]
                kind = node[0]
                if kind == "trap": continue
                if kind == "plain":
                    r1, _, kw1 = _insn_rw(node[1])
                    nl = ((live.get(pc + 4, 0) & ~kw1) | r1) & ~1
                elif kind == "br":
                    r1, _, _ = _insn_rw(node[1])
                    r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                    if node[4]:
                        lt = (live.get(node[3], 0) & ~kw2) | r2
                        nl = (lt | live.get(pc + 8, 0) | r1) & ~1
                    else:
                        lt = ((live.get(node[3], 0) | live.get(pc + 8, 0)) & ~kw2) | r2
                        nl = (lt | r1) & ~1
                elif kind == "j":
                    r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                    nl = ((live.get(node[3], 0) & ~kw2) | r2) & ~1
                elif kind == "switch":
                    r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                    out = 0
                    for nxt in node[4]: out |= live.get(nxt, 0)
                    nl = (((out & ~kw2) | r2) | (1 << node[3])) & ~1
                elif kind == "ret":
                    r2, _, _ = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                    nl = r2 & ~1
                elif kind in ("jal", "tail"):
                    r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                    tk = node[4]
                    cr = reads_in[tk] if tk in reads_in else ind_reads_in
                    cmw = must_write[tk] if tk in must_write else 0
                    out = ((live.get(pc + 8, 0) & ~cmw) if kind == "jal" else 0) | cr
                    lk = (1 << 31) if kind == "jal" else 0
                    nl = (((out & ~kw2) | r2) & ~lk) & ~1
                elif kind == "ind":
                    r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                    out = (live.get(pc + 8, 0) if node[5] else 0) | ind_reads_in
                    lk = (1 << node[4]) if (node[5] and node[4]) else 0
                    nl = ((((out & ~kw2) | r2) & ~lk) | (1 << node[3])) & ~1
                else:
                    nl = 0
                if nl != live[pc]:
                    live[pc] = nl
                    for p in preds[pc]:
                        if p not in in_wl: wl.append(p); in_wl.add(p)
            ri = live.get(entry, 0)
            if (reads_in[k] | ri) != reads_in[k]:
                reads_in[k] |= ri
                dirty_ri |= callers[k]
                if k in indirect_keys:
                    new_ind_ri |= ri
        if new_ind_ri != ind_reads_in:
            ind_reads_in = new_ind_ri
            dirty_ri |= ind_callers

    # Phase 1: forward may_wide propagation (in rounds)
    entry_wide = {k: 0 for k in cfgs}
    exit_wide_new = {k: 0 for k in cfgs}
    ind_call_wide = 0
    ind_ret_wide = 0
    hilo_wide = False
    w_in_all = {}
    w_slot_all = {}

    dirty = set(cfgs)
    while dirty:
        cur = dirty
        dirty = set()
        new_ind_call = ind_call_wide
        new_ind_ret = ind_ret_wide
        for k in cur:
            entry, body = cfgs[k]
            ew = entry_wide[k]
            sp = sp_saved[k]
            w_in = {entry: ew}
            w_slot = {}
            wl = [entry]
            in_wl = {entry}
            ret_w = 0
            while wl:
                pc = wl.pop(); in_wl.discard(pc)
                if pc not in body: continue
                node = body[pc]
                kind = node[0]
                m = w_in[pc] & ~1
                if kind == "trap": continue
                if kind == "plain":
                    w = node[1]
                    op, rs, *_, fn = fields(w)
                    if op in (0, 28) and fn in (17, 19) and (m & (1 << rs)) and not hilo_wide:
                        hilo_wide = True
                        dirty |= mfhi_fns
                    m2, _, _ = _step_wide(w, m, ew, sp, hilo_wide)
                    nxt = pc + 4
                    old = w_in.get(nxt)
                    if old is None or (old | m2) != old:
                        w_in[nxt] = (old or 0) | m2
                        if nxt not in in_wl: wl.append(nxt); in_wl.add(nxt)
                elif kind == "br":
                    _, w, sw, t, likely = node
                    w_slot[pc] = m
                    if sw:
                        op, rs, *_, fn = fields(sw)
                        if op in (0, 28) and fn in (17, 19) and (m & (1 << rs)) and not hilo_wide:
                            hilo_wide = True
                            dirty |= mfhi_fns
                        m_sl, _, _ = _step_wide(sw, m, ew, sp, hilo_wide)
                    else:
                        m_sl = m
                    for nxt, nm in ((t, m_sl), (pc + 8, m if likely else m_sl)):
                        old = w_in.get(nxt)
                        if old is None or (old | nm) != old:
                            w_in[nxt] = (old or 0) | nm
                            if nxt not in in_wl: wl.append(nxt); in_wl.add(nxt)
                elif kind in ("j", "switch"):
                    sw = node[2]
                    w_slot[pc] = m
                    m_sl = _step_wide(sw, m, ew, sp, hilo_wide)[0] if sw else m
                    targets = (node[3],) if kind == "j" else node[4]
                    for nxt in targets:
                        old = w_in.get(nxt)
                        if old is None or (old | m_sl) != old:
                            w_in[nxt] = (old or 0) | m_sl
                            if nxt not in in_wl: wl.append(nxt); in_wl.add(nxt)
                elif kind == "ret":
                    sw = node[2]
                    w_slot[pc] = m
                    m_sl = _step_wide(sw, m, ew, sp, hilo_wide)[0] if sw else m
                    ret_w |= m_sl
                elif kind in ("jal", "tail", "ind"):
                    sw = node[2]
                    if kind == "jal": m_lk = m & ~(1 << 31)
                    elif kind == "ind" and node[5] and node[4]: m_lk = m & ~(1 << node[4])
                    else: m_lk = m
                    w_slot[pc] = m_lk
                    m_sl = _step_wide(sw, m_lk, ew, sp, hilo_wide)[0] if sw else m_lk
                    tk = node[4] if kind in ("jal", "tail") else None
                    if tk in cfgs:
                        prop = m_sl & reads_in[tk]
                        if (entry_wide[tk] | prop) != entry_wide[tk]:
                            entry_wide[tk] |= prop
                            dirty.add(tk)
                        m_after = (m_sl & ~must_write[tk]) | exit_wide_new[tk]
                    else:
                        new_ind_call |= m_sl
                        m_after = m_sl | ind_ret_wide
                    if kind == "jal" or (kind == "ind" and node[5]):
                        nxt = pc + 8
                        old = w_in.get(nxt)
                        if old is None or (old | m_after) != old:
                            w_in[nxt] = (old or 0) | m_after
                            if nxt not in in_wl: wl.append(nxt); in_wl.add(nxt)
                    else:
                        ret_w |= m_after
            w_in_all[k] = w_in
            w_slot_all[k] = w_slot
            new_ex = ret_w & may_write[k]
            if (exit_wide_new[k] | new_ex) != exit_wide_new[k]:
                exit_wide_new[k] |= new_ex
                dirty |= callers[k]
                if k in indirect_keys:
                    new_ind_ret |= new_ex
        if new_ind_call != ind_call_wide:
            ind_call_wide = new_ind_call
            for g in indirect_keys:
                prop = ind_call_wide & reads_in[g]
                if (entry_wide[g] | prop) != entry_wide[g]:
                    entry_wide[g] |= prop
                    dirty.add(g)
        if new_ind_ret != ind_ret_wide:
            ind_ret_wide = new_ind_ret
            dirty |= ind_callers

    # Phase 2: backward need_hi propagation (bounded by may_wide; sx32 -> need_hi edges materialize r_hi)
    exit_need = {k: 0 for k in cfgs}
    entry_need = {k: 0 for k in cfgs}
    ind_need_out = 0
    ind_need_in = 0
    result = {}

    dirty = set(cfgs)
    while dirty:
        cur = dirty
        dirty = set()
        new_ind_out = ind_need_out
        new_ind_in = ind_need_in
        for k in cur:
            entry, body = cfgs[k]
            ew = entry_wide[k]
            sp = sp_saved[k]
            w_in = w_in_all[k]
            w_slot = w_slot_all[k]
            preds = preds_map[k]
            nh_in = {pc: 0 for pc in body}
            wl = list(reversed(sorted(body)))
            in_wl = set(wl)
            while wl:
                pc = wl.pop(); in_wl.discard(pc)
                node = body[pc]
                kind = node[0]
                m = w_in.get(pc, 0) & ~1
                if kind == "trap": continue
                if kind == "plain":
                    nh_out = nh_in.get(pc + 4, 0)
                    _, hr, kill = _step_wide(node[1], m, ew, sp, hilo_wide)
                    nb = (((nh_out & ~kill) | hr) & m) & ~1
                elif kind == "br":
                    _, w, sw, t, likely = node
                    m_sl = w_slot.get(pc, m)
                    _, hr_br, _ = _step_wide(w, m, ew, sp, hilo_wide)
                    nh_t, nh_f = nh_in.get(t, 0), nh_in.get(pc + 8, 0)
                    nh_slot_out = nh_t if likely else (nh_t | nh_f)
                    if sw:
                        _, hr_sl, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide)
                        nh_before_sl = (((nh_slot_out & ~kill_sl) | hr_sl) & m_sl) & ~1
                    else:
                        nh_before_sl = nh_slot_out & m_sl
                    nb = (((nh_before_sl | (nh_f if likely else 0)) | hr_br) & m) & ~1
                elif kind == "j":
                    sw = node[2]
                    m_sl = w_slot.get(pc, m)
                    nh_slot_out = nh_in.get(node[3], 0)
                    if sw:
                        _, hr_sl, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide)
                        nb = (((nh_slot_out & ~kill_sl) | hr_sl) & m) & ~1
                    else:
                        nb = (nh_slot_out & m) & ~1
                elif kind == "switch":
                    sw = node[2]
                    m_sl = w_slot.get(pc, m)
                    nh_slot_out = 0
                    for nxt in node[4]: nh_slot_out |= nh_in.get(nxt, 0)
                    if sw:
                        _, hr_sl, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide)
                        nb = (((nh_slot_out & ~kill_sl) | hr_sl) & m) & ~1
                    else:
                        nb = (nh_slot_out & m) & ~1
                elif kind == "ret":
                    sw = node[2]
                    m_sl = w_slot.get(pc, m)
                    nh_slot_out = exit_need[k]
                    if sw:
                        _, hr_sl, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide)
                        nb = (((nh_slot_out & ~kill_sl) | hr_sl) & m) & ~1
                    else:
                        nb = (nh_slot_out & m) & ~1
                elif kind in ("jal", "tail", "ind"):
                    sw = node[2]
                    m_sl = w_slot.get(pc, m)
                    has_ret = (kind == "jal") or (kind == "ind" and node[5])
                    nh_after = nh_in.get(pc + 8, 0) if has_ret else exit_need[k]
                    tk = node[4] if kind in ("jal", "tail") else None
                    if tk in cfgs:
                        prop_ex = nh_after & may_write[tk]
                        if (exit_need[tk] | prop_ex) != exit_need[tk]:
                            exit_need[tk] |= prop_ex
                            dirty.add(tk)
                        nh_slot_out = (nh_after & ~must_write[tk]) | entry_need[tk]
                    else:
                        new_ind_out |= nh_after
                        nh_slot_out = nh_after | ind_need_in
                    if sw:
                        _, hr_sl, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide)
                        nh_before_sl = (((nh_slot_out & ~kill_sl) | hr_sl) & m_sl) & ~1
                    else:
                        nh_before_sl = nh_slot_out & m_sl
                    link_reg = 31 if kind == "jal" else (node[4] if (kind == "ind" and node[5] and node[4]) else 0)
                    nb = ((nh_before_sl & ~(1 << link_reg)) & m) & ~1 if link_reg else (nh_before_sl & m) & ~1
                if nb != nh_in[pc]:
                    nh_in[pc] = nb
                    for p in preds[pc]:
                        if p not in in_wl: wl.append(p); in_wl.add(p)
            result[k] = nh_in
            ne = (nh_in.get(entry, 0) & ew) & ~1
            if (entry_need[k] | ne) != entry_need[k]:
                entry_need[k] |= ne
                dirty |= callers[k]
                if k in indirect_keys:
                    new_ind_in |= ne
        if new_ind_out != ind_need_out:
            ind_need_out = new_ind_out
            for g in indirect_keys:
                prop_ex = ind_need_out & may_write[g]
                if (exit_need[g] | prop_ex) != exit_need[g]:
                    exit_need[g] |= prop_ex
                    dirty.add(g)
        if new_ind_in != ind_need_in:
            ind_need_in = new_ind_in
            dirty |= ind_callers

    # Pack exact read/write masks and sx32 -> need_hi edge materialization per instruction
    packed = {}
    for k, (entry, body) in cfgs.items():
        ew = entry_wide[k]
        sp = sp_saved[k]
        w_in = w_in_all[k]
        w_slot = w_slot_all[k]
        nh_in = result[k]
        fn_res = {}
        for pc, node in body.items():
            kind = node[0]
            m = w_in.get(pc, 0) & ~1
            if kind == "trap":
                fn_res[pc] = (m, m, 0, 0, 0, 0, 0)
            elif kind == "plain":
                m_out, _, kill = _step_wide(node[1], m, ew, sp, hilo_wide)
                nh_out = nh_in.get(pc + 4, 0)
                # If the instruction writes d as sx32 and nh_out requests d, ee_w32sx covers it; materialize other sx32 regs afterward
                mat = (nh_out & ~m_out & ~kill) & ~1
                fn_res[pc] = (m, m, nh_out, 0, 0, mat, 0)
            elif kind == "br":
                _, _, sw, t, likely = node
                m_sl = w_slot.get(pc, m)
                m_after_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide)[0] if sw else m_sl
                nh_t, nh_f = nh_in.get(t, 0), nh_in.get(pc + 8, 0)
                nh_sl = nh_t if likely else (nh_t | nh_f)
                kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide)[2] if sw else 0
                mat_t = (nh_t & ~m_after_sl & ~kill_sl) & ~1
                mat_f = (nh_f & ~m) & ~1 if likely else (nh_f & ~m_after_sl & ~kill_sl) & ~1
                fn_res[pc] = (m, m_sl, 0, nh_sl, 0, mat_t, mat_f)
            elif kind == "j":
                sw = node[2]
                m_sl = w_slot.get(pc, m)
                m_after_sl, _, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide) if sw else (m_sl, 0, 0)
                nh_sl = nh_in.get(node[3], 0)
                mat_t = (nh_sl & ~m_after_sl & ~kill_sl) & ~1
                fn_res[pc] = (m, m_sl, 0, nh_sl, 0, mat_t, 0)
            elif kind == "switch":
                sw = node[2]
                m_sl = w_slot.get(pc, m)
                m_after_sl, _, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide) if sw else (m_sl, 0, 0)
                nh_sl = 0
                for nxt in node[4]: nh_sl |= nh_in.get(nxt, 0)
                mat_t = (nh_sl & ~m_after_sl & ~kill_sl) & ~1
                fn_res[pc] = (m, m_sl, 0, nh_sl, 0, mat_t, 0)
            elif kind == "ret":
                sw = node[2]
                m_sl = w_slot.get(pc, m)
                m_after_sl, _, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide) if sw else (m_sl, 0, 0)
                nh_sl = exit_need[k]
                mat_t = (nh_sl & ~m_after_sl & ~kill_sl) & ~1
                fn_res[pc] = (m, m_sl, 0, nh_sl, 0, mat_t, 0)
            elif kind in ("jal", "tail", "ind"):
                sw = node[2]
                m_sl = w_slot.get(pc, m)
                m_after_sl, _, kill_sl = _step_wide(sw, m_sl, ew, sp, hilo_wide) if sw else (m_sl, 0, 0)
                has_ret = (kind == "jal") or (kind == "ind" and node[5])
                nh_after = nh_in.get(pc + 8, 0) if has_ret else exit_need[k]
                tk = node[4] if kind in ("jal", "tail") else None
                need_call = entry_need[tk] if tk in cfgs else ind_need_in
                nh_sl = ((nh_after & ~must_write[tk]) if tk in cfgs else nh_after) | need_call
                mat_call = (nh_sl & ~m_after_sl & ~kill_sl) & ~1
                link_reg = 31 if kind == "jal" else (node[4] if (kind == "ind" and node[5] and node[4]) else 0)
                # If the slot does not overwrite link_reg and the target needs it, ee_w32sx covers it
                nh_lk = (nh_sl & ~kill_sl) & ~1 if link_reg else 0
                if link_reg: mat_call &= ~(1 << link_reg)
                fn_res[pc] = (m, m_sl, 0, nh_sl, nh_lk, mat_call, 0)
        packed[k] = fn_res

    return packed, hilo_wide, entry_wide


def _mat_sx(mask):
    """Materialize r_hi = sign(r) for sx32 registers crossing an edge to a 64-bit use."""
    if not mask:
        return ""
    return " ".join(f"c->r_hi[{r}] = (u32)((s32)R({r}) >> 31);" for r in range(1, 32) if mask & (1 << r))


def _is_pure_alu(w):
    """Return the destination register (>0) if the instruction only writes one GPR with no side effects."""
    if w == 0:
        return 0
    op, rs, rt, rd, sa, fn = fields(w)
    if op == 0:
        if fn in (0, 2, 3, 4, 6, 7, 16, 18, 20, 22, 23, 32, 33, 34, 35, 36, 37, 38, 39,
                  42, 43, 45, 47, 56, 58, 59, 60, 62, 63):
            return rd
        return 0
    if op in (8, 9, 10, 11, 12, 13, 14, 15, 24, 25):
        return rt
    return 0


def _find_dma_fns(cfgs):
    """Functions reachable from the DMA handler (0x145020), whose stack at 0x1FE0000 is compared."""
    dma = set()
    todo = [(0, 0x145020)] if (0, 0x145020) in cfgs else []
    while todo:
        k = todo.pop()
        if k in dma or k not in cfgs:
            continue
        dma.add(k)
        for node in cfgs[k][1].values():
            if node[0] in ("jal", "tail") and node[4] in cfgs and node[4] not in dma:
                todo.append(node[4])
    return dma


def _analyze_opt(cfgs, masks_map, entry_wide):
    """Conservative size optimization analysis:
    - Pure prologue/epilogue saves/restores on $sp ($ra and $s0..$s7/$fp).
    - Functions that never read $ra except in jr $ra (to omit R(31) = retaddr).
    - Base registers always in RAM (unmodified $sp and $gp).
    - Intraprocedural liveness to eliminate dead ALU writes."""
    dma_fns = _find_dma_fns(cfgs)
    opt_info = {}  # k -> (drop_ra_slots, local_s_slots, ram_base, dead_pcs)
    reads_ra = {}
    tail_callers = {k: set() for k in cfgs}

    for k, (entry, body) in cfgs.items():
        # Predecessors and tracking of writes to $gp/$sp
        preds = {pc: [] for pc in body}
        writes_gp = False
        sp_mods = []  # (pc, is_slot, imm)
        for pc, node in body.items():
            kind = node[0]
            if kind == "plain":
                if pc + 4 in preds: preds[pc + 4].append(pc)
            elif kind == "br":
                for nxt in (node[3], pc + 8):
                    if nxt in preds: preds[nxt].append(pc)
            elif kind == "j":
                if node[3] in preds: preds[node[3]].append(pc)
            elif kind == "switch":
                for nxt in node[4]:
                    if nxt in preds: preds[nxt].append(pc)
            elif kind == "jal":
                if pc + 8 in preds: preds[pc + 8].append(pc)
            elif kind == "tail":
                if node[4] in tail_callers: tail_callers[node[4]].add(k)
            elif kind == "ind":
                if node[5] and pc + 8 in preds: preds[pc + 8].append(pc)
            words = [(node[1], False)] if kind == "plain" else ([(node[1], False)] + ([(node[2], True)] if node[2] else [])) if len(node) > 2 else []
            for w, is_sl in words:
                if not w: continue
                _, mw, _ = _insn_rw(w)
                if mw & (1 << 28): writes_gp = True
                if mw & (1 << 29):
                    op, rs, rt, *_ = fields(w)
                    if op in (8, 9) and rs == 29 and rt == 29:
                        sp_mods.append((pc, is_sl, simm(w)))
                    else:
                        sp_mods.append((pc, is_sl, None))

        # $sp always points to RAM (0x1FE0000 or 0x1FFF000); so does $gp if the function leaves it unchanged.
        ram_base = (1 << 29) | (0 if writes_gp else (1 << 28))

        # 1. Conservative recognition of pure $sp prologue/epilogue (outside DMA_HANDLER)
        drop_ra = set()
        local_s = {}
        if k not in dma_fns and masks_map is not None:
            # Walk the linear entry block up to the first jump/branch or label with >1 predecessors.
            pro_words = []  # (pc, is_slot, w)
            cur = entry
            seen_pro = set()
            while cur in body and cur not in seen_pro:
                if cur != entry and len(preds[cur]) != 1:
                    break
                seen_pro.add(cur)
                node = body[cur]
                kind = node[0]
                if kind == "plain":
                    pro_words.append((cur, False, node[1]))
                    cur += 4
                elif kind in ("jal", "j") or (kind == "br" and not node[4]):
                    # The delay slot of jal/j/non-likely branches always executes on entry.
                    if node[2]:
                        pro_words.append((cur, True, node[2]))
                    break
                else:
                    break

            allocs = [(pc, is_sl, imm) for pc, is_sl, imm in sp_mods if imm is not None and imm < 0]
            bad_sp = any(imm is None for _, _, imm in sp_mods)
            frame_sz = 0
            alloc_site = None
            if not bad_sp and len(allocs) == 1:
                a_pc, a_sl, a_imm = allocs[0]
                if any(pc == a_pc and sl == a_sl for pc, sl, _ in pro_words):
                    frame_sz = -a_imm
                    alloc_site = (a_pc, a_sl)
                    # Any other $sp modification must be exactly +frame_sz in an epilogue (ret/tail or immediately before).
                    for pc, is_sl, imm in sp_mods:
                        if (pc, is_sl) == alloc_site:
                            continue
                        if imm != frame_sz:
                            frame_sz = 0
                            break
                        if not (body[pc][0] in ("ret", "tail") or (body[pc][0] == "plain" and body.get(pc + 4, ("",))[0] in ("ret", "tail"))):
                            frame_sz = 0
                            break

            if frame_sz > 0:
                # Collect sd/sq of $s0..$s7/$fp/$ra after the $sp adjustment in the entry block.
                after_alloc = False
                cand = {}  # (rt, imm) -> (op, store_site)
                for pc, is_sl, w in pro_words:
                    if (pc, is_sl) == alloc_site:
                        after_alloc = True
                        continue
                    if not after_alloc or not w:
                        continue
                    op, rs, rt, *_ = fields(w)
                    if rs == 29 and op in (63, 31) and rt in (16, 17, 18, 19, 20, 21, 22, 23, 30, 31):
                        imm = simm(w)
                        if 0 <= imm < frame_sz and (rt, imm) not in cand:
                            cand[(rt, imm)] = (op, (pc, is_sl))

                if cand:
                    # Check that no other access or pointer from $sp overlaps candidate slots.
                    sp_addrs = []
                    bad_sp_arith = False
                    sp_writes_other = []  # (imm, sz, site, rt, op)
                    sp_reads_other = []   # (imm, sz, site, rt, op)
                    fn_masks = masks_map[k]
                    wide_written = 0
                    qhi_written = 0
                    ew_k = entry_wide[k]
                    for pc, node in body.items():
                        kind = node[0]
                        m, m_sl, nh_out, nh_sl, nh_lk, mat_a, mat_b = fn_masks[pc]
                        wide_written |= mat_a | mat_b
                        pairs = [(node[1], False, nh_out)] if kind == "plain" else (
                            ([(node[1], False, 0)] if len(node) > 1 and isinstance(node[1], int) else []) +
                            ([(node[2], True, nh_sl)] if len(node) > 2 and node[2] else [])
                        )
                        for w, is_sl, nh in pairs:
                            if not w: continue
                            op, rs, rt, rd, sa, fn = fields(w)
                            # Does it write any register r_hi or r_qhi?
                            _, mw, _ = _insn_rw(w)
                            if op in (30, 55) and rs == 29 and (rt, simm(w)) in cand:
                                pass  # the candidate restore itself does not invalidate the register
                            else:
                                if mw & nh: wide_written |= (mw & nh)
                                if op in (26, 27): wide_written |= (1 << rt)
                                elif op == 30: wide_written |= (1 << rt); qhi_written |= (1 << rt)
                                elif op == 18 and not (rs & 16) and rs == 1:
                                    wide_written |= (1 << rt); qhi_written |= (1 << rt)
                                elif op == 28 and (fn, sa) in MMI:
                                    wide_written |= (1 << rd); qhi_written |= (1 << rd)
                            # Accesses or address calculations based on $sp
                            if rs == 29 and op in (40, 41, 42, 43, 44, 45, 46, 63, 31, 57, 62):
                                sz = 16 if op in (31, 62) else 8 if op in (44, 45, 63) else 4 if op in (42, 43, 46, 57) else 2 if op == 41 else 1
                                sp_writes_other.append((simm(w), sz, (pc, is_sl), rt, op))
                            elif rs == 29 and op in (32, 33, 34, 35, 36, 37, 38, 39, 55, 30, 49, 54):
                                sz = 16 if op in (30, 54) else 8 if op in (26, 27, 55) else 4 if op in (34, 35, 38, 39, 49) else 2 if op in (33, 37) else 1
                                sp_reads_other.append((simm(w), sz, (pc, is_sl), rt, op))
                            elif rs == 29 and op in (8, 9, 24, 25) and rt != 29:
                                sp_addrs.append(simm(w))
                            elif op == 0 and fn in (32, 33, 34, 35, 45, 47) and (rs == 29 or rt == 29) and rd != 29:
                                bad_sp_arith = True

                    for (rt, imm), (sop, ssite) in cand.items():
                        sz = 16 if sop == 31 else 8
                        # No $sp-derived pointer may point inside [imm, imm + sz).
                        if bad_sp_arith or any(imm <= off < imm + sz for off in sp_addrs):
                            continue
                        # Ninguna otra escritura a $sp puede solapar [imm, imm + sz).
                        if any(site != ssite and o < imm + sz and o + osz > imm for o, osz, site, _, _ in sp_writes_other):
                            continue
                        # Any overlapping $sp read must be the exact ld/lq with the same register, offset and size.
                        want_lop = 30 if sop == 31 else 55
                        if any(o < imm + sz and o + osz > imm and (o != imm or r2 != rt or lop != want_lop)
                               for o, osz, _, r2, lop in sp_reads_other):
                            continue
                        if rt == 31:
                            drop_ra.add((31, imm))
                        elif not (qhi_written & (1 << rt)):
                            # Mode 1: 32 bits only (r_hi and r_qhi unchanged); mode 2: 64 bits (r_qhi unchanged).
                            mode = 2 if ((ew_k | wide_written) & (1 << rt)) else 1
                            local_s[(rt, imm)] = (rt, mode)

        # 2. Does this function read $ra (r31) outside jr $ra and candidate sd $ra instructions?
        ra_read = (k in dma_fns)
        if not ra_read:
            for pc, node in body.items():
                kind = node[0]
                if kind == "ind" and not node[5]:
                    ra_read = True
                    break
                if kind == "tail" and node[4] not in cfgs:
                    ra_read = True
                    break
                words = (node[1],) if kind == "plain" else (
                    ((node[1],) if kind in ("br", "switch", "ind") else ()) + ((node[2],) if len(node) > 2 and node[2] else ())
                )
                for w in words:
                    if not w: continue
                    op, rs, rt, *_ = fields(w)
                    if op == 63 and rs == 29 and rt == 31 and (31, simm(w)) in drop_ra:
                        continue
                    if op == 55 and rs == 29 and rt == 31 and (31, simm(w)) in drop_ra:
                        continue
                    r_m, _, _ = _insn_rw(w)
                    if r_m & (1 << 31):
                        ra_read = True
                        break
                if ra_read:
                    break
        if ra_read:
            drop_ra.clear()
        reads_ra[k] = ra_read

        # 3. Conservative intraprocedural liveness (all GPRs live at calls/returns/traps) to eliminate dead ALU writes
        live_in = {pc: 0 for pc in body}
        wl = list(reversed(sorted(body)))
        in_wl = set(wl)
        while wl:
            pc = wl.pop(); in_wl.discard(pc)
            node = body[pc]
            kind = node[0]
            if kind in ("trap", "ret", "tail"):
                out = 0xFFFFFFFE
                sw = node[2] if len(node) > 2 else None
                if sw:
                    r2, _, kw2 = _insn_rw(sw)
                    nl = ((out & ~kw2) | r2) & ~1
                else:
                    nl = out
            elif kind == "plain":
                r1, _, kw1 = _insn_rw(node[1])
                nl = ((live_in.get(pc + 4, 0xFFFFFFFE) & ~kw1) | r1) & ~1
            elif kind == "br":
                r1, _, _ = _insn_rw(node[1])
                r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                if node[4]:
                    lt = (live_in.get(node[3], 0xFFFFFFFE) & ~kw2) | r2
                    nl = (lt | live_in.get(pc + 8, 0xFFFFFFFE) | r1) & ~1
                else:
                    lt = ((live_in.get(node[3], 0xFFFFFFFE) | live_in.get(pc + 8, 0xFFFFFFFE)) & ~kw2) | r2
                    nl = (lt | r1) & ~1
            elif kind == "j":
                r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                nl = ((live_in.get(node[3], 0xFFFFFFFE) & ~kw2) | r2) & ~1
            elif kind == "switch":
                r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                out = 0
                for nxt in node[4]: out |= live_in.get(nxt, 0xFFFFFFFE)
                nl = (((out & ~kw2) | r2) | (1 << node[3])) & ~1
            elif kind in ("jal", "ind"):
                out = 0xFFFFFFFE
                r2, _, kw2 = _insn_rw(node[2]) if node[2] else (0, 0, 0)
                lk = (1 << 31) if kind == "jal" else ((1 << node[4]) if (node[5] and node[4]) else 0)
                rs_m = (1 << node[3]) if kind == "ind" else 0
                nl = ((((out & ~kw2) | r2) & ~lk) | rs_m) & ~1
            else:
                nl = 0xFFFFFFFE
            if nl != live_in[pc]:
                live_in[pc] = nl
                for p in preds[pc]:
                    if p not in in_wl: wl.append(p); in_wl.add(p)

        dead_pcs = set()
        for pc, node in body.items():
            if node[0] == "plain":
                dst = _is_pure_alu(node[1])
                if dst and not (live_in.get(pc + 4, 0xFFFFFFFE) & (1 << dst)):
                    dead_pcs.add(pc)
            elif node[0] in ("br", "j", "switch") and node[2]:
                dst = _is_pure_alu(node[2])
                if dst:
                    if node[0] == "br":
                        la = live_in.get(node[3], 0xFFFFFFFE) if node[4] else (live_in.get(node[3], 0xFFFFFFFE) | live_in.get(pc + 8, 0xFFFFFFFE))
                    elif node[0] == "j":
                        la = live_in.get(node[3], 0xFFFFFFFE)
                    else:
                        la = 0
                        for nxt in node[4]: la |= live_in.get(nxt, 0xFFFFFFFE)
                    if not (la & (1 << dst)):
                        dead_pcs.add(pc + 4)

        opt_info[k] = (drop_ra, local_s, ram_base, dead_pcs)

    # Propagate reads_ra backward only through tail calls (jal overwrites $ra)
    wl_ra = [k for k, v in reads_ra.items() if v]
    while wl_ra:
        k = wl_ra.pop()
        for c in tail_callers[k]:
            if not reads_ra[c]:
                reads_ra[c] = True
                opt_info[c][0].clear()  # if it now reads $ra through a tail call, preserve sd/ld $ra
                wl_ra.append(c)

    return opt_info, reads_ra


def _emit_function(entry, body, mod_id=0, trace=True, masks=None, hilo_wide=True, opt=None, reads_ra=None, keep_labels=()):
    """Emit C for an already analyzed function."""
    drop_ra, local_s, ram_base, dead_pcs = opt if opt is not None else (set(), {}, 0, set())

    def step(pc):
        tick = f"ee_dma_tick(c, 0x{pc:08x}u); " if (0x144A90 <= pc < 0x144B50 or 0x105380 <= pc < 0x1053B0 or pc in (0x1391A0, 0x1391C8)) else ""
        return tick + (f"EE_STEP(c, 0x{pc:08x}u);" if trace else "")

    def emit_plain(w, pc, wm, nh):
        if w == 0 or pc in dead_pcs:
            return ""
        op, rs, rt, *_ = fields(w)
        if rs == 29 and op in (63, 55, 31, 30):
            imm = simm(w)
            if (rt, imm) in drop_ra:
                return ""
            if (rt, imm) in local_s:
                _, mode = local_s[(rt, imm)]
                if mode == 1:
                    return f"_s{rt} = R({rt});" if op in (63, 31) else f"R({rt}) = _s{rt};"
                if op in (63, 31):
                    hi = f"c->r_hi[{rt}]" if (wm & (1 << rt)) else f"(u32)((s32)R({rt}) >> 31)"
                    return f"_s{rt} = R({rt}); _sh{rt} = {hi};"
                return f"R({rt}) = _s{rt}; c->r_hi[{rt}] = _sh{rt};"
        return plain(w, pc, wm, nh, hilo_wide, ram_base)

    def slot(pc, sw, wm, nh):
        if sw is None:
            return f"ee_trap(c, 0x{pc + 4:08x}u);"
        s = emit_plain(sw, pc + 4, wm, nh)
        return f"{step(pc + 4)} {s}"

    def call_expr(t, tk):
        if tk is None:
            return f"ee_trap(c, 0x{t:08x}u);"
        if tk[0] == 0: return f"f_{t:08x}(c);"
        if tk[0] > 0: return f"f_{tk[0]}_{t:08x}(c);"
        return f"ee_dispatch_ovl(c, 0x{t:08x}u);"

    order = sorted(body)
    next_map = {order[i]: order[i + 1] for i in range(len(order) - 1)}
    c_body = {}
    for pc in order:
        node = body[pc]
        nxt_pc = next_map.get(pc, -1)
        if masks is not None:
            m, m_sl, nh_out, nh_sl, nh_lk, mat_a, mat_b = masks[pc]
        else:
            m = m_sl = nh_out = nh_sl = nh_lk = 0xFFFFFFFE
            mat_a = mat_b = 0
        kind = node[0]
        if kind == "trap":
            c_body[pc] = f"ee_trap(c, 0x{pc:08x}u);"
        elif kind == "plain":
            c_body[pc] = f"{emit_plain(node[1], pc, m, nh_out)} {_mat_sx(mat_a)}".strip()
        elif kind == "br":
            _, w, sw, t, likely = node
            cond = branch(pc, w, m)[0]
            go = f"{_mat_sx(mat_a)} goto L{t:08x};"
            fall_go = "" if (pc + 8 == nxt_pc) else f"goto L{pc + 8:08x};"
            fall = f"{_mat_sx(mat_b)} {fall_go}".strip()
            sl = slot(pc, sw, m_sl, nh_sl)
            c_body[pc] = (f"if ({cond}) {{ {sl} {go} }} {fall}" if likely else
                          f"{{ int t = {cond}; {sl} if (t) {{ {go} }} {fall} }}")
        elif kind == "jal":
            _, _, sw, t, tk = node
            need_ra = True if reads_ra is None or tk not in reads_ra else reads_ra[tk]
            lk = write32(31, f"0x{pc + 8:x}u", nh_lk) if need_ra else ""
            fall = "" if (pc + 8 == nxt_pc) else f"goto L{pc + 8:08x};"
            c_body[pc] = f"{lk} {slot(pc, sw, m_sl, nh_sl)} {_mat_sx(mat_a)} {call_expr(t, tk)} {fall}".strip()
        elif kind == "j":
            _, _, sw, t = node
            go = "" if (t == nxt_pc) else f"goto L{t:08x};"
            c_body[pc] = f"{slot(pc, sw, m_sl, nh_sl)} {_mat_sx(mat_a)} {go}".strip()
        elif kind == "tail":
            _, _, sw, t, tk = node
            c_body[pc] = f"{slot(pc, sw, m_sl, nh_sl)} {_mat_sx(mat_a)} {call_expr(t, tk)} return;"
        elif kind == "ret":
            _, _, sw = node
            c_body[pc] = f"{slot(pc, sw, m_sl, nh_sl)} {_mat_sx(mat_a)} return;"
        elif kind == "switch":
            _, _, sw, rs, table = node
            cases = " ".join(f"case 0x{t:08x}u: goto L{t:08x};" for t in table)
            c_body[pc] = f"{{ u32 t = {reg32(rs)}; {slot(pc, sw, m_sl, nh_sl)} {_mat_sx(mat_a)} switch (t) {{ {cases} }} ee_trap(c, t); }}"
        elif kind == "ind":
            _, _, sw, rs, rd, is_link = node
            link = write32(rd, f"0x{pc + 8:x}u", nh_lk) if is_link and rd else ""
            go = ("" if (pc + 8 == nxt_pc) else f"goto L{pc + 8:08x};") if is_link else "return;"
            c_body[pc] = f"{{ u32 t = {reg32(rs)}; {link} {slot(pc, sw, m_sl, nh_sl)} {_mat_sx(mat_a)} ee_dispatch(c, t); {go} }}"

    used_labels = set()
    for s in c_body.values():
        for m_lbl in re.finditer(r"goto L([0-9a-f]{8});", s):
            used_labels.add(int(m_lbl.group(1), 16))
    need_entry_goto = (bool(order) and entry != order[0])
    if need_entry_goto:
        used_labels.add(entry)

    name = fn_name(mod_id, entry)
    uses_ram = any(("LD(" in s or "ST(" in s or "LD_RAM(" in s or "ST_RAM(" in s
                    or "ee_ptr_r(" in s or "ee_lq(" in s or "ee_sq(" in s or "ram + " in s)
                   for s in c_body.values())
    out = [f"void {name}(EE *restrict c) {{"]
    if PROFILE_MARKS:
        out.append(f"  EE_PROFILE_SCOPE({mod_id}, 0x{entry:08x}u);")
    if uses_ram:
        out.append("  u8 *const ram = c->ram;")
    if local_s:
        decls = []
        for r, mode in sorted(set(local_s.values())):
            decls.append(f"_s{r}")
            if mode == 2: decls.append(f"_sh{r}")
        out.append(f"  u32 {', '.join(decls)};")
    if need_entry_goto:
        out.append(f"  goto L{entry:08x};")
    for pc in order:
        st = step(pc)
        stmt = c_body[pc]
        if pc in used_labels or keep_labels is True or pc in keep_labels:
            out.append(f"  L{pc:08x}: {st} {stmt or ';'}")
        elif st or stmt:
            out.append(f"  {st} {stmt}".rstrip())
    return "\n".join(out + ["}"])


def translate(code, entry, unsupported, mod_id=0, starts=None, trace=True):
    """C for a function and its calls: return (C code, set of (target_module, address)).
    target_module is 0 (resident), mod_id (same overlay) or -1 (cross-call to another overlay)."""
    body, calls = _build_cfg(code, entry, unsupported, mod_id=mod_id, starts=starts)
    return _emit_function(entry, body, mod_id=mod_id, trace=trace), calls


def code_pointers(code, starts=None, pointers=()):
    """Indirect entries from disc: tables and addresses constructed with lui/addiu."""
    if starts is None:
        starts = STARTS

    def valid(a):
        if a & 15 or not code.executable(a): return False
        try:
            w = code.word(a)
            if a in starts or w == 0x03E00008: return True
            if w >> 26 not in (2, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 32, 33, 35, 36, 37, 39, 43, 55):
                return False
            for k in (0, 4, 8):
                w = code.word(a + k)
                if plain(w) is None and branch(a + k, w) is None and w >> 26 not in (2, 3) and w & 0xFC00003F not in (8, 9):
                    return False
            return True
        except ValueError: return False

    out = {a for a in pointers if valid(a)}
    for va, b in code.segs:
        words = struct.unpack_from(f"<{len(b) // 4}I", b, 0)
        for i, w in enumerate(words):
            if valid(w): out.add(w)
            if w >> 26 == 15:
                r, high = w >> 16 & 31, (w & 0xFFFF) << 16
                for v in words[i + 1:i + 9]:
                    op, rs, rt, *_ = fields(v)
                    if rs == r and op in (9, 13):
                        a = (high + simm(v) if op == 9 else high | (v & 0xFFFF)) & 0xFFFFFFFF
                        if valid(a): out.add(a)
                    if rt == r and op in (9, 13, 15, 35, 55): break
    # Some pointed-to entries start after a tail jump and are only 4-byte aligned.
    pointed = _scan_pointers(code.segs, 0, 0x2000000) | set(pointers)
    for va, b in code.segs:
        words = struct.unpack_from(f"<{len(b) // 4}I", b)
        out |= {a for a in pointed if va <= a < va + 4 * len(words) and code.executable(a)
                and _after_ret_or_tailj(words, (a - va) // 4)}
    return out


def _after_jr_ra(words, idx):
    if idx == 0:
        return True
    k = idx - 1
    while k > max(0, idx - 6) and words[k] == 0:
        k -= 1
    return 0x03E00008 in words[max(0, k - 1):k + 1]


def _after_ret_or_tailj(words, idx):
    if _after_jr_ra(words, idx):
        return True
    k = idx - 1
    while k > max(0, idx - 6) and words[k] == 0:
        k -= 1
    # A tail jump may be direct (j) or through a register (jr other than $ra).
    return any(words[p] >> 26 == 2 or words[p] & 0xFC1FFFFF == 8 for p in (k, k - 1) if p >= 0)


def _scan_pointers(segs, lo, hi):
    """4-byte aligned addresses in [lo, hi) taken from tables or lui/addiu/ori pairs."""
    out = set()
    for _, b in segs:
        words = struct.unpack_from(f"<{len(b) // 4}I", b, 0)
        for i, w in enumerate(words):
            if lo <= w < hi and not w & 3:
                out.add(w)
            if w >> 26 == 15:
                r, high = w >> 16 & 31, (w & 0xFFFF) << 16
                for v in words[i + 1:i + 17]:
                    op, rs, rt, *_ = fields(v)
                    if rs == r and op in (9, 13):
                        a = (high + simm(v) if op == 9 else high | (v & 0xFFFF)) & 0xFFFFFFFF
                        if lo <= a < hi and not a & 3:
                            out.add(a)
                    if rt == r and op in (9, 13, 15, 35, 55):
                        break
    return out


def _external_refs(res_segs, all_ovls):
    """jal/j targets and pointers to overlays from the resident and all overlays,
    plus resident jal targets called from overlays."""
    ext_jals, res_jals_from_ovls = set(), set()
    for va, b in res_segs:
        text_len = min(len(b), max(0, RESIDENT_HI - va))
        words = struct.unpack_from(f"<{text_len // 4}I", b, 0)
        for i, w in enumerate(words):
            if w >> 26 in (2, 3):
                t = ((va + 4 * i + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
                if t >= OVERLAY_BASE:
                    ext_jals.add(t)
    res_ptrs = _scan_pointers(res_segs, OVERLAY_BASE, 0xE07000)
    for m in all_ovls.values():
        if not m.has_code:
            continue
        words = struct.unpack_from(f"<{(m.text_hi - m.text_lo) // 4}I", m.data, 0x80)
        for i, w in enumerate(words):
            if w >> 26 in (2, 3):
                t = ((m.text_lo + 4 * i + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
                if RESIDENT_LO <= t < RESIDENT_HI:
                    if w >> 26 == 3:
                        res_jals_from_ovls.add(t)
                elif t >= OVERLAY_BASE and not (m.text_lo <= t < m.text_hi):
                    ext_jals.add(t)
    return ext_jals, res_ptrs, res_jals_from_ovls


def discover_overlay(mod, ext_jals, res_ptrs):
    """Function entries discovered in a specific overlay."""
    code = Code([(mod.va, mod.data)])
    words = struct.unpack_from(f"<{(mod.text_hi - mod.text_lo) // 4}I", mod.data, 0x80)
    starts = {mod.text_lo}
    c0, c1 = mod.ctors
    if mod.va <= c0 < c1 <= mod.va + len(mod.data):
        for a in range(c0, c1, 4):
            t = code.word(a)
            if code.executable(t):
                starts.add(t)
    for i, w in enumerate(words):
        if w >> 26 == 3:
            t = ((mod.text_lo + 4 * i + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
            if mod.text_lo <= t < mod.text_hi:
                starts.add(t)
    cp = {a for a in code_pointers(code, starts, res_ptrs) if a in starts or _after_ret_or_tailj(words, (a - mod.text_lo) // 4)}
    entries = set(starts) | cp
    pointed = _scan_pointers([(mod.va, mod.data)], mod.text_lo, mod.text_hi)
    for t in ext_jals:
        if mod.text_lo <= t < mod.text_hi and _after_ret_or_tailj(words, (t - mod.text_lo) // 4):
            entries.add(t)
    for t in pointed | res_ptrs:
        if mod.text_lo <= t < mod.text_hi and _after_ret_or_tailj(words, (t - mod.text_lo) // 4):
            entries.add(t)
    for i, w in enumerate(words):
        if w >> 16 == 0x27BD and w & 0x8000 and _after_jr_ra(words, i):
            entries.add(mod.text_lo + 4 * i)
    return code, entries


def discover_resident(res_segs, extra_entries, res_jals_from_ovls, extra_starts=False):
    """Function entries discovered in the resident executable."""
    code = Code(res_segs)
    starts = set(res_jals_from_ovls)
    words_map = {}
    for va, b in res_segs:
        text_len = min(len(b), max(0, RESIDENT_HI - va))
        words = struct.unpack_from(f"<{text_len // 4}I", b, 0)
        words_map[va] = words
        for i, w in enumerate(words):
            if w >> 26 == 3:
                t = ((va + 4 * i + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
                if RESIDENT_LO <= t < RESIDENT_HI:
                    starts.add(t)

    def after_ret(a):
        for va, words in words_map.items():
            if va <= a < va + 4 * len(words):
                return _after_ret_or_tailj(words, (a - va) // 4)
        return False

    cp = {a for a in code_pointers(code, starts) if a in starts or after_ret(a)}
    entries = {a for a in extra_entries if code.executable(a)} | cp | starts
    if extra_starts:
        pointed = _scan_pointers(res_segs, RESIDENT_LO, RESIDENT_HI)
        for va, b in res_segs:
            text_len = min(len(b), max(0, RESIDENT_HI - va))
            words = struct.unpack_from(f"<{text_len // 4}I", b, 0)
            for i in range(8, len(words)):
                a, w = va + 4 * i, words[i]
                if not (w >> 16 == 0x27BD and w & 0x8000 or w and a in pointed):
                    continue
                if _after_jr_ra(words, i):
                    entries.add(a)
    return code, starts | entries, entries


def _collect_module_cfgs(code, mod_id, entries, starts):
    """Build CFGs for all reachable functions in a module."""
    todo, cfgs, traps, unsupported, res_calls, ext_calls = list(entries), {}, set(), set(), set(), set()
    while todo:
        a = todo.pop()
        if a in cfgs or a in traps:
            continue
        if not code.executable(a):
            print(f"warning: {fn_name(mod_id, a)}: address has no code {a:08x}", file=sys.stderr)
            traps.add(a)
            continue
        body, calls = _build_cfg(code, a, unsupported, mod_id=mod_id, starts=starts)
        cfgs[a] = (a, body)
        for dest_mod, t in calls:
            if dest_mod == mod_id:
                if t not in cfgs and t not in traps:
                    todo.append(t)
            elif dest_mod == 0:
                res_calls.add(t)
            else:
                ext_calls.add(t)
    return cfgs, traps, unsupported, res_calls, ext_calls


def translate_module(code, mod_id, entries, starts, trace=True):
    """Translate all reachable functions within a module (resident or overlay)."""
    cfgs, traps, unsupported, res_calls, ext_calls = _collect_module_cfgs(code, mod_id, entries, starts)
    keyed = {(mod_id, a): v for a, v in cfgs.items()}
    masks_map, hilo_wide, entry_wide = _analyze_wide64(keyed)
    opt_info, reads_ra = _analyze_opt(keyed, masks_map, entry_wide)
    done = {a: _emit_function(a, body, mod_id=mod_id, trace=trace, masks=masks_map[(mod_id, a)],
                              hilo_wide=hilo_wide, opt=opt_info[(mod_id, a)], reads_ra=reads_ra)
            for a, (_, body) in cfgs.items()}
    for a in traps:
        done[a] = f"void {fn_name(mod_id, a)}(EE *restrict c) {{ ee_trap(c, 0x{a:08x}u); }}"
    return done, unsupported, res_calls, ext_calls


def hash_table_c(mod_id, addrs, static=True):
    """Open-addressed C hash table for ee_lookup (load factor <= 0.67, always terminates)."""
    addrs = sorted(addrs)
    if not addrs:
        return "", 0
    size = 2
    while size * 2 < len(addrs) * 3:
        size <<= 1
    mask = size - 1
    slots = {}
    for a in addrs:
        i = (((a >> 2) * 2654435761) & 0xFFFFFFFF) & mask
        while i in slots:
            i = (i + 1) & mask
        slots[i] = a
    qual = "static " if static else ""
    lines = [f"{qual}const EEEntry ee_mod_{mod_id}_entries[{size}] = {{"]
    lines += [f"  [{i}] = {{0x{a:08x}u, {fn_name(mod_id, a)}}}," for i, a in sorted(slots.items())]
    lines.append("};")
    return "\n".join(lines), mask


DISPATCH_BODY = """/* Shared helpers compiled once to avoid duplicating them in each unit. */
u8 *ee_ptr_slow(EE *restrict c, u32 a) {
#ifdef EE_HOST
    /* Scratchpad (0x70000000) is the most common non-RAM case in Task_RunFrame. */
    if (__builtin_expect((a >> 28) == 7, 1)) return c->spr + (a & 0x3FFF);
    u32 p = a >= 0x80000000u ? a & 0x1FFFFFFFu
          : a >= 0x20000000u && a < 0x40000000u ? a & 0x0FFFFFFFu : a;
    if (p < 0x2000000u) return c->ram + p;
    if (c->mmio) return c->mmio(c, a);
    if (c->host_io) {
        memset(c->io, 0, 16); return c->io;
    }
    return c->ram + (a & 0x1FFFFFFu);
#else
    return (a >> 28) == 7 ? c->spr + (a & 0x3FFF) : c->ram + (a & 0x1FFFFFF);
#endif
}

void ee_dma_fire(EE *restrict c) {
#ifdef EE_HOST
    c->dma_spin = 0;
    EE saved = *c;
    c->trace = 0;
    for (int channel = 1; channel <= 2; channel++) {
        c->r[4] = (u32)channel; c->r_hi[4] = 0;
        c->r[29] = 0x1FE0000u; c->r_hi[29] = 0;
        c->r[31] = 0x01FFFFF0u; c->r_hi[31] = 0;
        ee_dispatch(c, 0x145020u);
    }
    memcpy(c->r, saved.r, sizeof c->r);
    memcpy(c->r_hi, saved.r_hi, sizeof c->r_hi);
    memcpy(c->r_qhi, saved.r_qhi, sizeof c->r_qhi);
    c->hi = saved.hi; c->lo = saved.lo;
    c->hi1 = saved.hi1; c->lo1 = saved.lo1;
    memcpy(c->f, saved.f, sizeof c->f);
    memcpy(c->vf, saved.vf, sizeof c->vf);
    c->pc = saved.pc; c->trace = saved.trace; c->dma_spin = 0;
#else
    (void)c;
#endif
}

void ee_unaligned32(EE *restrict c, int rt, u32 a, int left, int store, int need_hi) {
    int k = a & 3, size = left ? k + 1 : 4 - k;
    u8 *m = ee_ptr(c, a - k) + (left ? 0 : k);
    u32 v = rt ? c->r[rt] : 0u;
    u8 *r = (u8 *)&v + (left ? 3 - k : 0);
    if (store) { memcpy(m, r, size); return; }
    memcpy(r, m, size);
    if (rt) {
        c->r[rt] = v;
        if (need_hi && (left || !k)) c->r_hi[rt] = (u32)((s32)v >> 31);
    }
}

void ee_unaligned64(EE *restrict c, int rt, u32 a, int left, int store, int src_wide) {
    int k = a & 7, size = left ? k + 1 : 8 - k;
    u8 *m = ee_ptr(c, a - k) + (left ? 0 : k);
    u64 v = src_wide ? ee_r64(c, rt) : (u64)(s64)(s32)(rt ? c->r[rt] : 0u);
    u8 *r = (u8 *)&v + (left ? 7 - k : 0);
    if (store) { memcpy(m, r, size); return; }
    memcpy(r, m, size);
    ee_w64(c, rt, v);
}

void ee_div32(EE *restrict c, u32 x, u32 y, int uns) {
    s32 a = (s32)x, b = (s32)y, q, r;
    if (uns) { q = b ? (s32)((u32)a / (u32)b) : -1; r = b ? (s32)((u32)a % (u32)b) : a; }
    else if (b == 0) { q = a < 0 ? 1 : -1; r = a; }
    else if (b == -1) { q = (s32)(0u - (u32)a); r = 0; }
    else { q = a / b; r = a % b; }
    c->lo = (s64)q; c->hi = (s64)r;
}

void ee_mmi(EE *restrict c, int rd, int rs, int rt, int fn, int sa, int rs_wide, int rt_wide) {
    u64 a[2], b[2], d[2] = {0, 0};
    a[0] = rs_wide ? ee_r64(c, rs) : (u64)(s64)(s32)(rs ? c->r[rs] : 0u);
    a[1] = rs ? c->r_qhi[rs] : 0ull;
    b[0] = rt_wide ? ee_r64(c, rt) : (u64)(s64)(s32)(rt ? c->r[rt] : 0u);
    b[1] = rt ? c->r_qhi[rt] : 0ull;
    if (fn == 8 && (sa == 0 || sa == 1 || sa == 4 || sa == 5 || sa == 8 || sa == 9)) {
        /* PADD/PSUB W/H/B: nonsaturating lane arithmetic, including destination == source. */
        if (sa <= 1) {
            u32 aw[4], bw[4], dw[4];
            memcpy(aw, a, 16); memcpy(bw, b, 16);
            for (int i = 0; i < 4; i++) dw[i] = sa & 1 ? aw[i] - bw[i] : aw[i] + bw[i];
            memcpy(d, dw, 16);
        } else if (sa <= 5) {
            u16 aw[8], bw[8], dw[8];
            memcpy(aw, a, 16); memcpy(bw, b, 16);
            for (int i = 0; i < 8; i++) dw[i] = sa & 1 ? aw[i] - bw[i] : aw[i] + bw[i];
            memcpy(d, dw, 16);
        } else for (int i = 0; i < 16; i++) ((u8 *)d)[i] = sa & 1 ? ((u8 *)a)[i] - ((u8 *)b)[i] : ((u8 *)a)[i] + ((u8 *)b)[i];
    } else if (fn == 9 && sa == 18) { d[0] = a[0] & b[0]; d[1] = a[1] & b[1]; }
    else if (fn == 9 && sa == 19) { d[0] = a[0] ^ b[0]; d[1] = a[1] ^ b[1]; }
    else if (fn == 41 && sa == 18) { d[0] = a[0] | b[0]; d[1] = a[1] | b[1]; }
    else if (fn == 41 && sa == 19) { d[0] = ~(a[0] | b[0]); d[1] = ~(a[1] | b[1]); }
    else if (fn == 9 && sa == 31) { /* PROT3W: y,z,x,w; save sources first, including rd == rt */
        d[0] = (b[0] >> 32) | (b[1] << 32);
        d[1] = (b[1] & 0xFFFFFFFF00000000ull) | (u32)b[0];
    } else if (sa == 14) {
        d[0] = fn == 9 ? b[0] : a[1]; d[1] = fn == 9 ? a[0] : b[1];
    } else if (sa == 27) {
        d[0] = (b[0] & 0xFFFFu) * 0x0001000100010001ull;
        d[1] = (b[1] & 0xFFFFu) * 0x0001000100010001ull;
    } else if (sa == 18) {
        int k = fn == 8 ? 0 : 1;
        d[0] = (u32)b[k] | ((u64)(u32)a[k] << 32);
        d[1] = (b[k] >> 32) | (a[k] & 0xFFFFFFFF00000000ull);
    } else {
        for (int k = 0; k < 16; k++) {
            unsigned v = ((u8 *)a)[k] + ((u8 *)b)[k];
            ((u8 *)d)[k] = v > 255 ? 255 : v;
        }
    }
    if (rd) { ee_w64(c, rd, d[0]); c->r_qhi[rd] = d[1]; }
}

static inline void ee_lookup(const EEModTable *m, EE *restrict c, u32 a) {
    if (__builtin_expect(!m->entries, 0)) ee_trap(c, a);
    u32 mask = m->mask;
    u32 i = ((a >> 2) * 2654435761u) & mask;
    for (;;) {
        u32 k = m->entries[i].addr;
        if (__builtin_expect(k == a, 1)) { m->entries[i].fn(c); return; }
        if (__builtin_expect(!k, 0)) ee_trap(c, a);
        i = (i + 1) & mask;
    }
}

static inline u32 ee_mwo3_at(const u8 *ram, u32 base, u32 a) {
    u32 magic, id;
    memcpy(&magic, ram + base, 4);
    if (__builtin_expect(magic != 0x336F574Du, 0)) return 0;
    memcpy(&id, ram + base + 4, 4);
    if (__builtin_expect(id >= EE_MAX_MODS || ee_mods[id].base != base || a >= ee_mods[id].end, 0)) return 0;
    return id;
}

void ee_dispatch_ovl(EE *restrict c, u32 a) {
    const u8 *ram = c->ram;
    u32 id;
    if (__builtin_expect(a >= 0x930000u && a < 0xCCE000u, 1)) {
        /* Region 6/7 (game, select, league_common, defaultdataset, lobby),
         * overlapping regions 8 (0xAE1800) and 9 (0xB8F800): the highest base wins. */
        if (a >= 0xB8F800u) {
            id = ee_mwo3_at(ram, 0xB8F800u, a);
            if (!id) id = ee_mwo3_at(ram, 0x930000u, a);
        } else if (a >= 0xAE1800u) {
            id = ee_mwo3_at(ram, 0xAE1800u, a);
            if (!id) id = ee_mwo3_at(ram, 0x930000u, a);
        } else {
            id = ee_mwo3_at(ram, 0x930000u, a);
        }
    } else if (a >= 0x8F6000u && a < 0x930000u) {
        id = ee_mwo3_at(ram, 0x8F6000u, a);
    } else if (a < 0x8F6000u) {
        if (a >= 0x8B2800u) id = ee_mwo3_at(ram, 0x8B2800u, a);
        else if (a >= 0x802800u) id = ee_mwo3_at(ram, 0x802800u, a);
        else if (a >= 0x61F800u) id = ee_mwo3_at(ram, 0x61F800u, a);
        else id = 0;
    } else {
        if (a < 0xD07000u) id = ee_mwo3_at(ram, 0xCCE000u, a);
        else if (a < 0xE07000u) id = ee_mwo3_at(ram, 0xD07000u, a);
        else id = 0;
    }
    if (__builtin_expect(!id, 0)) ee_trap(c, a);
    ee_lookup(&ee_mods[id], c, a);
}

void ee_dispatch(EE *restrict c, u32 a) {
    if (__builtin_expect(a < 0x61F800u, 1)) {
        ee_lookup(&ee_mods[0], c, a);
        return;
    }
    ee_dispatch_ovl(c, a);
}"""


def dispatch_c(tables, external=False):
    """Generate the full dispatcher from {mod_id: (mask, base, end)}."""
    lines = ["/* EE_DISPATCH */"]
    if external:
        lines += [f"extern const EEEntry ee_mod_{mid}_entries[];" for mid in sorted(tables)]
    lines.append(f"static const EEModTable ee_mods[EE_MAX_MODS] = {{")
    for mid, (mask, base, end) in sorted(tables.items()):
        lines.append(f"  [{mid}] = {{ee_mod_{mid}_entries, {mask}u, 0x{base:08x}u, 0x{end:08x}u}},")
    lines.append("};")
    lines.append(DISPATCH_BODY)
    return "\n".join(lines)


PROFILE_MARKS = False  # Only emission requested by tools/live.py; normal tests are unchanged.
STARTS = set()


def _write_if_changed(path, text):
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


def translate_modules(out_dir, modules="all", chunk=128, trace=True, include_resident=True, extra_entries=(), keep_labels=()):
    """Translate each module into separate files in out_dir (headers, .c chunks, tables and dispatch.c).
    Return [(mod_id, name, function_count, unsupported_count, [.c files])]."""
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    res_segs = resident_segments()
    all_ovls = overlays()
    selected = resolve_modules(modules, code_only=True)
    ext_jals, res_ptrs, res_jals_from_ovls = _external_refs(res_segs, all_ovls)

    needed_res = set(res_jals_from_ovls)
    all_cfgs = {}
    indirect_keys = set()
    ovl_meta = []
    for mod in selected:
        code, entries = discover_overlay(mod, ext_jals, res_ptrs)
        extra = {a for a in extra_entries if code.executable(a)}
        entries |= extra
        cfgs, traps, unsup, res_calls, _ = _collect_module_cfgs(code, mod.ident, entries, entries)
        needed_res |= res_calls
        ind = code_pointers(code, entries) | (_scan_pointers([(mod.va, mod.data)], mod.text_lo, mod.text_hi) | res_ptrs | ext_jals) | extra | {mod.text_lo}
        for a, v in cfgs.items():
            all_cfgs[(mod.ident, a)] = v
            if a in ind: indirect_keys.add((mod.ident, a))
        ovl_meta.append((mod, cfgs, traps, unsup))

    res_code, res_starts, res_entries = discover_resident(res_segs, list(extra_entries) + list(needed_res),
                                                          needed_res, extra_starts=True)
    if include_resident:
        res_cfgs, res_traps, res_unsup, _, _ = _collect_module_cfgs(res_code, 0, res_entries, res_starts)
        res_ind = code_pointers(res_code, res_starts) | _scan_pointers(res_segs, RESIDENT_LO, RESIDENT_HI) | set(extra_entries)
        for a, v in res_cfgs.items():
            all_cfgs[(0, a)] = v
            if a in res_ind: indirect_keys.add((0, a))
    else:
        res_cfgs, res_traps, res_unsup = {}, set(), set()

    # Conservative interprocedural 64-bit register analysis and size optimizations.
    masks_map, hilo_wide, entry_wide = _analyze_wide64(all_cfgs, indirect_keys)
    opt_info, reads_ra = _analyze_opt(all_cfgs, masks_map, entry_wide)

    def emit_dict(mid, cfgs, traps):
        done = {a: _emit_function(a, body, mod_id=mid, trace=trace, masks=masks_map[(mid, a)],
                                  hilo_wide=hilo_wide, opt=opt_info[(mid, a)], reads_ra=reads_ra, keep_labels=keep_labels)
                for a, (_, body) in cfgs.items()}
        for a in traps:
            done[a] = f"void {fn_name(mid, a)}(EE *restrict c) {{ ee_trap(c, 0x{a:08x}u); }}"
        return done

    res_done = emit_dict(0, res_cfgs, res_traps) if include_resident else {}
    ovl_results = [(mod, emit_dict(mod.ident, cfgs, traps), unsup) for mod, cfgs, traps, unsup in ovl_meta]

    # Resident header: always includes functions called by overlays so they compile separately.
    res_protos = sorted(res_done) if include_resident else sorted(needed_res)
    res_hdr_lines = ['#include "ee.h"'] + [f"void f_{a:08x}(EE *restrict c){' EE_HOT' if a in HOT_RANK else ''};" for a in res_protos]
    _write_if_changed(out_dir / "mod_00_resident.h", "\n".join(res_hdr_lines) + "\n")

    written = {"mod_00_resident.h"}
    tables = {}
    stats = []

    def emit_mod(mid, name, base, end, done, unsup):
        prefix = f"mod_{mid:02d}_{name}"
        hdr = f"{prefix}.h"
        use_hot = mid == 0 or mid in MATCH
        if mid > 0:
            hdr_lines = ['#include "mod_00_resident.h"'] + [f"void {fn_name(mid, a)}(EE *restrict c){' EE_HOT' if (use_hot and a in HOT_RANK) else ''};" for a in sorted(done)]
            _write_if_changed(out_dir / hdr, "\n".join(hdr_lines) + "\n")
            written.add(hdr)
        inc = f'#include "{hdr}"\n'
        addrs = sorted(done, key=lambda a: (HOT_RANK.get(a, 1 << 30) if use_hot else (1 << 30), a))
        files = []
        for i in range(0, len(addrs), chunk):
            fname = f"{prefix}_{i // chunk:03d}.c"
            body = "\n".join(done[a] for a in addrs[i:i + chunk]) + "\n"
            _write_if_changed(out_dir / fname, inc + body)
            written.add(fname)
            files.append(out_dir / fname)
        tab_code, mask = hash_table_c(mid, addrs, static=False)
        if tab_code:
            tname = f"{prefix}_tab.c"
            _write_if_changed(out_dir / tname, inc + tab_code + "\n")
            written.add(tname)
            files.append(out_dir / tname)
            tables[mid] = (mask, base, end)
        stats.append((mid, name, len(done), len(unsup), files))

    if include_resident:
        emit_mod(0, "resident", 0, RESIDENT_HI, res_done, res_unsup)
    for mod, done, unsup in ovl_results:
        emit_mod(mod.ident, mod.name, mod.va, mod.text_hi, done, unsup)

    disp = '#include "ee.h"\n' + dispatch_c(tables, external=True) + "\n"
    _write_if_changed(out_dir / "dispatch.c", disp)
    written.add("dispatch.c")

    for p in list(out_dir.glob("*.c")) + list(out_dir.glob("*.h")):
        if p.name not in written:
            p.unlink()
    return stats


def main(out, entries, indirect=False, modules=MATCH, exact_hi=False, keep_labels=()):
    """Single .c file mode (used by test_ball.py, test_frame.py, export_frame.py and live.py)."""
    res_segs = resident_segments()
    all_ovls = overlays()
    selected = resolve_modules(modules, code_only=True)
    res_code = Code(res_segs)
    ovl_codes = {m.ident: Code([(m.va, m.data)]) for m in selected}
    ovl_words = {m.ident: struct.unpack_from(f"<{(m.text_hi - m.text_lo) // 4}I", m.data, 0x80) for m in selected}

    all_cfgs = {}   # (mod_id, addr) -> (addr, body)
    all_traps = set()
    indirect_keys = set()
    unsupported = set()

    if indirect:
        # Conservative reachable closure from entries + constructors + .data/.rodata pointers + lui/addiu pairs in reachable code.
        res_words_map = {}
        res_jals = set()
        for va, b in res_segs:
            tlen = min(len(b), max(0, RESIDENT_HI - va))
            words = struct.unpack_from(f"<{tlen // 4}I", b, 0)
            res_words_map[va] = words
            for i, w in enumerate(words):
                if w >> 26 == 3:
                    t = ((va + 4 * i + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
                    if RESIDENT_LO <= t < RESIDENT_HI:
                        res_jals.add(t)
        ovl_jals = {}
        for mod in selected:
            s = {mod.text_lo}
            c0, c1 = mod.ctors
            if mod.va <= c0 < c1 <= mod.va + len(mod.data):
                for a in range(c0, c1, 4):
                    t = ovl_codes[mod.ident].word(a)
                    if ovl_codes[mod.ident].executable(t):
                        s.add(t)
            for i, w in enumerate(ovl_words[mod.ident]):
                if w >> 26 == 3:
                    t = ((mod.text_lo + 4 * i + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
                    if mod.text_lo <= t < mod.text_hi:
                        s.add(t)
                    elif RESIDENT_LO <= t < RESIDENT_HI:
                        res_jals.add(t)
            ovl_jals[mod.ident] = s

        def valid_entry(mid, a):
            if mid == 0:
                if not res_code.executable(a): return False
                if a in res_jals: return True
                for va, words in res_words_map.items():
                    if va <= a < va + 4 * len(words):
                        return _after_ret_or_tailj(words, (a - va) // 4)
                return False
            mod = next((x for x in selected if x.ident == mid), None)
            if mod is None or not (mod.text_lo <= a < mod.text_hi) or (a & 3):
                return False
            if a in ovl_jals[mid]: return True
            return _after_ret_or_tailj(ovl_words[mid], (a - mod.text_lo) // 4)

        roots = set()
        for a in entries:
            if res_code.executable(a):
                roots.add((0, a))
            for mod in selected:
                if ovl_codes[mod.ident].executable(a):
                    roots.add((mod.ident, a))
        for mod in selected:
            roots.add((mod.ident, mod.text_lo))
            c0, c1 = mod.ctors
            if mod.va <= c0 < c1 <= mod.va + len(mod.data):
                for a in range(c0, c1, 4):
                    t = ovl_codes[mod.ident].word(a)
                    if valid_entry(mod.ident, t):
                        roots.add((mod.ident, t))

        def scan_data_ptrs(segs, text_ranges):
            for va, b in segs:
                words = struct.unpack_from(f"<{len(b) // 4}I", b, 0)
                for i, w in enumerate(words):
                    a = va + 4 * i
                    if any(lo <= a < hi for lo, hi in text_ranges):
                        continue
                    if valid_entry(0, w):
                        roots.add((0, w))
                    for mod in selected:
                        if valid_entry(mod.ident, w):
                            roots.add((mod.ident, w))

        scan_data_ptrs(res_segs, [(RESIDENT_LO, RESIDENT_HI)])
        for mod in selected:
            scan_data_ptrs([(mod.va, mod.data)], [(mod.text_lo, mod.text_hi)])
        # Include callbacks registered at startup through lui/addiu/ori in the resident and active overlays.
        for a in code_pointers(res_code, res_jals):
            if valid_entry(0, a):
                roots.add((0, a))
        for mod in selected:
            for a in code_pointers(ovl_codes[mod.ident], ovl_jals[mod.ident]):
                if valid_entry(mod.ident, a):
                    roots.add((mod.ident, a))
            for a in _scan_pointers(res_segs, mod.text_lo, mod.text_hi):
                if valid_entry(mod.ident, a):
                    roots.add((mod.ident, a))

        indirect_keys |= roots
        todo = list(roots)
        while todo:
            mid, a = todo.pop()
            if (mid, a) in all_cfgs or (mid, a) in all_traps:
                continue
            code = res_code if mid == 0 else ovl_codes[mid]
            starts = res_jals if mid == 0 else ovl_jals[mid]
            if not code.executable(a):
                print(f"warning: {fn_name(mid, a)}: address has no code {a:08x}", file=sys.stderr)
                all_traps.add((mid, a))
                continue
            body, calls = _build_cfg(code, a, unsupported, mod_id=mid, starts=starts)
            all_cfgs[(mid, a)] = (a, body)
            for dm, t in calls:
                if dm >= 0:
                    if (dm, t) not in all_cfgs and (dm, t) not in all_traps:
                        todo.append((dm, t))
                else:
                    for mod in selected:
                        if valid_entry(mod.ident, t):
                            indirect_keys.add((mod.ident, t))
                            if (mod.ident, t) not in all_cfgs and (mod.ident, t) not in all_traps:
                                todo.append((mod.ident, t))
            # lui + addiu/ori pairs only within reachable code (indirect callback discovery).
            all_w = []
            for pc in sorted(body):
                node = body[pc]
                if node[0] == "plain":
                    all_w.append(node[1])
                elif len(node) > 2:
                    all_w.append(node[1])
                    if node[2]:
                        all_w.append(node[2])
            for i, w in enumerate(all_w):
                if w >> 26 == 15:
                    r, high = w >> 16 & 31, (w & 0xFFFF) << 16
                    for v in all_w[i + 1:i + 17]:
                        op, rs, rt, *_ = fields(v)
                        if rs == r and op in (9, 13):
                            cand = (high + simm(v) if op == 9 else high | (v & 0xFFFF)) & 0xFFFFFFFF
                            if valid_entry(0, cand):
                                indirect_keys.add((0, cand))
                                if (0, cand) not in all_cfgs and (0, cand) not in all_traps:
                                    todo.append((0, cand))
                            for mod in selected:
                                if valid_entry(mod.ident, cand):
                                    indirect_keys.add((mod.ident, cand))
                                    if (mod.ident, cand) not in all_cfgs and (mod.ident, cand) not in all_traps:
                                        todo.append((mod.ident, cand))
                        if rt == r and op in (9, 13, 15, 35, 55):
                            break
        tables_addrs = {}
        for mid, a in set(all_cfgs) | all_traps:
            tables_addrs.setdefault(mid, []).append(a)
        for mid in tables_addrs:
            tables_addrs[mid].sort()
    else:
        # Minimal scope from entries (e.g. test_ball.py): follow only reachable code.
        STARTS.clear()
        for va, b in res_segs:
            text_len = min(len(b), max(0, RESIDENT_HI - va))
            for i, (w,) in enumerate(struct.iter_unpack("<I", b[:text_len & ~3])):
                if w >> 26 == 3:
                    STARTS.add(((va + 4 * i + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2))
        for mod in selected:
            for i, w in enumerate(ovl_words[mod.ident]):
                if w >> 26 == 3:
                    STARTS.add(((mod.text_lo + 4 * i + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2))
        todo = []
        for a in entries:
            if res_code.executable(a):
                todo.append((0, a))
            else:
                for mod in selected:
                    if ovl_codes[mod.ident].executable(a):
                        todo.append((mod.ident, a))
        while todo:
            mid, a = todo.pop()
            if (mid, a) in all_cfgs or (mid, a) in all_traps:
                continue
            code = res_code if mid == 0 else ovl_codes[mid]
            if not code.executable(a):
                print(f"warning: {fn_name(mid, a)}: address has no code {a:08x}", file=sys.stderr)
                all_traps.add((mid, a))
                continue
            body, calls = _build_cfg(code, a, unsupported, mod_id=mid, starts=STARTS)
            all_cfgs[(mid, a)] = (a, body)
            for dest_mod, t in calls:
                if dest_mod >= 0:
                    if (dest_mod, t) not in all_cfgs and (dest_mod, t) not in all_traps:
                        todo.append((dest_mod, t))
                else:
                    for mod in selected:
                        if mod.text_lo <= t < mod.text_hi and _after_ret_or_tailj(ovl_words[mod.ident], (t - mod.text_lo) // 4):
                            if (mod.ident, t) not in all_cfgs and (mod.ident, t) not in all_traps:
                                todo.append((mod.ident, t))
        tables_addrs = {}
        for mid, a in set(all_cfgs) | all_traps:
            tables_addrs.setdefault(mid, []).append(a)

    if exact_hi:
        masks_map, hilo_wide, opt_info, reads_ra = None, True, None, None
    else:
        masks_map, hilo_wide, entry_wide = _analyze_wide64(all_cfgs, indirect_keys if indirect else set(all_cfgs))
        opt_info, reads_ra = _analyze_opt(all_cfgs, masks_map, entry_wide)

    all_done = {}
    for (mid, a), (_, body) in all_cfgs.items():
        all_done[(mid, a)] = _emit_function(a, body, mod_id=mid, trace=True,
                                            masks=masks_map[(mid, a)] if masks_map is not None else None,
                                            hilo_wide=hilo_wide,
                                            opt=opt_info[(mid, a)] if opt_info is not None else None,
                                            reads_ra=reads_ra, keep_labels=keep_labels)
    for mid, a in all_traps:
        all_done[(mid, a)] = f"void {fn_name(mid, a)}(EE *restrict c) {{ ee_trap(c, 0x{a:08x}u); }}"

    order = sorted(all_done, key=lambda k: (HOT_RANK.get(k[1], 1 << 30), k))
    src = ['#include "ee.h"']
    src += [f"void {fn_name(mid, a)}(EE *restrict c){' EE_HOT' if a in HOT_RANK else ''};" for mid, a in order]
    src += [all_done[k] for k in order]

    mod_by_id = {m.ident: m for m in selected}
    tables = {}
    tab_blocks = []
    for mid, addrs in sorted(tables_addrs.items()):
        if not addrs:
            continue
        code_t, mask = hash_table_c(mid, addrs, static=True)
        tab_blocks.append(code_t)
        base = 0 if mid == 0 else mod_by_id[mid].va
        end = RESIDENT_HI if mid == 0 else mod_by_id[mid].text_hi
        tables[mid] = (mask, base, end)
    src.append("/* EE_DISPATCH */")
    src += tab_blocks
    src.append(dispatch_c(tables, external=False).replace("/* EE_DISPATCH */\n", "", 1))

    Path(out).parent.mkdir(parents=True, exist_ok=True)
    Path(out).write_text("\n".join(src) + "\n")
    print(f"{len(all_done)} functions; {len(unsupported)} unsupported instructions")


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1].startswith("--"):
        p = argparse.ArgumentParser(description=__doc__)
        p.add_argument("--modules", default="all", help="comma-separated list, or match, menu, all")
        p.add_argument("--out-dir", required=True)
        p.add_argument("--chunk", type=int, default=128)
        p.add_argument("--no-trace", action="store_true")
        p.add_argument("--no-resident", action="store_true")
        args = p.parse_args()
        stats = translate_modules(args.out_dir, args.modules, chunk=args.chunk,
                                  trace=not args.no_trace, include_resident=not args.no_resident)
        for mid, name, nf, nu, files in stats:
            print(f"{mid:2d} {name:24s}: {nf:5d} functions, {nu:4d} unsupported ({len(files)} files)")
    else:
        main(sys.argv[1], [int(a, 16) for a in sys.argv[2:]])
