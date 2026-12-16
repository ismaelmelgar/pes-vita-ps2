# Referencias de otros ports y recompilaciones (2026-12-04)

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

[English](../REFERENCES.md)

Investigación de fuentes públicas. **Comprobado** = leído en el repositorio (clonados en `research/ports/`, que Git ignora).
**Supuesto** = deducido o recordado, sin verificar aquí. No se ha ejecutado nada de lo que se cita.

## 1. Ports de PS2 a Vita

| Port | Base | Qué publica | Comprobado en |
|---|---|---|---|
| [ICO-Vita](https://github.com/Rinnegatamante/ICO-Vita) | [decompilación de nathanialf](https://github.com/nathanialf/ico) (sin licencia declarada) | README, capturas y, en Releases, `.vpk` (5,8 MB) y `setup.zip` (24 MB) | API de GitHub |
| [recvx_vita](https://github.com/Rinnegatamante/recvx_vita) | [recvx-decomp](https://github.com/AshfordFamily/recvx-decomp) (MIT) | Igual: `.vpk` (28,9 MB) y `setup.zip` (24 MB) | API de GitHub |
| [Gran-Turismo-3-Vita](https://github.com/Rinnegatamante/Gran-Turismo-3-Vita) | [GT3-revisited](https://github.com/matt-pulsipher/GT3-revisited) (MIT), motor reimplementado | Solo `.vpk` (10,8 MB); sin `setup.zip`, la ISO se deja tal cual | API de GitHub |

- **Confirmado:** los tres repositorios solo contienen `README.md` y capturas (sin `.c`). No son código abierto aunque se apoyen en bases abiertas.
- **Otros ports de PS2 a Vita:** no he encontrado ninguno, ni de Rinnegatamante ni de TheFloW, entre los repositorios públicos de ambos.
  `re4-vita` (Rinnegatamante) existe pero está vacío. Lo demás de ambos son so-loaders de Android (MIT o GPL-3 con código): SoulCalibur
  ([repo](https://github.com/Rinnegatamante/soulcalibur_vita)), GTA SA, Bully, Fahrenheit... Sirven para la parte de Vita, no para PS2.
- **TheFloW** no tiene ports de PS2. [VitaMips](https://github.com/TheOfficialFloW/VitaMips) ejecuta MIPS de PSP desde una app sin plugin
  de kernel (flags `0x2800000000000013`). **Supuesto:** no sirve, porque es el Allegrex de la PSP y no un R5900.
- **Supuesto, no verificable sin los binarios:** ICO y CVX salen de decompilaciones compiladas a ARM; GT3 es el motor de GT3-revisited
  con una capa de plataforma de Vita. Rinnegatamante no explica nada más.

## 2. Lo que se deduce de los ports de Rinnegatamante

**Comprobado en los README:**
- **Datos del usuario:** ICO y GT3 leen la ISO entera desde `ux0:data/<juego>/`; no extraen nada. CVX necesita un paso en el PC:
  `prepare_assets.py` convierte la ISO en `native-assets.psarc` (datos reempaquetados) y `movies.psarc` (vídeos, con ffmpeg), y la ISO sigue
  haciendo falta. ICO usa un `setup.cmd` que genera `setup-manifest.json` y vídeos `.mp4` ([README de ICO](https://github.com/Rinnegatamante/ICO-Vita#how-to-install),
  [README de CVX](https://github.com/Rinnegatamante/recvx_vita#how-to-install)).
- **Vídeos:** se transcodifican a MP4 en el PC y no se decodifican PSS en la consola (ICO, CVX). GT3 reproduce los suyos desde la ISO
  (v1.1: "audio/video desync on the opening FMV"). **Supuesto:** el MP4 lo decodifica el hardware de la Vita (no lo confirman).
- **Distribución:** el usuario aporta `libshacccg.suprx` (compilador de shaders de Sony, [guía](https://samilops2.gitbook.io/vita-troubleshooting-guide/shader-compiler/extract-libshacccg.suprx)),
  CapUnlocker (ICO y GT3) y su ISO; el resto va en la Release. Esto ya está en `docs/ESTADO.md`.
- **Rendimiento:** 960x544, MSAA 4x opcional, 30 fps fijos en ICO (PAL: 25 en origen), hasta 60 en GT3. CVX: "reduced CPU workload up to 40 %"
  (v1.3), "up to 30 %" simplificando mallas translúcidas (v1.4), y vaciar framebuffers al cambiar el MSAA para gestionar la CDRAM (v1.4.5).
  **Lección:** el cuello es la CPU y se gana quitando trabajo por frame, no con el overclock.
- **Menús:** un menú propio con toque en la esquina superior izquierda (ICO, CVX) y menú "home" al salir del título (GT3).
- **No se sabe:** cómo tratan el audio, el guardado ni los hilos. No lo dicen y no hay código.

**Comprobado en código abierto de la misma persona (so-loaders, MIT/GPL, sirven como plantilla de Vita):**
- `scePowerSetArmClockFrequency(444)` y reloj de bus y GPU, sin ir más arriba por defecto
  ([init.c:40-44](https://github.com/Rinnegatamante/soulcalibur_vita/blob/master/source/utils/init.c)); el 500 MHz se deja a PSVshell, opcional ([README:41](https://github.com/Rinnegatamante/soulcalibur_vita#setup-instructions-for-end-users)).
- Heap de libc de 24 MB (`main.c:31`) y vitaGL con parámetro de buffer de 4 MB, pool de vértices de 6 MB y MSAA 4x (`glutil.c:52-56`).
- Las banderas de vitaGL que más rinden: "scratch memory" y "draw speedhack", hasta un 250 % según su changelog (v1.2, README:16), y el pool
  circular de vértices (v1.1). Lista completa en el [README de vitaGL](https://github.com/Rinnegatamante/vitaGL#readme) (`USE_SCRATCH_MEMORY`, `DRAW_SPEEDHACK`, `HAVE_SHADER_CACHE`, `HAVE_VERTEX_LAYOUT_CACHE`...).
  Todas "may cause crashes/glitches": hay que probarlas una a una.
- Código que no es del juego se carga con `so_util` + kubridge (TheFloW) en una dirección fija (`LOAD_ADDRESS 0x98000000`, `init.c:35`).

## 3. Otros proyectos con lecciones para nosotros

Los que más aportan, todos de PC y todos recompilación estática con `bring your own disc`.

**[Drakan2PC](https://github.com/ChristopherVR/Drakan2PC)** (GPL-3, activo hoy, 27 estrellas). El más útil: documenta por escrito todo lo que a nosotros nos falta.
- **IOP sin emular su CPU:** engancha en la frontera del SDK del EE (`sceSifBindRpc/CallRpc/RegisterRpc/RpcLoop`, `scePad*`, `sceMc*`) y sirve
  los RPC con servicios nativos, leyendo la ISO directamente (`docs/reference/iop-and-io.md`, §0 puntos 5, §7.1-7.5).
  Arranque mínimo: devolver 0 en el reinicio del IOP y en `sceMcInit`/`sceSdRemoteInit` (§7.4, líneas 504-509). Las llamadas con modo no bloqueante
  van en un hilo y se completan por el hilo servidor del EE, nunca desde el del host (§7.2, líneas 439-454).
- **Módulos de IOP cargados desde memoria** (`sceSifLoadModuleBuffer`): el juego saca los módulos de un contenedor propio, no de `\IOP\MODULES\`. Mirad si PES6 hace lo mismo (§0 punto 1).
- **SPU2 por software** aparte del juego (`runtime/spu2/README.md`): decodificador ADPCM comprobado contra una referencia
  en Python, mezclador de 48 kHz con reverb, ADMA y la API de libsd; el hilo de salida lo consume. Sin dependencias.
- **Vídeo IPU propio** (`runtime/fmv/README.md`): tablas de FFmpeg, LGPL 2.1+. Cada fotograma es independiente.
- **Tarjeta de memoria como carpeta del host** y una variable para cambiarla (`DRAKAN_MEMCARD_DIR`, `docs/reference/env-flags.md:293`); rastreo de cada llamada `sceMc*`
  para hallar bucles que esperan una respuesta que nunca llega (`DRAKAN_MC_TRACE`, línea 409). Formato de guardado: `iop-and-io.md` §5.6.
- **Rendimiento** (`perf.md`): lo que midieron es que en su juego el 79 % del hilo del EE era el intérprete de VU1 y el código del EE
  recompilado solo el 1 %; pasaron de 3,1 a 25 fps. Medidas útiles para nosotros: función de entrada sin
  `ctx->pc = start`, `JAL`/`JALR` en línea por una tabla densa, contabilidad de ciclos por lotes (cada 256), `__restrict`, macros de memoria con una
  sola prueba de RAM rápida, código generado sin comentarios (161 MB a 100 MB), y el microcódigo de VU1 especializado en tiempo de compilación
  (1.523 pares fijos, cada uno una función; líneas 27-47). Comprobación diferencial del VU1 con 130.000 ejecuciones por arranque (línea 48).
  **Para nosotros** ya no necesitamos emular VU1 (`docs/es/GRAFICOS.md`), pero la receta del 1 % es la de `tools/recomp.py`.
- **Hilos del EE:** el runtime del que parte (`ps2xRuntime/src/lib/Kernel/EeScheduler.cpp`) planifica los hilos del juego y exige que cada función generada pueda reanudarse desde cualquier llamada o salto atrás (`EeScheduler.cpp:515-516`; `stability.md` §9). Es la técnica que haría falta para el kernel de PS2 con hilos.
- **Distribución:** el usuario ejecuta un *builder* en su PC que compila el juego desde su ISO; nada generado se sube (README, líneas 1-8; `install.md:9,40`).
  Los datos y los guardados quedan en una carpeta de juego aparte. Cada compilador necesita hasta 2 GB de RAM. **Supuesto que nos afecta:** en la Vita
  no se puede compilar, así que habría que generar el ARM en el PC del usuario y cargarlo como hace `so_util` (ver §4).

**[GT3-revisited](https://github.com/matt-pulsipher/GT3-revisited)** (MIT, 9 MB de código): solo reimplementación; lo aprovechable es el método.
- Importación y exportación de guardados de PS2 en `.psu`, imagen de tarjeta `.ps2`/`.mcd` y carpeta (`docs/FORMATS.md:190-193`),
  útil para que el usuario traiga los guardados de PCSX2.
- Reproductor de MPEG-2 propio de unas 800 líneas en `src/video/`, y por qué descartó FFmpeg (LGPL/GPL, autotools) y libmpeg2 (GPL) (`docs/dev/MOVIES.md`). Alternativa MIT: pl_mpeg, solo MPEG-1.
- Hilos: lógica y render en el principal, audio en su hilo con copia de sus voces, lectura de disco con mutex, carga de modelos en hasta 5 hilos con subida a GPU
  en el principal (`docs/ARCHITECTURE.md:45-60`).
- **Es la base real del port de GT3 en Vita**, así que prueba que un motor con capa de plataforma separada llega a la Vita. No hay rastro de Vita en su repositorio (solo `stb_vorbis`).

**[recvx-decomp](https://github.com/AshfordFamily/recvx-decomp)** (MIT): decompila también la biblioteca **CRI ADXT** (`include/cri/mwlib/ee/lib/libadxe/`).
Si PES6 usa ADX (**no comprobado**), es la referencia más cercana de cómo se decodifica; consultad antes lo que ya dice `research/pes6decomp`.
**[urban-reign-recomp](https://github.com/thiagordsfx/urban-reign-recomp)** (GPL-3): reparte EE, VU1, GIF, GS, IOP y ventana en 6 hilos y mide cuánto consume cada uno (`docs/ROADMAP.md:27-36`); útil como plantilla del reparto entre núcleos.
**[vgmstream](https://github.com/vgmstream/vgmstream)**: decodifica cientos de formatos de juegos (ADX, VAG, ADPCM de Sony). Licencia no clara en la API (`NOASSERTION`); solo como referencia para validar decodificadores propios.
**[PS2Recomp](https://github.com/ran-j/PS2Recomp)** (GPL-3): ya tratado en `ESTADO.md`; Drakan2PC y urban-reign lo usan como base, lo que confirma que el límite es el que ya medimos (overlays, sin importador de `OVER.AFS`).
**No he encontrado a nadie que haya resuelto overlays de código solapados** (los módulos de `OVER.AFS` de PES6) en una recompilación de PS2: es terreno propio.

Los proyectos pequeños de la lista de GitHub (Shadow the Hedgehog, MotorStorm AE, Haunting Ground, [CoreGS](https://github.com/moesuito/coregs), etc.) no se han leído; solo consta su licencia (GPL-3, MIT y Apache-2.0).

## 4. Técnicas, por orden de utilidad

| # | Técnica | Fuente | Licencia: código o idea |
|---|---|---|---|
| 1 | **Servir el IOP en la frontera del SDK**: `sceSif*`, `scePad*`, `sceMc*`, `sceCd*` y `sceSd*` los atiende código nuestro, sin emular el R3000. Empezar por el arranque mínimo (reinicio del IOP, `sceMcInit`, `sceSdRemoteInit` devuelven 0), seguir con ficheros desde la ISO. Cubre el backlog 5, 7 y 8 | Drakan2PC `iop-and-io.md` §7 | GPL-3: **solo la idea** (nosotros no somos GPL) |
| 2 | **Cargar el ARM generado en el PC del usuario** con un cargador de ELF/`.so` (`so_util` + kubridge) en lugar de compilarlo en la Vita. Ni el VPK ni el repositorio llevan código derivado del juego. **Supuesto:** hay que comprobar que la Vita permite mapear código ejecutable desde `ux0:data` con kubridge, como hacen los so-loaders | Rinnegatamante `soulcalibur_vita/source/utils/init.c:35,61`; [so_util](https://github.com/Rinnegatamante/so_util); modelo de distribución de Drakan2PC | `so_util` (MIT) y SoulCalibur (MIT): reutilizables con atribución. kubridge: sin licencia declarada, solo se usa como plugin |
| 3 | **Hilos del juego cooperativos** con puntos de control en cada llamada, para que `CreateThread`/`SleepThread`/semáforos del kernel de PS2 funcionen sin hilos nativos | Drakan2PC `perf.md` y `stability.md` §9; `EeScheduler.cpp` | GPL-3: **solo la idea** |
| 4 | **ISO leída desde `ux0:data` tal cual**, más un paso opcional en el PC (Python y ffmpeg) para lo que no se pueda hacer en la Vita (vídeos a MP4, datos reempaquetados). Guía de instalación con `libshacccg.suprx` y CapUnlocker | READMEs de ICO, CVX y GT3 | Idea; no hay código |
| 5 | **Tarjeta de memoria como carpeta de `ux0:data`** más importación de `.psu`/`.ps2` de PCSX2, y trazas de cada llamada `sceMc*` | Drakan2PC `env-flags.md:293,409`; GT3-revisited `docs/FORMATS.md:190` | Drakan2PC GPL-3: idea. GT3-revisited MIT: reutilizable |
| 6 | **SPU2/libsd por software** con ADPCM validado contra referencia y hilo de audio propio; en la Vita, salir por `sceAudioOut` (**supuesto**, API conocida de vitasdk) en un núcleo libre | Drakan2PC `runtime/spu2`; GT3-revisited `ARCHITECTURE.md:45-52` | Drakan GPL-3: idea. GT3 MIT: reutilizable |
| 7 | **Banderas de vitaGL** (`USE_SCRATCH_MEMORY`, `DRAW_SPEEDHACK`, pool circular, `HAVE_SHADER_CACHE`) y shaders precompilados con vitaShaRK en vez de compilar en tiempo de ejecución. Se prueba una a una en `vita/gfx` | vitaGL README; SoulCalibur v1.1-1.2 | LGPL-3 (vitaGL/vitaShaRK) |
| 8 | **Quitar trabajo por frame antes que subir el reloj**: Drakan 79 % del tiempo en VU1 y 1 % en EE; CVX recorta un 40 % de CPU simplificando lo que el juego manda dibujar. En PES6 mide primero con el perfilador | Drakan2PC `perf.md:27-47`; changelog de CVX | Idea |
| 9 | **Decodificador de vídeo propio y pequeño** o transcodificar a MP4 en el PC. Cada fotograma de Drakan es intra, el de GT3 es MPEG-2 completo | Drakan2PC `runtime/fmv` (LGPL 2.1+); GT3 `docs/dev/MOVIES.md` | Drakan: LGPL (se puede enlazar, sin copiar tablas); GT3: MIT |
| 10 | **Evitar:** (a) depender de que `libshacccg.suprx` no esté (todos lo exigen); (b) las banderas de vitaGL "unsafe" a la vez, sin medir; (c) copiar código de Drakan2PC/urban-reign (GPL) o de pes6decomp (partes GPL/AGPL) al repositorio; (d) empaquetar en el VPK nada derivado del ejecutable del juego; (e) confiar en la instalación de CapUnlocker: debe ser opcional | los anteriores | — |

## 5. Qué no he podido comprobar
- Cómo hacen ICO, CVX y GT3 el audio, el guardado, los hilos y las banderas de vitaGL: no hay código y no he descargado sus binarios.
- Si el vídeo de ICO/CVX lo decodifica el hardware (`sceAvPlayer`) y qué códec y resolución usan.
- Si la Vita permite ejecutar código cargado en tiempo de ejecución desde un VPK sin plugin extra (técnica 2); los so-loaders usan kubridge, que es un plugin de kernel.
- Si PES6 usa ADX, PSS o formatos propios para música y vídeo.
- Que los proyectos pequeños de la lista (§3, último párrafo) aporten algo; solo he mirado cinco repositorios a fondo.
- Los números de Drakan2PC y urban-reign son de un PC de gama alta con GPU dedicada; no se trasladan a la Vita.
