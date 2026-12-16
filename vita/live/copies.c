/* Another core copies DMA list reads from EE RAM (live: everything except inline data in the packet arena:
 * live.c, chain) while the game continues. See copies.h. */
#include "copies.h"
#include <stdlib.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#else
#include <pthread.h>
#endif

#define COPY_JOBS 4096                /* A heavy frame has ~6000 blocks: with 1024, the producer waited for space */
#define COPY_PUBLISH 32               /* Jobs published together: the thread does not read the slot currently being written */
static struct { u32 *to; const u8 *from; u32 n, hash_n; const u32 *hash_at; u64 *hash_out; } copy_jobs[COPY_JOBS];
/* Producer and consumer write separate cursors, without sharing an L1 line. copies_written is producer-only;
 * copies_queued is the published end. Anything inspecting or waiting for a boundary publishes first. */
static u32 copies_written;
static u32 copies_queued __attribute__((aligned(64)));
static u32 copies_done __attribute__((aligned(64)));
static u32 copy_awake __attribute__((aligned(64)));
CopiesStats copies_stats;
static u64 (*copy_clock)(void);
#ifndef COPY_BATCH_BYTES
#define COPY_BATCH_BYTES (32u << 10)
#endif
#ifndef COPY_SLEEP_BATCH
#define COPY_SLEEP_BATCH (4 * COPY_BATCH_BYTES)
#endif
static u32 unannounced;
static int copy_core_req = 2, copy_prio_req = 0, copy_core_active = -1;
static u64 copy_work_total __attribute__((aligned(64)));
static u64 copy_spin_total __attribute__((aligned(64)));
void copies_config(int core, int prio_delta) {
    copy_core_req = core == 3 ? 3 : 2;
    if (prio_delta < -16) prio_delta = -16;
    if (prio_delta > 16) prio_delta = 16;
    copy_prio_req = prio_delta;
}
int copies_core(void) { return copy_core_active; }
int copies_prio(void) { return copy_prio_req; }
u64 copies_work_us(void) { return __atomic_load_n(&copy_work_total, __ATOMIC_RELAXED); }
u64 copies_spin_us(void) { return __atomic_load_n(&copy_spin_total, __ATOMIC_RELAXED); }
void copies_timer(u64 (*microseconds)(void)) { copy_clock = microseconds; }
static void copies_publish(void) { if (copies_queued != copies_written) __atomic_store_n(&copies_queued, copies_written, __ATOMIC_RELEASE); }
u32 copies_mark(void) { copies_publish(); return copies_written; }
u32 copies_tail(void) { return copies_written; }

/* Live and boot renew this budget every frame (copies_begin_frame). The limit prevents a short inter-packet
 * wait from monopolizing the thread's core. */
#define COPY_SPIN_SLICE 16384u
#define COPY_SPIN_BUDGET 131072u
static u32 spin_epoch, spin_done __attribute__((aligned(64)));
void copies_begin_frame(void) { __atomic_store_n(&spin_epoch, spin_epoch + 1, __ATOMIC_RELAXED); }
u32 copies_spin_mark(void) { return __atomic_load_n(&spin_done, __ATOMIC_RELAXED); }
static int copies_spin(void) {
    static u32 epoch, left, total;
    u32 current = __atomic_load_n(&spin_epoch, __ATOMIC_RELAXED);
    if (current != epoch) { epoch = current; left = COPY_SPIN_BUDGET; }
    if (!left || copies_done != __atomic_load_n(&copies_queued, __ATOMIC_RELAXED))
        return copies_done != __atomic_load_n(&copies_queued, __ATOMIC_RELAXED);
    u64 t0 = copy_clock ? copy_clock() : 0;
    unsigned used = 0;
    for (; used < COPY_SPIN_SLICE && left; used++, left--) {
        if (copies_done != __atomic_load_n(&copies_queued, __ATOMIC_RELAXED)) break;
        __asm__ volatile("yield");
    }
    if (copy_clock && used) __atomic_fetch_add(&copy_spin_total, copy_clock() - t0, __ATOMIC_RELAXED);
    total += used;
    __atomic_store_n(&spin_done, total, __ATOMIC_RELAXED);
    return copies_done != __atomic_load_n(&copies_queued, __ATOMIC_RELAXED);
}

