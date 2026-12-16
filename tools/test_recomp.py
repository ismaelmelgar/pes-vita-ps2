#!/usr/bin/env python3
"""Translator regressions: MWo3 boundaries, entries after j, and MMI aliasing and overflow."""
import struct
import subprocess
from pathlib import Path
import recomp

ROOT = Path(__file__).resolve().parent.parent


def main():
    # A 16-byte text section starts after the header, even when it reaches the file end.
    data = bytearray(0x90)
    struct.pack_into("<4s3I", data, 0, b"MWo3", 12, 0x800000, 16)
    code = recomp.Code([(0x800000, data)])
    assert code.executable(0x80008C) and not code.executable(0x800090)
    for m in recomp.overlays().values():
        assert recomp.Code([(m.va, m.data)]).text == [(m.text_lo, m.text_hi)]
    assert not recomp.overlays()[3].has_code and not recomp.overlays()[33].has_code
    assert sum(m.has_code for m in recomp.overlays().values()) == 26
    code = recomp.Code(recomp.resident_segments())
    assert 0x172DF8 in recomp.code_pointers(code)
    game = recomp.overlays()[17]
    assert 0xC6C830 in recomp.code_pointers(recomp.Code([(game.va, game.data)]), pointers=(0xC6C830,))
    words = struct.unpack_from(f"<{(game.text_hi - game.text_lo) // 4}I", game.data, 0x80)
    assert recomp._after_ret_or_tailj(words, (0xC05370 - game.text_lo) // 4)
    bootset = next(m for m in recomp.overlays().values() if m.name == "bootset")
    assert recomp.Code([(bootset.va, bootset.data)]).executable(0x8F9A40)

    lines = ['#include "ee.h"', '#include <assert.h>', '#include <stdlib.h>',
             'static const EEModTable ee_mods[EE_MAX_MODS] = {0};',
             'void ee_trap(EE *c, u32 pc) { abort(); }', recomp.DISPATCH_BODY,
             'int main(void) { EE state = {0}, *c = &state;']
    a = int.from_bytes(bytes.fromhex("ffffffffffff00808000ff7f01020304"), "little")
    b = int.from_bytes(bytes.fromhex("0101020380ff0080ffff0180ffffffff"), "little")
    mask = (1 << 64) - 1
    cases = 0
    for fn, sa in ((8, 0), (8, 1), (8, 4), (8, 5), (8, 8), (8, 9), (9, 18), (9, 19), (41, 18), (41, 19), (9, 31)):
        for rd in (0, 1, 2, 3):
            lines += [f'ee_w64(c, 1, {a & mask}ull); c->r_qhi[1] = {a >> 64}ull;',
                      f'ee_w64(c, 2, {b & mask}ull); c->r_qhi[2] = {b >> 64}ull;']
            if fn == 8:
                bits = {0: 32, 4: 16, 8: 8}[sa & ~1]
                lane = (1 << bits) - 1
                expected = sum((((a >> k & lane) + (-1 if sa & 1 else 1) * (b >> k & lane)) & lane) << k
                               for k in range(0, 128, bits))
            elif (fn, sa) == (9, 31):
                expected = sum((b >> (32 * k) & 0xFFFFFFFF) << (32 * i) for i, k in enumerate((1, 2, 0, 3)))
            else:
                expected = (a & b) if (fn, sa) == (9, 18) else (a ^ b) if fn == 9 else (a | b) if sa == 18 else ~(a | b) & ((1 << 128) - 1)
            if not rd: expected = 0
            w = 28 << 26 | 1 << 21 | 2 << 16 | rd << 11 | sa << 6 | fn
            lines += [recomp.plain(w), f'assert(ee_r64(c, {rd}) == {expected & mask}ull && c->r_qhi[{rd}] == {expected >> 64}ull);']
            cases += 1
    # The boot fallback must preserve already supported cfc2/ctc2 (CLIP, I).
    for reg, value in ((1, 0xCDEF), (16, 0xFC0), (18, 0xABCDEF), (20, 0x3FABCDEF),
                       (21, 0xBF800000), (22, 0x3F800000)):
        lines += [f'R(1) = {value}u;', recomp.plain(18 << 26 | 6 << 21 | 1 << 16 | reg << 11),
                  recomp.plain(18 << 26 | 2 << 21 | 2 << 16 | reg << 11), f'assert((u32)R(2) == {value}u);']
    for fn, x, y, lo, hi in ((26, -7, 3, -2, -1), (26, -2147483648, -1, -2147483648, 0),
                             (26, 7, 0, -1, 7), (27, 0xFFFFFFFF, 2, 0x7FFFFFFF, 1)):
        lines += [f'c->hi = 123; c->lo = 456; ee_w32sx(c, 1, (u32){x}ll); ee_w32sx(c, 2, (u32){y}ll);',
                  recomp.plain(28 << 26 | 1 << 21 | 2 << 16 | fn),
                  f'assert(c->hi == 123 && c->lo == 456 && (s64)c->lo1 == {lo}ll && (s64)c->hi1 == {hi}ll);']
    lines += ['return 0; }']
    out = ROOT / "build/recomp-regressions"
    out.mkdir(parents=True, exist_ok=True)
    source = out / "test.c"
    source.write_text("\n".join(lines))
    subprocess.run(["cc", "-O2", "-I" + str(ROOT / "runtime"), str(source), "-lm", "-o", str(out / "test")], check=True)
    subprocess.run([str(out / "test")], check=True)
    print(f"OK: MWo3 boundaries, entry 0x172DF8, {cases} MMI cases, COP2 and DIV1/DIVU1")


if __name__ == "__main__":
    main()
