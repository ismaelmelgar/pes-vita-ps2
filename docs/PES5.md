# Reusing the `pes6-vita` port for PES 5 (PS2)

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

[Español](es/PES5.md)

**Date:** 2026-12-04 · **Scope:** static and build analysis on the host (Mac); the repository is not modified and PES 5 is not run in PCSX2 or on Vita.

## Conclusion

**Almost all of `pes6-vita`'s architecture and code can be reused for PES 5.** Essentially the same engine, compiled with the same compiler (`MW MIPS C Compiler 2.4.1.01`), with the same `MWo3` overlay format, byte-identical VU1 microcode, audio formats and R5900 instruction set. Game code (`game.ovl`) diverges substantially internally, but with static recompilation this **does not require rewriting logic**, only parameterizing binary addresses and metadata.

| Port component | Reuse | Reason |
|---|---|---|
| Translator (`tools/recomp.py`) and `runtime/ee.h` | **With minimal adjustments** | Translates PES 5 without new unsupported opcodes and builds without warnings on Mac; only 5 constants change (`.text`, `MATCH`, `WAIT`/`DI_EI`, `DMA_HANDLER`, executable `PT_LOAD` filter). |
| Graphics (`vita/gfx/*`: `lists.c`, shaders, renderer) | **As is** *(assumed at runtime)* | The 15.744 B of VU1 microcode (and the complete 24.144 B of VU microcode) are **byte-identical**. No PES6 addresses in `vita/gfx/`. |
| ADX audio (`tools/audio_afs.py`, `vita/audio/*`) | **As is** | 100 % standard unencrypted ADX at 24 kHz; `0_TEXT.AFS` repeats the 24 `aPDT` banks and 34 ADX files; `CRI_ADXI`, `LIBSD`, `SDRDRV` and `CDVDSTM` are byte-identical. |
| Live harness, controller and tests (`vita/live/*`, `tools/*.py`) | **With adjustments (per-game profile)** | Main loop, vblank, DMA and `libpad` are equivalent 1 to 1, but function addresses, `$gp` and RAM variables are embedded. |
| SPU2 effects (`AUDIO.IRX`) and match RAM state | **To be verified** | `AUDIO.IRX` differs by 560 B; RAM variable addresses (`FRAME_SKIP`, `LOGIC_OFF`, counters) require PCSX2 save states or a PES 5 boot trace. |

---

## 1. Disc, executable and `MWo3` modules

| Item | PES 5 (`SLES-535.44`, PAL, v1.02) | PES6 (`SLES-543.62`, PAL, v1.01) |
|---|---|---|
| ISO / executable | 2,13 GiB / 2.832.208 B (SHA-256 `5c2be4d4…`) | 1,53 GiB (mod. 2018) / 3.057.568 B (`764abd5c…`) |
| `$gp` / resident `.text` | `0x3B5670` / `0x100000..0x345E60` | `0x3EF370` / `0x100000..0x372AE0` |
| `PT_LOAD` segments containing data | 2 (`PT[0]` code+data and `PT[36]` zeroed 12 KiB RW at `0x1D82000`) | 1 (`PT[0]`) |
| AFS files | `0_SOUND`, `0_TEXT`, `{E,F,G,S}_{SOUND,TEXT}`, `OVER.AFS` (12,0 MB); `MODULE.AFS` (755 KB) and `BOOT.AFS` (513 KB) are Konami containers (`00060000`), not `AFS\0` | `0_SOUND`, `0_TEXT`, `S_SOUND`, `S_TEXT`, `OVER.AFS` (13,3 MB) |
| `MWo3` overlays in `OVER.AFS` | **35** (all with equivalent empty `PT_LOAD`) | **37** (adds `connect.ovl` and `realconditionP.ovl`) |
| Load base regions | 11 bases (`0x5D1000`, `0x7B7000`, `0x86A000`, `0x8B1000`, `0x8E9800`, `0xA90800`, `0xB2C000`, `0xCAB800`, `0xCE0800`, `0xDE0800`, `0x3000000`); table of 13 regions at `0x3AD600` | 11 bases (`0x61F800`, `0x802800`, `0x8B2800`, `0x8F6000`, `0x930000`, `0xAE1800`, `0xB8F800`, `0xCCE000`, `0xD07000`, `0xE07000`, `0x3000000`); 14 regions at `0x3E7300` |
| Match (`game.ovl`) | Member 8, `MWo3` id **18**, `0x8E9800` (3,75 MB `.text`) | Member 9, `MWo3` id **17**, `0x930000` (3,58 MB `.text`) |