/* One signal while the consumer is active. Before sleeping it rechecks the queue: a submission published
 * during that transition cannot lose its notification. */
static int copies_again(void) {
    if (copies_spin()) return 1;
    /* The exchange orders store -> load between copy_awake and copies_queued. */
    __atomic_exchange_n(&copy_awake, 0, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&copies_done, __ATOMIC_RELAXED) == __atomic_load_n(&copies_queued, __ATOMIC_ACQUIRE)) return 0;
    return !__atomic_exchange_n(&copy_awake, 1, __ATOMIC_SEQ_CST);
}
static int copies_need_wake(void) {
    if (__atomic_load_n(&copies_done, __ATOMIC_ACQUIRE) == copies_queued) return 0;
    return !__atomic_exchange_n(&copy_awake, 1, __ATOMIC_SEQ_CST);
}
static void copies_run(void) {
    if (copies_done == __atomic_load_n(&copies_queued, __ATOMIC_ACQUIRE)) return;
    u64 t0 = copy_clock ? copy_clock() : 0;
    for (; copies_done != __atomic_load_n(&copies_queued, __ATOMIC_ACQUIRE); __atomic_store_n(&copies_done, copies_done + 1, __ATOMIC_RELEASE)) {
        __typeof__(copy_jobs[0]) *j = copy_jobs + copies_done % COPY_JOBS;
        copy(j->to, j->from, j->n);
        if (j->hash_out) *j->hash_out = lists_hash(j->hash_at, j->hash_n);   /* still in this core's cache */
    }
    if (copy_clock) __atomic_fetch_add(&copy_work_total, copy_clock() - t0, __ATOMIC_RELAXED);
}
#ifdef __vita__
static SceUID copy_sema;
static int copy_thread(SceSize size, void *arg) { (void)size; (void)arg; for (;;) { sceKernelWaitSema(copy_sema, 1, NULL); do { copies_run(); } while (copies_again()); } return 0; }
void copies_wake(void) { copies_publish(); unannounced = 0; if (copies_need_wake()) { copies_stats.wakes++; sceKernelSignalSema(copy_sema, 1); } }
int copies_start(void) {
    copy_sema = sceKernelCreateSema("copy", 0, 0, 1 << 20, NULL);
    if (copy_sema < 0) return 0;
    /* If core 3 is requested without CapUnlocker, fall back to 2. */
    for (int core = copy_core_req; core >= 2; core--) {
        SceUID t = sceKernelCreateThread("copy", copy_thread, 0x10000100 + copy_prio_req, 0x4000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) >= 0) { copy_core_active = core; return 1; }
        sceKernelDeleteThread(t);
    }
    sceKernelDeleteSema(copy_sema);
    return 0;
}
#else
/* Unnamed semaphore: simultaneous harnesses would steal each other's notifications. */
static pthread_mutex_t copy_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t copy_cond = PTHREAD_COND_INITIALIZER;
static unsigned copy_posted;
static void *copy_thread(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&copy_lock);
        while (!copy_posted) pthread_cond_wait(&copy_cond, &copy_lock);
        copy_posted--;
        pthread_mutex_unlock(&copy_lock);
        do { copies_run(); } while (copies_again());
    }
    return NULL;
}
static void copies_signal(void) { pthread_mutex_lock(&copy_lock); copy_posted++; pthread_cond_signal(&copy_cond); pthread_mutex_unlock(&copy_lock); }
void copies_wake(void) { copies_publish(); unannounced = 0; if (copies_need_wake()) { copies_stats.wakes++; copies_signal(); } }
int copies_start(void) { pthread_t t; return !pthread_create(&t, NULL, copy_thread, NULL); }
#endif

