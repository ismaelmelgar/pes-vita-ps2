# Memory card (menus app)

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

Spanish version: [`es/TARJETA.md`](es/TARJETA.md).

The menus app (`vita/boot`, `tools/boot.py` on the Mac) no longer skips the memory card. `runtime/card.c` answers the game's
libmc requests to MCSERV (SIF RPC server `0x80000400`) from one host folder per slot, as a formatted PS2 card would (64 MB by default).
The game keeps its own save code, checksums, icons and dialogs.

| Where | Slot 1 | Slot 2 |
|---|---|---|
| PS Vita | `ux0:data/pes6vita/mc0/` (created if missing) | `ux0:data/pes6vita/mc1/`, only if the folder exists |
| Mac (`tools/boot.py`) | `build/boot/mc0/` (`--card DIR` changes `build/boot`) | `build/boot/mc1/`, only if it exists |

On the Mac every run starts with an empty `mc0` so that `--runs N` stays repeatable; `--keep-card` keeps it.
Create the parent folder before using a new `--card DIR`; `mc0` itself is created by the runtime.
The game's save folders show up as plain directories, e.g. `mc0/BESLES-54362PES6OPT/` with `icon.sys`, `icon_view` and
`BESLES-54362PES6OPT` (the Option File, 1,191,936 bytes).

## How the game uses the card

libmc lives in the resident ELF (same layout as the SDK libmc of the decompiled `NTGUI2EU.ELF`):

| EE function | RPC | Request | Reply |
|---|---|---|---|
| `sceMcInit` `0x1153C0` | `0xFE` | | result, MCSERV and MCMAN versions (`0x20E`, `0x20E`) |
| `sceMcGetInfo` `0x115FF8` | 1 | port +4, slot +8, buffer for the end callback +0x1C | type (2 = PS2), free 1 KB clusters, formatted (word at +0x90) in that buffer; result 0, -1 (new formatted card) or -10 (no card) |
| `sceMcOpen` `0x115898` | 2 | port, slot, mode +8, name +0x14 | descriptor; mode `0x40` is `sceMcMkdir` (`0x1159C0`) |
| `sceMcClose` `0x1159F8` / `sceMcSeek` `0x115AB8` | 3 / 4 | descriptor; offset +0x10, origin +0x14 | 0 / new position |
| `sceMcRead` `0x115C48` | 5 | descriptor, size +0xC, buffer +0x18 | bytes read; the unaligned edges normally come back through the callback buffer (+0x1C), here both counts are 0 and the data goes straight to the buffer |
| `sceMcWrite` `0x115D60` | 6 | descriptor, unaligned head (length +0x14, bytes at +0x20), rest (length +0xC, address +0x18) | bytes written |
| `sceMcFlush` `0x1166F8` | 10 | descriptor | 0 |
| `sceMcGetDir` `0x1161E8` | 13 | port, slot, flags (0 first call), maximum +0xC, table +0x10, `DIR/PATTERN` | number of 64-byte `sceMcTblGetDir` entries |
| `sceMcSetFileInfo` `0x1167B8`, `sceMcRename` `0x116988` | 14 | name, flags (16 = rename), info +0x10 | 0 |
| `sceMcDelete` `0x1165D8` | 15 | name | 0, -4, -6 (directory not empty) |
| `sceMcFormat` `0x116508`, `sceMcUnformat` `0x116AE0` | 16, 17 | port +4, slot +8 | 0 |
| `sceMcGetEntSpace` `0x116BB0`, `0x1157D8`, `0x116178` | 18, 21, 53 | | 0 |

Everything except init, `0x1157D8` and `0x116178` is asynchronous: the RPC carries an end callback that signals libmc's
semaphore, and `sceMcSync` (`0x115ED8`) then returns the result word. `runtime/boot.c` already calls that callback when the
RPC returns, so the card answers at once.

What PES6 does (trace from `boot.txt`, lines `card FNO NAME RESULT`; GetInfo is polled every frame and not logged):

