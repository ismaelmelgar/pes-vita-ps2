/* Split of the draw preparation (vita/live/split.c) in boot, without moving any EE time.
 * The worker runs the iterations it owns with a private clock (its own r10 on the Vita, the thread-local ee_delta on the Mac)
 * that starts far from 0, so it never calls the kernel. At the join core 0 adds the lines of those iterations, the same sum a
 * single thread would have added, before any alarm check. An alarm (the vblank) that a single thread would have met inside
 * the loop cannot be handled mid-iteration on the worker, so the split only runs when the room to the alarm is at least twice
 * the last serial cost of that loop (measured: 0 crossings in 7,200 match frames). If one still happens it is a violation:
 * the pending alarm is delivered once, at the join (a late vblank, like hardware jitter), and counted in the log. */
#include <stdio.h>
#include <stdlib.h>
#include "kernel.h"
#include "boot_split.h"

void f_0027ab50(EE *restrict c);
void f_0017c0f0(EE *restrict c);
static void (*const loops[2])(EE *restrict) = {f_0027ab50, f_0017c0f0};
static const char *const names[2] = {"animation", "skeletons"};

int boot_split_on = 0;                        /* debug.txt split=1 (Vita), LIVE_SPLIT=1 (Mac): off until split_check finds no difference on the Vita */
u32 boot_body_at, boot_body_lines;
int boot_in_body;
static u32 last_cost[2];
static int inside;
static EE *owner;
static unsigned long long calls[2], splits[2], violations[2];

static void half(EE *restrict c, int loop) {
    if (c != split_cpu && c != split_check_cpu) { loops[loop](c); return; }
    /* The worker, and core 0 rerunning the loop serially for split_check: a private clock, 2^31 lines before a tick could call
     * the kernel, and the clock of core 0 untouched. Only the worker's lines are added at the join. */
    u32 keep = ee_delta;
    ee_delta = 0x80000000u;
    if (c == split_cpu) boot_in_body = 0, boot_body_lines = 0;
    loops[loop](c);
    ee_delta = keep;
}
static void half0(EE *restrict c) { half(c, 0); }
static void half1(EE *restrict c) { half(c, 1); }

int boot_split(EE *c, int loop) {
    if (inside || c == split_cpu) return 0;
    if (c != owner) {
#ifndef __vita__
        const char *e = getenv("LIVE_SPLIT");
        if (e) boot_split_on = atoi(e) != 0;
#endif
        owner = c;
        split_init(c, boot_split_on);
    }
    u32 start = ee_alarm + ee_delta, vblanks = kernel_vblanks, need = last_cost[loop] > 50000 ? last_cost[loop] : 50000;
    inside = 1;
    calls[loop]++;
    split_frame = kernel_vblanks;
    if ((s32)ee_delta < 0 && (u32)-(s32)ee_delta / 2 >= need && split_run(c, loop ? half1 : half0, loop)) {
        splits[loop]++;
        ee_delta += boot_body_lines;
        if (kernel_vblanks != vblanks || (s32)ee_delta >= 0) {
            violations[loop]++;
            if ((s32)ee_delta >= 0) kernel_tick(c);
        }
    } else loops[loop](c);
    inside = 0;
    last_cost[loop] = ee_alarm + ee_delta - start;
    return 1;
}

void boot_split_report(void) {
    if (!split_enabled()) { puts("Split (vita/live/split.c): off"); return; }
    for (int k = 0; k < 2; k++)
        printf("Split %s: %llu calls, %llu split, %llu alarm violations (vblank delivered at the join)\n", names[k], calls[k], splits[k], violations[k]);
    split_check_report(stdout);
}
