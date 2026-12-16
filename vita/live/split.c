/* Split animation (0x27AB50) and skeleton matrices (0x17C0F0), keeping goalkeepers on core 0.
 * The worker owns a suffix: this preserves iteration order, final EE registers and temporary state.
 * Known shared temporaries are private (SPLIT_BIAS); visual random draws wait for the main half. */
#include <setjmp.h>
#include <string.h>
#include "split.h"
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
static u64 now_us(void) { return sceKernelGetProcessTimeWide(); }
#else
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
static u64 now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
#endif

#define SPLIT_SP SPLIT_PRIV                 /* Worker stack grows downward from its page (measured: < 2 KB) */
static const u32 PRIV_AT[2] = {0x3FB788u, 0xCB5280u}, PRIV_SIZE[2] = {8, 32};

EE *split_cpu;
u8 split_dirty[2];
static EE *main_cpu, worker;
static u8 worker_io[16];
static void (*job_fn)(EE *restrict);
static u32 mid, main_n, worker_n, worker_failed;
static int enabled, nested, job_loop;
static int cfg_core = 2, cfg_prio = -1, active_core = -1;
static volatile int active, main_done, worker_done;
static unsigned published_job, consumed_job;
#ifndef __vita__
/* Host scheduling stress: preserve the random-number dependency even when the worker goes first. */
static int forced_order;
static int forced_delay_us;
static int worker_serial_wait;
#endif
static jmp_buf worker_trap;
static struct { unsigned long long jobs[2], work_us[2], wait_us, wait_worst, serial; } st;

/* debug.txt split_check=N (LIVE_SPLIT_CHECK=N on the Mac; off by default): every N-th split job (1: every 50th) core 0 runs the
 * loop again, serially, over a copy of the EE RAM and scratchpad taken before the split, and compares that with what the split
 * left, byte by byte outside the stacks. Only the copy changes: what is drawn comes from the split result, as without the check. */
unsigned split_frame;                        /* set by live.c and boot_split.c, for the log */
EE *split_check_cpu;
static EE check_ee;
static u32 check_every, check_jobs;
static u8 *shadow, shadow_spr[0x4000];
static jmp_buf check_trap;
static struct { unsigned long long samples[2], bad[2], skipped; int no_memory; char first[2][768]; } ck;

static void worker_body(void) {
    /* A native semaphore wake alone is not the publication protocol for the shared EE and job parameters. */
    unsigned job;
    while ((job = __atomic_load_n(&published_job, __ATOMIC_ACQUIRE)) == consumed_job) __asm__ volatile("yield");
    consumed_job = job;
#ifndef __vita__
    if (forced_order == 1)
        while (!__atomic_load_n(&main_done, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
#endif
    u64 t0 = now_us();
    if (!setjmp(worker_trap)) job_fn(&worker);
    __atomic_add_fetch(&st.work_us[job_loop], now_us() - t0, __ATOMIC_RELAXED);
    __atomic_store_n(&worker_done, 1, __ATOMIC_RELEASE);
}

#ifdef __vita__
static SceUID go;
static int worker_thread(SceSize n, void *arg) {
    (void)n; (void)arg;
    ee_fpu_mode();
    for (;;) { sceKernelWaitSema(go, 1, NULL); worker_body(); }
    return 0;
}
static int start(void) {
    if ((go = sceKernelCreateSema("split", 0, 0, 1, NULL)) < 0) return 0;
    /* Core 3 if requested (with CapUnlocker; otherwise fall back to 2), or core 2. Priority relative to
     * 0x10000100 (default -1). 256 KB stack: translated code uses its thread stack, like logic (2 MB). */
    for (int core = cfg_core; core >= 2; core--) {
        SceUID t = sceKernelCreateThread("split", worker_thread, 0x10000100 + cfg_prio, 0x40000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) >= 0) { active_core = core; return 1; }
        sceKernelDeleteThread(t);
    }
    sceKernelDeleteSema(go);
    return 0;
}
static void wake(void) { sceKernelSignalSema(go, 1); }
#else
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int posted;
static void *worker_thread(void *arg) {
    (void)arg;
    ee_fpu_mode();
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);   /* Performance core, like the main thread */
#endif
    for (;;) {
        pthread_mutex_lock(&lock);
        while (!posted) pthread_cond_wait(&cond, &lock);
        posted = 0;
        pthread_mutex_unlock(&lock);
        worker_body();
    }
    return NULL;
}
static int start(void) { pthread_t t; return !pthread_create(&t, NULL, worker_thread, NULL); }
static void wake(void) { pthread_mutex_lock(&lock); posted = 1; pthread_cond_signal(&cond); pthread_mutex_unlock(&lock); }
#endif

