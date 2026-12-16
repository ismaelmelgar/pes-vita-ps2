/* Split of the draw preparation in boot (vita/live/split.c), with the virtual clock kept exact: see boot_split.c.
 * Included by the translated units that hold the two split loops (tools/boot.py). */
#pragma once
#include "split.h"
int boot_split(EE *c, int loop);              /* 1 if it ran the whole function (split or serial) */
extern u32 boot_body_at, boot_body_lines;
extern int boot_in_body;
/* The worker counts only the lines of the iterations it owns, from their first block to the end label: everything else
 * (prologue, the tail of every iteration, epilogue) core 0 also runs and counts, exactly once as in a single thread. */
#define SPLIT_BODY(c) do { if ((c) == split_cpu) boot_in_body = 1, boot_body_at = ee_delta; } while (0)
#define SPLIT_TAIL(c) do { if ((c) == split_cpu && boot_in_body) boot_in_body = 0, boot_body_lines += ee_delta - boot_body_at; } while (0)
