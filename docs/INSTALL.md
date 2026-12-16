# Installing pes6-vita 1.0

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

[Español](es/INSTALAR.md) · [Release notes](RELEASE_NOTES.md)

pes6-vita runs the PS2 version of Pro Evolution Soccer 6 natively on a PS Vita. The project ships **no game
files**: you provide your own legally dumped disc, and the VPK is built from it on your computer.
An unofficial project, unrelated to Konami or Sony.

## What you need

- A PS Vita with homebrew (HENkaku/Enso) and VitaShell.
- **Your own dump of the European PES6 disc, SLES-54362 (PAL)**, as an `.iso` file. Other regions and
  editions do not work: the translated code and every address belong to this disc.
- **`libshacccg.suprx` in `ur0:data/`**, extracted from your own console (the usual homebrew guides explain how).
  Without it the app cannot compile its shaders and closes at start.
- A computer with **Docker** (Docker Desktop on macOS and Windows, Docker Engine on Linux), **Git**, **Python 3.9+**
  and about 4 GB of free disk space. On Windows, use WSL 2 (Ubuntu) with Docker Desktop's WSL integration turned
  on, and run every command below inside the Ubuntu terminal.

## 1. Build the VPK

The VPK contains code translated from your disc, so it is built on your computer and is for your console only:
**do not share it**. Install Docker and start it, then:

```sh
git clone https://github.com/ismaelmelgar/pes-vita-ps2.git pes-vita
cd pes-vita
./build_vpk.sh "/path/to/your/PES6.iso"
```

The script checks Docker, Python and the free space, verifies that the ISO is the supported disc (and refuses any
other with a clear message), extracts the two files the translator needs into `disc/`, translates and compiles the
game in Docker and checks that the VPK carries no disc data. The disc is identified by the SHA-256 of `SLES_543.62`
and the boot entry/PAL mode in `SYSTEM.CNF`; a different volume ID warns. A different `OVER.AFS` hash or different
sound/text archive sizes also warn and continue. The development
`OVER.AFS` is dated 2018 and is not a verified retail reference, so it must not be used to reject an original dump.
Overlay/native-hook compatibility is not guaranteed by the executable check alone; see the developer README.
It reads the ISO and never changes it. The first run
downloads the Vita SDK image (about 500 MB) and takes about 30 minutes (20 once the image is there); running it again reuses what is already done.
`--clean` starts from scratch; `--with-live` also builds the test app below.

The result is `out/pes6boot.vpk`.

| VPK | What it is |
|---|---|
| `pes6boot.vpk` ("Pro Evolution Soccer 6", `PESV00005`) | **The game.** Boots from your ISO: menus, memory card, matches, replays, sound. Install this one. |
| `pes6live.vpk` ("pes6-vita live", `PESV00003`) | A developer test app: it starts straight into a match exported from a PCSX2 save state and cannot leave it. You do not need it. |

## 2. Copy the files to the Vita

In VitaShell, press SELECT to connect over FTP or USB, then:

1. Copy `pes6boot.vpk` to `ux0:` and install it with X.
2. Copy your ISO as **`ux0:data/pes6vita/pes6.iso`** (that exact name). The app only reads it. A patched ISO (kits,
   faces, transfers) works here too, with its option file; the build still needs the original disc.
3. Check that `ur0:data/libshacccg.suprx` exists.

Data folder layout:

```
ux0:data/pes6vita/
  pes6.iso        your disc (required)
  mc0/            memory card slot 1, one folder per save (created by the game)
  debug.txt       options (optional, see below)
  boot.txt        log written by the app
  settings.txt    screen choice from the start menu (written by the app)
```

## 3. Optional: bring your old saves

Saves from PCSX2, AetherSX2/NetherSX2 or a real PS2 card image can be copied into `ux0:data/pes6vita/mc0/` with
`tools/mc_import.py`: see [Importing your old PES6 saves](IMPORT_SAVES.md). Only SLES-54362 saves work.
The card behaves as a 64 MB card.

## 4. Options (`debug.txt`)

Plain text in `ux0:data/pes6vita/debug.txt`, options separated by spaces or lines; `#` starts a comment.
Without the file, the defaults below apply. Read once, when the app starts.

| Option | Default | Effect |
|---|---|---|
| `hz=60` | 50 Hz | Runs the game at 60 frames per second instead of PAL 50. See the limitations. |
| `sfx=0` | on | Turns off sound effects. |
| `voz=0` | on | Turns off commentary and music. |
| `split=1` | off | Splits animation work over two cores. Slightly faster, but **breaks skeletons** (see below). Leave it off. |

Example:

```
# ux0:data/pes6vita/debug.txt
hz=60
```

The other options in the code (`tandas`, `pausas`, `copiacola`, `copiamin=N`, `publico`, `lod`, `lodms`, `fibers`, `split_check`) are
for testing; their defaults are the tuned ones.

## Screen: 16:9 or 4:3

Before the game starts, `pes6boot` shows a short menu: 16:9 widescreen or 4:3 original. Up/down to change, X or START
to play; with no input it starts after 3 s. The choice is saved in `settings.txt` and preselected next time.

## Optional: your own bubble and LiveArea pictures

The VPK carries a plain drawing of a pitch, because the project cannot ship the game's art. To use your own pictures,
put them in a folder named `art/` at the root of the repository (Git ignores it) before running `build_vpk.sh`:

| File | Used for | Size it is cropped to |
|---|---|---|
| `art/icon0.png` (or `.jpg`) | the bubble on the home screen | 128×128 |
| `art/bg.jpg` (or `.png`) | the LiveArea background | 840×500 |
| `art/startup.png` (optional) | the start button picture; without it, `bg` is used | 280×158 |

Each picture is cropped to fill its size and reduced to 256 colours, as the Vita requires. This needs Pillow
(`pip3 install pillow`). The result only affects your own VPK. For PES5, use `games/pes5/art/` with the same names.

## Controls

The Vita's buttons and sticks act as the DualShock 2. L2/R2 and L3/R3 are the rear touch panel quadrants.
The PS button closes the app. Videos are skipped.

## Known limitations

- **`split=1` can break skeletons:** players with bent-backwards knees or legs, stiff goalkeeper arms, mostly in
  replays. It is off by default; keep it off.
- **60 Hz does not always fit in the frame budget:** a frame at 60 Hz has 16.7 ms and the game's core needs
  about 17-18 ms in a match, so 60 Hz drops some frames (52.4 fps measured in pes6live). 50 Hz is the reference
  mode. Choose 60 Hz in the game's first menu (it asks at every boot) or set `hz=60` in `debug.txt`.
- **The live test app cannot leave the match**; use `pes6boot`.
- Busy moments (penalty-area scrambles with many players, some cut-scenes) can dip below 50 fps.
- Online and network modes are not included.

## Troubleshooting

- **The app closes at start or shows nothing:** check `ur0:data/libshacccg.suprx`.
- **An error screen with an error code:** the reason stays on screen until you press START. The usual one
  is the ISO missing or misnamed: it must be `ux0:data/pes6vita/pes6.iso`, the SLES-54362 disc.
- **Anything else:** copy `ux0:data/pes6vita/boot.txt` (and `live.txt` if you used the live app) and attach it to
  your report, with your `debug.txt`.
- **Saves do not appear:** the folders must sit directly in `mc0/` with names like `BESLES-54362PES6OPT`.