/* Worker must not touch hardware, kernel or DMA: core 0 converts any such access into a trap at completion. */
static u8 *worker_mmio(EE *c, u32 a) { (void)c; if (!worker_failed) worker_failed = a; memset(worker_io, 0, sizeof worker_io); return worker_io; }
static void worker_syscall(EE *c) { if (!worker_failed) worker_failed = 0x53590000u | (c->r[3] & 0xFF); }
void split_trap(EE *c, u32 pc) { if (c == &check_ee) longjmp(check_trap, 1); worker_failed = pc ? pc : 1; longjmp(worker_trap, 1); }

void split_config(int core, int prio_delta) {
    cfg_core = core == 3 ? 3 : 2;
    if (prio_delta < -16) prio_delta = -16;
    if (prio_delta > 16) prio_delta = 16;
    cfg_prio = prio_delta;
}
void split_init(EE *cpu, int on) {
    main_cpu = cpu;
#ifndef __vita__
    /* main-first / worker-first serialize halves for comparison; positive delays slow worker iterations,
     * negative delays slow main iterations, allowing overlap with the opposite half (microseconds). */
    const char *order = getenv("LIVE_SPLIT_ORDER");
    forced_order = order && !strcmp(order, "main-first") ? 1 : order && !strcmp(order, "worker-first") ? 2 : 0;
    if (getenv("LIVE_SPLIT_CHECK")) split_check_config((unsigned)atoi(getenv("LIVE_SPLIT_CHECK")));
    const char *delay = getenv("LIVE_SPLIT_DELAY_US");
    forced_delay_us = delay ? atoi(delay) : 0;
    if (forced_delay_us > 10000) forced_delay_us = 10000;
    if (forced_delay_us < -10000) forced_delay_us = -10000;
#endif
    if (on && !enabled) enabled = start();
    if (!on) enabled = 0;
    split_cpu = enabled ? &worker : NULL;
}
int split_enabled(void) { return enabled; }
int split_core(void) { return enabled ? active_core : -1; }
int split_prio(void) { return cfg_prio; }
u64 split_work_us(void) {
    return (u64)__atomic_load_n(&st.work_us[0], __ATOMIC_RELAXED) + (u64)__atomic_load_n(&st.work_us[1], __ATOMIC_RELAXED);
}

void split_check_config(unsigned every) { check_every = every == 1 ? 50 : every; }

static u8 *shadow_alloc(void) {
#ifdef __vita__
    void *p = NULL;     /* its own block: the newlib heap (128 MB) already holds the EE RAM and the draw buffers */
    SceUID b = sceKernelAllocMemBlock("split_check", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 32u << 20, NULL);
    return b >= 0 && sceKernelGetMemBlockBase(b, &p) >= 0 ? p : NULL;
#else
    return malloc(32u << 20);
#endif
}

static u32 rd32(const u8 *ram, u32 a) { u32 v; if (a > 0x2000000u - 4) return 0; memcpy(&v, ram + a, 4); return v; }
static int rd8(const u8 *ram, u32 a) { return a < 0x2000000u ? ram[a] : 0; }

/* Worker-half start (0: no split). Balance working iterations: for animation, the 23 players at 0x58E5B0 (576
 * B) with a loaded model, as checked by 0x27AB50; for skeletons, active models in the 4 lists at 0x510FF0
 * (next at +304). */
