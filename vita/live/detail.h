/* Detail options for loaded scenes, off by default; shared by the live match (live.c) and the menus app (vita/boot/draw.c).
 * The translated code calls live_crowd at 0x181AF0 and live_lod_bias at 0x1AAE50 and live_lod_cap at 0x1AAED8 (CROWD_DRAW and LOD_TABLE in tools/live.py). */
#pragma once
#include "ee.h"

/* Spectators 0-3 of both teams (0x591BC4, and 0x51FF48 for a stadium already built); N = 0 also stops drawing the crowd group.
 * -1 touches nothing. */
void detail_publico(u8 *ram, int n);
int live_crowd(EE *c);
/* Players use N less detailed LOD levels (0-4), but never past level 2 unless the game picks it; with ms, only from a frame over
 * ms milliseconds (live_lod_frame) until LOD_CALM frames in a row below 80 %. live_lod_toggle(N) (host test): on and off every N
 * frames instead. */
void live_lod(unsigned shift, unsigned ms);
void live_lod_frame(u64 us);
void live_lod_toggle(unsigned frames);
u32 live_lod_bias(void);
void live_lod_cap(EE *c);
/* Stale poses (STALE_DRAW in tools/live.py): 0x27AB50 calls live_pose at its two pose gates (posed 0 when skipping) and at
 * 0x27AD50 (posed 1); at 0x142FA0 (body) and 0x142980 (shadow), after cull B, live_stale gives 1 for a model (a2 = model + 0x50)
 * not posed this frame, which is then skipped for this frame instead of drawn with an old pose. live_pose_frame (0x153E20)
 * clears the record at the start of every frame. */
void live_pose_frame(void);
void live_pose(u32 iteration, u32 node, u32 posed);
int live_stale(EE *c, u32 model);
