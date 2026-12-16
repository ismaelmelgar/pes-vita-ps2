# References from other ports and recompilations (2026-12-04)

> **Still a work in progress.** In the next few days we'll release the PC port of PES6, **now working with its SecuROM protection**, a converter from PS2 patches to PC, and the improvements from the PC PES5 fork ported to the Vita.

[Español](es/REFERENCIAS.md)

Research into public sources. **Verified** = read in the repository (cloned in `research/ports/`, which Git ignores).
**Assumed** = inferred or remembered, not verified here. Nothing cited here was executed.

## 1. PS2-to-Vita ports

| Port | Base | What is published | Verified through |
|---|---|---|---|
| [ICO-Vita](https://github.com/Rinnegatamante/ICO-Vita) | [nathanialf's decompilation](https://github.com/nathanialf/ico) (no declared license) | README, screenshots and, in Releases, `.vpk` (5,8 MB) and `setup.zip` (24 MB) | GitHub API |
| [recvx_vita](https://github.com/Rinnegatamante/recvx_vita) | [recvx-decomp](https://github.com/AshfordFamily/recvx-decomp) (MIT) | Same: `.vpk` (28,9 MB) and `setup.zip` (24 MB) | GitHub API |
| [Gran-Turismo-3-Vita](https://github.com/Rinnegatamante/Gran-Turismo-3-Vita) | [GT3-revisited](https://github.com/matt-pulsipher/GT3-revisited) (MIT), reimplemented engine | Only `.vpk` (10,8 MB); no `setup.zip`, ISO used as is | GitHub API |

- **Confirmed:** all three repositories contain only `README.md` and screenshots (no `.c`). They are not open source despite using open bases.
- **Other PS2-to-Vita ports:** I found none among Rinnegatamante's or TheFloW's public repositories.
  `re4-vita` (Rinnegatamante) exists but is empty. Their other projects are Android so-loaders (MIT or GPL-3 with source): SoulCalibur
  ([repo](https://github.com/Rinnegatamante/soulcalibur_vita)), GTA SA, Bully, Fahrenheit... Useful for the Vita side, not PS2.
- **TheFloW** has no PS2 ports. [VitaMips](https://github.com/TheOfficialFloW/VitaMips) runs PSP MIPS from an app without a kernel
  plugin (flags `0x2800000000000013`). **Assumed:** unusable here, because it is PSP Allegrex rather than R5900.
- **Assumed, unverifiable without binaries:** ICO and CVX derive from decompilations compiled to ARM; GT3 is the GT3-revisited engine
  with a Vita platform layer. Rinnegatamante explains nothing further.

## 2. What can be inferred from Rinnegatamante's ports

**Verified in READMEs:**

- **User data:** ICO and GT3 read the entire ISO from `ux0:data/<juego>/`; they extract nothing. CVX requires a PC step:
  `prepare_assets.py` converts the ISO into `native-assets.psarc` (repacked data) and `movies.psarc` (videos, with ffmpeg), and the ISO is still
  needed. ICO uses a `setup.cmd` producing `setup-manifest.json` and `.mp4` videos ([ICO README](https://github.com/Rinnegatamante/ICO-Vita#how-to-install),
  [CVX README](https://github.com/Rinnegatamante/recvx_vita#how-to-install)).
- **Videos:** transcoded to MP4 on the PC; PSS is not decoded on the console (ICO, CVX). GT3 plays its videos from the ISO
  (v1.1: “audio/video desync on the opening FMV”). **Assumed:** Vita hardware decodes MP4 (not confirmed by them).
- **Distribution:** the user supplies `libshacccg.suprx` (Sony shader compiler, [guide](https://samilops2.gitbook.io/vita-troubleshooting-guide/shader-compiler/extract-libshacccg.suprx)),
  CapUnlocker (ICO and GT3) and their ISO; the rest is in the Release. Already covered in `docs/ESTADO.md`.
- **Performance:** 960x544, optional 4x MSAA, fixed 30 fps in ICO (PAL: originally 25), up to 60 in GT3. CVX: “reduced CPU workload up to 40 %”
  (v1.3), “up to 30 %” by simplifying translucent meshes (v1.4), and flushing framebuffers when changing MSAA to manage CDRAM (v1.4.5).
  **Lesson:** CPU is the bottleneck; reducing work per frame yields gains, rather than overclocking.
- **Menus:** a custom menu opened by touching the upper-left corner (ICO, CVX) and a “home” menu when leaving the title (GT3).
- **Unknown:** how they handle audio, saves or threads. They do not say, and there is no code.

**Verified in the same author's open source (so-loaders, MIT/GPL, useful as Vita templates):**

- `scePowerSetArmClockFrequency(444)` and bus and GPU clocks, without going higher by default
  ([init.c:40-44](https://github.com/Rinnegatamante/soulcalibur_vita/blob/master/source/utils/init.c)); 500 MHz is left to optional PSVshell ([README:41](https://github.com/Rinnegatamante/soulcalibur_vita#setup-instructions-for-end-users)).
- 24 MB libc heap (`main.c:31`) and vitaGL with a 4 MB buffer parameter, 6 MB vertex pool and 4x MSAA (`glutil.c:52-56`).
- Best-performing vitaGL flags: “scratch memory” and “draw speedhack”, up to 250 % according to its changelog (v1.2, README:16), and the
  circular vertex pool (v1.1). Full list in the [vitaGL README](https://github.com/Rinnegatamante/vitaGL#readme) (`USE_SCRATCH_MEMORY`, `DRAW_SPEEDHACK`, `HAVE_SHADER_CACHE`, `HAVE_VERTEX_LAYOUT_CACHE`...).
  All “may cause crashes/glitches”: test them individually.
- Non-game code is loaded through `so_util` + kubridge (TheFloW) at a fixed address (`LOAD_ADDRESS 0x98000000`, `init.c:35`).

## 3. Other projects with lessons for us

The most useful ones, all on PC and all static recompilation with `bring your own disc`.

**[Drakan2PC](https://github.com/ChristopherVR/Drakan2PC)** (GPL-3, active today, 27 stars). The most useful: documents everything we are missing.

- **IOP without CPU emulation:** hooks the EE SDK boundary (`sceSifBindRpc/CallRpc/RegisterRpc/RpcLoop`, `scePad*`, `sceMc*`) and serves
  RPCs with native services, reading the ISO directly (`docs/reference/iop-and-io.md`, §0 item 5, §7.1-7.5).
  Minimal boot: return 0 for IOP reset and `sceMcInit`/`sceSdRemoteInit` (§7.4, lines 504-509). Nonblocking calls
  run in a thread and complete through the EE server thread, never the host thread (§7.2, lines 439-454).
- **IOP modules loaded from memory** (`sceSifLoadModuleBuffer`): the game extracts modules from its own container, not `\IOP\MODULES\`. Check whether PES6 does the same (§0 item 1).
- **Software SPU2** separate from the game (`runtime/spu2/README.md`): ADPCM decoder checked against a
  Python reference, 48 kHz mixer with reverb, ADMA and libsd API; consumed by the output thread. No dependencies.
- **Own IPU video** (`runtime/fmv/README.md`): FFmpeg tables, LGPL 2.1+. Each frame is independent.
- **Memory card as a host folder** and a variable to change it (`DRAKAN_MEMCARD_DIR`, `docs/reference/env-flags.md:293`); trace every `sceMc*` call
  to find loops awaiting a response that never arrives (`DRAKAN_MC_TRACE`, line 409). Save format: `iop-and-io.md` §5.6.
- **Performance** (`perf.md`): measurements in its game showed 79 % of EE thread time in the VU1 interpreter and only
  1 % in recompiled EE code; they went from 3,1 to 25 fps. Useful measures for us: entry function without
  `ctx->pc = start`, inline `JAL`/`JALR` through a dense table, batched cycle accounting (every 256), `__restrict`, memory macros with a
  single fast-RAM test, generated code without comments (161 MB to 100 MB), and VU1 microcode specialized at compile time
  (1.523 fixed pairs, each a function; lines 27-47). Differential VU1 testing with 130.000 runs per boot (line 48).
  **For us**, VU1 emulation is no longer needed (`docs/GRAPHICS.md`), but the 1 % recipe applies to `tools/recomp.py`.
- **EE threads:** its underlying runtime (`ps2xRuntime/src/lib/Kernel/EeScheduler.cpp`) schedules game threads and requires each generated function to resume from any call or backward jump (`EeScheduler.cpp:515-516`; `stability.md` §9). This is the technique needed for a threaded PS2 kernel.
- **Distribution:** the user runs a *builder* on their PC that compiles the game from their ISO; no generated material is uploaded (README, lines 1-8; `install.md:9,40`).
  Data and saves live in a separate game folder. Each compiler requires up to 2 GB of RAM. **An assumption affecting us:** the Vita
  cannot compile, so ARM code would need generating on the user's PC and loading as `so_util` does (see §4).

**[GT3-revisited](https://github.com/matt-pulsipher/GT3-revisited)** (MIT, 9 MB of code): reimplementation only; the useful part is its method.

- PS2 save import and export in `.psu`, `.ps2`/`.mcd` card images and folders (`docs/FORMATS.md:190-193`),
  useful for users bringing PCSX2 saves.
- Own MPEG-2 player of around 800 lines in `src/video/`, and why it rejected FFmpeg (LGPL/GPL, autotools) and libmpeg2 (GPL) (`docs/dev/MOVIES.md`). MIT alternative: pl_mpeg, MPEG-1 only.
- Threads: logic and rendering on the main thread, audio on its own thread with a copy of its voices, disc reading with a mutex, model loading on up to 5 threads with GPU uploads
  on the main thread (`docs/ARCHITECTURE.md:45-60`).
- **The actual basis of the GT3 Vita port**, proving that an engine with a separate platform layer can reach the Vita. No trace of Vita in its repository (only `stb_vorbis`).

**[recvx-decomp](https://github.com/AshfordFamily/recvx-decomp)** (MIT): also decompiles **CRI ADXT** (`include/cri/mwlib/ee/lib/libadxe/`).
If PES6 uses ADX (**not verified**), this is the closest reference for decoding it; first consult what `research/pes6decomp` already says.
**[urban-reign-recomp](https://github.com/thiagordsfx/urban-reign-recomp)** (GPL-3): splits EE, VU1, GIF, GS, IOP and window over 6 threads and measures each one's consumption (`docs/ROADMAP.md:27-36`); useful as a core allocation template.
**[vgmstream](https://github.com/vgmstream/vgmstream)**: decodes hundreds of game formats (ADX, VAG, Sony ADPCM). License unclear in the API (`NOASSERTION`); reference only for validating our own decoders.
**[PS2Recomp](https://github.com/ran-j/PS2Recomp)** (GPL-3): already discussed in `ESTADO.md`; Drakan2PC and urban-reign use it as a base, confirming the limit already measured (overlays, no `OVER.AFS` importer).
**I have found nobody who has solved overlapping code overlays** (PES6's `OVER.AFS` modules) in a PS2 recompilation: this is our own territory.

The small projects in GitHub's list (Shadow the Hedgehog, MotorStorm AE, Haunting Ground, [CoreGS](https://github.com/moesuito/coregs), etc.) were not read; only their licenses are recorded (GPL-3, MIT and Apache-2.0).

## 4. Techniques, ordered by usefulness

| # | Technique | Source | License: code or idea |
|---|---|---|---|
| 1 | **Serve the IOP at the SDK boundary**: our code handles `sceSif*`, `scePad*`, `sceMc*`, `sceCd*` and `sceSd*`, without emulating R3000. Start with minimal boot (IOP reset, `sceMcInit`, `sceSdRemoteInit` return 0), then files from ISO. Covers backlog 5, 7 and 8 | Drakan2PC `iop-and-io.md` §7 | GPL-3: **idea only** (we are not GPL) |
| 2 | **Load ARM code generated on the user's PC** with an ELF/`.so` loader (`so_util` + kubridge), instead of compiling on the Vita. Neither VPK nor repository contains game-derived code. **Assumed:** check whether Vita allows mapping executable code from `ux0:data` with kubridge, as so-loaders do | Rinnegatamante `soulcalibur_vita/source/utils/init.c:35,61`; [so_util](https://github.com/Rinnegatamante/so_util); Drakan2PC distribution model | `so_util` (MIT) and SoulCalibur (MIT): reusable with attribution. kubridge: no declared license, used only as a plugin |
| 3 | **Cooperative game threads** with checkpoints at every call so PS2 kernel `CreateThread`/`SleepThread`/semaphores work without native threads | Drakan2PC `perf.md` and `stability.md` §9; `EeScheduler.cpp` | GPL-3: **idea only** |
| 4 | **Read the ISO as is from `ux0:data`**, plus an optional PC step (Python and ffmpeg) for what cannot be done on Vita (MP4 video conversion, repacked data). Installation guide with `libshacccg.suprx` and CapUnlocker | ICO, CVX and GT3 READMEs | Idea; no code |
| 5 | **Memory card as a `ux0:data` folder** plus PCSX2 `.psu`/`.ps2` import, and traces of every `sceMc*` call | Drakan2PC `env-flags.md:293,409`; GT3-revisited `docs/FORMATS.md:190` | Drakan2PC GPL-3: idea. GT3-revisited MIT: reusable |
| 6 | **Software SPU2/libsd** with reference-validated ADPCM and its own audio thread; on Vita, output through `sceAudioOut` (**assumed**, known vitasdk API) on a free core | Drakan2PC `runtime/spu2`; GT3-revisited `ARCHITECTURE.md:45-52` | Drakan GPL-3: idea. GT3 MIT: reusable |
| 7 | **vitaGL flags** (`USE_SCRATCH_MEMORY`, `DRAW_SPEEDHACK`, circular pool, `HAVE_SHADER_CACHE`) and shaders precompiled with vitaShaRK instead of runtime compilation. Test individually in `vita/gfx` | vitaGL README; SoulCalibur v1.1-1.2 | LGPL-3 (vitaGL/vitaShaRK) |
| 8 | **Reduce work per frame before raising clocks**: Drakan 79 % time in VU1 and 1 % in EE; CVX cuts CPU by 40 % by simplifying what the game requests to draw. Profile PES6 first | Drakan2PC `perf.md:27-47`; CVX changelog | Idea |
| 9 | **Small custom video decoder** or transcode to MP4 on the PC. Each Drakan frame is intra, GT3's is full MPEG-2 | Drakan2PC `runtime/fmv` (LGPL 2.1+); GT3 `docs/dev/MOVIES.md` | Drakan: LGPL (can be linked, without copying tables); GT3: MIT |
| 10 | **Avoid:** (a) relying on `libshacccg.suprx` being absent (all require it); (b) enabling all “unsafe” vitaGL flags together without measuring; (c) copying Drakan2PC/urban-reign (GPL) or pes6decomp (parts GPL/AGPL) code into the repository; (d) packaging anything derived from the game executable in the VPK; (e) relying on CapUnlocker being installed: it must be optional | above | — |

## 5. What I could not verify

- How ICO, CVX and GT3 handle audio, saves, threads and vitaGL flags: no source code, and I did not download their binaries.
- Whether hardware (`sceAvPlayer`) decodes ICO/CVX video, and which codec and resolution they use.
- Whether Vita can execute runtime-loaded code from a VPK without an extra plugin (technique 2); so-loaders use kubridge, a kernel plugin.
- Whether PES6 uses ADX, PSS or custom formats for music and video.
- Whether the small projects listed (§3, last paragraph) contribute anything; I only examined five repositories in depth.
- Drakan2PC and urban-reign figures come from a high-end PC with a dedicated GPU; they do not carry over to Vita.