static u32 split_point(const u8 *ram, int loop) {
    u8 w[64];
    u32 n = 0, busy = 0, protected_end = 0;
    if (loop == 0)
        for (; n < 23; n++) {
            u32 player = rd32(ram, 0x58E5B0u + n * 576 + 4), model = rd32(ram, player);
            busy += w[n] = rd8(ram, player + 44) && model && rd32(ram, model + 16);
        }
    else {
        /* Model-list order is not roster order (normally reversed). Resolve the actual
         * skeleton nodes through player -> model -> +16, never through list indices.
         * Only a known outfield suffix is eligible for the worker. Keep the referee,
         * ball and unclassified attachment/IK objects on core 0 too: their dependency
         * on keeper hands is not proven independent. An unknown roster fails closed. */
        u32 outfield[20], count = 0, keeper[2] = {0, 0};
        int keeper_present = 0;
        for (u32 i = 0; i < 23; i++) {
            u32 player = rd32(ram, 0x58E5B4u + i * 576);
            u32 model = player ? rd32(ram, player) : 0;
            if (!player || !model) return 0;
            if (i != 0 && i != 1 && i != 12) outfield[count++] = rd32(ram, model + 16);
            if (i == 1 || i == 12) keeper[i == 12] = rd32(ram, model + 16);
        }
        for (u32 k = 0; k < 4; k++)
            for (u32 p = rd32(ram, 0x510FF0u + k * 4); p; p = rd32(ram, p + 304)) {
                if (n == sizeof w) return 0;
                keeper_present |= p == keeper[0] || p == keeper[1];
                int independent = 0;
                for (u32 i = 0; i < count; i++) independent |= p == outfield[i];
                busy += w[n] = rd8(ram, p) != 0;
                if (!independent) protected_end = n + 1;
                n++;
            }
        /* Until the actual IK dependency is isolated, even another outfield model
         * could supply a hand/ball target. Keep the entire pass in original order
         * whenever a keeper is listed; this must not depend on current list order. */
        if (keeper_present) return 0;
    }
    if (busy < 2) return 0;
    u32 at = 0;
    for (u32 half = 0; half < (busy + 1) / 2; at++) half += w[at];   /* Core 0 keeps the larger half: it starts earlier */
    if (loop == 0) {
        /* The match table is referee, home XI, away XI: keeper slots are 1 and 12.
         * Their replay/catch animation must not run concurrently on different CPUs. Keeping a contiguous
         * prefix also keeps the original order of their callbacks, unlike moving individual iterations. */
        if (w[12] && at < 13) at = 13;
        else if (w[1] && at < 2) at = 2;
    }
    if (at < protected_end) at = protected_end;
    unsigned remaining = 0;
    for (u32 i = at; i < n; i++) remaining += w[i];
    if (!remaining) return 0;
    return at;
}

/* The roster slot (0x58E5B0, 576 B each) whose entry, player, model or skeleton (model +16) holds address a: the nearest base
 * below a, within 16 KB. */
static int slot_of(const u8 *ram, u32 a, char *out, size_t size) {
    static const char *const kinds[4] = {"entry", "player", "model", "skeleton"};
    u32 best = ~0u, slot = 0, kind = 0;
    for (u32 n = 0; n < 23; n++) {
        u32 base[4];
        base[0] = 0x58E5B0u + n * 576, base[1] = rd32(ram, base[0] + 4), base[2] = rd32(ram, base[1]), base[3] = rd32(ram, base[2] + 16);
        for (u32 k = 0; k < 4; k++)
            if (base[k] && a >= base[k] && a - base[k] < 0x4000 && a - base[k] < best) best = a - base[k], slot = n, kind = k;
    }
    if (best == ~0u) return snprintf(out, size, "no roster slot");
    return snprintf(out, size, "slot %u (%s) %s+0x%x", slot, slot < mid ? "core 0" : "worker", kinds[kind], best);
}

/* Differing ranges of split (p) against serial (q), n bytes from base, skipping [skip_lo, skip_hi) and [skip2_lo, skip2_hi). */
static unsigned diff_ranges(const u8 *p, const u8 *q, u32 n, u32 base, u32 skip_lo, u32 skip_hi, u32 skip2_lo, u32 skip2_hi,
                            u32 at[8][2], unsigned found) {
    for (u32 a = 0; a < n; a += 4096) {
        u32 len = n - a < 4096 ? n - a : 4096;
        if (!memcmp(p + a, q + a, len)) continue;
        for (u32 b = a; b < a + len; b++) {
            if (p[b] == q[b] || (b - skip_lo < skip_hi - skip_lo) || (b - skip2_lo < skip2_hi - skip2_lo)) continue;
            if (found && base + b - at[found - 1][1] < 16) at[found - 1][1] = base + b + 1;
            else if (found < 8) at[found][0] = base + b, at[found][1] = base + b + 1, found++;
            else return found + 1;           /* more than 8 */
        }
    }
    return found;
}

