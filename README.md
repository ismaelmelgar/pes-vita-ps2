# pes-vita-ps2

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

[Español](README.es.md)

**Pro Evolution Soccer 6 and Pro Evolution Soccer 5 (PS2) running natively on the PS Vita.** No emulator: the game's
own R5900 code is translated to C by a static recompiler (`tools/recomp.py`) and compiled for the Vita's ARM CPU with
VitaSDK. Both games share the Konami engine, so they share the recompiler and the runtime: PES6 lives at the
repository root and PES5 in [games/pes5/](games/pes5/), which reuses it.

| Game | Disc it needs (original only) | State |
|---|---|---|
| Pro Evolution Soccer 6 | European PAL, SLES-54362 | Version 1.0: the whole game, 45–50 fps in matches |
| Pro Evolution Soccer 5 | European PAL, SLES-53544 | Experimental: menus, Master League, matches and replays run on the Vita, about 44 fps in matches ([details](#pro-evolution-soccer-5)) |

You build the VPK yourself, from **your own copy of the game**, with one command. The repository holds no game code,
data or BIOS. An unofficial fan project, unrelated to Konami or Sony.

## What works (PES6)

- **The whole game:** menus, exhibition matches, Master League, leagues and cups, Edit mode, training, replays.
  Network modes are not included.
- **16:9 widescreen** (or the original 4:3, unstretched, with black bars), chosen in a small menu at start.
- **50 Hz PAL**, with optional 60 Hz.
- **Sound:** effects, commentary and music, mixed on their own core.
- **Memory card** as a folder on the Vita (64 MB of space), plus a tool to import your saves from PCSX2,
  AetherSX2/NetherSX2 or a real PS2 card image.
- **The controls:** the Vita works as a DualShock 2; L2/R2 and L3/R3 are on the rear touch panel.

**Performance:** matches run at 45–50 fps most of the time. Crowded moments, such as corners and scrambles in the
penalty area with the wide camera, can dip to around 40 fps. Menus run at full speed.

## What you need

- A PS Vita with homebrew (HENkaku/Enso) and [VitaShell](https://github.com/TheOfficialFloW/VitaShell).
- **`libshacccg.suprx` in `ur0:data/`**, extracted from your own console
  ([guide](https://samilops2.gitbook.io/vita-troubleshooting-guide/shader-compiler/extract-libshacccg.suprx)).
- **Your own dump of the European PES6 disc, SLES-54362 (PAL)**, or of the **European PES5 disc, SLES-53544 (PAL)**,
  as an `.iso`. Other regions and editions do not work: every translated address belongs to these discs.
  The build script recognises the disc and refuses any other. **Patches work:** once built, copy a patched ISO to the
  Vita in place of the original, with its option file (tested on both games).
- A computer with **Docker**, **Git**, **Python 3.9+** and about 4 GB of free disk space. It runs on macOS and Linux,
  and on Windows through WSL 2 (Ubuntu) with Docker Desktop's WSL integration turned on.

## Build the VPK

```sh
git clone https://github.com/ismaelmelgar/pes-vita-ps2.git pes-vita
cd pes-vita
./build_vpk.sh "/path/to/your/PES6.iso"      # or your PES5 ISO
```

The script checks the prerequisites, verifies the ISO (it only reads it), translates and compiles the game inside
Docker, and checks that the result carries no disc data. The first run downloads the Vita SDK image (about 500 MB)
and takes about 30 minutes; running it again reuses what is already done. `--clean` starts from scratch.

The result is **`out/pes6boot.vpk`** (**`out/pes5boot.vpk`** for PES5). It contains code translated from your disc: it is for your console only,
**do not share it**.

## Install on the Vita

These steps are for PES6; for PES5 see [its section](#pro-evolution-soccer-5). In VitaShell, press SELECT to connect over FTP or USB, then:

1. Copy `out/pes6boot.vpk` to `ux0:` and install it with X.
2. Copy your ISO as **`ux0:data/pes6vita/pes6.iso`** (exactly that name).
3. Check that `ur0:data/libshacccg.suprx` exists.

Start **Pro Evolution Soccer 6**. The full guide, with troubleshooting, is in [docs/INSTALL.md](docs/INSTALL.md).

### Bring your old saves (optional)

```sh
python3 tools/mc_import.py Mcd001.ps2 my-card
```

Then copy the `BESLES-54362PES6…` folders into `ux0:data/pes6vita/mc0/`.
See [Importing your old PES6 saves](docs/IMPORT_SAVES.md).

## Options

Write them in `ux0:data/pes6vita/debug.txt`, separated by spaces or new lines (`#` starts a comment). They are read when
the app starts; without the file, the defaults apply.

| Option | Default | Effect |
|---|---|---|
| `hz=60` | 50 Hz | Runs at 60 Hz (NTSC timing). The game can also ask at boot. It does not always hold 60 fps. |
| `panoramico=0` | from the start menu | Forces 4:3 (`panoramico=1` forces 16:9) |
| `sfx=0` | on | Turns off sound effects |
| `voz=0` | on | Turns off commentary and music |
| `lod=0` | on (PES6), off (PES5) | Always draws players with their most detailed model. Slower. In PES5, `lod=1` turns detail levels on, but the goalkeeper's ball can float and arms go stiff. |

The remaining options in the code are for testing; their defaults are the tuned ones.

## Known issues

- Crowded penalty-area moments and some cut-scenes can dip below 50 fps.
- 60 Hz does not hold a full 60 fps: a frame then has 16.7 ms, and the game sometimes needs more.
- `split=1` (off by default) can bend players' legs the wrong way. Leave it off.
- If something goes wrong, the log is `ux0:data/pes6vita/boot.txt`: attach it to your report, with your `debug.txt`.

## Pro Evolution Soccer 5

Experimental. It reuses the PES6 recompiler and runtime with a per-game profile
([games/pes5/profiles/pes5.json](games/pes5/profiles/pes5.json)) and its own small layer in [games/pes5/](games/pes5/).

- **State on the Vita** (five console sessions, 7 to 10 December 2026): it boots through the menus, loads the memory
  card and Master League, and plays matches in 16:9 or 4:3, at about 34–45 fps, with hitches: black fades when the
  camera changes (corners, free kicks) and occasional freezes. Sound effects, commentary and music play. A later
  test (14 December 2026, original disc, empty memory card): menus, a match and replays look right, 44 fps on average
  in matches.
- **Build:** `./build_vpk.sh "/path/to/your/PES5.iso"` gives `out/pes5boot.vpk`. `--with-live` is PES6 only.
- **Install:** install `out/pes5boot.vpk`, copy your ISO as **`ux0:data/pes5vita/pes5.iso`** and start
  **Pro Evolution Soccer 5**. It has its own data folder and title id (`PESV00105`), so it sits next to PES6. Saves go
  in `ux0:data/pes5vita/mc0/` (`BESLES-53544PES5…` folders, imported with `tools/mc_import.py` as above).
- **Options:** `ux0:data/pes5vita/debug.txt`, the same as PES6's plus a few for testing.
- Full guide: [games/pes5/docs/INSTALL_VITA.md](games/pes5/docs/INSTALL_VITA.md). How PES5 reuses PES6: [docs/PES5.md](docs/PES5.md).

## Roadmap

The goals are better performance (steady 50 fps in PES6, and PES5 at the same level) and support for every PES released on the PS2, all running natively on the Vita.

In progress, a technical improvement: the repository root holds both the shared core (recompiler, runtime, graphics,
sound, memory card) and PES6, while PES5 sits on top of it in `games/pes5/`. PES6 is moving to `games/pes6/`, so that
the root keeps only the shared core and every game, the next ones included, has its own folder with its profile. The
result for the player will not change: the same VPKs, built with the same `build_vpk.sh`.

## How it works

- **Recompiler:** `tools/recomp.py` reads the PS2 executable and the match overlays from your disc and translates each
  R5900 function to C. That includes the 128-bit multimedia instructions, the FPU with PS2 semantics, and the VU0
  macro mode. `tools/test_ball.py` checks the translated physics against a reference interpreter.
- **Runtime:** it reimplements the parts of the PS2 the game talks to: the kernel and threads, the DMA and VIF, the
  GS (drawn with [vitaGL](https://github.com/Rinnegatamante/vitaGL)), the SPU2 and ADX audio, the controller, the
  memory card and disc reads from the ISO.
- **Four cores:**
  - Core 0 runs the game.
  - Core 1 draws.
  - Core 2 handles copies and animation.
  - Core 3 handles audio and the logs.
- **Speed-ups:** hot game functions are replaced with exact native versions, each checked against the original
  translation.

More: [memory card](docs/MEMORY_CARD.md), [references](docs/REFERENCES.md).

## Credits

- [pes6decomp](https://github.com/Subarasheese/pes6decomp) by Subarasheese, used as a reference to check results.
- [VitaSDK](https://vitasdk.org), [vitaGL](https://github.com/Rinnegatamante/vitaGL) by Rinnegatamante, and
  [VitaShell](https://github.com/TheOfficialFloW/VitaShell) by TheFloW.
- [PCSX2](https://pcsx2.net), used to study the game and to compare results.
- Pro Evolution Soccer 6 and Pro Evolution Soccer 5 belong to Konami. This project includes none of their files.

## License

The project's own code is under the [MIT license](LICENSE). Code translated from the games (`build/`, `games/pes5/build/`, the VPKs) is not
part of the project and must not be distributed.
