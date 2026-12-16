/* Self and inclusive sampling without per-call clock hooks. Original code. Mutex protects only frame
 * boundaries and counters, never calls. */
#include "profile.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
static SceUID mutex, thread;
static void lock(void) { sceKernelLockMutex(mutex, 1, NULL); }
static void unlock(void) { sceKernelUnlockMutex(mutex, 1); }
#else
#include <pthread.h>
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t thread;
static void lock(void) { pthread_mutex_lock(&mutex); }
static void unlock(void) { pthread_mutex_unlock(&mutex); }
#endif
_Atomic uint32_t profile_top, profile_stack[PROFILE_DEPTH], profile_overflow;
int profile_enabled;
static _Atomic int running;
static int active, core = -1;
static const struct { unsigned address, module; const char *mod, *name; } meta[] = {
#include "profile_meta.h"
};
#define COUNT (sizeof meta / sizeof *meta)
typedef struct { uint64_t self[COUNT], incl[COUNT], samples, frames, us; } Counts;
static Counts bucket[3], frame;   /* Normal frames (up to 25 ms), slow frames (25-40), spikes (over 40) */
static uint64_t rejected, attempts;
static unsigned seen[COUNT], serial;
static unsigned touched[COUNT], touched_count;
static void touch(unsigned id) {
    if (!frame.self[id] && !frame.incl[id]) touched[touched_count++] = id;
}

