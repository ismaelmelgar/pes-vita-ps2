# pes-vita-ps2 1.0 release notes

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

[Español](es/NOTAS_VERSION.md) · [Installation](INSTALL.md)

The first release: PES6 (PAL, SLES-54362) playable on a real PS Vita, from the title screen to the end of a match,
in widescreen and at 50 Hz, together with an experimental PES5 (PAL, SLES-53544) built on the same recompiler and
runtime. Built from your own disc; no game files are included.

**Patches work in both games.** Community patches (kits, faces, transfers, with their option file) have been tested
on PES6 and PES5 without problems: build from your original disc, then copy the patched ISO to the Vita in place of
the original.

## PES5 (experimental)

- Lives in `games/pes5/` and reuses the PES6 recompiler and runtime with its own profile. `build_vpk.sh` recognises the
  disc and builds `out/pes5boot.vpk` ("Pro Evolution Soccer 5", `PESV00105`, data in `ux0:data/pes5vita/`).
- Tested on the Vita with the original disc (14 December 2026): menus, a match and replays look right, about 44 fps in
  matches. Master League and 4:3 ran in earlier console sessions.
- Player detail levels (`lod`) are off by default: PES5 lacks PES6's level cap, and the far levels made the ball float
  in the goalkeeper's arms and stiffened the players' arms. `lod=1` in `debug.txt` turns them on.
- An option file made for a patched game can show wrong kits or black boxes on the original disc.

# PES6

## What works

- **Static recompilation** of the game's R5900 code to C (`tools/recomp.py`), compiled for the Vita with VitaSDK.
  Resident code and overlays, including Edit, results, leagues, cups and training. Network modules are excluded.
- **Boots from your ISO** (`ux0:data/pes6vita/pes6.iso`, read-only) through the menus to the match and back.
  Disc reads run on their own thread.
- **Graphics:** the GS command stream is drawn with OpenGL (vitaGL) on its own core, with mip levels, fades,
  additive and fixed-alpha blending, and widescreen clipping.
- **Sound:** sound effects from the game's banks, commentary and music from its ADX tracks, mixed on a separate core.
- **Memory card:** slot 1 as the folder `ux0:data/pes6vita/mc0/`, 64 MB of space (Option File, Master League,
  replays), and `tools/mc_import.py` to bring saves from PCSX2, AetherSX2/NetherSX2 or a PS2 card image.
- **Controls:** buttons and sticks as a DualShock 2; L2/R2 and L3/R3 on the rear touch panel.
- **Options** in `debug.txt` without rebuilding, among them `hz=60`, `sfx`, `voz` and `split`.
- **Format menu** when the menus app opens: 16:9 (preselected) or 4:3, arrows to change, X or START to play, starts
  on its own after 3 s; the choice is kept in `ux0:data/pes6vita/settings.txt` and `panoramico=` in `debug.txt` still
  overrides it (b21814c). 4:3 keeps the original projection, centred with black bars, unstretched (f6257ab), and
  clips to its window so nothing is drawn over the bars (d1b87f9).
- **60 Hz from the game's own first menu:** choosing 60 Hz switches to the 448-line NTSC mode and fills the 16:9 screen
  with the same framing as PAL (3972b4b). The game asks at every boot; `hz=60` in `debug.txt` still forces it.
- **No stale poses:** a player who enters the picture (mostly on replay camera cuts) is no longer drawn for one frame
  with the pose from the last time he was visible (3df0d5a).
- **Original dumps accepted:** `build_vpk.sh` identifies the disc by its executable (SLES_543.62 and SYSTEM.CNF) and
  only warns when other data, such as OVER.AFS, differs from the known copy (36a6977).
- **Packaging:** both apps are version 01.00, titled "Pro Evolution Soccer 6" (menus) and "PES6 Vita match test" (live), with our
  own placeholder LiveArea images (`tools/livearea.py`, no game art). The start screen, `boot.txt` and `live.txt` begin
  with `pes6-vita 1.0 (<git commit>)`. Title IDs are unchanged, so 1.0 installs over earlier builds.
- **Offside line in 16:9:** the game's own screen edges are widened with the picture, so the offside line reaches the
  sides of the screen (faa8e38).
- **Player detail levels (lod) on by default,** capped at level 2 so legs and the ball stay right (33399d5, 219f47f);
  `lod=0` in `debug.txt` turns it off.
- **Exact native versions of hot functions** (texture cache lookups, pose interpolation, small DMA copies) for speed,
  each checked against the translated original.
- **Your own bubble and LiveArea pictures:** put them in `art/` (ignored by Git) before building; see the installation
  guide.
- **License:** the project's own code is MIT (`LICENSE`); the game is not included and remains Konami's.

## Performance (measured on the Vita, CPU 444 MHz, GPU 222 MHz, 50 Hz)

| Build | Match | Game core (core 0) |
|---|---|---|
| pes6boot RC7, 2026-12-14, wide camera | 47.1 fps average over match blocks | 19.2 ms average |
| pes6boot, 2026-12-08 night (vita37) | median 49.2 fps | 18.4 ms per frame |
| pes6boot, 2026-12-08 afternoon (vita36) | median 49.8 fps | 17.4 ms, the same as the live app |
| pes6live, 2026-12-08 night (vita37) | 48.3 fps | 16.6 ms; draw core in the penalty area 8.7 ms (was 11) |

For comparison, the first live match measured on the Vita ran at 25.8 fps. The menus app now matches the
match-only test app. At 60 Hz (`hz=60`, 2026-12-09) pes6live ran at 52.4 fps with the game core at 17.0 ms.

## Known issues

- `split=1` (off by default) can break skeletons: knees and legs bent backwards, stiff goalkeeper arms, mostly in
  replays.
- 60 Hz does not hold a full 60 fps yet (52.4 fps in pes6live): the game core does not always fit in 16.7 ms. The game
  does not save the choice and asks again at every boot.
- 60 Hz chosen from the game's menu in pes6boot, the stale-pose fix and the 4:3 fix (the game no longer paints over the
  black bars on the Vita, d1b87f9) are tested on the Mac, not yet confirmed on the Vita.
- Busy moments (penalty-area scrambles, some cut-scenes, loading transitions) can dip below 50 fps.
- The live test app cannot leave the match.

## What's next

The goals are better performance (steady 50 fps in PES6, and PES5 at the same level) and support for every PES released on the PS2, on the Vita. Under way: PES6 moves to `games/pes6/`, so the
repository root keeps only the core shared by every game.

