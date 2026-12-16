/* Batched match transitions: at each restart 0xBEA590 advances 0x591BE4 match steps at once (50, one second),
 * causing a 60-100 ms Vita frame. With batches, present a frame every K steps without further game code (the
 * previous image stays visible), then continue: final state matches all-at-once execution. tools/live.py hooks
 * live_transition into 0xBEA590 at each step start. Pauses: when disc reads finish, 0x93FD30 builds every
 * model (0x1AB5E0) and its animations (0x1AC5A0) and sets up the 22 players at once. live_pause runs at every
 * turn of those loops and presents a frame the same way if the current slice of the frame already exceeds
 * transition_pause_us; it needs the timer. */
#pragma once
#include "ee.h"

/* batch: steps per batch (0, all at once as before); present: wait for a frame without touching the EE; timer:
 * µs, or NULL. */
void transition_setup(unsigned batch, void (*present)(void), u64 (*timer)(void));
void transition_frame(void);             /* at the start of every frame (live_frame) */
extern unsigned transition_batch;
extern unsigned transition_pause_us;     /* 0: no pauses */
extern u64 transition_held_us;           /* Time inside present, excluded from game time */
extern unsigned transition_holds;        /* Frames presented in batches */
extern unsigned transition_pauses;       /* frames presented in pauses */
void live_transition(EE *c);
void live_pause(EE *c);
#define TRANSITION_BATCH 8               /* Default on Vita (tandas= in debug.txt) and Mac (--tandas) */
#define TRANSITION_PAUSE_MS 10           /* default on the Vita (pausas= in debug.txt, ms) and on the Mac (--pausas) */