All 35 PES 5 overlay names exist in PES6. `MODULE.AFS` groups 17 IRX files and `BOOT.AFS` includes an identical copy of `bootset.ovl` and an `aPDT` bank. In `IOP/`, `CRI_ADXI`, `LIBSD`, `SDRDRV`, `CDVDSTM`, `PADMAN` and `IOPINT` are **byte-identical**; only `AUDIO.IRX` differs (66.304 vs 66.864 B).

## 2. Code similarity (PES6 functions in PES 5)

Normalization applied: mask external `jal` and `j` targets (internal `j` targets become relative to function start), `lui` pairs (RAM/overlay range `0x000E..0x0301`) + `addiu`/`ori`/loads/stores using that register (respecting the `jal`/`jalr` *delay slot*) and `$gp`-relative offsets.

| Scope or area (direct subgraph in resident + `game.ovl`) | PES6 funcs | Identical | Same normalized | Instructions covered | PES 5 equivalent |
|---|---:|---:|---:|---:|---|
| **Resident (`SLES`)** | 9.729 | 9,0 % (874) | **57,3 %** (5.576) | 34,2 % | `SLES_535.44` (9.021 funcs) |
| **`game.ovl`** | 4.550 | 1,9 % (87) | **16,3 %** (742) | 1,6 % | `game.ovl` (4.127 funcs) |
| **Resident + `game.ovl`** | 14.279 | 6,7 % (963) | **44,4 %** (6.345) | 15,1 % | 13.148 funcs |
| **Total (resident + all `OVER.AFS`)** | 31.955 | 5,1 % (1.627) | **33,6 %** (10.742) | 12,9 % | 26.763 funcs |
| Ball physics (`0x285100`) | 56 (34r/22o) | 16,1 % (9) | **58,9 %** (33) | 23,1 % | **`0x2894A0`** (1.620 vs 1.624 insts, J=0,81) |
| Logic (`Scene_Dispatch` `0x17A3C0`) | 5.794 | 6,9 % (402) | **37,5 %** (2.172) | 9,1 % | **`0x179C00`** (same normalized) |
| Drawing (`Task_RunFrame` `0x120E80`) | 184 (184r) | 25,0 % (46) | **91,8 %** (169) | 82,2 % | **`0x1207E0`** (66 vs 59 insts, same 9 calls) |
| Main loop (`0x1201B0`) | 6.625 | 7,3 % (485) | **43,8 %** (2.905) | 11,6 % | **`0x11FA10`** (same normalized; 7 steps 1 to 1) |
| Controller (`0x111EF8`, `0x111F70`) | 9 (9r) | 55,6 % (5) | **100,0 %** (9) | 100,0 % | **`0x111F38`**, **`0x111FB0`** (`Pad_UpdateAll` `0x153DE0`, 97,0 %) |
| Sound (`0x24FA00`) | 20 (20r) | 50,0 % (10) | **95,0 %** (19) | 82,0 % | **`0x24E380`** (same normalized) |

The system core (controller, sound, drawing tasks, loop, DMA `0x144430`/`0x144640`/`0x1449C0` and vblank `0x14A2B0`) is almost intact (92–100 %). In `game.ovl`, the low exact match rate is explained by structure offset and match logic changes. For functions of ≥4 instructions, normalized matching is 53,4 % in the resident and 28,8 % overall.

