# Instalación de PES5 en PS Vita

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

**Estado:** las dos aplicaciones se han probado en la consola (cinco sesiones, del 7 al 10-12-2026): menús, Liga Máster y partidos funcionan, por debajo de la velocidad completa y con tirones (fundidos en negro, alguna congelación).

Versión en inglés: [docs/INSTALL_VITA.md](../INSTALL_VITA.md).

---

## 1. Requisitos previos en la PS Vita

- PS Vita con HENkaku y **VitaShell** (para copiar por FTP o USB e instalar los VPK).
- `ur0:data/libshacccg.suprx` instalado (necesario para la compilación de shaders de `vitaGL`, igual que en `pes6-vita`).
- Unos **2,2 GB** libres en `ux0:` (para la ISO de PES5, los dos VPK, el estado del partido en vivo y las partidas de tarjeta de memoria).
- Tu propio disco europeo original de PES5 (`SLES-53544`) como ISO; otras regiones y las ISO modificadas se rechazan. En este repositorio nunca se distribuyen datos del juego ni VPKs.

---

## 2. Las dos aplicaciones de PES5

Ambas aplicaciones usan Title IDs distintos para convivir en el LiveArea junto a `pes6-vita`, y comparten la misma carpeta de datos (`ux0:data/pes5vita/`):

| Aplicación | VPK | Title ID | Nombre en LiveArea | Función | Registro (log) |
|---|---|---|---|---|---|
| Menús / arranque completo | `pes5boot.vpk` | `PESV00105` | `Pro Evolution Soccer 5` | Arranca desde la ISO pasando por menús, tarjeta (`mc0/`) y partido | `ux0:data/pes5vita/boot.txt` |
| Partido en vivo | `pes5live.vpk` | `PESV00103` | `PES5 Vita match test` | Salta directamente a un partido desde un guardado `.p2s` de PCSX2 exportado | `ux0:data/pes5vita/live.txt` |

---

## 3. Lista exacta de archivos en la PS Vita

Copia los VPK a una carpeta temporal (p. ej. `ux0:vpk/`) para instalarlos con VitaShell, y coloca los datos en **`ux0:data/pes5vita/`** con estos nombres exactos (igual que `ux0:data/pes6vita/` en `pes6-vita`):

```text
ux0:vpk/
  pes5boot.vpk                        # Aplicación de menús / arranque completo (PESV00105)
  pes5live.vpk                        # Aplicación de partido en vivo (PESV00103)

ux0:data/pes5vita/
  pes5.iso                            # Necesaria para AMBAS apps (debe llamarse pes5.iso)
  live-ram.bin                        # Necesaria para pes5live.vpk (32 MiB, 33.554.432 B)
  live-spr.bin                        # Necesaria para pes5live.vpk (16 KiB, 16.384 B)
  live-vram.bin                       # Necesaria para pes5live.vpk (4 MiB, 4.194.304 B)
  mc0/                                # Usada por pes5boot.vpk (tarjeta de memoria PS2, ranura 1)
    BESLES-53544PES5OPT/              #   Option File (equipos, equipaciones, plantillas)
    BESLES-53544PES5000/              #   Liga Máster / otras partidas (opcional)
    ...
  debug.txt                           # Opciones de depuración opcionales (texto plano)
  settings.txt                        # Lo escribe pes5boot.vpk: el formato de pantalla elegido al arrancar
```

### Notas importantes sobre los nombres

- **`pes5.iso`**: Tanto `vita/boot/main.c` como `vita/live/main.c` abren `ux0:data/pes5vita/pes5.iso` (del mismo modo que `pes6-vita` abre `ux0:data/pes6vita/pes6.iso`). Renombra tu ISO a `pes5.iso` al copiarla a la Vita.
  - Con `pes5live.vpk`, `pes5.iso` debe ser la misma ISO con la que se creó el estado `.p2s`.
- **`live-ram.bin`, `live-spr.bin`, `live-vram.bin`**: Generados desde un estado `.p2s` de partido de PES5 (`scene == 8`, `game.ovl` en `0x8E9800`) mediante `tools/live.py`. Solo los usa `pes5live.vpk`.
- **`mc0/`**: Reproduce la ranura 1 de la Memory Card de PS2 (`runtime/card.c` lee `ux0:data/pes5vita/mc0/`). Cada subcarpeta es una partida de PS2 (`BESLES-53544PES5...`). Se pueden extraer de una imagen `.ps2` con `python3 ../../tools/mc_import.py Mcd001.ps2 carpeta-salida`. Solo la usa `pes5boot.vpk`.
- **`debug.txt` (opcional)**: Banderas separadas por espacios o saltos de línea:
  - `pes5boot.vpk`: `sfx=0`, `voz=0`, `tandas=K`, `hz=60` (60 frames por segundo en PAL), `panoramico=0` o `aspect=4:3` (preselecciona 4:3 en el menú inicial)
  - Las dos apps: `panoramico=0` o `aspect=4:3` dibuja la imagen 4:3 original centrada con franjas negras (16:9 por defecto)
