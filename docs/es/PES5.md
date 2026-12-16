# Reutilización del port `pes6-vita` para PES 5 (PS2)

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

[English](../PES5.md)

**Fecha:** 2026-12-04 · **Alcance:** análisis estático y de compilación en host (Mac); no se modifica el repositorio ni se ejecuta PES 5 en PCSX2 ni en Vita.

## Conclusión

**Se puede reutilizar casi toda la arquitectura y el código de `pes6-vita` para PES 5.** Son esencialmente el mismo motor compilado con el mismo compilador (`MW MIPS C Compiler 2.4.1.01`), el mismo formato de overlays `MWo3`, el mismo microcódigo VU1 byte a byte, los mismos formatos de audio y el mismo repertorio de instrucciones R5900. El código de juego (`game.ovl`) diverge bastante en su interior, pero con recompilación estática eso **no exige reescribir lógica**, solo parametrizar las direcciones y metadatos del binario.

| Pieza del port | Reutilización | Motivo |
|---|---|---|
| Traductor (`tools/recomp.py`) y `runtime/ee.h` | **Con ajustes mínimos** | Traduce PES 5 sin nuevos opcodes sin soporte y compila sin avisos en Mac; solo cambian 5 constantes (`.text`, `MATCH`, `WAIT`/`DI_EI`, `DMA_HANDLER`, filtro `PT_LOAD` ejecutable). |
| Gráficos (`vita/gfx/*`: `lists.c`, shaders, renderizador) | **Tal cual** *(supuesto en ejecución)* | Los 15.744 B de microcódigo VU1 (y los 24.144 B completos de microcódigo VU) son **idénticos byte a byte**. Cero direcciones de PES6 en `vita/gfx/`. |
| Audio ADX (`tools/audio_afs.py`, `vita/audio/*`) | **Tal cual** | 100 % ADX estándar a 24 kHz sin cifrar; `0_TEXT.AFS` repite los 24 bancos `aPDT` y 34 ADX; `CRI_ADXI`, `LIBSD`, `SDRDRV` y `CDVDSTM` son idénticos byte a byte. |
| Arnés en vivo, mando y pruebas (`vita/live/*`, `tools/*.py`) | **Con ajustes (perfil por juego)** | El bucle principal, vblank, DMA y `libpad` son equivalentes 1 a 1, pero sus direcciones de función, `$gp` y variables de RAM están incrustadas. |
| Efectos SPU2 (`AUDIO.IRX`) y estado en RAM de partido | **Por verificar** | `AUDIO.IRX` difiere en 560 B; las direcciones de variables de RAM (`FRAME_SKIP`, `LOGIC_OFF`, contadores) requieren guardados de PCSX2 o traza de arranque de PES 5. |

---

## 1. Disco, ejecutable y módulos `MWo3`

| Concepto | PES 5 (`SLES-535.44`, PAL, v1.02) | PES6 (`SLES-543.62`, PAL, v1.01) |
|---|---|---|
| ISO / ejecutable | 2,13 GiB / 2.832.208 B (SHA-256 `5c2be4d4…`) | 1,53 GiB (mod. 2018) / 3.057.568 B (`764abd5c…`) |
| `$gp` / `.text` residente | `0x3B5670` / `0x100000..0x345E60` | `0x3EF370` / `0x100000..0x372AE0` |
| Segmentos `PT_LOAD` con datos | 2 (`PT[0]` código+datos y `PT[36]` RW de 12 KiB a ceros en `0x1D82000`) | 1 (`PT[0]`) |
| Archivos AFS | `0_SOUND`, `0_TEXT`, `{E,F,G,S}_{SOUND,TEXT}`, `OVER.AFS` (12,0 MB); `MODULE.AFS` (755 KB) y `BOOT.AFS` (513 KB) son contenedores Konami (`00060000`), no `AFS\0` | `0_SOUND`, `0_TEXT`, `S_SOUND`, `S_TEXT`, `OVER.AFS` (13,3 MB) |
| Overlays `MWo3` en `OVER.AFS` | **35** (todos con `PT_LOAD` vacío equivalente) | **37** (añade `connect.ovl` y `realconditionP.ovl`) |
| Regiones base de carga | 11 bases (`0x5D1000`, `0x7B7000`, `0x86A000`, `0x8B1000`, `0x8E9800`, `0xA90800`, `0xB2C000`, `0xCAB800`, `0xCE0800`, `0xDE0800`, `0x3000000`); tabla de 13 regiones en `0x3AD600` | 11 bases (`0x61F800`, `0x802800`, `0x8B2800`, `0x8F6000`, `0x930000`, `0xAE1800`, `0xB8F800`, `0xCCE000`, `0xD07000`, `0xE07000`, `0x3000000`); 14 regiones en `0x3E7300` |
| Partido (`game.ovl`) | Miembro 8, id `MWo3` **18**, `0x8E9800` (3,75 MB `.text`) | Miembro 9, id `MWo3` **17**, `0x930000` (3,58 MB `.text`) |