- **Boot, empty card:** GetInfo on both slots, `GetDir BESLES-54362PES6*` (0 entries), then the real dialog
  "No Option File has been loaded... Save / Cancel". With Save it asks for a user name, creates `/BESLES-54362PES6OPT`,
  writes `icon_view` (59,682 B), `icon.sys` (964 B) and the Option File (1,191,936 B), and shows "Option File save complete".
  With Cancel it goes on with the default data, as before (the game itself now runs `defaultdataset` `0x930080`).
- **Boot with an Option File:** `GetDir`, opens the Option File, reads 5,120 bytes (header), then the whole file; no dialog.
- **Options > PES data management > Option File > Save:** "Overwrite this data?", then writes 9,532 bytes at the start of the
  file and seeks to the end, and touches `icon.sys`. The browser of that menu lists the card and its free space (62,772 KB with
  only the Option File at the default capacity; 6,772 KB at 8 MB).

## Speed

The card itself was never slow: every request takes under 0.2 ms on the Mac. What made saving and loading crawl on the Vita
(3 frames per second while creating the Option File, `build/tarjeta2/boot-vita.txt`) is that PES6 polls each libmc request
once per frame, so every card operation lasts 2 vblanks, and while the game waits the three file threads (`0x180120`,
`0x17FEF0`, `0x1812D0`) wake each other through their semaphores without doing anything. Each round only runs a few dozen EE
instructions, so a vblank (1,000,000 instructions) took ~13,700 thread switches: 27,400 per card operation, ~0.58 s on the
Vita at ~21 µs per switch. `runtime/boot.c` (`file_idle`) now recognises that idle loop (no job in channels 1-4 of
`Pes6File_Channels` `0x519E20`, nobody else waiting on its semaphores at `0x519E48`) and the kernel (`kernel_idle`) jumps to
the next vblank as when no thread is ready. Same vblank for every card call, same scenes and frames, byte-identical card files;
14 switches per card operation instead of 27,400.

Each `card` line of `boot.txt` ends with `vblank V us U since N vblanks S switches`: the vblank of the call, its real time in
µs (0 without a clock) and, since the previous card call, the vblanks and EE thread switches. On the Vita, `us` is the real
cost of the file access.

## Free space and other limits

- Free space: `CARD_MB * 1000` clusters minus 1 KB per started KB of each file and one cluster per two directory entries
  (with "." and ".."). The default is 64,000 clusters, preserving the original 8 MB estimate of 8,000 when
  compiled with `-DCARD_MB=8`. The allowed build values are 8, 16, 32 and 64; change the single `CARD_MB` default in
  `runtime/card.c` to affect both normal host and Vita builds. No save conversion or extra RAM allocation is needed.
  Accounting uses 64 bits and saturates at zero if imported files exceed capacity. This is an allocation estimate,
  not a disk image. Writes still do not enforce a quota; the game checks its required space before saving.
- Directory listings are sorted by name (a real card returns creation order). Subdirectories list "." and ".."; the root does
  not.
- Dates are the host modification time in Japan time; `sceMcSetFileInfo` only applies renames.
- `sceMcFormat` does not erase the folder; the folder is always "formatted".
- Names containing `..` are refused, so the game cannot write outside the card folder.
- `mc_conv` (probably the "Load PES5" import of the Option File menu) is not translated in `tools/boot.py`; choosing it would trap.

## Larger cards: PES6 and PES5

64 MB is the largest supported configuration, among the conventional 8/16/32/64 MB sizes. It is a deliberate supported
range, not a claim that the games' integer representation ends at 64 MB. Both games retain signed 32-bit free-space
values throughout the inspected libmc, card-state and save-menu paths:

