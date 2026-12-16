/* Native hot game functions (NATIVE table in tools/live.py). Only with EE_FAST_FPU: Vita NEON rounds to
 * nearest while the fast FPU truncates, so they differ in the last bit. EE_NO_NATIVE disables them for
 * comparison with translated code. */
#pragma once
#include "ee.h"
/* ee_native_translated (native_load.c) runs the translated body instead: a native's fallback and the checks (BOOT_NATIVE_CHECK,
 * LIVE_NATIVE_CHECK). */
extern int ee_native_translated;
#if defined(EE_FAST_FPU) && !defined(EE_NO_NATIVE)
#define EE_NATIVE(f) do { if (!ee_native_translated) { f(c); return; } } while (0)
#else
#define EE_NATIVE(f) ((void)0)
#endif
/* Integer natives (NATIVE_INT in tools/live.py): no floating point, also used with the exact FPU. */
#ifndef EE_NO_NATIVE
#define EE_NATIVE_INT(f) do { if (!ee_native_translated) { f(c); return; } } while (0)
#else
#define EE_NATIVE_INT(f) ((void)0)
#endif
void native_00103bb8(EE *restrict c);
void native_00134120(EE *restrict c);
void native_001493f0(EE *restrict c);
void native_001440e0(EE *restrict c);
void native_00144920(EE *restrict c);
void native_001435b0(EE *restrict c);
void native_00143ea0(EE *restrict c);
void native_00140f40(EE *restrict c);
void native_00208210(EE *restrict c);
void native_00bdb730(EE *restrict c);
void native_00bdb8b0(EE *restrict c);
void native_001eeda0(EE *restrict c);
void native_001eee60(EE *restrict c);
void native_001c48e8(EE *restrict c);
void native_00187800(EE *restrict c);   /* the ball against a goal collision quad (fades before corners) */
/* native.c: last miss of the 0x1493F0 lookup, reused while armed (0: off, 1: armed and empty, 2: holds a miss) */
typedef struct { int armed; u32 kind, key; int touched; u32 last, head, list; } LruMiss;
extern LruMiss lru_miss;
/* Bumped by a harness whose kernel calls can run game code (live.c: disc queue and DMA jobs from SignalSema) whenever
 * they do; lru_outside_tracked says it does so. Without it, any translated call drops a cached miss. */
extern unsigned lru_outside_work;
extern int lru_outside_tracked;
/* Entry (+1) and exit (-1) of a translated function that may edit those lists (LRU_WRITERS hooks in tools/live.py):
 * bumps lru_outside_work and, while one runs, lru_writing turns the key index of 0x1493F0 off. */
extern int lru_writing;
extern unsigned lru_list_work;
void lru_writer(u32 address, int d);
/* native_tex.c: texture cache (0x146CF0 and helpers) */
void native_00146cf0(EE *restrict c);
void native_00149530(EE *restrict c);
void native_00145d70(EE *restrict c);
void native_001454c0(EE *restrict c);
void native_00146e90(EE *restrict c);
/* native_stadium.c: stadium and stands path */
void native_001038e8(EE *restrict c);
void native_001d2f90(EE *restrict c);
void native_001d4c20(EE *restrict c);
/* native_logic.c: match event log (statistics) */
void native_00c12fd0(EE *restrict c);
void native_001424e0(EE *restrict c);   /* end of a part's VU1 packet: scratchpad copy under 256 B */
/* native_load.c: zlib uncompress and calloc of the scene loads (NATIVE_INT), pow of the menu's colour gamma (NATIVE) */
void native_0011d5c8(EE *restrict c);
void native_0014ad60(EE *restrict c);
void native_0012c020(EE *restrict c);
