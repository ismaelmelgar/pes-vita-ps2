/* macOS only: calls, inclusive and exclusive time per function of the translated EE code while profile_active is set (runtime/boot.c
 * BOOT_PROFILE=FROM:TO, vita/live/mac.c LIVE_PROFILE=FROM:TO). tools/boot.py and tools/live.py compile the translated units with
 * -finstrument-functions when those are set; without it these hooks are never called. Lock-free table: split.c's worker runs
 * translated code on another thread; each thread keeps its own stack of entry times. */
#include <stdio.h>
#include <stdint.h>
#include <time.h>

#define SLOTS (1u << 16)
#define DEPTH 512
#define NI __attribute__((no_instrument_function))
int profile_active;
static struct { void *fn; unsigned long long calls, ns, self; } slot[SLOTS];
static _Thread_local struct { void *fn; unsigned long long t, child; } stack[DEPTH];
static _Thread_local unsigned depth;

NI static unsigned long long now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
NI static unsigned find(void *fn) {
    for (uintptr_t i = ((uintptr_t)fn >> 2) * 2654435761u % SLOTS;; i = (i + 1) % SLOTS) {
        void *seen = __atomic_load_n(&slot[i].fn, __ATOMIC_ACQUIRE);
        if (!seen && __atomic_compare_exchange_n(&slot[i].fn, &seen, fn, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) seen = fn;
        if (seen == fn) return (unsigned)i;
    }
}
NI void __cyg_profile_func_enter(void *fn, void *caller) {
    (void)caller;
    if (!__atomic_load_n(&profile_active, __ATOMIC_RELAXED)) { depth = 0; return; }
    __atomic_add_fetch(&slot[find(fn)].calls, 1, __ATOMIC_RELAXED);
    if (depth < DEPTH) stack[depth].fn = fn, stack[depth].t = now_ns(), stack[depth].child = 0;
    depth++;
}
NI void __cyg_profile_func_exit(void *fn, void *caller) {
    (void)caller;
    if (!depth) return;
    depth--;
    /* recursion counts once, at its outermost call */
    if (depth >= DEPTH || stack[depth].fn != fn) return;
    unsigned long long spent = now_ns() - stack[depth].t;
    unsigned i = find(fn);
    __atomic_add_fetch(&slot[i].self, spent - stack[depth].child, __ATOMIC_RELAXED);   /* exclusive: minus the callees */
    if (depth) stack[depth - 1].child += spent;
    for (unsigned d = 0; d < depth; d++) if (stack[d].fn == fn) return;
    __atomic_add_fetch(&slot[i].ns, spent, __ATOMIC_RELAXED);
}

/* "base ADDRESS" (this function, for the slide against nm), then "ADDRESS CALLS INCLUSIVE_NS SELF_NS" per function */
NI void profile_write(const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "base %p\n", (void *)profile_write);
    for (unsigned i = 0; i < SLOTS; i++)
        if (slot[i].fn) fprintf(f, "%p %llu %llu %llu\n", slot[i].fn, slot[i].calls, slot[i].ns, slot[i].self);
    fclose(f);
}
