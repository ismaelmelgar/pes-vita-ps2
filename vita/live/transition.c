/* Batched match transitions (transition.h). At 0xBEA590, R(17) counts completed steps in this call and R(16)
 * is the total; read-only. Between batches no game code runs: no refresh, drawing, file queues or sound, so
 * RAM, scratchpad and EE remain exactly in place. Pauses in long setups work the same way: nothing of the game
 * runs while held, so the state is untouched. */
#include "transition.h"

unsigned transition_batch, transition_holds, transition_pause_us, transition_pauses;
u64 transition_held_us;
static void (*present_frame)(void);
static u64 (*now_us)(void);
static u64 slice_from;                   /* start of the frame or end of the last hold */

void transition_setup(unsigned batch, void (*present)(void), u64 (*timer)(void)) {
    transition_batch = batch, present_frame = present, now_us = timer;
}
void transition_frame(void) { if (now_us) slice_from = now_us(); }

static void hold(void) {
    u64 begin = now_us ? now_us() : 0;
    present_frame();
    if (now_us) slice_from = now_us(), transition_held_us += slice_from - begin;
}

/* At step start, every K steps. Final steps run with the rest of the frame (remaining logic, drawing and
 * submission): in measured transitions (02, 03 and 05), the game then draws only the fade, 10 submissions
 * costing less than a step. */
void live_transition(EE *c) {
    u32 done = (u32)R(17);
    if (!transition_batch || !present_frame || !done || done % transition_batch) return;
    hold();
    transition_holds++;
}

/* At every turn of the setup loops (PAUSES in tools/live.py): hold if this slice of the frame already exceeds transition_pause_us. */
void live_pause(EE *c) {
    (void)c;
    if (!transition_pause_us || !present_frame || !now_us || now_us() - slice_from < transition_pause_us) return;
    hold();
    transition_pauses++;
}
