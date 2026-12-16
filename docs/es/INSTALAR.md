# Instalar pes6-vita 1.0

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

[English](../INSTALL.md) · [Notas de la versión](NOTAS_VERSION.md)

pes6-vita ejecuta de forma nativa en la PS Vita la versión de PS2 de Pro Evolution Soccer 6. El proyecto **no
incluye ningún archivo del juego**: tú pones tu propia copia legal del disco y el VPK se compila a partir de ella en tu
ordenador. Proyecto no oficial, sin relación con Konami ni con Sony.

## Qué necesitas

- Una PS Vita con homebrew (HENkaku/Enso) y VitaShell.
- **Tu propia copia del disco europeo de PES6, SLES-54362 (PAL)**, en un archivo `.iso`. Otras regiones y ediciones
  no funcionan: el código traducido y todas las direcciones son de este disco.
- **`libshacccg.suprx` en `ur0:data/`**, extraído de tu propia consola (lo explican las guías de homebrew habituales).
  Sin él la aplicación no puede compilar sus shaders y se cierra al arrancar.
- Un ordenador con **Docker** (Docker Desktop en macOS y Windows, Docker Engine en Linux), **Git**, **Python 3.9+**
  y unos 4 GB libres en disco. En Windows, usa WSL 2 (Ubuntu) con la integración WSL de Docker Desktop activada y
  ejecuta todos los comandos de abajo en el terminal de Ubuntu.

## 1. Compilar el VPK

El VPK contiene código traducido de tu disco, así que se compila en tu ordenador y es solo para tu consola:
**no lo compartas**. Instala Docker, arráncalo y después:

```sh
git clone https://github.com/ismaelmelgar/pes-vita-ps2.git pes-vita
cd pes-vita
./build_vpk.sh "/ruta/a/tu/PES6.iso"
```

El script comprueba Docker, Python y el espacio libre, verifica que la ISO es el disco admitido (y rechaza cualquier
otro con un mensaje claro), extrae a `disc/` los dos archivos que necesita el traductor, traduce y compila el juego en
Docker y comprueba que el VPK no lleva datos del disco. El disco se identifica por el SHA-256 de `SLES_543.62` y la entrada de arranque/modo PAL de `SYSTEM.CNF`; un
identificador de volumen diferente genera un aviso. Un hash distinto de `OVER.AFS` o tamaños distintos de los archivos
de sonido/texto también avisan y continúan. El `OVER.AFS` de desarrollo está fechado en 2018 y no es una referencia
comercial verificada, por lo que no se usa para rechazar un volcado original. La comprobación del ejecutable no garantiza
la compatibilidad de los módulos y las funciones nativas; consulta el README de desarrollo. Solo lee la ISO,
nunca la modifica. La primera vez descarga la
imagen del SDK de Vita (unos 500 MB) y tarda unos 30 minutos (20 cuando ya está la imagen); si lo vuelves a ejecutar, reutiliza lo ya hecho.
`--clean` empieza desde cero; `--with-live` compila también la aplicación de pruebas de abajo.

El resultado es `out/pes6boot.vpk`.

| VPK | Qué es |
|---|---|
| `pes6boot.vpk` («Pro Evolution Soccer 6», `PESV00005`) | **El juego.** Arranca desde tu ISO: menús, tarjeta de memoria, partidos, repeticiones y sonido. Instala este. |
| `pes6live.vpk` («pes6-vita live», `PESV00003`) | Aplicación de pruebas para desarrollo: empieza directamente en un partido exportado de un guardado de PCSX2 y no puede salir de él. No la necesitas. |

## 2. Copiar los archivos a la Vita

En VitaShell, pulsa SELECT para conectar por FTP o USB y después:

1. Copia `pes6boot.vpk` a `ux0:` e instálalo con X.
2. Copia tu ISO como **`ux0:data/pes6vita/pes6.iso`** (con ese nombre exacto). La aplicación solo la lee. Una ISO
   parcheada (equipaciones, caras, fichajes) también vale aquí, con su option file; la compilación sigue necesitando
   el disco original.
3. Comprueba que existe `ur0:data/libshacccg.suprx`.

Carpeta de datos:

```
ux0:data/pes6vita/
  pes6.iso        tu disco (obligatorio)
  mc0/            ranura 1 de la tarjeta de memoria, una carpeta por partida guardada (la crea la aplicación)
  debug.txt       opciones (opcional, ver abajo)
  boot.txt        registro que escribe la aplicación
  settings.txt    pantalla elegida en el menú de inicio (la escribe la aplicación)
```

## 3. Opcional: traer tus partidas guardadas