static void check(EE *c, const EE *pre, void (*fn)(EE *restrict), int loop) {
    check_ee = *pre;
    check_ee.ram = shadow, check_ee.spr = shadow_spr;
    check_ee.io = worker_io, check_ee.mmio = worker_mmio, check_ee.syscall = worker_syscall, check_ee.host_io = 0, check_ee.trace = NULL;
    worker_failed = 0;
    split_check_cpu = &check_ee;
    if (!setjmp(check_trap)) fn(&check_ee);
    else if (!worker_failed) worker_failed = 1;
    split_check_cpu = NULL;
    if (worker_failed) { ck.skipped++; worker_failed = 0; return; }
    ck.samples[loop]++;
    /* Not compared: live's stack, the worker's stack and private page (0x1FEF000-0x1FFF000), and the 64 KB below core 0's sp. */
    u32 sp = (u32)pre->r[29], at[8][2];
    unsigned found = diff_ranges(c->ram, shadow, 32u << 20, 0, 0x1FEF000u, 0x1FFF000u, sp > 0x10000 ? sp - 0x10000 : 0, sp, at, 0);
    if (found <= 8) found = diff_ranges(c->spr, shadow_spr, sizeof shadow_spr, 0x70000000u, 0, 0, 0, 0, at, found);
    /* Registers the caller can still see: v0/v1, s0-s7, gp, s8 and f20-f31. Temporaries and ra (r8 and r31 on the Mac) may
     * keep their loop-entry value on the worker when its last iterations make no call that sets them; no caller reads them. */
    static const u8 live_regs[] = {2, 3, 16, 17, 18, 19, 20, 21, 22, 23, 28, 30};
    int reg = -1;
    for (unsigned i = 0; i < sizeof live_regs && reg < 0; i++) {
        int k = live_regs[i];
        if (c->r[k] != check_ee.r[k] || c->r_hi[k] != check_ee.r_hi[k]) reg = k;
    }
    for (int k = 20; k < 32 && reg < 0; k++) if (memcmp(&c->f[k], &check_ee.f[k], 4)) reg = 32 + k;
    if (!found && reg < 0) return;
    if (ck.bad[loop]++) return;
    char *o = ck.first[loop];
    size_t size = sizeof ck.first[loop], len = 0;
    len += snprintf(o + len, size - len, "frame %u (split job %llu, worker from iteration %u):", split_frame, st.jobs[loop], mid);
    for (unsigned i = 0; i < found && i < 8 && len < size; i++) {
        char where[96];
        if (at[i][0] >= 0x70000000u) snprintf(where, sizeof where, "scratchpad");
        else slot_of(c->ram, at[i][0], where, sizeof where);
        len += snprintf(o + len, size - len, " %08x-%08x (%s)", at[i][0], at[i][1], where);
    }
    if (found > 8 && len < size) len += snprintf(o + len, size - len, " and more");
    if (found && len < size) {
        u32 a = at[0][0] & ~3u, v[2][4];
        const u8 *src[2] = {a >= 0x70000000u ? c->spr + (a & 0x3FFF) : c->ram + a, a >= 0x70000000u ? shadow_spr + (a & 0x3FFF) : shadow + a};
        for (int k = 0; k < 2; k++) memcpy(v[k], src[k], 16);
        len += snprintf(o + len, size - len, "; at %08x split %08x %08x %08x %08x, serial %08x %08x %08x %08x", a,
                        v[0][0], v[0][1], v[0][2], v[0][3], v[1][0], v[1][1], v[1][2], v[1][3]);
    }
    if (reg >= 0 && len < size)
        snprintf(o + len, size - len, "; register %s%d differs", reg < 32 ? "r" : "f", reg & 31);
}

void split_check_report(FILE *f) {
    if (!check_every) return;
    static const char *const names[2] = {"animation", "skeletons"};
    if (ck.no_memory) fputs("Split check: no memory for the 32 MB copy, not run\n", f);
    for (int k = 0; k < 2; k++)
        if (ck.samples[k] || ck.bad[k])
            fprintf(f, "Split check %s (every %u jobs): %llu compared, %llu differ from the serial run%s%s\n", names[k], check_every,
                    ck.samples[k], ck.bad[k], ck.bad[k] ? "; first: " : "", ck.bad[k] ? ck.first[k] : "");
    if (ck.skipped) fprintf(f, "Split check: %llu samples skipped (the serial run trapped)\n", ck.skipped);
}

