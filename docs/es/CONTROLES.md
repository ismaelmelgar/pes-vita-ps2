# Cómo lee PES6 el mando (2026-12-04)

> **Seguimos trabajando en ello.** En los próximos días publicaremos el port de PES6 de PC, **que ya funciona con su protección SecuROM**, un conversor de parches de PS2 a PC y las mejoras del fork de PES5 de PC portado a la Vita.

[English](../CONTROLS.md)

Fuente: desensamblado propio del código en los guardados 01 y 04 (`eeMemory.bin`), traza con el intérprete R5900 y `tools/pad_probe.py`. Direcciones del EE. "Comprobado" = visto en el intérprete con guardados; "supuesto" = deducido o no ejecutado.

## 1. Qué lee el mando y dónde queda

Comprobado:

| Qué | Dirección |
|---|---|
| `scePadRead(port, slot, dst)`: copia a `dst` el registro más reciente (mayor contador de frame) y devuelve su longitud (0x20) | `0x111EF8` |
| `scePadGetState(port, slot)`: devuelve el byte `+0x70` del registro (6 = estable); 0x63 si el puerto no está abierto | `0x111F70` |
| Ayuda: elige y copia el registro de la ranura (DIntr, SyncDCache) | `0x111D48` |
| Tabla de ranuras `D_003F3250[2][4]`, 0x1C bytes: `+0` puntero al búfer, `+0x10` abierto | `0x3F3250` |
| **Búfer DMA del IOP**, puerto 0 ranura 0: dos registros de 0x80 B (`+0x58` contador de frame, `+0x60` longitud 0x20, `+0x70` estado). Puerto 0 ranura 1: `0x50DA00`; puerto 1 ranura 0: `0x50DDC0`; cada ranura ocupa 0x140 | `0x50D8C0` |
| Copia por ranura que recibe `scePadRead` (32 B: `[0]` 0 = ok, `[1]` 0x79 = DualShock2, `[2..3]` botones activos a 0, `[4..7]` RX RY LX LY, `[8..19]` presiones) | `0x50D9D0 + 0x140*ranura` |
| Estado anterior por ranura (máquina de estados de configuración; 6 = listo) | `0x50D9C0 + 0x140*ranura` |
| `Pad_UpdateOne(índice, salida)`: lee el estado, llama a `scePadRead` y convierte | `0x1551D0` |
| `Pad_UpdateAll`: para los 8 índices llama a `Pad_UpdateOne` y al posprocesado | `0x154550` |
| Posprocesado `0x154640(índice)`: zona muerta de ±37 en los sticks, flancos y repetición | `0x154640` |
| Índice de mando a `puerto*4+ranura` | `0x3C73A0` = `[0,4,1,2,3,5,6,7]`: el índice 0 es puerto 0/ranura 0 y el 1, puerto 1/ranura 0 |
| Máscara de ranuras activas (bit `puerto*4+ranura`; vale 0x11) | byte en `0x3E9838` |
| **Estado ya procesado**, 88 B por índice (`+0` u16 botones activos a 0, `+2..5` sticks RX RY LX LY, `+6..17` presiones, `+18` 0 = conectado / 0xFF = no, `+20..` botones procesados, flancos y repetición, `+44..67` direcciones) | `0x50D4B0 + 88*índice` |
| Quién asigna lado a cada índice (8 × 0x34) | `Pes6PadAssign` `0x3AA200` |

Los bits de los botones, en alto (`~u16`): SELECT 0, L3 1, R3 2, START 3, ARRIBA 4, DERECHA 5, ABAJO 6, IZQUIERDA 7, L2 8, R2 9, L1 10, R1 11, TRIÁNGULO 12, CÍRCULO 13, CRUZ 14, CUADRADO 15.

## 2. Dónde se llama

