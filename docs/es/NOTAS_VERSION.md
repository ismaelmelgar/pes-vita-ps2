# Notas de la versión 1.0 de pes-vita-ps2

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

[English](../RELEASE_NOTES.md) · [Instalación](INSTALAR.md)

La primera versión: PES6 (PAL, SLES-54362) jugable en una PS Vita real, desde la pantalla de título hasta el final de
un partido, en panorámico y a 50 Hz, junto con un PES5 (PAL, SLES-53544) experimental hecho sobre el mismo recompilador y
runtime. Se compila a partir de tu propio disco; no incluye archivos del juego.

**Los parches funcionan en los dos juegos.** Se han probado parches de la comunidad (equipaciones, caras, fichajes, con
su option file) en PES6 y en PES5 sin problemas: compilas con tu disco original y luego copias a la Vita la ISO
parcheada en lugar de la original.

## PES5 (experimental)

- Vive en `games/pes5/` y reutiliza el recompilador y el runtime de PES6 con su propio perfil. `build_vpk.sh` reconoce
  el disco y genera `out/pes5boot.vpk` («Pro Evolution Soccer 5», `PESV00105`, datos en `ux0:data/pes5vita/`).
- Probado en la Vita con el disco original (14-12-2026): los menús, un partido y las repeticiones se ven bien, unos
  44 fps en los partidos. La Liga Master y el 4:3 funcionaron en sesiones anteriores en la consola.
- Los niveles de detalle de los jugadores (`lod`) van desactivados por defecto: PES5 no tiene el tope de nivel de PES6,
  y los niveles lejanos hacían flotar el balón en los brazos del portero y dejaban tiesos los brazos de los jugadores.
  `lod=1` en `debug.txt` los activa.
- Un option file hecho para un juego parcheado puede mostrar equipaciones raras o recuadros negros con el disco original.

# PES6

## Qué funciona

- **Recompilación estática** del código R5900 del juego a C (`tools/recomp.py`), compilado para la Vita con VitaSDK.
  Código residente y overlays, con Editar, resultados, ligas, copas y entrenamiento. Sin los módulos de red.
- **Arranca desde tu ISO** (`ux0:data/pes6vita/pes6.iso`, solo lectura) y recorre los menús hasta el partido y de
  vuelta. Las lecturas del disco van en su propio hilo.
- **Gráficos:** las órdenes del GS se dibujan con OpenGL (vitaGL) en su propio núcleo, con niveles de mip, fundidos,
  mezcla aditiva y de alfa fijo y recorte panorámico.
- **Sonido:** efectos de los bancos del juego y comentarios y música de sus pistas ADX, mezclados en otro núcleo.
- **Tarjeta de memoria:** la ranura 1 es la carpeta `ux0:data/pes6vita/mc0/`, con 64 MB de espacio (Option File,
  Liga Master, repeticiones), y `tools/mc_import.py` para traer partidas de PCSX2, AetherSX2/NetherSX2 o de una imagen
  de tarjeta de PS2.
- **Controles:** botones y sticks como un DualShock 2; L2/R2 y L3/R3 en el panel táctil trasero.
- **Opciones** en `debug.txt` sin recompilar, entre ellas `hz=60`, `sfx`, `voz` y `split`.
- **Menú de formato** al abrir la aplicación de los menús: 16:9 (preseleccionado) o 4:3, las flechas cambian, X o
  START arrancan y sin tocar nada arranca a los 3 s; la elección se guarda en `ux0:data/pes6vita/settings.txt` y
  `panoramico=` en `debug.txt` sigue mandando (b21814c). El 4:3 conserva la proyección original, centrada con franjas
  negras y sin estirar (f6257ab), y recorta a su ventana para no pintar sobre las franjas (d1b87f9).
- **60 Hz desde el primer menú del juego:** al elegir 60 Hz se usa el modo NTSC de 448 líneas y la imagen llena el 16:9
  con el mismo encuadre que en PAL (3972b4b). El juego lo pregunta en cada arranque; `hz=60` en `debug.txt` sigue
  sirviendo para fijarlo.
