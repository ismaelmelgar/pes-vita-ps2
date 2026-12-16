# pes-vita-ps2

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

[English](README.md)

**Pro Evolution Soccer 6 y Pro Evolution Soccer 5 (PS2) funcionando de forma nativa en la PS Vita.** No es un emulador:
un recompilador estático (`tools/recomp.py`) traduce a C el código R5900 del propio juego, y VitaSDK lo compila para la
CPU ARM de la Vita. Los dos juegos comparten el motor de Konami, así que comparten el recompilador y el runtime: PES6
está en la raíz del repositorio y PES5 en [games/pes5/](games/pes5/), que lo reutiliza.

| Juego | Disco que necesita (solo el original) | Estado |
|---|---|---|
| Pro Evolution Soccer 6 | Europeo PAL, SLES-54362 | Versión 1.0: el juego entero, 45-50 fps en los partidos |
| Pro Evolution Soccer 5 | Europeo PAL, SLES-53544 | Experimental: menús, Liga Master, partidos y repeticiones funcionan en la Vita, unos 44 fps en los partidos ([detalles](#pro-evolution-soccer-5)) |

El VPK lo generas tú, a partir de **tu propia copia del juego**, con un solo comando. El repositorio no contiene código,
datos ni BIOS del juego. Es un proyecto de aficionados no oficial, sin relación con Konami ni con Sony.

## Qué funciona (PES6)

- **El juego entero:** menús, amistosos, Liga Master, ligas y copas, modo Edición, entrenamiento y repeticiones. Los
  modos en red no están incluidos.
- **Panorámico 16:9**, o el 4:3 original sin estirar y con bandas negras. Se elige en un pequeño menú al arrancar.
- **50 Hz PAL**, con 60 Hz opcional.
- **Sonido:** efectos, comentarios y música, mezclados en su propio núcleo.
- **Tarjeta de memoria** como carpeta en la Vita, con 64 MB de espacio. Incluye una herramienta para importar tus
  partidas de PCSX2, AetherSX2/NetherSX2 o de una imagen de tarjeta de PS2 real.
- **Controles:** la Vita funciona como un DualShock 2; L2/R2 y L3/R3 están en el panel táctil trasero.

**Rendimiento:** los partidos van casi siempre a 45-50 fps. Los momentos con mucha gente, como los córners y los líos
en el área con la cámara amplia, pueden bajar a unos 40 fps. Los menús van a velocidad completa.

## Qué necesitas

- Una PS Vita con homebrew (HENkaku/Enso) y [VitaShell](https://github.com/TheOfficialFloW/VitaShell).
- **`libshacccg.suprx` en `ur0:data/`**, extraído de tu propia consola
  ([guía](https://samilops2.gitbook.io/vita-troubleshooting-guide/shader-compiler/extract-libshacccg.suprx)).
- **Tu propio volcado del disco europeo de PES6, SLES-54362 (PAL)**, o del **disco europeo de PES5, SLES-53544
  (PAL)**, en `.iso`. Otras regiones y ediciones no funcionan, porque todas las direcciones traducidas son de estos
  discos. El script de compilación reconoce el disco y rechaza cualquier otro. **Los parches funcionan:** una vez
  generado, copia a la Vita una ISO parcheada en lugar de la original, con su option file (probado en los dos juegos).
- Un ordenador con **Docker**, **Git**, **Python 3.9+** y unos 4 GB libres. Funciona en macOS y Linux, y en Windows con
  WSL 2 (Ubuntu) y la integración WSL de Docker Desktop activada.

## Generar el VPK

```sh
git clone https://github.com/ismaelmelgar/pes-vita-ps2.git pes-vita
cd pes-vita
./build_vpk.sh "/ruta/a/tu/PES6.iso"      # o tu ISO de PES5
```

El script:

- comprueba los requisitos;
- verifica la ISO, que solo lee;
- traduce y compila el juego dentro de Docker;
- comprueba que el resultado no lleva datos del disco.

La primera vez descarga la imagen del SDK de la Vita (unos 500 MB) y tarda unos 30 minutos. Las siguientes veces
reutiliza lo ya hecho. `--clean` empieza de cero.

El resultado es **`out/pes6boot.vpk`** (**`out/pes5boot.vpk`** con PES5). Contiene código traducido de tu disco: es solo para tu consola, **no lo
compartas**.

## Instalar en la Vita

Estos pasos son para PES6; para PES5, mira [su sección](#pro-evolution-soccer-5). En VitaShell, pulsa SELECT para conectarte por FTP o USB y después:

1. Copia `out/pes6boot.vpk` a `ux0:` e instálalo con X.
2. Copia tu ISO como **`ux0:data/pes6vita/pes6.iso`** (con ese nombre exacto).
3. Comprueba que existe `ur0:data/libshacccg.suprx`.

Abre **Pro Evolution Soccer 6**. La guía completa, con la solución de problemas, está en [docs/es/INSTALAR.md](docs/es/INSTALAR.md).

### Traer tus partidas (opcional)

```sh
python3 tools/mc_import.py Mcd001.ps2 mi-tarjeta
```

Después copia las carpetas `BESLES-54362PES6…` en `ux0:data/pes6vita/mc0/`.
Consulta [Importar tus partidas de PES6](docs/es/IMPORTAR_PARTIDAS.md).

## Opciones

Se escriben en `ux0:data/pes6vita/debug.txt`, separadas por espacios o saltos de línea (`#` empieza un comentario). Se
leen al abrir la aplicación; sin el archivo se usan los valores por defecto.

| Opción | Por defecto | Efecto |
|---|---|---|
| `hz=60` | 50 Hz | Funciona a 60 Hz (ritmo NTSC). El juego también puede preguntarlo al arrancar. No siempre mantiene los 60 fps. |
| `panoramico=0` | según el menú de inicio | Fuerza 4:3 (`panoramico=1` fuerza 16:9) |
| `sfx=0` | activado | Quita los efectos de sonido |
| `voz=0` | activado | Quita los comentarios y la música |
| `lod=0` | activado (PES6), desactivado (PES5) | Dibuja siempre a los jugadores con su modelo más detallado. Va más lento. En PES5, `lod=1` activa los niveles de detalle, pero el balón del portero puede flotar y los brazos quedar tiesos. |

El resto de opciones del código son de prueba; sus valores por defecto son los ya ajustados.

## Problemas conocidos

- Los momentos con mucha gente en el área y algunas escenas pueden bajar de 50 fps.
- 60 Hz no mantiene los 60 fps: cada frame tiene entonces 16,7 ms y a veces el juego necesita más.
- `split=1` (desactivado por defecto) puede doblar las piernas de los jugadores hacia atrás. Déjalo desactivado.
- Si algo falla, el registro es `ux0:data/pes6vita/boot.txt`: adjúntalo a tu aviso junto con tu `debug.txt`.

## Pro Evolution Soccer 5

Experimental. Reutiliza el recompilador y el runtime de PES6 con un perfil por juego
([games/pes5/profiles/pes5.json](games/pes5/profiles/pes5.json)) y una capa pequeña propia en [games/pes5/](games/pes5/).

- **Estado en la Vita** (cinco sesiones en la consola, del 7 al 10 de diciembre de 2026): arranca por los menús, carga
  la tarjeta y la Liga Master y juega partidos en 16:9 o 4:3, a unos 34-45 fps y con tirones: fundidos en negro al
  cambiar la cámara (córners, faltas) y alguna congelación. Suenan los efectos, los comentarios y la música. Una
  prueba posterior (14 de diciembre de 2026, disco original, tarjeta de memoria vacía): los menús, un partido y las
  repeticiones se ven bien, a 44 fps de media en los partidos.
- **Compilar:** `./build_vpk.sh "/ruta/a/tu/PES5.iso"` deja `out/pes5boot.vpk`. `--with-live` es solo para PES6.
- **Instalar:** instala `out/pes5boot.vpk`, copia tu ISO como **`ux0:data/pes5vita/pes5.iso`** y arranca
  **Pro Evolution Soccer 5**. Tiene su propia carpeta de datos y su title id (`PESV00105`), así que convive con PES6.
  Las partidas van en `ux0:data/pes5vita/mc0/` (carpetas `BESLES-53544PES5…`, importadas con `tools/mc_import.py`
  como arriba).
- **Opciones:** `ux0:data/pes5vita/debug.txt`, las mismas que en PES6 y algunas más para pruebas.
- Guía completa: [games/pes5/docs/es/INSTALAR_VITA.md](games/pes5/docs/es/INSTALAR_VITA.md). Cómo PES5 reutiliza PES6: [docs/es/PES5.md](docs/es/PES5.md).

## Hoja de ruta

Los objetivos son mejorar el rendimiento (50 fps estables en PES6, y PES5 al mismo nivel) y dar soporte a todos los PES de PS2 en la Vita, todos funcionando de forma nativa.

En marcha, una mejora técnica: la raíz del repositorio contiene a la vez el núcleo compartido (recompilador, runtime,
gráficos, sonido, tarjeta de memoria) y PES6, mientras que PES5 va encima en `games/pes5/`. PES6 pasará a
`games/pes6/`, para que la raíz quede solo con el núcleo compartido y cada juego, también los próximos, tenga su propia
carpeta con su perfil. Para el jugador no cambia nada: los mismos VPK, generados con el mismo `build_vpk.sh`.

## Cómo funciona

- **Recompilador:** `tools/recomp.py` lee de tu disco el ejecutable de PS2 y los overlays del partido, y traduce a C
  cada función R5900. Eso incluye las instrucciones multimedia de 128 bits, la FPU con la semántica de PS2 y el modo
  macro de la VU0. `tools/test_ball.py` compara la física traducida con un intérprete de referencia.
- **Runtime:** reimplementa las partes de la PS2 con las que habla el juego: el kernel y los hilos, el DMA y el VIF, el
  GS (dibujado con [vitaGL](https://github.com/Rinnegatamante/vitaGL)), el audio SPU2 y ADX, el mando, la tarjeta de
  memoria y la lectura del disco desde la ISO.
- **Cuatro núcleos:**
  - el núcleo 0 ejecuta el juego;
  - el 1 dibuja;
  - el 2 hace las copias y la animación;
  - el 3 se encarga del audio y los registros.
- **Aceleraciones:** las funciones más costosas del juego se sustituyen por versiones nativas exactas, cada una
  comprobada contra la traducción original.

Más: [tarjeta de memoria](docs/es/TARJETA.md) y [referencias](docs/es/REFERENCIAS.md).

## Créditos

- [pes6decomp](https://github.com/Subarasheese/pes6decomp), de Subarasheese, usado como referencia para comprobar
  resultados.
- [VitaSDK](https://vitasdk.org); [vitaGL](https://github.com/Rinnegatamante/vitaGL), de Rinnegatamante; y
  [VitaShell](https://github.com/TheOfficialFloW/VitaShell), de TheFloW.
- [PCSX2](https://pcsx2.net), usado para estudiar el juego y comparar resultados.
- Pro Evolution Soccer 6 y Pro Evolution Soccer 5 son de Konami. Este proyecto no incluye ninguno de sus archivos.

## Licencia

El código propio del proyecto está bajo la [licencia MIT](LICENSE). El código traducido de los juegos (`build/`, `games/pes5/build/` y los VPK)
no forma parte del proyecto y no se debe distribuir.