int split_run(EE *c, void (*fn)(EE *restrict), int loop) {
    if (!enabled || nested || c != main_cpu) return 0;
    if (!(mid = split_point(c->ram, loop))) return 0;
    main_n = worker_n = 0, worker_failed = 0;
    int sample = check_every && !(++check_jobs % check_every);
    if (sample && !shadow && !(shadow = shadow_alloc())) sample = 0, ck.no_memory = 1;
    EE pre;
    if (sample) memcpy(shadow, c->ram, 32u << 20), memcpy(shadow_spr, c->spr, sizeof shadow_spr), pre = *c;
    job_fn = fn, job_loop = loop;
    split_dirty[0] = split_dirty[1] = 0;
    for (int k = 0; k < 2; k++) memcpy(c->ram + SPLIT_PRIV + (PRIV_AT[k] & 0xFFF), c->ram + PRIV_AT[k], PRIV_SIZE[k]);
    worker = *c;
    worker.r[29] = SPLIT_SP, worker.r_hi[29] = 0;
    worker.io = worker_io, worker.mmio = worker_mmio, worker.syscall = worker_syscall, worker.host_io = 0, worker.trace = NULL;
    main_done = worker_done = 0;
#ifndef __vita__
    worker_serial_wait = 0;
#endif
    active = 1;
    __atomic_add_fetch(&published_job, 1, __ATOMIC_RELEASE);
    wake();
#ifndef __vita__
    if (forced_order == 2)
        while (!__atomic_load_n(&worker_done, __ATOMIC_ACQUIRE) && !__atomic_load_n(&worker_serial_wait, __ATOMIC_ACQUIRE))
            __asm__ volatile("yield");
#endif
    nested = 1;
    fn(c);                                   /* First half here */
    nested = 0;
    __atomic_store_n(&main_done, 1, __ATOMIC_RELEASE);
    u64 t0 = now_us();
    while (!__atomic_load_n(&worker_done, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
    u64 waited = now_us() - t0;
    active = 0;
    st.jobs[loop]++, st.wait_us += waited;
    if (waited > st.wait_worst) st.wait_worst = waited;
    if (worker_failed) ee_trap(c, worker_failed);
    for (int k = 0; k < 2; k++)
        if (split_dirty[k]) memcpy(c->ram + PRIV_AT[k], c->ram + SPLIT_PRIV + (PRIV_AT[k] & 0xFFF), PRIV_SIZE[k]);
    /* Registers match the last iteration, run by the worker; stack and harness pointers belong to core 0. */
    EE keep = *c;
    *c = worker;
    c->r[29] = keep.r[29], c->r_hi[29] = keep.r_hi[29];
    c->io = keep.io, c->mmio = keep.mmio, c->syscall = keep.syscall, c->host_io = keep.host_io, c->trace = keep.trace, c->dma_spin = keep.dma_spin;
    if (sample) check(c, &pre, fn, loop);
    return 1;
}

int split_skip(EE *c) {
    if (!active) return 0;
    int skip = c == &worker ? worker_n++ < mid : main_n++ >= mid;
#ifndef __vita__
    if (!skip && ((c == &worker && forced_delay_us > 0) || (c != &worker && forced_delay_us < 0))) {
        int us = forced_delay_us > 0 ? forced_delay_us : -forced_delay_us;
        struct timespec delay = {0, us * 1000};
        nanosleep(&delay, NULL);
    }
#endif
    return skip;
}

void split_serial(EE *c) {
    if (c != &worker || !active) return;
#ifndef __vita__
    __atomic_store_n(&worker_serial_wait, 1, __ATOMIC_RELEASE);
#endif
    st.serial++;
    while (!__atomic_load_n(&main_done, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
}

void split_report(FILE *f, unsigned long long frames) {
    if (!enabled) { fputs("Drawing split (split.c): disabled, single thread\n", f); return; }
    double per = frames ? 1000.0 * frames : 1;
    unsigned long long w0 = __atomic_load_n(&st.work_us[0], __ATOMIC_RELAXED);
    unsigned long long w1 = __atomic_load_n(&st.work_us[1], __ATOMIC_RELAXED);
    fprintf(f, "Drawing split (split.c, core %d, prio %+d): animation %llu and skeletons %llu jobs; work %.3f + %.3f ms per frame, "
            "core 0 waited %.3f ms per frame (worst %.3f); random-state waits: %llu\n",
            active_core, cfg_prio, st.jobs[0], st.jobs[1], w0 / per, w1 / per, st.wait_us / per, st.wait_worst / 1000.0, st.serial);
    split_check_report(f);
}