## 3. Graphics (VU1), 4. Audio (AFS) and 5. Translator

- **VU1 (verified):** the **15.744-byte** block (1.968 instructions, 8 VIF `MPG` packets at `0x000..0x7AF`, SHA-256 `0ef8814d19c11ff3…`) appears in `SLES_535.44` at VA `0x389514` (PES6: `0x3BF694`) with **0 differing bytes**. The 9 entries used in PES6 (`0x02, 0x0C, 0x0E, 0x12, 0x1A, 0x1C, 0x26, 0x28, 0x2A`) and the 6 unused ones are identical; so is the complete 24.144 B block (`0x387480..0x38D2D0`).
- **Audio (verified on host with unchanged `tools/audio_afs.py`):** `0_SOUND.AFS` (372 entries, 356,6 MiB, 230 min, 2ch/24 kHz) and `{E,F,G,S}_SOUND.AFS` (10.922 entries each, 10.863 mono + 59 stereo at 24 kHz, 258–315 MiB) are **100 % standard unencrypted ADX** (0 nonstandard in `0_SOUND` and `S_SOUND`). `0_TEXT.AFS` (386,3 MiB) contains the same **24 `aPDT` banks** (entries 8997–9020, 10,3 MiB), **34 stereo ADX files** and **15 WAV files**. Samples from `0_SOUND`, `S_SOUND` (stereo and mono) and `0_TEXT` were decoded to WAV without errors.
- **Translator (verified on host):** `build/pes5/recomp_pes5.py` (copy of `tools/recomp.py` adapted to `SLES_535.44` and `MATCH={3,13,18,32}`) translates:
  - Ball (`0x2894A0`): **65** funcs, **0** unsupported insts (PES6: 70 / 0).
  - Direct loop (`0x11FA10`): **6.439** funcs, **71** unsupported insts (PES6: 7.226 / 71).
  - Match with `indirect=True` (`0x11FA10, 0x179C00, 0x1207E0, 0x1449C0`): **13.580** funcs (0 outside code) and **120** unsupported insts (PES6: 14.387 / 122), with **0 new unsupported instruction types** (same profile, led by `BREAK` 77 vs 78).
  - **Mac build (`cc -O1 -fPIC -DEE_HOST -Iruntime` + `runtime/frame.c`):** **OK** — 109 units linked into `pes5_frame.dylib` (64,7 MB) in 57,9 s, **0 errors and 0 warnings**.

## 6. What to separate to support both games (PES6 constants)

A per-game profile (a JSON/header shared by Python and C) with ~20 addresses and metadata would suffice. **`vita/gfx/*` and `vita/audio/adx.*` contain no PES6 constants.**

