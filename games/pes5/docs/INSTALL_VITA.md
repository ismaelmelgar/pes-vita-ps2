# Installing PES5 on PS Vita

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

**Status:** both apps have been tested on the console (five sessions, 2026-12-07 to 12-10): menus, Master League and matches run, below full speed and with hitches (black fades, occasional freezes).

Spanish version: [docs/es/INSTALAR_VITA.md](es/INSTALAR_VITA.md).

---

## 1. Prerequisites on the PS Vita

- A PS Vita with HENkaku and **VitaShell** (for FTP or USB transfers and VPK installation).
- `ur0:data/libshacccg.suprx` installed (required by `vitaGL` runtime shader compilation, same as `pes6-vita`).
- Roughly **2.2 GB** of free space on `ux0:` (for the PES5 ISO, both VPKs, the live match state, and Memory Card saves).
- Your own original European PES5 disc (`SLES-53544`) as an ISO; other regions and modified ISOs are refused. No game data or VPKs are distributed in this repository.

---

## 2. The Two PES5 Apps

Both apps use distinct Title IDs so they coexist on the LiveArea alongside `pes6-vita`, and both read from the same data folder (`ux0:data/pes5vita/`):

| App | VPK | Title ID | LiveArea Name | Purpose | Log File |
|---|---|---|---|---|---|
| Menus / Full boot | `pes5boot.vpk` | `PESV00105` | `Pro Evolution Soccer 5` | Boots from the ISO through menus, Memory Card (`mc0/`), and into matches | `ux0:data/pes5vita/boot.txt` |
| Live match | `pes5live.vpk` | `PESV00103` | `PES5 Vita match test` | Jumps straight into a match from an exported PCSX2 `.p2s` save state | `ux0:data/pes5vita/live.txt` |

---

## 3. Exact Files Required on the PS Vita

Copy the VPKs anywhere temporary (e.g. `ux0:vpk/`) to install them with VitaShell, and place the data files in **`ux0:data/pes5vita/`** with these exact names (mirroring `ux0:data/pes6vita/` in `pes6-vita`):

```text
ux0:vpk/
  pes5boot.vpk                        # Menus / full boot app (PESV00105)
  pes5live.vpk                        # Live match app (PESV00103)

ux0:data/pes5vita/
  pes5.iso                            # Required by BOTH apps (must be named pes5.iso)
  live-ram.bin                        # Required by pes5live.vpk (32 MiB, 33,554,432 B)
  live-spr.bin                        # Required by pes5live.vpk (16 KiB, 16,384 B)
  live-vram.bin                       # Required by pes5live.vpk (4 MiB, 4,194,304 B)
  mc0/                                # Used by pes5boot.vpk (PS2 Memory Card slot 1)
    BESLES-53544PES5OPT/              #   Option File (teams, kits, rosters)
    BESLES-53544PES5000/              #   Master League / other saves (optional)
    ...
  debug.txt                           # Optional runtime flags (plain text)
  settings.txt                        # Written by pes5boot.vpk: the screen format chosen at start
```

### Important notes on filenames

- **`pes5.iso`**: Both `vita/boot/main.c` and `vita/live/main.c` open `ux0:data/pes5vita/pes5.iso` (just as `pes6-vita` opens `ux0:data/pes6vita/pes6.iso`). Rename your ISO to `pes5.iso` on the Vita.
  - With `pes5live.vpk`, `pes5.iso` must be the same ISO the `.p2s` save state was made with.
- **`live-ram.bin`, `live-spr.bin`, `live-vram.bin`**: Generated from a PES5 match `.p2s` save state (`scene == 8`, `game.ovl` loaded at `0x8E9800`) using `tools/live.py`. Only needed by `pes5live.vpk`.
- **`mc0/`**: Mirrors PS2 Memory Card slot 1 (`runtime/card.c` reads `ux0:data/pes5vita/mc0/`). Each subfolder is a PS2 save directory (`BESLES-53544PES5...`). You can extract a `.ps2` memory card image into folders with `python3 ../../tools/mc_import.py Mcd001.ps2 out-dir`. Only used by `pes5boot.vpk`.
- **`debug.txt` (optional)**: Space- or newline-separated flags:
  - `pes5boot.vpk`: `sfx=0`, `voz=0`, `tandas=K`, `hz=60` (60 frames per second in PAL), `panoramico=0` or `aspect=4:3` (preselects 4:3 in the start menu)
  - Both apps: `panoramico=0` or `aspect=4:3` draws the original 4:3 picture centred with black bars (16:9 by default)