Los 35 nombres de overlay de PES 5 existen en PES6. `MODULE.AFS` agrupa 17 IRX y `BOOT.AFS` incluye una copia idéntica de `bootset.ovl` y un banco `aPDT`. En `IOP/`, `CRI_ADXI`, `LIBSD`, `SDRDRV`, `CDVDSTM`, `PADMAN` e `IOPINT` son **idénticos byte a byte**; solo `AUDIO.IRX` difiere (66.304 vs 66.864 B).

## 2. Similitud de código (funciones PES6 en PES 5)

Normalización aplicada: se enmascaran los destinos de `jal` y `j` externos (los `j` internos se hacen relativos al inicio de función), los pares `lui` (rango RAM/overlays `0x000E..0x0301`) + `addiu`/`ori`/cargas/escrituras sobre ese registro (respetando el *delay slot* de `jal`/`jalr`) y los desplazamientos respecto a `$gp`.

| Ámbito o zona (subgrafo directo en residente + `game.ovl`) | Funcs PES6 | Idénticas | Iguales norm. | Insts cubiertas | Equivalente en PES 5 |
|---|---:|---:|---:|---:|---|
| **Residente (`SLES`)** | 9.729 | 9,0 % (874) | **57,3 %** (5.576) | 34,2 % | `SLES_535.44` (9.021 funcs) |
| **`game.ovl`** | 4.550 | 1,9 % (87) | **16,3 %** (742) | 1,6 % | `game.ovl` (4.127 funcs) |
| **Residente + `game.ovl`** | 14.279 | 6,7 % (963) | **44,4 %** (6.345) | 15,1 % | 13.148 funcs |
| **Total (residente + todos `OVER.AFS`)** | 31.955 | 5,1 % (1.627) | **33,6 %** (10.742) | 12,9 % | 26.763 funcs |
| Física del balón (`0x285100`) | 56 (34r/22o) | 16,1 % (9) | **58,9 %** (33) | 23,1 % | **`0x2894A0`** (1.620 vs 1.624 insts, J=0,81) |
| Lógica (`Scene_Dispatch` `0x17A3C0`) | 5.794 | 6,9 % (402) | **37,5 %** (2.172) | 9,1 % | **`0x179C00`** (igual normalizada) |
| Dibujo (`Task_RunFrame` `0x120E80`) | 184 (184r) | 25,0 % (46) | **91,8 %** (169) | 82,2 % | **`0x1207E0`** (66 vs 59 insts, mismas 9 llamadas) |
| Bucle principal (`0x1201B0`) | 6.625 | 7,3 % (485) | **43,8 %** (2.905) | 11,6 % | **`0x11FA10`** (igual norm.; los 7 pasos 1 a 1) |
| Mando (`0x111EF8`, `0x111F70`) | 9 (9r) | 55,6 % (5) | **100,0 %** (9) | 100,0 % | **`0x111F38`**, **`0x111FB0`** (`Pad_UpdateAll` `0x153DE0`, 97,0 %) |
| Sonido (`0x24FA00`) | 20 (20r) | 50,0 % (10) | **95,0 %** (19) | 82,0 % | **`0x24E380`** (igual normalizada) |

El núcleo de sistema (mando, sonido, tareas de dibujo, bucle, DMA `0x144430`/`0x144640`/`0x1449C0` y vblank `0x14A2B0`) está casi intacto (92–100 %). En `game.ovl`, la baja coincidencia exacta se explica por cambios en desplazamientos de estructuras y en la lógica de partido. En funciones de ≥4 instrucciones, la coincidencia normalizada es 53,4 % en residente y 28,8 % en el total.