- **Sin poses viejas:** un jugador que entra en imagen (sobre todo en los cortes de cámara de las repeticiones) ya no
  se dibuja un frame con la pose de la última vez que fue visible (3df0d5a).
- **Volcados originales:** `build_vpk.sh` identifica el disco por su ejecutable (SLES_543.62 y SYSTEM.CNF) y solo avisa
  si otros datos, como OVER.AFS, no coinciden con la copia conocida (36a6977).
- **Empaquetado:** las dos aplicaciones son la versión 01.00, con los títulos «Pro Evolution Soccer 6» (menús) y «PES6 Vita match
  test» (live) e imágenes de LiveArea provisionales propias (`tools/livearea.py`, sin arte del juego). La pantalla de
  inicio, `boot.txt` y `live.txt` empiezan por `pes6-vita 1.0 (<commit de git>)`. Los TITLE_ID no cambian, así que la
  1.0 se instala encima de las versiones anteriores.
- **Línea del fuera de juego en 16:9:** los bordes de pantalla del propio juego se ensanchan con la imagen, así que la
  línea del fuera de juego llega a los lados de la pantalla (faa8e38).
- **Niveles de detalle de los jugadores (lod) activados por defecto,** limitados al nivel 2 para que las piernas y el
  balón se vean bien (33399d5, 219f47f); `lod=0` en `debug.txt` los desactiva.
- **Versiones nativas exactas de las funciones más costosas** (búsquedas en la caché de texturas, interpolación de
  poses, copias DMA pequeñas) para ganar velocidad, cada una comprobada contra el original traducido.
- **Tu propia burbuja e imágenes del LiveArea:** ponlas en `art/` (Git la ignora) antes de compilar; consulta la guía
  de instalación.
- **Licencia:** el código propio del proyecto es MIT (`LICENSE`); el juego no se incluye y sigue siendo de Konami.

## Rendimiento (medido en la Vita, CPU a 444 MHz, GPU a 222 MHz, 50 Hz)

| Versión | Partido | Núcleo del juego (núcleo 0) |
|---|---|---|
| pes6boot RC7, 14-12-2026, cámara amplia | 47,1 fps de media en los bloques de partido | 19,2 ms de media |
| pes6boot, noche del 8-12-2026 (vita37) | mediana 49,2 fps | 18,4 ms por frame |
| pes6boot, tarde del 8-12-2026 (vita36) | mediana 49,8 fps | 17,4 ms, lo mismo que la aplicación live |
| pes6live, noche del 8-12-2026 (vita37) | 48,3 fps | 16,6 ms; núcleo de dibujo en el área 8,7 ms (antes 11) |

Como referencia, el primer partido en vivo medido en la Vita iba a 25,8 fps. La aplicación de los menús ya rinde
como la de pruebas del partido. A 60 Hz (`hz=60`, 9-12-2026) pes6live fue a 52,4 fps con el núcleo del juego en 17,0 ms.

## Problemas conocidos

- `split=1` (apagado por defecto) puede romper esqueletos: rodillas y piernas del revés y porteros con los brazos
  tiesos, sobre todo en las repeticiones.
- A 60 Hz aún no se llega a 60 fps completos (52,4 fps en pes6live): el núcleo del juego no siempre cabe en 16,7 ms.
  El juego no guarda la elección y la pregunta en cada arranque.
- Los 60 Hz elegidos desde el menú del juego en pes6boot, la corrección de las poses viejas y la del 4:3 (el juego ya
  no pinta sobre las franjas negras en la Vita, d1b87f9) están probados en el Mac, aún sin confirmar en la Vita.
- Los momentos más cargados (jugadas de área, algunas cinemáticas, transiciones de carga) pueden bajar de 50 fps.
- La aplicación de pruebas live no puede salir del partido.

## Lo próximo

Los objetivos son mejorar el rendimiento (50 fps estables en PES6, y PES5 al mismo nivel) y dar soporte a todos los PES de PS2 en la Vita. En marcha: PES6 pasa a `games/pes6/`, para que la raíz
del repositorio quede solo con el núcleo que comparten todos los juegos.