void copies_wait_until(u32 mark) {
    if ((s32)(__atomic_load_n(&copies_done, __ATOMIC_ACQUIRE) - mark) >= 0) return;
    u64 begin = copy_clock ? copy_clock() : 0;
    copies_stats.waits++;
    copies_wake();
    while ((s32)(__atomic_load_n(&copies_done, __ATOMIC_ACQUIRE) - mark) < 0) __asm__ volatile("yield");
    if (copy_clock) {
        u64 elapsed = copy_clock() - begin;
        copies_stats.wait_us += elapsed;
        if (elapsed > copies_stats.wait_worst) copies_stats.wait_worst = elapsed;
    }
}
void copies_wait(void) { copies_wait_until(copies_mark()); }

static u64 reader_wait_total __attribute__((aligned(64))), reader_wait_worst;
u64 copies_reader_us(void) { return __atomic_load_n(&reader_wait_total, __ATOMIC_RELAXED); }
u64 copies_reader_worst_us(void) { return __atomic_load_n(&reader_wait_worst, __ATOMIC_RELAXED); }
/* Only reads copies_done: the producer's cursors and stats stay its own. A single reader thread at a time (lists.c). */
void copies_wait_for(u32 mark) {
    if ((s32)(__atomic_load_n(&copies_done, __ATOMIC_ACQUIRE) - mark) >= 0) return;
    u64 begin = copy_clock ? copy_clock() : 0;
    while ((s32)(__atomic_load_n(&copies_done, __ATOMIC_ACQUIRE) - mark) < 0) __asm__ volatile("yield");
    if (!copy_clock) return;
    u64 elapsed = copy_clock() - begin;
    __atomic_fetch_add(&reader_wait_total, elapsed, __ATOMIC_RELAXED);
    if (elapsed > __atomic_load_n(&reader_wait_worst, __ATOMIC_RELAXED)) __atomic_store_n(&reader_wait_worst, elapsed, __ATOMIC_RELAXED);
}

/* Only the producer writes slots: pending slots stay intact while traversing them. */
u32 copies_reading(const u8 *from, u32 n) {
    u32 done = __atomic_load_n(&copies_done, __ATOMIC_ACQUIRE);
    for (u32 i = copies_written; i != done; i--) {
        const __typeof__(copy_jobs[0]) *j = copy_jobs + (i - 1) % COPY_JOBS;
        if ((uintptr_t)j->from < (uintptr_t)from + n && (uintptr_t)from < (uintptr_t)j->from + j->n) return i;
    }
    return done;
}

void copy_later(u32 *to, const u8 *from, u32 n) { copy_later_hash(to, from, n, NULL, 0, NULL); }
void copy_later_hash(u32 *to, const u8 *from, u32 n, const u32 *hash_at, u32 hash_n, u64 *hash_out) {
    /* The consumer's cursor is read again only when the queue looks full: reading it for every block (~5,000 per area frame)
     * pulled the cache line the copy thread writes after each job. */
    static u32 done_seen;
    if (copies_written - done_seen >= COPY_JOBS && copies_written - (done_seen = __atomic_load_n(&copies_done, __ATOMIC_ACQUIRE)) >= COPY_JOBS) {
        copies_stats.queue_waits++;
        u64 before = copies_stats.wait_us;
        copies_wait_until(++done_seen);       /* Recovering one slot is sufficient */
        copies_stats.queue_wait_us += copies_stats.wait_us - before;
    }
    copies_stats.queued_bytes += n; copies_stats.queued_blocks++;
    copy_jobs[copies_written++ % COPY_JOBS] = (__typeof__(copy_jobs[0])){to, from, n, hash_n, hash_at, hash_out};
    unannounced += n;
    /* A sleeping copy thread is woken for bigger batches (COPY_SLEEP_BATCH): every wake costs core 0 a kernel call. */
    if (unannounced >= (__atomic_load_n(&copy_awake, __ATOMIC_RELAXED) ? COPY_BATCH_BYTES : COPY_SLEEP_BATCH)) { copies_stats.batches++; copies_wake(); }
    else if (copies_written - copies_queued >= COPY_PUBLISH) copies_publish();
}