Comprobado con traza de los cinco pasos del bucle `0x1201B0`: `Pad_UpdateAll` (`0x154550`) se ejecuta **una vez por vuelta, en el paso `0x153E20`** (sistema/entrada, vía `0x154110`; `ra = 0x153EE0`), antes de `Scene_Dispatch`. **Ni `Scene_Dispatch` (`0x17A3C0`) ni el dibujo llaman a `scePadRead`/`scePadGetState`.** Con el estado de los guardados, los dos se llaman con puerto 0, ranura 0 (índice 0) y, para el índice 1, `GetState(1,0)` (que da 0, sin mando). `Scene_Dispatch` lee 48 palabras del estado procesado: ahí consume la lógica el mando. Supuesto: el mando 0 gobierna el lado local (`Pes6PadAssign[0]` lado 0xFF = -1); no he probado el índice 1.

## 3. Recomendación

**Sustituir por dirección `scePadGetState` (`0x111F70`) y `scePadRead` (`0x111EF8`)** por funciones en C: `GetState` devuelve 6 y `Read` escribe en `dst` los 32 B de la entrada de la Vita y devuelve 32 (ambas para puerto 0 ranura 0; resto, 0). Mantiene intacta toda la conversión del juego (zona muerta, flancos, repetición) y no depende de la capa SIF/IOP, que el port no tiene.

Alternativa equivalente: escribir los dos registros del búfer DMA (`0x50D8C0`, 0x80 B cada uno) antes de cada vuelta, con `+0x70 = 6`. Funciona igual en el intérprete, pero el port tendría que dejar vivas `scePadInit`, `PortOpen` y la ranura abierta (`+0x10 = 1`) y rellenar `+0x58/+0x60/+0x70`.

Riesgos y condiciones, ambas opciones:
- **Arranque en frío (comprobado):** si el estado anterior `0x50D9C0` no es 6, el juego ejecuta su máquina de configuración (`0x155680`, que usa `scePadInfoMode`, `SetMainMode`... y registros de respuesta del IOP). En el intérprete, con ese estado a 0 se queda en 4 y el mando no se lee. Hay que poner 6 en `0x50D9C0` (y `0x3E9838` con el bit 0), o sustituir también esas funciones (`0x112398`, `0x1120D8`, `0x112888`, `0x112168`) o `0x155680`.
- Los menús y el arranque (detección de mando, asignación de lado en `Pes6PadAssign`, `Pes6MatchSelect_*`) usan el mismo estado: falta probarlos. Supuesto: bastará con lo anterior.
- Convención: botones activos a 0, sticks 0x80 en reposo y modo 0x79 en `[1]`; cualquier otro modo hace que el juego ponga los sticks a 0x80 y omita las presiones.
- La sustitución por dirección hay que aplicarla en el traductor (no la he tocado) y el JIT/AOT debe enviar a la función en C antes de seguir el código traducido.

## 4. Prueba (`tools/pad_probe.py`)

`python3 tools/pad_probe.py GUARDADO.p2s [3] [funciones|dma]`: ejecuta N vueltas (`0x153E20` + `0x17A3C0`) con cada entrada para el mando 0.

Resultado (guardados 01 y 04, 3 vueltas, ambos modos con resultados idénticos):
- Registro procesado del mando 0: reposo `ffff/80808080`; cruz `bfff` (bit 14 a 0); stick a la izquierda LX `0x00` (`+4`).
- `Scene_Dispatch` cambia RAM respecto al reposo: cruz 117 palabras (guardado 04) / 299 (01); stick 132 / 219.
- Guardado 04, candidato a jugador controlado (0x58EF90/98, floats x,z): reposo -7350,79/5098,23; cruz -7355,78/5098,84; stick izquierda -7358,21/5098,58.

No comprobado:
- Que 0x58EF90 sea el jugador controlado (solo se ve que cambia con la entrada); no he mirado velocidad ni dirección con nombres de campo.
- El ejecutable traducido y la Vita; el estado a 0 en arranque con la sustitución completa; menús, mando 1 y otros modos del mando (no DualShock2); nada de lo que hace el IOP real (se ejecutó sobre guardados de PCSX2 con la DMA simulada, como `measure_frame.py`).