Las partidas de PCSX2, AetherSX2/NetherSX2 o de una imagen de tarjeta de una PS2 real se copian a
`ux0:data/pes6vita/mc0/` con `tools/mc_import.py`: ver [Importar tus partidas de PES6](IMPORTAR_PARTIDAS.md). Solo
sirven las de SLES-54362. La tarjeta se comporta como una de 64 MB.

## 4. Opciones (`debug.txt`)

Texto plano en `ux0:data/pes6vita/debug.txt`, con las opciones separadas por espacios o líneas; `#` empieza un
comentario. Sin el archivo se usan los valores por defecto. Se lee una vez, al arrancar la aplicación.

| Opción | Por defecto | Efecto |
|---|---|---|
| `hz=60` | 50 Hz | El juego va a 60 frames por segundo en lugar de los 50 de PAL. Ver las limitaciones. |
| `sfx=0` | activado | Quita los efectos de sonido. |
| `voz=0` | activado | Quita los comentarios y la música. |
| `split=1` | desactivado | Reparte la animación entre dos núcleos. Algo más rápido, pero **rompe esqueletos** (ver abajo). Déjalo apagado. |

Ejemplo:

```
# ux0:data/pes6vita/debug.txt
hz=60
```

Las demás opciones del código (`tandas`, `pausas`, `copiacola`, `copiamin=N`, `publico`, `lod`, `lodms`, `fibers`, `split_check`) son
para pruebas; sus valores por defecto son los ajustados.

## Pantalla: 16:9 o 4:3

Antes de arrancar el juego, `pes6boot` muestra un menú corto: 16:9 panorámico o 4:3 original. Arriba/abajo para
cambiar, X o START para jugar; sin tocar nada arranca a los 3 s. La elección se guarda en `settings.txt` y sale
preseleccionada la próxima vez.

## Opcional: tu propia burbuja e imágenes del LiveArea

El VPK lleva un dibujo sencillo de un campo, porque el proyecto no puede incluir el arte del juego. Para usar tus
propias imágenes, ponlas en una carpeta llamada `art/` en la raíz del repositorio (Git la ignora) antes de ejecutar
`build_vpk.sh`:

| Archivo | Para qué | Tamaño al que se recorta |
|---|---|---|
| `art/icon0.png` (o `.jpg`) | la burbuja de la pantalla de inicio | 128×128 |
| `art/bg.jpg` (o `.png`) | el fondo del LiveArea | 840×500 |
| `art/startup.png` (opcional) | la imagen del botón de inicio; sin ella se usa `bg` | 280×158 |

Cada imagen se recorta hasta llenar su tamaño y se reduce a 256 colores, como exige la Vita. Hace falta Pillow
(`pip3 install pillow`). El resultado solo afecta a tu propio VPK. Para PES5, usa `games/pes5/art/` con los mismos nombres.

## Controles

Los botones y los sticks de la Vita hacen de DualShock 2. L2/R2 y L3/R3 son los cuadrantes del panel táctil trasero.
El botón PS cierra la aplicación. Los vídeos se saltan.

## Limitaciones conocidas

- **`split=1` puede romper esqueletos:** jugadores con la rodilla o las piernas del revés y porteros con los brazos
  tiesos, sobre todo en las repeticiones. Viene apagado; déjalo así.
- **60 Hz no siempre cabe en el frame:** a 60 Hz un frame tiene 16,7 ms y el núcleo del juego necesita unos 17-18 ms
  en un partido, así que a 60 Hz se pierde algún frame (52,4 fps medidos en pes6live). El modo de referencia es
  50 Hz. Elige 60 Hz en el primer menú del juego (lo pregunta en cada arranque) o pon `hz=60` en `debug.txt`.
- **La aplicación de pruebas live no puede salir del partido**; usa `pes6boot`.
- Los momentos más cargados (jugadas de área con muchos jugadores, algunas cinemáticas) pueden bajar de 50 fps.
- No incluye los modos en línea ni de red.

## Problemas

- **La aplicación se cierra al arrancar o no muestra nada:** comprueba `ur0:data/libshacccg.suprx`.
- **Una pantalla de error con un código:** el motivo se queda en pantalla hasta que pulsas START. Lo más habitual es
  que falte la ISO o tenga otro nombre: debe ser `ux0:data/pes6vita/pes6.iso`, del disco SLES-54362.
- **Cualquier otra cosa:** copia `ux0:data/pes6vita/boot.txt` (y `live.txt` si usaste la aplicación live) y adjúntalo
  a tu informe junto con tu `debug.txt`.
- **No aparecen las partidas:** las carpetas deben estar directamente en `mc0/`, con nombres como
  `BESLES-54362PES6OPT`.