- **Start menu of `pes5boot.vpk`**: the first screen offers `16:9 widescreen` or `4:3 original` (up/down change it, X or START starts once released; with no input it starts after 3 s). The choice is saved in `ux0:data/pes5vita/settings.txt`; `panoramico=`/`aspect=` in `debug.txt` preselects over it.
- **60 Hz**: choose `Set Video Mode to NTSC(60Hz)` in the game's own video menu after the language (the game asks every time it boots).
  - `pes5live.vpk`: `vsync=1`, `hz=60`, `sfx=0`, `voz=0`, `publico=0`, `lod=1`, `lodms=25`, `lhilos=1`, `copiacola=0`, `copiamin=N` (DMA blocks under N bytes copied by core 0 instead of queued, default 128, `0` queues all; also in `pes5boot.vpk`), `pausas=MS` (`0` disables the pauses), `split=1` (animation and skeletons on core 2, off by default), `tandas=K` (default 8: a frame every K steps of a play-change transition; `0` runs them all at once)
  - `pes5boot.vpk`: `log=0` (no timing lines every 150 frames in `boot.txt`); `split_check=N` (core 0 reruns one split job in N serially and compares it; `1` = every 500 jobs; each sample stops core 0 to hash the 32 MB of EE RAM, a visible hitch: verification only, also in `pes5live.vpk`)

---

## 4. Preparing the Files on macOS

0. **One command**, from the repository root: `./build_vpk.sh path/to/PES5.iso` recognises the disc, builds `pes5boot.vpk` and leaves it in `out/` (see the [README](../../../README.md)). The steps below are the manual route, from `games/pes5/`.
1. **Build both VPKs** (never run while another `pes6-vita-sdk` container is running; both scripts enforce `JOBS<=2`):
   ```sh
   BOOT_JOBS=2 ./vita/boot/build.sh     # -> build/pes5boot.vpk
   LIVE_JOBS=2 ./vita/live/build.sh     # -> build/pes5live.vpk
   ```
2. **Export a PCSX2 match save state** (creates `live-ram.bin`, `live-spr.bin`, `live-vram.bin` under `build/live/<slot>/`):
   ```sh
   python3 tools/live.py \
     ~/Library/Application\ Support/PCSX2/sstates/"SLES-53544 (A48BE001).01.p2s" 1 \
     --iso "path/to/PES5.iso" \
     --reuse-code
   ```
3. **Stage everything under `build/vita-install/`** (gitignored; uses APFS clones on macOS):
   ```sh
   mkdir -p build/vita-install/vpk build/vita-install/ux0/data/pes5vita/mc0
   cp -c build/pes5boot.vpk build/pes5live.vpk build/vita-install/vpk/
   cp -c build/live/01/live-{ram,spr,vram}.bin build/vita-install/ux0/data/pes5vita/
   cp -c path/to/PES5.iso build/vita-install/ux0/data/pes5vita/pes5.iso
   cp -Rc path/to/your/extracted/saves/. build/vita-install/ux0/data/pes5vita/mc0/   # optional
   ```

---

## 5. Copying and Installing via VitaShell

1. Open **VitaShell** on the PS Vita and start USB or FTP (`SELECT`).
2. Copy the contents of `build/vita-install/ux0/data/pes5vita/` to **`ux0:data/pes5vita/`** on the Vita.
3. Copy `build/vita-install/vpk/pes5boot.vpk` and `build/vita-install/vpk/pes5live.vpk` to `ux0:vpk/` (or any temporary folder).
4. In VitaShell, select each `.vpk` and press `X` to install it (you can delete the `.vpk` files afterwards to save space).
5. Launch **`Pro Evolution Soccer 5`** (menus/full boot) or **`PES5 Vita match test`** (direct match) from the LiveArea.
6. After running, check `ux0:data/pes5vita/boot.txt` or `ux0:data/pes5vita/live.txt` for frame timings, disc reads, and diagnostics.
