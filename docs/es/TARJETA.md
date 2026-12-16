# Tarjeta de memoria (app de los menús)

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

Versión en inglés: [`../MEMORY_CARD.md`](../MEMORY_CARD.md), con la tabla completa de llamadas.

La app de los menús (`vita/boot`, y `tools/boot.py` en el Mac) ya no se salta la tarjeta. `runtime/card.c` responde a las
peticiones de libmc al servidor RPC de MCSERV (`0x80000400`) con una carpeta del sistema por ranura, como lo haría una tarjeta
de PS2 formateada (64 MB por defecto). El juego conserva su código de guardado, sus sumas de control, sus iconos y sus diálogos.

| Dónde | Ranura 1 | Ranura 2 |
|---|---|---|
| PS Vita | `ux0:data/pes6vita/mc0/` (se crea si falta) | `ux0:data/pes6vita/mc1/`, solo si existe |
| Mac (`tools/boot.py`) | `build/boot/mc0/` (`--card DIR` cambia `build/boot`) | `build/boot/mc1/`, solo si existe |

En el Mac cada ejecución empieza con `mc0` vacía para que `--runs N` siga siendo repetible; `--keep-card` la conserva.
Crea la carpeta padre antes de usar un nuevo `--card DIR`; el runtime crea `mc0`.
Las carpetas de guardado son directorios normales, p. ej. `mc0/BESLES-54362PES6OPT/` con `icon.sys`, `icon_view` y
`BESLES-54362PES6OPT` (el Archivo de Opciones, 1.191.936 bytes).

## Cómo usa el juego la tarjeta

libmc está en el ELF residente (`sceMcInit` `0x1153C0` … `sceMcGetEntSpace` `0x116BB0`). Las peticiones son descriptores de
48 bytes en `0x3F3900` y peticiones con nombre de `0x414` bytes; casi todas son asíncronas: la RPC lleva una función de fin que
señala el semáforo de libmc y `sceMcSync` (`0x115ED8`) devuelve el resultado.

- **Arranque con la tarjeta vacía:** `GetInfo` en las dos ranuras, `GetDir BESLES-54362PES6*` (0 entradas) y el diálogo real
  «No se ha cargado el Archivo de Opción… Guardar / Cancelar». Con Guardar pide el nombre de usuario, crea
  `/BESLES-54362PES6OPT`, escribe `icon_view`, `icon.sys` y el Archivo de Opciones y muestra «Guardar archivo de opción
  completado». Con Cancelar sigue con los datos predeterminados, como antes.
- **Arranque con Archivo de Opciones:** lo abre, lee 5.120 bytes (cabecera) y luego entero; sin diálogo.
- **Opciones > Control de datos PES > Archivo Opciones > Guardar:** «¿Desea sobreescribir estos datos?», escribe 9.532 bytes al
  principio del archivo y toca `icon.sys`. El explorador de ese menú muestra 62.772 KB libres con solo el Archivo de Opciones (6.772 KB con 8 MB).

## Velocidad

La tarjeta en sí nunca fue lenta: cada petición tarda menos de 0,2 ms en el Mac. Lo que hacía que guardar y cargar se
arrastraran en la Vita (3 frames por segundo al crear el Archivo de Opciones, `build/tarjeta2/boot-vita.txt`) es que PES6
consulta cada petición de libmc una vez por frame, así que cada operación dura 2 vblanks, y mientras el juego espera los tres
hilos de archivos (`0x180120`, `0x17FEF0`, `0x1812D0`) se despiertan unos a otros con sus semáforos sin hacer nada. Cada vuelta
ejecuta unas decenas de instrucciones del EE, así que una vblank (1.000.000 de instrucciones) costaba ~13.700 cambios de hilo:
27.400 por operación, ~0,58 s en la Vita a ~21 µs por cambio. `runtime/boot.c` (`file_idle`) reconoce ahora ese bucle ocioso
(ningún trabajo en los canales 1-4 de `Pes6File_Channels` `0x519E20` y nadie más esperando en sus semáforos de `0x519E48`) y
el kernel (`kernel_idle`) salta a la vblank siguiente, como cuando no hay hilos listos. Misma vblank en cada llamada a la
tarjeta, mismas escenas y vueltas y archivos de la tarjeta idénticos byte a byte; 14 cambios de hilo por operación en vez de
27.400.

Cada línea `card` de `boot.txt` acaba en `vblank V us U since N vblanks S switches`: la vblank de la llamada, su tiempo real en
µs (0 sin reloj) y, desde la llamada anterior, las vblanks y los cambios de hilo del EE. En la Vita, `us` es el coste real del
acceso a los archivos.

## Límites

- Espacio libre estimado: `CARD_MB * 1000` clusters menos 1 KB por KB empezado de cada archivo y un cluster por cada dos
  entradas de directorio. Por defecto son 64.000 clusters; `-DCARD_MB=8` conserva los 8.000 anteriores. Se admiten
  8, 16, 32 y 64 MB al compilar; cambiar el único valor predeterminado `CARD_MB` en `runtime/card.c` afecta a las
  compilaciones normales del host y de Vita. No hay que convertir partidas ni reservar más RAM. La cuenta usa 64 bits
  y se satura a cero si los archivos importados superan la capacidad. No es una imagen de disco y las escrituras
  siguen sin imponer una cuota; el juego comprueba el espacio necesario antes de guardar.
- Listados ordenados por nombre; los subdirectorios incluyen «.» y «..», la raíz no.
- Fechas: la de modificación del archivo, en hora de Japón. `sceMcSetFileInfo` solo aplica los renombrados.
- `sceMcFormat` no borra la carpeta. Se rechazan nombres con `..`.
- `mc_conv` (seguramente «Cargar PES5») no está traducido en `tools/boot.py`: elegirlo daría una trampa.