/* Arena blocks in the list 0x3FC850: +4 next, +8 offset from 0x3FC880, +12 log2 of the size. */
u32 copies_release_mark(const u8 *ram, u32 release, int *whole) {
    u32 node, at = release - COPIES_ARENA;
    memcpy(&node, ram + 0x3FC850, 4);
    *whole = 0;
    for (unsigned guard = 0; node - 0x3FC000u < 0x850u && guard < 256; guard++, memcpy(&node, ram + node + 4, 4)) {
        u32 offset, log2 = ram[node + 12];
        memcpy(&offset, ram + node + 8, 4);
        if (offset != at) continue;
        if (log2 > 18 || at >= COPIES_ARENA_SIZE || (1u << log2) > COPIES_ARENA_SIZE - at) break;
        return copies_reading(ram + release, 1u << log2);
    }
    *whole = 1;
    return copies_mark();
}

/* ---- Index of a send buffer (CopiesIndex) ---- */

int copies_index_send(CopiesIndex *x, u32 at) {
    u32 m = copies_tail();
    if (x->nmarks && x->marks[x->nmarks * 2 - 1] == m) return 1;
    if (x->nmarks == x->mcap) {
        u32 *q = realloc(x->marks, (x->mcap ? x->mcap * 2 : 1024) * 8);
        if (!q) return 0;
        x->marks = q, x->mcap = x->mcap ? x->mcap * 2 : 1024;
    }
    x->marks[x->nmarks * 2] = at, x->marks[x->nmarks * 2 + 1] = m, x->nmarks++;
    return 1;
}

/* Fixed size: the copy thread writes into it, so it must not move. Full, a copy is queued without its hash (lists.c rereads). */
#define KNOWN_MAX 16384
#define KNOWN_MIN COPIES_KNOWN_MIN          /* bytes: smaller than any cached mesh (lists.c: 32 words or more) */
u64 *copies_index_known(CopiesIndex *x, u32 at, u32 bytes) {
    if (bytes < KNOWN_MIN || (!x->known && !(x->known = malloc(KNOWN_MAX * sizeof *x->known))) || x->nknown == KNOWN_MAX) return NULL;
    CopiesKnown *k = x->known + x->nknown++;
    k->at = at, k->bytes = bytes & ~15u;
    return &k->hash;
}

static const CopiesIndex *known_in;        /* the sends copies_draw is reading, for lists_known */
static const u32 *known_data;
static size_t known_words;
static u32 known_next;
static int known(const void *p, unsigned *bytes, unsigned long long *hash) {
    const CopiesIndex *x = known_in;
    if (!x || (const u32 *)p < known_data || (const u32 *)p >= known_data + known_words) return 0;
    u32 at = (u32)((const u32 *)p - known_data);
    while (known_next < x->nknown && x->known[known_next].at < at) known_next++;
    if (known_next == x->nknown || x->known[known_next].at != at) return 0;
    *bytes = x->known[known_next].bytes, *hash = x->known[known_next].hash;
    return 1;
}

/* Starts on the sends whose copies are done while the copy thread finishes the rest (copies are done in queue order). */
const Scene *copies_draw(const u32 *data, size_t words, const CopiesIndex *x, u32 fence) {
    const u32 *marks = x->marks, *last = marks + x->nmarks * 2, *end = data + words;
    known_in = x, known_data = data, known_words = words, known_next = 0, lists_known = known;
    lists_start();
    for (const u32 *p = data; p < end && p[0] != 2; p += 2 + p[1] / 4) {
        for (u32 at = (u32)(p - data); marks < last && marks[0] <= at; marks += 2) copies_wait_for(marks[1]);
        (p[0] ? lists_gif : lists_vif)(p + 2, p[1]);
    }
    copies_wait_for(fence);
    known_in = NULL;
    return lists_end();
}