## 3. Gráficos (VU1), 4. Audio (AFS) y 5. Traductor

- **VU1 (comprobado):** el bloque de **15.744 bytes** (1.968 instrucciones, 8 paquetes VIF `MPG` en `0x000..0x7AF`, SHA-256 `0ef8814d19c11ff3…`) aparece en `SLES_535.44` en VA `0x389514` (PES6: `0x3BF694`) con **0 bytes distintos**. Las 9 entradas usadas en PES6 (`0x02, 0x0C, 0x0E, 0x12, 0x1A, 0x1C, 0x26, 0x28, 0x2A`) y las 6 no usadas son idénticas; también lo es el bloque completo de 24.144 B (`0x387480..0x38D2D0`).
- **Audio (comprobado en host con `tools/audio_afs.py` sin cambios):** `0_SOUND.AFS` (372 entradas, 356,6 MiB, 230 min, 2ch/24 kHz) y `{E,F,G,S}_SOUND.AFS` (10.922 entradas c/u, 10.863 mono + 59 estéreo a 24 kHz, 258–315 MiB) son **100 % ADX estándar sin cifrar** (0 no estándar en `0_SOUND` y `S_SOUND`). `0_TEXT.AFS` (386,3 MiB) contiene los mismos **24 bancos `aPDT`** (entradas 8997–9020, 10,3 MiB), **34 ADX estéreo** y **15 WAV**. Se decodificaron muestras de `0_SOUND`, `S_SOUND` (estéreo y mono) y `0_TEXT` a WAV sin errores.
- **Traductor (comprobado en host):** `build/pes5/recomp_pes5.py` (copia de `tools/recomp.py` adaptada a `SLES_535.44` y `MATCH={3,13,18,32}`) traduce:
  - Balón (`0x2894A0`): **65** funcs, **0** insts sin soporte (PES6: 70 / 0).
  - Bucle directo (`0x11FA10`): **6.439** funcs, **71** insts sin soporte (PES6: 7.226 / 71).
  - Partido con `indirect=True` (`0x11FA10, 0x179C00, 0x1207E0, 0x1449C0`): **13.580** funcs (0 fuera de código) y **120** insts sin soporte (PES6: 14.387 / 122), con **0 tipos de instrucción nuevos sin soporte** (mismo perfil, liderado por `BREAK` 77 vs 78).
  - **Compilación en Mac (`cc -O1 -fPIC -DEE_HOST -Iruntime` + `runtime/frame.c`):** **OK** — 109 unidades enlazadas en `pes5_frame.dylib` (64,7 MB) en 57,9 s, **0 errores y 0 avisos**.

## 6. Qué separar para admitir ambos juegos (constantes de PES6)

Bastaría un perfil por juego (un JSON/header compartido entre Python y C) con ~20 direcciones y metadatos. **`vita/gfx/*` y `vita/audio/adx.*` no tienen ninguna constante de PES6.**

