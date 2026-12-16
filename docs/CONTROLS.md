# How PES6 reads the controller (2026-12-04)

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

[Español](es/CONTROLES.md)

Source: our own disassembly of code in save states 01 and 04 (`eeMemory.bin`), tracing with the R5900 interpreter and `tools/pad_probe.py`. EE addresses. “Verified” = observed in the interpreter with save states; “assumed” = inferred or not executed.

## 1. What reads the controller and where it is stored

Verified:

| What | Address |
|---|---|
| `scePadRead(port, slot, dst)`: copies the latest record (highest frame counter) to `dst` and returns its length (0x20) | `0x111EF8` |
| `scePadGetState(port, slot)`: returns the record's `+0x70` byte (6 = stable); 0x63 if the port is not open | `0x111F70` |
| Helper: selects and copies the slot record (DIntr, SyncDCache) | `0x111D48` |
| Slot table `D_003F3250[2][4]`, 0x1C bytes: `+0` buffer pointer, `+0x10` open | `0x3F3250` |
| **IOP DMA buffer**, port 0 slot 0: two 0x80 B records (`+0x58` frame counter, `+0x60` length 0x20, `+0x70` state). Port 0 slot 1: `0x50DA00`; port 1 slot 0: `0x50DDC0`; each slot occupies 0x140 | `0x50D8C0` |
| Per-slot copy received by `scePadRead` (32 B: `[0]` 0 = ok, `[1]` 0x79 = DualShock2, `[2..3]` buttons active at 0, `[4..7]` RX RY LX LY, `[8..19]` pressures) | `0x50D9D0 + 0x140*ranura` |
| Previous state per slot (configuration state machine; 6 = ready) | `0x50D9C0 + 0x140*ranura` |
| `Pad_UpdateOne(índice, salida)`: reads the state, calls `scePadRead` and converts it | `0x1551D0` |
| `Pad_UpdateAll`: calls `Pad_UpdateOne` and postprocessing for all 8 indices | `0x154550` |
| Postprocessing `0x154640(índice)`: ±37 stick dead zone, edges and repeat | `0x154640` |
| Controller index to `puerto*4+ranura` | `0x3C73A0` = `[0,4,1,2,3,5,6,7]`: index 0 is port 0/slot 0 and index 1 is port 1/slot 0 |
| Active slot mask (bit `puerto*4+ranura`; value 0x11) | byte at `0x3E9838` |
| **Processed state**, 88 B per index (`+0` u16 buttons active at 0, `+2..5` sticks RX RY LX LY, `+6..17` pressures, `+18` 0 = connected / 0xFF = not connected, `+20..` processed buttons, edges and repeat, `+44..67` directions) | `0x50D4B0 + 88*índice` |
| What assigns a side to each index (8 × 0x34) | `Pes6PadAssign` `0x3AA200` |

Button bits, active high (`~u16`): SELECT 0, L3 1, R3 2, START 3, UP 4, RIGHT 5, DOWN 6, LEFT 7, L2 8, R2 9, L1 10, R1 11, TRIANGLE 12, CIRCLE 13, CROSS 14, SQUARE 15.

## 2. Where it is called

Verified by tracing the five steps of loop `0x1201B0`: `Pad_UpdateAll` (`0x154550`) runs **once per iteration, in step `0x153E20`** (system/input, via `0x154110`; `ra = 0x153EE0`), before `Scene_Dispatch`. **Neither `Scene_Dispatch` (`0x17A3C0`) nor drawing calls `scePadRead`/`scePadGetState`.** With the saved state, both are called with port 0, slot 0 (index 0), and, for index 1, `GetState(1,0)` (which returns 0, no controller). `Scene_Dispatch` reads 48 words of processed state: that is where the logic consumes controller input. Assumed: controller 0 controls the home side (`Pes6PadAssign[0]` side 0xFF = -1); I have not tested index 1.

## 3. Recommendation

**Replace `scePadGetState` (`0x111F70`) and `scePadRead` (`0x111EF8`) by address** with C functions: `GetState` returns 6 and `Read` writes the 32 B of Vita input to `dst` and returns 32 (both for port 0 slot 0; otherwise, 0). This preserves all game conversion (dead zone, edges, repeat) and does not depend on the SIF/IOP layer, which the port lacks.

Equivalent alternative: write both DMA buffer records (`0x50D8C0`, 0x80 B each) before every iteration, with `+0x70 = 6`. It works identically in the interpreter, but the port would need to keep `scePadInit`, `PortOpen` and the open slot (`+0x10 = 1`) alive and fill in `+0x58/+0x60/+0x70`.

Risks and conditions for both options:

- **Cold boot (verified):** if previous state `0x50D9C0` is not 6, the game runs its configuration machine (`0x155680`, which uses `scePadInfoMode`, `SetMainMode`... and IOP response records). In the interpreter, setting that state to 0 leaves it stuck at 4 and the controller is not read. Set `0x50D9C0` to 6 (and bit 0 of `0x3E9838`), or also replace those functions (`0x112398`, `0x1120D8`, `0x112888`, `0x112168`) or `0x155680`.
- Menus and startup (controller detection, side assignment in `Pes6PadAssign`, `Pes6MatchSelect_*`) use the same state: they still need testing. Assumed: the above will suffice.
- Convention: buttons active at 0, sticks at rest at 0x80 and mode 0x79 in `[1]`; any other mode makes the game set sticks to 0x80 and omit pressures.
- Address replacement must be implemented in the translator (I have not changed it), and the JIT/AOT must route to the C function before continuing with translated code.

## 4. Test (`tools/pad_probe.py`)

`python3 tools/pad_probe.py GUARDADO.p2s [3] [funciones|dma]`: runs N iterations (`0x153E20` + `0x17A3C0`) with each input for controller 0.

Results (save states 01 and 04, 3 iterations, identical results in both modes):

- Controller 0 processed record: idle `ffff/80808080`; cross `bfff` (bit 14 = 0); stick left LX `0x00` (`+4`).
- `Scene_Dispatch` changes RAM compared with idle: cross 117 words (save state 04) / 299 (01); stick 132 / 219.
- Save state 04, candidate for the controlled player (0x58EF90/98, x,z floats): idle -7350,79/5098,23; cross -7355,78/5098,84; stick left -7358,21/5098,58.

Not verified:

- Whether 0x58EF90 is the controlled player (only that it changes with input); I have not examined velocity or direction using named fields.
- The translated executable and the Vita; state 0 at startup with the complete replacement; menus, controller 1 and other controller modes (non-DualShock2); anything done by the real IOP (executed on PCSX2 save states with simulated DMA, as in `measure_frame.py`).