| Path | PES6 | PES5 |
|---|---|---|
| GetInfo / end callback | `0x115FF8` / `0x115FA0` | `0x115F70` / `0x115F18` |
| Copy free clusters from request +40 to card state +8 | `0x21C160`–`0x21C188` | `0x21E770`–`0x21E798` |
| Save-menu free-space check | `0x63C12C`–`0x63C13C` | `0x5EDCD4`–`0x5EDCE4` |
| Format free KB for display | `0x62E720`–`0x62E730` | `0x5E04EC`–`0x5E04FC` |
| Format string | `0x65ABD0`: `%4d KB` | `0x60CC58`: `%4d KB` |

The save check compares free KB against the required allocation with a signed 32-bit less-than operation. The format's
`4` is a minimum width, so 62,425 is not truncated. Card recognition checks PS2 type (2) and formatted status, not an
8 MB capacity. `sceMcGetDir` still reports each file's byte size in its 32-bit field; changing the total capacity changes
neither entries nor files. The inspected paths contain no 8,000/8,192 KB upper-capacity rejection. The menu's fixed save
slot counts remain unchanged; more capacity does not create extra numbered slots.

PES5 needs no source patch: after integrating this change in pes6-vita, rebuild PES5 with its default shared-core path,
or select that checkout with `PES6_VITA=/path/to/pes6-vita vita/boot/build.sh` (host: `tools/boot.py --core PATH`). Its build
already compiles the shared `runtime/card.c`; its own `card_root` remains `ux0:data/pes5vita`. No existing saves need moving.
PES5 compatibility here is based on the translated game paths, not a new PES5 console test.

Host validation (2026-12-07), using only `build/tarjeta/test-card`, copied from an existing offline test card:

- Option File: changed Autosave from Valid to Invalid, saved 9,532 bytes through the real menu, restarted and verified Invalid.
- Replay: the real Copy menu read replay 17 (290,816 bytes), created replay 1 with its icons, wrote 290,816 bytes and read
  it back. The two replay payloads match byte for byte. After restarting, the menu reads the new replay again. This tests
  the save/copy and readback path, not recording a new match replay or playing it to the end.
- The save browser displays 62,425 KB before the copy and 62,077 KB afterwards; the replay requires 348 KB.
- With a 9 MiB sparse filler file on the same disposable card (more than the old capacity already occupied), the game
  saves another replay to slot 2, reads its 290,816 bytes back unchanged and displays 52,513 KB free.
- `python3 tools/test_card.py`: 8/16/32/64 MB, both slots, file/directory allocation, exact-full and overfull cards, including
  a sparse file larger than 4 GB. `test_ball.py 2000`: zero different and zero untested cases. `boot.py --runs 2`: identical
  scenes/modules and 111 reads, reaching scene 4 at lap 856 with a fresh card at the default capacity.

The 64 MB configuration has not been tested on a Vita. Private logs and screenshots are under `build/tarjeta/` and are
excluded from the patch and from Git.

## Importing a PCSX2 card

`tools/mc_import.py CARD.ps2 DEST/mc0 [SAVE ...]` copies the files of an 8 MB card image (with or without ECC bytes) into the
folder format. `tools/mc_import.py --test` checks it on a synthetic card. Existing imported PES6 replay files were used in
the host validation above. The folder card's capacity comes from `CARD_MB`, independently of the source image's capacity.

## Status

- **Tested on the Mac (host):** first boot with an empty card reaches the menu (Cancel) or creates the Option File (Save);
  a change to "Autosave setting" (Valid to Invalid) saved from Options survives a restart; `tools/boot.py --runs 2` identical;
  `build/escena9/verify.py` reaches the match; `test_ball 2000` and `test_frame` unchanged.
- **Compiled for the Vita (2026-12-07):** full `vita/boot/build.sh` passes with `pes6-vita-sdk` at the default 64 MB capacity
  and generates a private VPK. Docker was empty for 60 seconds before the build started.
- **Tested on the Vita:** earlier 8 MB versions save and load; the slow trace described in Speed is historical. This 64 MB
  capacity change has not been tested on console hardware.
- The larger-card checks are listed above. Not checked in this capacity change: league, Master League or Edit saves,
  slot 2 through the game, full-card game dialogs, deleting, or complete replay playback.