| File | Lines | PES6-specific constants to parameterize |
|---|---|---|
| `tools/recomp.py` | 10, 15, 19–21, 37, 251 | `MATCH={3,15,17,33}`, `SLES_*`, filter executable `PT_LOAD` (`flags&1`), `.text` end `0x372AE0`, `WAIT`/`DI_EI` ranges (`0x144A90..0x144B50`, `0x105380..0x1053B0`) |
| `runtime/ee.h` | 44–45, 52 | `WAIT` (`0x144A90..0x144B50`), `DMA_HANDLER` (`0x145020`) |
| `runtime/frame.c` / `hostlib.c` | 21 / 10, 27 | `$gp = 0x3EF370` / symbol `f_00285100` |
| `vita/live/live.c` | 9–12, 137, 143, 153 | `VBLANK` (`0x14AA30`), `FRAME_SKIP` (`0x4FDC12`), `FRAME_VBLANKS` (`0x4FDC11`), `LOGIC_OFF` (`0x3F77A4`), `$gp`, `steps[]` (`0x153E20, 0x17A3C0, 0x120E80, 0x1210E0, 0x120450`) |
| `vita/live/main.c` / `mac.c` | 14, 107 / 79 | `DIR`, vblank counter `0x3E9830` and counter `0x3F7790` |
| `vita/main.c` | 14, 21, 76, 134, 142 | `DIR`, `f_00285100`, `$gp`, `0x120E80`, `0x17A3C0` |
| `vita/{,live/,gfx/,audio/}build.sh` | 16 / 20 / 13 / 12 | `TITLE_ID` (`PESV00001..4`) and VPK names (and `DIR` in `vita/audio/main.c:12`) |
| `tools/live.py` | 18–20, 95, 154 | `STEPS`, `VBLANK`, `FRAME_SKIP`, `FRAME_VBLANKS`, `LOGIC_OFF`, `PAD` (`0x111F70, 0x111EF8`), `game.ovl` header `(MWo3, 17)` at `0x930000`, `$gp` |
| `tools/test_frame.py` / `export_frame.py` | 19–20, 87, 99–103, 219 / 50 | `ENTRY`, `TASK`, `DMA_HANDLER`, `$gp`, `WAIT`/`DI_EI`, `game.ovl` signature at `0x930000` |
| `tools/test_ball.py` | 14–15, 46, 50–51 | `BALL`, `DT_PTR`, `OWNER`, `ENTRY`, `$gp`, pointer `0x3E7574`, air constants `0x591BF8`/`0x591C00` |
| `tools/measure_frame.py` / `measure_gfx.py` | 14–17, 24, 48 / 15–23, 79, 242 | `STEPS`, `TASKS`, `WAIT`, `DI_EI`, `DMA_SEND`, `DMA_HANDLER`, `FRAME_SKIP`, `$gp`, `game.ovl` signature |
| `tools/pad_probe.py` / `audio_rpc.py` | 16–20, 50, 82, 91 / 16–28, 78, 83 | `GET_STATE`/`PAD_READ`, `PAD_OUT`/`DMA_AREA`, `CLIENTS`, `SIF`/`STUBS`/`WATCH`, `STEPS`, `WAIT`/`DI_EI`, `$gp`, `game.ovl` signature |
| `tools/modules.py` / `boot_trace.py` | 12–14 / 18–22, 44–46 | `MODULE_TABLE`/`REGION_BASES`/`REGION_NEXT`/`REGION_PTR`; `BSS_LOOP`, `FRAME`, `SCENE`, `PAD_*`, `WATCH`, `DELAY`, `SIF` table |

## Verified versus assumed and how to reproduce

- **Executed (Mac host):** minimal PES 5 extraction with `7zz`, ELF/AFS/IRX inspection, function and area comparisons, byte-for-byte VU1 microcode comparison, AFS listing and decoding with `tools/audio_afs.py`, PES 5 translation with `build/pes5/recomp_pes5.py` and compilation to `.dylib` with `cc`.
- **Assumed (not executed):** that PES 5 does not use the 6 VU1 entries unseen in PES6 during matches; that frame cost on Vita and GS effects are equivalent; that the 560 B difference in `AUDIO.IRX` does not change RPC protocol `0x770`. PES 5 has not run in PCSX2, the interpreter or on Vita.
- **Reproduction (from the repository root, after extracting with `7zz e -obuild/pes5/disc "ps2-rom/PES 5 (Europe) (En,Fr,De,Es).iso" SYSTEM.CNF SLES_535.44 OVER.AFS MODULE.AFS BOOT.AFS`):**
  1. Disc and modules: `python3 build/pes5/analyze_disc.py` and `python3 tools/modules.py`.
  2. Code and areas: `python3 build/pes5/compare_code.py`.
  3. VU1 microcode: `python3 build/pes5/compare_vu1.py`.
  4. Audio: `python3 tools/audio_afs.py "ps2-rom/PES 5 (Europe) (En,Fr,De,Es).iso" 0_SOUND.AFS` (and `S_SOUND.AFS`, `0_TEXT.AFS`).
  5. Translator and Mac build: `python3 build/pes5/test_recomp_pes5.py`.
