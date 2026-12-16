/* lists.c on its own thread (lhilos=1 in debug.txt, default; LIVE_LHILOS=1 on the Mac): convert frame N
 * submissions while the draw thread uploads scene N-1 to vitaGL. lists.c alternates two scene sets (lists.h),
 * so this thread runs at most one ahead: before starting a frame, wait until the scene from two frames ago is
 * released. Requires GFX_POOL (otherwise lists_end writes the frame into the fixed buffer still read by
 * drawing). vitaGL remains on the draw thread only. */
#pragma once
#include "../gfx/lists.h"

typedef struct {
    unsigned long long frames, work_us, worst_us, wait_in_us, wait_slot_us;   /* List thread: work, submission wait and free-scene wait */
    unsigned long long draw_wait_us;                                           /* Draw thread: scene wait */
} LhStats;
extern LhStats lh_stats;                 /* Read with __atomic_load_n */
extern Warning lh_warnings[2][WARNINGS]; /* lists.c warnings after each scene, per slot: list-thread warnings keep changing */
extern int lh_core;                      /* List-thread core on Vita */

int lh_start(const Scene *(*run)(void *arg, unsigned slot));   /* run calls lists_start ... lists_end once; 0 without a thread */
void lh_put(void *arg);                                         /* Submissions ready for run (at most 4 pending) */
const Scene *lh_get(unsigned *slot, unsigned *us);              /* Wait for the next scene; us is lists.c elapsed time */
void lh_release(void);                                          /* The scene is in OpenGL: its set is free */
