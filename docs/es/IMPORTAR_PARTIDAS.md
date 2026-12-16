# Importar tus partidas antiguas de PES6

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

[English](../IMPORT_SAVES.md)

La app de los menús (`pes6boot`) guarda cada ranura de tarjeta de memoria de PS2 como una carpeta en la Vita: `ux0:data/pes6vita/mc0/` (ranura 1).
Cada partida es una subcarpeta con un nombre como `BESLES-54362PES6OPT` y los mismos archivos que tendría una tarjeta real de PS2.
Así puedes traer partidas hechas en PCSX2, AetherSX2/NetherSX2 (Android, Retroid…) o en una PS2 real (mediante una imagen de la tarjeta).

## Qué necesitas
- La imagen de tu tarjeta de memoria: un archivo `.ps2` de 8 MB (PCSX2: `memcards/Mcd001.ps2`; AetherSX2/NetherSX2: su carpeta `memcards`).
  Solo sirven las partidas del PES6 europeo (SLES-54362).
- Un ordenador con Python 3 y este repositorio.
- El FTP de VitaShell (o el USB) para copiar archivos a la Vita.

## Pasos
1. Extrae la tarjeta a carpetas:
   ```sh
   python3 tools/mc_import.py Mcd001.ps2 mi-tarjeta
   ```
   Sale una carpeta por partida, p. ej. `mi-tarjeta/BESLES-54362PES6OPT` (archivo de opciones), `BESLES-54362PES6000`
   (Liga Master n.º 1)… El título de cada partida está en su `icon.sys`.
   Para copiar solo algunas: `python3 tools/mc_import.py Mcd001.ps2 mi-tarjeta BESLES-54362PES6OPT BESLES-54362PES6000`.
2. Haz una copia de lo que ya tengas en la Vita: copia `ux0:data/pes6vita/mc0/` al ordenador.
3. Copia las carpetas `BESLES-54362PES6…` dentro de `ux0:data/pes6vita/mc0/` (con el mismo nombre). Una carpeta con el mismo nombre se sobrescribe.
4. Abre la app de los menús. El juego encuentra el archivo de opciones y las partidas como en una PS2.

## Notas
- Las partidas de PES5 (`BESLES-53544PES5…`) son para el futuro port de PES5, no para este.
- `tools/mc_import.py` lee el formato público del sistema de archivos de la tarjeta de PS2 (superbloque, FAT y entradas de directorio),
  con o sin ECC. Nunca modifica la imagen de la tarjeta.
