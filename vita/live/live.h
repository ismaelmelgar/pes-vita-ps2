/* Live match: translated code advances frame by frame and its VIF1/GIF submissions go through lists.c. Shared
 * by the Vita application (main.c) and Mac harness (mac.c). */
#pragma once
#include <stddef.h>
#include <stdio.h>
#include "ee.h"
#include "../gfx/lists.h"
#include "copies.h"

/* Frame submissions in replay.h format: channel (0 VIF1, 1 GIF, 2 end), size and data. */
/* fence: copies (copies.c) still writing into data when live_frame returns; live_ready waits for them.
 * index: each send's own copies and the copied ranges with their hash (CopiesIndex in copies.h), for live_draw. */
typedef struct { u32 *data; size_t words, cap; u32 fence; CopiesIndex index; } Lists;
enum { LIVE_VBLANK, LIVE_MEMORY, LIVE_LOGIC, LIVE_DRAW, LIVE_SEND, LIVE_COUNTERS, LIVE_COPY, LIVE_FILES, LIVE_PHASES };
typedef struct { u64 total, worst; } LiveTime;
/* Drawn-frame breakdown (live_note): core-0 phases in µs, cost of preceding undrawn frames and, on core 1,
 * lists.c, OpenGL upload, buffer swap and interval since the previous shown frame. */
enum { LIVE_SKIP = LIVE_PHASES, LIVE_LISTS, LIVE_SCENE, LIVE_SWAP, LIVE_SHOWN, LIVE_COLUMNS };
/* Bytes copied by core 0, by reason: inline chain data in the packet arena (live.c, chain), data left out of
 * the queue only by copiacola=0 (chain and references below 1 KB), normal unchained submission, scratchpad
 * source, and headers, VU0 or no copy thread. */
enum { LIVE_SYNC_ARENA, LIVE_SYNC_OLD, LIVE_SYNC_NORMAL, LIVE_SYNC_SCRATCH, LIVE_SYNC_OTHER, LIVE_SYNCS };
/* LIVE_WAIT_END: the previous frame's copies, before the draw phase (0x120E80), the first point where the game rewrites their
 * sources, or at the end of a frame without drawing. LIVE_WAIT_REUSE: a send buffer whose copies are still pending. */
enum { LIVE_WAIT_RELEASE, LIVE_WAIT_ROOM, LIVE_WAIT_FILES, LIVE_WAIT_END, LIVE_WAIT_QUEUE, LIVE_WAIT_REUSE, LIVE_WAITS };
typedef struct { u64 bytes, blocks, queued_bytes, queued_blocks, source[3], sync[LIVE_SYNCS], wait_us[LIVE_WAITS], waits, wait_total_us, wakes, batches, releases, release_waits, release_all, idle_spins; } LiveCopies;
typedef struct { u32 frame, skipped, textures, tex_kb, vertices, us[LIVE_COLUMNS]; LiveCopies copies; } LiveFrame;

/* Unsupported game requests: count and continue. */
typedef struct { unsigned other_dma, other_io, overflow, syscalls[256]; u32 last_io, trap_ra, disc_reads, vu0_runs, sfx_cmds;
    u64 disc_bytes, timed_frames; LiveTime time[LIVE_PHASES];
    u64 disc_us, disc_worst_us, disc_wait_us, disc_wait_worst_us; unsigned disc_waits;
    LiveCopies copies, copy_worst; LiveFrame last; } LiveStats;  /* Times with live_timer; last is the last drawn frame (frame includes undrawn frames) */
extern LiveStats live_stats;

void live_init(u8 *ram, const u8 *spr);   /* ram: 32 MB from the save, modified by the game */
void live_scratch(u8 *spr);              /* Scratchpad checkpoint alongside RAM */
int live_disc(const char *path);         /* User's ISO, read-only; 0 if opening fails */
void live_disc_async(int enabled);      /* Reads on another thread, as on the IOP (on the Mac also with LIVE_DISC_ASYNC=1) */
int live_disc_core(void);               /* Vita disc-thread core (2 or 3; -1 without a thread or on host) */
int live_sfx_init(void);                /* Load resident match banks from 0_TEXT.AFS (after live_disc, before frames) */
int live_voz_init(const char *iso_path);/* Open the ISO for ADX streaming (commentary/chants) and resume saved active channels */
void live_voz_stop(void);               /* Stop streaming I/O thread and close its ISO descriptor */
void live_timer(u64 (*microseconds)(void)); /* NULL: no timing; phases exclude separately measured DMA copies */
void live_times(FILE *file);            /* Diagnostic averages/worst times per phase, histograms and worst frames */
void live_note(const LiveFrame *f);     /* Record an already drawn frame for live_times */
void live_profile_select(int enabled); /* Select the translated copy once before the first frame. */
void live_split(int enabled);          /* Animation and skeletons split with core 2 (split.c); after live_profile_select */
/* Controller 0 in DualShock 2 format: active-low buttons (scePadRead bytes 2 and 3) and sticks RX RY LX LY;
 * idle FF FF 80 80 80 80. */
extern volatile u8 live_input[6];
/* 0, or trap address (unknown/unsupported target). With draw = 0, advance logic without preparing or
 * submitting drawing (0x120E80 and 0x1210E0): recover lateness without slowing the match. */
u32 live_frame(Lists *out, int draw);
/* live_frame's result when the game left the match: the frame limiter (0x13E310) waits for a vblank that live only gives between
 * frames, because the game went to the menus (Quit match, or the end of the match), which live does not run. */
#define LIVE_LEFT_MATCH 0x13E310u
/* Match frames per second (50 or 60): at match start, the game copies table 0x3C54C0 to 0x591BE4 according to
 * the 50/60 Hz setting (0x529AA8: 0 is 60 Hz). With 60, match time counts 60 Hz frames. After live_init. */
void live_hz(unsigned hz);
/* Performance options for heavy scenes, off by default (without calls nothing changes). After live_init.
 * live_publico(N): both teams' spectators 0-3 (0x591BC4 and 0x51FF48); an already loaded stadium keeps its
 * crowd mesh, so N = 0 also stops drawing that part group. -1 leaves it unchanged. live_lod(N, ms): players
 * use N less detailed LOD levels (0-4, never past level 2 unless the game picks it); with ms, only from a frame exceeding ms milliseconds (live_lod_frame)
 * until LOD_CALM consecutive frames below 80 %. */
void live_publico(int n);
/* copiacola: 1 (default) sends all DMA reads from EE RAM to the copy thread except inline chain data in the
 * packet arena; 0, as before, sends only references of 1 KB or more. */
void live_copy_queue(int all);
/* copiamin=N: chain blocks under N bytes are copied at the kick instead of queued (default COPIES_KNOWN_MIN, 128; 0 queues all). */
void live_copy_min(unsigned bytes);
void live_lod(unsigned shift, unsigned ms);
void live_lod_frame(u64 us);
void live_lod_toggle(unsigned frames);   /* host test: lod on and off every N frames (LIVE_LOD_TOGGLE) */
void live_ready(const Lists *in);         /* from any one reader thread: waits until the copies into in are done */
const Scene *live_draw(const Lists *in);  /* passes the sends through lists.c, each one once its own copies are done */