| Archivo | Líneas | Constantes propias de PES6 a parametrizar |
|---|---|---|
| `tools/recomp.py` | 10, 15, 19–21, 37, 251 | `MATCH={3,15,17,33}`, `SLES_*`, filtrar `PT_LOAD` ejecutables (`flags&1`), fin `.text` `0x372AE0`, rangos `WAIT`/`DI_EI` (`0x144A90..0x144B50`, `0x105380..0x1053B0`) |
| `runtime/ee.h` | 44–45, 52 | `WAIT` (`0x144A90..0x144B50`), `DMA_HANDLER` (`0x145020`) |
| `runtime/frame.c` / `hostlib.c` | 21 / 10, 27 | `$gp = 0x3EF370` / símbolo `f_00285100` |
| `vita/live/live.c` | 9–12, 137, 143, 153 | `VBLANK` (`0x14AA30`), `FRAME_SKIP` (`0x4FDC12`), `FRAME_VBLANKS` (`0x4FDC11`), `LOGIC_OFF` (`0x3F77A4`), `$gp`, `steps[]` (`0x153E20, 0x17A3C0, 0x120E80, 0x1210E0, 0x120450`) |
| `vita/live/main.c` / `mac.c` | 14, 107 / 79 | `DIR`, contador vblank `0x3E9830` y contador `0x3F7790` |
| `vita/main.c` | 14, 21, 76, 134, 142 | `DIR`, `f_00285100`, `$gp`, `0x120E80`, `0x17A3C0` |
| `vita/{,live/,gfx/,audio/}build.sh` | 16 / 20 / 13 / 12 | `TITLE_ID` (`PESV00001..4`) y nombres de VPK (y `DIR` en `vita/audio/main.c:12`) |
| `tools/live.py` | 18–20, 95, 154 | `STEPS`, `VBLANK`, `FRAME_SKIP`, `FRAME_VBLANKS`, `LOGIC_OFF`, `PAD` (`0x111F70, 0x111EF8`), cabecera `game.ovl` `(MWo3, 17)` en `0x930000`, `$gp` |
| `tools/test_frame.py` / `export_frame.py` | 19–20, 87, 99–103, 219 / 50 | `ENTRY`, `TASK`, `DMA_HANDLER`, `$gp`, `WAIT`/`DI_EI`, firma `game.ovl` en `0x930000` |
| `tools/test_ball.py` | 14–15, 46, 50–51 | `BALL`, `DT_PTR`, `OWNER`, `ENTRY`, `$gp`, puntero `0x3E7574`, constantes aire `0x591BF8`/`0x591C00` |
| `tools/measure_frame.py` / `measure_gfx.py` | 14–17, 24, 48 / 15–23, 79, 242 | `STEPS`, `TASKS`, `WAIT`, `DI_EI`, `DMA_SEND`, `DMA_HANDLER`, `FRAME_SKIP`, `$gp`, firma `game.ovl` |
| `tools/pad_probe.py` / `audio_rpc.py` | 16–20, 50, 82, 91 / 16–28, 78, 83 | `GET_STATE`/`PAD_READ`, `PAD_OUT`/`DMA_AREA`, `CLIENTS`, `SIF`/`STUBS`/`WATCH`, `STEPS`, `WAIT`/`DI_EI`, `$gp`, firma `game.ovl` |
| `tools/modules.py` / `boot_trace.py` | 12–14 / 18–22, 44–46 | `MODULE_TABLE`/`REGION_BASES`/`REGION_NEXT`/`REGION_PTR`; `BSS_LOOP`, `FRAME`, `SCENE`, `PAD_*`, `WATCH`, `DELAY`, tabla `SIF` |

## Comprobado frente a supuesto y cómo repetir

- **Ejecutado (host Mac):** extracción mínima de PES 5 con `7zz`, inspección de ELF/AFS/IRX, comparación de funciones y zonas, comparación byte a byte del microcódigo VU1, listado y decodificación de AFS con `tools/audio_afs.py`, traducción de PES 5 con `build/pes5/recomp_pes5.py` y compilación a `.dylib` con `cc`.
- **Supuesto (sin ejecutar):** que PES 5 no use en partido las 6 entradas de VU1 no vistas en PES6; que el coste por frame en Vita y los efectos GS sean equivalentes; que las diferencias de 560 B en `AUDIO.IRX` no cambien el protocolo RPC `0x770`. No se ha ejecutado PES 5 en PCSX2, ni en el intérprete, ni en la Vita.
- **Reproducción (desde la raíz del repo, tras extraer con `7zz e -obuild/pes5/disc "ps2-rom/PES 5 (Europe) (En,Fr,De,Es).iso" SYSTEM.CNF SLES_535.44 OVER.AFS MODULE.AFS BOOT.AFS`):**
  1. Disco y módulos: `python3 build/pes5/analyze_disc.py` y `python3 tools/modules.py`.
  2. Código y zonas: `python3 build/pes5/compare_code.py`.
  3. Microcódigo VU1: `python3 build/pes5/compare_vu1.py`.
  4. Audio: `python3 tools/audio_afs.py "ps2-rom/PES 5 (Europe) (En,Fr,De,Es).iso" 0_SOUND.AFS` (y `S_SOUND.AFS`, `0_TEXT.AFS`).
  5. Traductor y compilación Mac: `python3 build/pes5/test_recomp_pes5.py`.
