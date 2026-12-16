/* Split drawing preparation (0x120E80) between cores 0 and 2 (docs/TWO_CORES.md, phase 1). Used by translated
 * code (tools/live.py hooks) and live.c. Split loops: animation (0x27AB50) and skeletons (0x17C0F0). Core 0
 * handles the first half; a private EE on another thread handles the second. */
#pragma once
#include <stdio.h>
#include "ee.h"

/* The two shared iteration temporaries (0x3FB788, 8 B, and 0xCB5280, 32 B) move on the worker to this page of
 * the excluded 64 KB stack (0x1FEF000-0x1FFF000); its stack starts immediately below. */
#define SPLIT_PRIV 0x1FF7000u
extern EE *split_cpu;                        /* Worker EE; NULL without split */
extern u8 split_dirty[2];
#define SPLIT_BIAS(c, k, page) ((c) == split_cpu ? (split_dirty[k] = 1, SPLIT_PRIV - (u32)(page)) : 0u)

int split_run(EE *c, void (*fn)(EE *restrict), int loop);  /* 1 if the entire split function has already run */
int split_skip(EE *c);                       /* At each iteration start: 1 if handled by the other core */
void split_serial(EE *c);                    /* State requiring order (0x151D80): worker waits for core 0 to finish */
#define SPLIT_RUN(c, f, loop) do { if (split_run(c, f, loop)) return; } while (0)

void split_config(int core, int prio_delta); /* Before split_init: core (2 or 3; falls back to 2 without CapUnlocker) and priority relative to 0x10000100 */
void split_init(EE *main_cpu, int enabled);  /* Create the thread once; enabled = 0 leaves a single thread (split=0, LIVE_SPLIT=0) */
int split_enabled(void);
int split_core(void);                        /* Actual worker core (2 or 3 on Vita; -1 disabled or on host) */
int split_prio(void);                        /* Configured priority offset from 0x10000100 (lower = higher priority) */
u64 split_work_us(void);                     /* Total worker time (animation + skeletons, µs) */
void split_trap(EE *c, u32 pc);              /* Worker ee_trap: return to its thread and repeat on core 0 */
void split_report(FILE *file, unsigned long long frames);
void split_check_config(unsigned every);     /* debug.txt split_check=N: every N-th job (1: every 50th) compared with a serial run */
void split_check_report(FILE *file);         /* in split_report; boot calls it from boot_split_report */
extern EE *split_check_cpu;                  /* the EE of that serial run, while it runs (NULL otherwise) */
extern unsigned split_frame;                 /* frame for the log, set by the apps */