## Tarjetas grandes: PES6 y PES5

64 MB es la mayor configuración admitida, entre los tamaños convencionales de 8/16/32/64 MB. Es un límite elegido para
esta implementación, no el límite de representación de los juegos. En los caminos inspeccionados ambos conservan el
espacio libre como entero de 32 bits con signo:

| Camino | PES6 | PES5 |
|---|---|---|
| GetInfo / callback de fin | `0x115FF8` / `0x115FA0` | `0x115F70` / `0x115F18` |
| Copia de clusters de petición +40 a estado de tarjeta +8 | `0x21C160`–`0x21C188` | `0x21E770`–`0x21E798` |
| Comprobación del espacio para guardar | `0x63C12C`–`0x63C13C` | `0x5EDCD4`–`0x5EDCE4` |
| Formato de los KB libres | `0x62E720`–`0x62E730` | `0x5E04EC`–`0x5E04FC` |
| Cadena de formato | `0x65ABD0`: `%4d KB` | `0x60CC58`: `%4d KB` |

La comprobación compara los KB libres con los necesarios mediante «menor que» de 32 bits con signo. El 4 del formato
es un ancho mínimo: no recorta 62.425. El reconocimiento comprueba tipo PS2 (2) y estado formateado, sin exigir 8 MB.
`sceMcGetDir` conserva el tamaño de cada archivo en su campo de 32 bits; ampliar la capacidad no cambia sus entradas
ni los archivos. En esos caminos no hay un rechazo por superar 8.000/8.192 KB. Se mantienen los límites de casillas
numeradas por tipo de guardado; ampliar la tarjeta no crea más casillas.

PES5 no necesita otro parche: tras integrar el cambio en pes6-vita, basta recompilar PES5 con su ruta predeterminada
al núcleo compartido, o elegirla con `PES6_VITA=/ruta/a/pes6-vita vita/boot/build.sh` (host: `tools/boot.py --core RUTA`).
Su compilación ya utiliza `runtime/card.c` del núcleo; su `card_root` sigue siendo `ux0:data/pes5vita`. No hay que mover
partidas. La compatibilidad de PES5 se apoya aquí en los caminos traducidos, no en una nueva prueba en consola.

Validación en el Mac (7-12-2026), solo con `build/tarjeta/test-card`, copia de una tarjeta de pruebas local:

- Archivo de Opciones: cambiar autoguardado de Válido a Inválido, guardar 9.532 bytes desde el menú real, reiniciar y
  comprobar que sigue Inválido.
- Repetición: el menú Copiar lee la n.º 17 (290.816 bytes), crea la n.º 1 con sus iconos, escribe 290.816 bytes y vuelve
  a leerlos. Los dos contenidos coinciden byte a byte. Tras reiniciar, vuelve a leer la repetición nueva. Esto prueba
  guardar/copiar y releer, no grabar una repetición nueva de un partido ni reproducirla hasta el final.
- El explorador muestra 62.425 KB antes de copiar y 62.077 KB después; la repetición necesita 348 KB.
- Con un archivo disperso de relleno de 9 MiB en la misma tarjeta de pruebas (ya supera la capacidad anterior), el juego
  guarda otra repetición en la casilla 2, relee sus 290.816 bytes sin cambios y muestra 52.513 KB libres.
- `python3 tools/test_card.py`: 8/16/32/64 MB, ambas ranuras, archivos/directorios, tarjeta exactamente llena y sobreocupada,
  incluido un archivo disperso de más de 4 GB. `test_ball.py 2000`: 0 distintos y 0 sin comparar. `boot.py --runs 2`:
  escenas/módulos y 111 lecturas idénticos; llega a escena 4 en la vuelta 856 con tarjeta vacía y capacidad predeterminada.

Los 64 MB no se han probado en Vita. Registros y capturas privados en `build/tarjeta/`, fuera del parche y de Git.

## Importar una tarjeta de PCSX2

`tools/mc_import.py TARJETA.ps2 DESTINO/mc0 [PARTIDA ...]` copia los archivos de una imagen de 8 MB (con o sin bytes de ECC)
al formato de carpetas. `tools/mc_import.py --test` lo comprueba con una tarjeta sintética. Las pruebas anteriores utilizan
repeticiones de PES6 ya importadas. La capacidad de la tarjeta de carpetas la decide `CARD_MB`, independientemente de la
capacidad de la imagen de origen.

## Estado

- **Probado en el Mac:** el primer arranque con la tarjeta vacía llega al menú (Cancelar) o crea el Archivo de Opciones
  (Guardar); un cambio de «Ajuste auto-guardar» (Válido a Inválido) guardado desde Opciones se conserva al reiniciar;
  `tools/boot.py --runs 2` idénticas; `build/escena9/verify.py` llega al partido; `test_ball 2000` y `test_frame` iguales.
- **Compilado para Vita (7-12-2026):** `vita/boot/build.sh` completo termina correctamente con `pes6-vita-sdk`, capacidad
  predeterminada de 64 MB y VPK privado generado. Docker estuvo vacío durante 60 segundos antes de empezar.
- **Probado en Vita:** las versiones anteriores de 8 MB guardan y cargan; el registro lento de Velocidad es histórico.
  Este cambio de capacidad a 64 MB no se ha probado en una consola real.
- Las pruebas de capacidad ampliada se detallan arriba. En este cambio quedan sin comprobar: partidas de liga, Liga Máster
  o Editar, ranura 2 desde el juego, diálogos de tarjeta llena, borrar y reproducir una repetición completa.
