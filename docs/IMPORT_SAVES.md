# Importing your old PES6 saves

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

[Español](es/IMPORTAR_PARTIDAS.md)

The menus app (`pes6boot`) stores each PS2 memory card slot as a folder on the Vita: `ux0:data/pes6vita/mc0/` (slot 1).
Every save is a sub-folder named like `BESLES-54362PES6OPT` with the same files a real PS2 card holds.
So you can bring saves made on PCSX2, AetherSX2/NetherSX2 (Android, Retroid…) or a real PS2 (via a card image).

## What you need
- Your memory card image: a `.ps2` file of 8 MB (PCSX2: `memcards/Mcd001.ps2`; AetherSX2/NetherSX2: its `memcards` folder).
  Only the European PES6 (SLES-54362) saves work with this port.
- A computer with Python 3 and this repository.
- VitaShell's FTP (or USB) to copy files to the Vita.

## Steps
1. Extract the card into folders:
   ```sh
   python3 tools/mc_import.py Mcd001.ps2 my-card
   ```
   You get one folder per save, e.g. `my-card/BESLES-54362PES6OPT` (Option File), `BESLES-54362PES6000`
   (Master League No. 1)… The title of each save is in its `icon.sys`.
   To copy only some saves: `python3 tools/mc_import.py Mcd001.ps2 my-card BESLES-54362PES6OPT BESLES-54362PES6000`.
2. Back up what you already have on the Vita: copy `ux0:data/pes6vita/mc0/` to your computer.
3. Copy the `BESLES-54362PES6…` folders into `ux0:data/pes6vita/mc0/` (same names). A folder with the same name is overwritten.
4. Start the menus app. The game finds the Option File and the saves as on a PS2.

## Notes
- PES5 saves (`BESLES-53544PES5…`) are for the future PES5 port, not for this one.
- `tools/mc_import.py` reads the public PS2 memory card file system format (superblock, FAT and directory entries),
  with or without ECC. It never modifies the card image.
