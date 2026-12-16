/* DMA list copies on another core, like PS2 DMA: shared by live matches (live.c) and boot (vita/boot/draw.c).
 * The game does not touch a submission until finished: copies_wait before destination reuse, disc reads and
 * frame end. Live (live.c) does not wait at the end of a drawn frame: the thread that reads the sends waits
 * for their fence (copies_wait_for). Releasing a source only needs copies_reading: the boundary of the last
 * pending copy reading it. */
#pragma once
#include <arm_neon.h>
#include <string.h>
#include "ee.h"
#include "../gfx/lists.h"

/* Thousands of small blocks per frame: inline and prefetch the source (the latter unmeasured on Vita). */
static inline void copy(u32 *to, const u8 *from, u32 n) {
#if defined(__arm__) && defined(__ARM_NEON)
    /* Both ends aligned to 8 B: two instructions per 64 B block. The list destination is usually +8 from a 16
     * B boundary. */
    if (!(((uintptr_t)to | (uintptr_t)from) & 7)) {
        for (; n >= 64; n -= 64) {
            __builtin_prefetch(from + 256);
            __asm__ volatile("vldmia %1!, {d0-d7}\n\tvstmia %0!, {d0-d7}"
                             : "+&r"(to), "+&r"(from) : : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "memory");
        }
    }
#endif
    for (; n >= 64; n -= 64, from += 64, to += 16) {
        __builtin_prefetch(from + 256);
        vst1q_u32_x4(to, vld1q_u32_x4((const u32 *)from));
    }
    for (; n >= 16; n -= 16, from += 16, to += 4) vst1q_u32(to, vld1q_u32((const u32 *)from));
    if (n) memcpy(to, from, n);
}

int copies_start(void);                              /* 0 without a thread: then copy immediately with copy */
void copies_config(int core, int prio_delta);        /* Before copies_start: core (2 or 3; falls back to 2 without CapUnlocker) and priority relative to 0x10000100 */
int copies_core(void);                               /* Actual copy-thread core (2 or 3 on Vita; -1 without a thread or on host) */
int copies_prio(void);                               /* Configured priority offset from 0x10000100 (lower = higher priority) */
void copy_later(u32 *to, const u8 *from, u32 n);     /* Enqueue; copies_wake starts processing */
/* Same, and once copied the thread stores lists_hash(hash_at, hash_n) (inside the copy) in *hash_out, before the job counts as done. */
void copy_later_hash(u32 *to, const u8 *from, u32 n, const u32 *hash_at, u32 hash_n, u64 *hash_out);
void copies_wake(void);
void copies_wait(void);                              /* Until nothing remains to copy */

/* Producer counters; the copy thread does not write here. Clock is optional. */
typedef struct { u64 queued_bytes, queued_blocks, wait_us, wait_worst, waits, queue_waits, wakes, queue_wait_us, batches; } CopiesStats;
extern CopiesStats copies_stats;
void copies_timer(u64 (*microseconds)(void));
u32 copies_mark(void);                              /* Boundary of published jobs */
u32 copies_tail(void);                              /* the producer's end of the queue, published or not (no side effect) */
void copies_wait_until(u32 mark);                   /* Wait only for that boundary */
u32 copies_reading(const u8 *from, u32 n);          /* Boundary of the last pending copy reading [from, from + n) */
/* From a thread other than the producer: waits until every copy before mark is done. The producer must have called copies_wake
 * after copies_mark returned mark. The wait is added to copies_reader_us (µs, with copies_timer). */
void copies_wait_for(u32 mark);
u64 copies_reader_us(void);
u64 copies_reader_worst_us(void);
void copies_begin_frame(void);                      /* Bounded consumer spin-wait budget */
u32 copies_spin_mark(void);
u64 copies_work_us(void);                           /* Total copy-thread copying time (µs, with copies_timer) */
u64 copies_spin_us(void);                           /* Total copy-thread spin-wait time (µs, with copies_timer) */

/* PES6 packet arena (0x3FC880, 256 KB): the game retouches some packets with their data inside the chain before releasing them,
 * so those are copied at once. Its free list starts at 0x3FC850; 0x139150 releases a block and 0x139220 reuses it. */
#define COPIES_ARENA 0x3FC880u
#define COPIES_ARENA_SIZE 0x40000u
static inline int copies_in_arena(const u8 *ram, const u8 *from) { return (u32)(from - ram) - COPIES_ARENA < COPIES_ARENA_SIZE; }
/* Mark to wait for before 0x139150 releases the arena block at release (EE address): the last pending copy reading that block.
 * If the block is not in the list, every copy (and *whole = 1). */
u32 copies_release_mark(const u8 *ram, u32 release, int *whole);

/* Index of one send buffer, filled by its producer (vita/live/live.c, vita/boot/draw.c) and read by copies_draw.
 * marks: pairs (word offset of a send, copies_tail once its copies are queued), only where the mark moves: the reader waits for
 * each send's own copies instead of the whole fence. known: copied ranges (word offset, bytes) in increasing order, with the hash
 * the copy thread took of them (lists_known). */
typedef struct { u32 at, bytes; u64 hash; } CopiesKnown;
enum { COPIES_KNOWN_MIN = 128 };          /* smaller blocks cannot use the decoded-mesh cache */
typedef struct { u32 *marks; size_t nmarks, mcap; CopiesKnown *known; u32 nknown; } CopiesIndex;
static inline void copies_index_clear(CopiesIndex *x) { x->nmarks = 0, x->nknown = 0; }
int copies_index_send(CopiesIndex *x, u32 at);      /* after queuing the copies of the send at word at; 0: no room, wait for them */
u64 *copies_index_known(CopiesIndex *x, u32 at, u32 bytes);   /* hash_out for copy_later_hash of a range at word at, or NULL */
/* From the reader: passes the sends (channel 0 VIF1, 1 GIF, 2 end; bytes; data) through lists.c, each one once its own copies are
 * done, then waits for fence (the caller may reuse or read the buffer once this returns). */
const Scene *copies_draw(const u32 *data, size_t words, const CopiesIndex *x, u32 fence);
