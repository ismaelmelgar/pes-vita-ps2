/* Single-writer shadow stack. All shared accesses are atomic; top includes a generation to reject samples
 * crossing a call. */
#pragma once
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#define PROFILE_DEPTH 512u
extern _Atomic uint32_t profile_top, profile_stack[PROFILE_DEPTH], profile_overflow;
static inline unsigned profile_enter(unsigned id) {
    /* Acquire orders the previous top removal before slot reuse, including ARMv7; release publication protects
     * the new slot. */
    unsigned top = atomic_load_explicit(&profile_top, memory_order_acquire), depth = top & 1023u;
    if (depth < PROFILE_DEPTH) atomic_store_explicit(&profile_stack[depth], id, memory_order_relaxed);
    else atomic_fetch_add_explicit(&profile_overflow, 1, memory_order_relaxed);
    unsigned next = depth < PROFILE_DEPTH ? depth + 1 : PROFILE_DEPTH + 1;
    atomic_store_explicit(&profile_top, ((top + 1024u) & ~1023u) | next, memory_order_release);
    return depth;
}
static inline void profile_leave(unsigned *depth) {
    unsigned top = atomic_load_explicit(&profile_top, memory_order_relaxed);
    atomic_store_explicit(&profile_top, ((top + 1024u) & ~1023u) | *depth, memory_order_release);
}
#define PROFILE_SCOPE(id) unsigned _profile_guard __attribute__((cleanup(profile_leave))) = profile_enter(id)
int profile_start(void);
void profile_begin(void);
void profile_end(uint64_t us);
void profile_write(const char *path);
void profile_stop(void);
extern int profile_enabled;