- **Menú inicial de `pes5boot.vpk`**: la primera pantalla ofrece `16:9 widescreen` o `4:3 original` (arriba/abajo cambian, X o START arrancan al soltarlos; sin tocar nada arranca a los 3 s). La elección se guarda en `ux0:data/pes5vita/settings.txt`; `panoramico=`/`aspect=` en `debug.txt` la preseleccionan por encima.
- **60 Hz**: elige `Set Video Mode to NTSC(60Hz)` en el menú de vídeo del propio juego, tras el idioma (el juego lo pregunta en cada arranque).
  - `pes5live.vpk`: `vsync=1`, `hz=60`, `sfx=0`, `voz=0`, `publico=0`, `lod=1`, `lodms=25`, `lhilos=1`, `copiacola=0`, `copiamin=N` (bloques DMA de menos de N bytes copiados por el núcleo 0 en vez de encolados, 128 por defecto, `0` los encola todos; también en `pes5boot.vpk`), `pausas=MS` (`0` desactiva las pausas), `split=1` (animación y esqueletos en el núcleo 2, apagado por defecto), `tandas=K` (por defecto 8: un frame cada K pasos de una transición de jugada; `0` los hace todos de golpe)
  - `pes5boot.vpk`: `log=0` (sin líneas de tiempos cada 150 frames en `boot.txt`); `split_check=N` (el núcleo 0 repite en serie uno de cada N trabajos repartidos y lo compara; `1` = cada 500 trabajos; cada muestra para el núcleo 0 para hashear los 32 MB de RAM EE, un tirón visible: solo para comprobar, también en `pes5live.vpk`)

---

## 4. Preparar los archivos en macOS

0. **Un comando**, desde la raíz del repositorio: `./build_vpk.sh ruta/a/PES5.iso` reconoce el disco, compila `pes5boot.vpk` y lo deja en `out/` (ver el [README](../../../../README.es.md)). Los pasos siguientes son la vía manual, desde `games/pes5/`.
1. **Compilar ambos VPK** (sin otro contenedor `pes6-vita-sdk` en ejecución; ambos scripts limitan a `JOBS<=2`):
   ```sh
   BOOT_JOBS=2 ./vita/boot/build.sh     # -> build/pes5boot.vpk
   LIVE_JOBS=2 ./vita/live/build.sh     # -> build/pes5live.vpk
   ```
2. **Exportar un guardado `.p2s` de PCSX2** (crea `live-ram.bin`, `live-spr.bin`, `live-vram.bin` en `build/live/<ranura>/`):
   ```sh
   python3 tools/live.py \
     ~/Library/Application\ Support/PCSX2/sstates/"SLES-53544 (A48BE001).01.p2s" 1 \
     --iso "ruta/a/PES5.iso" \
     --reuse-code
   ```
3. **Dejar todo listo en `build/vita-install/`** (ignorado por Git; usa clones APFS en macOS):
   ```sh
   mkdir -p build/vita-install/vpk build/vita-install/ux0/data/pes5vita/mc0
   cp -c build/pes5boot.vpk build/pes5live.vpk build/vita-install/vpk/
   cp -c build/live/01/live-{ram,spr,vram}.bin build/vita-install/ux0/data/pes5vita/
   cp -c ruta/a/PES5.iso build/vita-install/ux0/data/pes5vita/pes5.iso
   cp -Rc ruta/a/tus/partidas/extraidas/. build/vita-install/ux0/data/pes5vita/mc0/   # opcional
   ```

---

## 5. Copiar e instalar con VitaShell

1. Abre **VitaShell** en la PS Vita y activa USB o FTP (`SELECT`).
2. Copia el contenido de `build/vita-install/ux0/data/pes5vita/` a **`ux0:data/pes5vita/`** en la Vita.
3. Copia `build/vita-install/vpk/pes5boot.vpk` y `build/vita-install/vpk/pes5live.vpk` a `ux0:vpk/` (o a cualquier carpeta temporal).
4. Desde VitaShell, selecciona cada `.vpk` y pulsa `X` para instalarlo (después puedes borrar los `.vpk` para liberar espacio).
5. Lanza **`Pro Evolution Soccer 5`** (menús / arranque completo) o **`PES5 Vita match test`** (partido directo) desde el LiveArea.
6. Tras probarlas, revisa `ux0:data/pes5vita/boot.txt` o `ux0:data/pes5vita/live.txt` para ver tiempos por frame, lecturas de disco y diagnósticos.