static void sample(void) {
    unsigned stack[PROFILE_DEPTH];
    lock();
    if (!active) { unlock(); return; }
    attempts++;
    unsigned before, depth, tries = 0;
    /* Retry immediately: rejecting outright would underweight functions with many short calls. */
    for (;; tries++) {
        before = atomic_load_explicit(&profile_top, memory_order_acquire), depth = before & 1023u;
        if (depth > PROFILE_DEPTH) { rejected++; unlock(); return; }
        for (unsigned i = 0; i < depth; i++) stack[i] = atomic_load_explicit(&profile_stack[i], memory_order_relaxed);
        /* Acquire fence pairs the reads with publication and prevents validation moving before them. */
        atomic_thread_fence(memory_order_seq_cst);
        if (before == atomic_load_explicit(&profile_top, memory_order_acquire)) break;
        if (tries == 7) { rejected++; unlock(); return; }
    }
    for (unsigned i = 0; i < depth; i++) if (stack[i] >= COUNT) { rejected++; unlock(); return; }
    frame.samples++;
    unsigned own = depth ? stack[depth - 1] : 0;
    touch(own); frame.self[own]++;
    if (!++serial) { memset(seen, 0, sizeof seen); serial = 1; }
    for (unsigned i = 0; i < depth; i++) if (seen[stack[i]] != serial) {
        seen[stack[i]] = serial;
        touch(stack[i]);
        frame.incl[stack[i]]++;
    }
    if (!depth) frame.incl[0]++;
    unlock();
}
#ifdef __vita__
static int sampler(SceSize size, void *arg) {
    (void)size; (void)arg;
    while (atomic_load(&running)) { sceKernelDelayThread(100); sample(); }
    return 0;
}
#else
static void *sampler(void *arg) {
    (void)arg;
    const struct timespec delay = {0, 100000};
    while (atomic_load(&running)) { nanosleep(&delay, NULL); sample(); }
    return NULL;
}
#endif
int profile_start(void) {
    atomic_store(&running, 1);
#ifdef __vita__
    mutex = sceKernelCreateMutex("profile", 0, 0, NULL);
    if (mutex < 0) { atomic_store(&running, 0); return 0; }
    /* CapUnlocker enables USER_3; otherwise try USER_2. Affinity does not move logic. */
    for (int c = 3; c >= 2; c--) {
        thread = sceKernelCreateThread("sampler", sampler, 0x10000100, 64 << 10, 0, 0x10000 << c, NULL);
        if (thread < 0) continue;
        if (sceKernelStartThread(thread, 0, NULL) >= 0) { core = c; profile_enabled = 1; return 1; }
        sceKernelDeleteThread(thread);
    }
    sceKernelDeleteMutex(mutex);
#else
    if (!pthread_create(&thread, NULL, sampler, NULL)) { profile_enabled = 1; return 1; }
#endif
    atomic_store(&running, 0);
    return 0;
}
void profile_begin(void) {
    lock();
    atomic_store(&profile_top, 0);
    active = 1;
    unlock();
}
void profile_end(uint64_t us) {
    lock();
    active = 0;
    atomic_store(&profile_top, 0); /* Also recover the stack after trap longjmp. */
    Counts *b = &bucket[(us > 25000) + (us > 40000)];
    b->frames++; b->us += us; b->samples += frame.samples;
    for (unsigned n = 0; n < touched_count; n++) {
        unsigned i = touched[n];
        b->self[i] += frame.self[i]; b->incl[i] += frame.incl[i];
        frame.self[i] = frame.incl[i] = 0;
    }
    touched_count = 0; frame.samples = 0;
    unlock();
}
static void table(FILE *f, Counts *b, int inclusive) {
    unsigned order[60], count = 0;
    uint64_t *values = inclusive ? b->incl : b->self;
    /* Small sorted list: avoid sorting 16.000 rows on the draw thread. */
    for (unsigned id = 0; id < COUNT; id++) {
        if (!values[id]) continue;
        unsigned pos = count;
        if (pos == 60) {
            if (values[id] <= values[order[59]]) continue;
            pos = 59;
        } else count++;
        while (pos && values[id] > values[order[pos - 1]]) { order[pos] = order[pos - 1]; pos--; }
        order[pos] = id;
    }
    fprintf(f, "\nTop 60 %s time (%% of all logic-core samples):\n", inclusive ? "inclusive" : "self");
    fputs("address module name samples percent estimated_ms/frame\n", f);
    for (unsigned n = 0; n < count; n++) {
        unsigned id = order[n];
        fprintf(f, "0x%08x %u:%s %s %llu %.3f%% %.4f\n", meta[id].address, meta[id].module, meta[id].mod,
                *meta[id].name ? meta[id].name : "-", (unsigned long long)values[id], 100.0 * values[id] / b->samples,
                b->frames ? (double)b->us / 1000 / b->frames * values[id] / b->samples : 0);
    }
}
void profile_write(const char *path) {
    if (!profile_enabled) return;
    /* Copy under mutex; the game can continue during sorting and writing. */
    Counts *copy = malloc(sizeof bucket);
    if (!copy) return;
    lock(); memcpy(copy, bucket, sizeof bucket); uint64_t a = attempts, r = rejected; unlock();
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "Sampling: requested sleep 100 us; core %d (-1: host), attempts %llu, rejected %llu, overflows %u\n",
                core, (unsigned long long)a, (unsigned long long)r, atomic_load(&profile_overflow));
        fputs("live_frame wall time; includes DMA and native services. Inclusive percentages must not be summed.\n", f);
        static const char *const kind[3] = {"normal (<=25 ms)", "slow (25-40 ms)", "spikes (>40 ms)"};
        for (int k = 0; k < 3; k++) {
            Counts *b = &copy[k];
            fprintf(f, "\nFrames %s: %llu, average %.3f ms, samples %llu, active us/sample %.1f\n", kind[k],
                    (unsigned long long)b->frames, b->frames ? b->us / 1000.0 / b->frames : 0,
                    (unsigned long long)b->samples, b->samples ? (double)b->us / b->samples : 0);
            table(f, b, 1); table(f, b, 0);
        }
        fclose(f);
    }
    free(copy);
}
void profile_stop(void) {
    if (!profile_enabled) return;
    atomic_store(&running, 0);
#ifdef __vita__
    sceKernelWaitThreadEnd(thread, NULL, NULL); sceKernelDeleteThread(thread);
#else
    pthread_join(thread, NULL);
#endif
}
