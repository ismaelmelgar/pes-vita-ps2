/* lists.c on its own thread: see lhilos.h. On Vita, core 3 (or 2 without CapUnlocker), one priority level
 * below sound to avoid interrupting it; on the Mac, a pthread. */
#include <string.h>
#include "lhilos.h"
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
typedef SceUID Sem;
static int sem_make(Sem *s, int n) { return (*s = sceKernelCreateSema("lhilos", 0, n, 4, NULL)) >= 0; }
static void sem_wait(Sem *s) { sceKernelWaitSema(*s, 1, NULL); }
static void sem_post(Sem *s) { sceKernelSignalSema(*s, 1); }
static unsigned long long now_us(void) { return sceKernelGetProcessTimeWide(); }
#else
#include <pthread.h>
#include <time.h>
typedef struct { pthread_mutex_t m; pthread_cond_t c; int n; } Sem;
static int sem_make(Sem *s, int n) { s->n = n; return !pthread_mutex_init(&s->m, NULL) && !pthread_cond_init(&s->c, NULL); }
static void sem_wait(Sem *s) { pthread_mutex_lock(&s->m); while (!s->n) pthread_cond_wait(&s->c, &s->m); s->n--; pthread_mutex_unlock(&s->m); }
static void sem_post(Sem *s) { pthread_mutex_lock(&s->m); s->n++; pthread_cond_signal(&s->c); pthread_mutex_unlock(&s->m); }
static unsigned long long now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (unsigned long long)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
#endif

LhStats lh_stats;
Warning lh_warnings[2][WARNINGS];
int lh_core = 1;
static const Scene *(*job)(void *, unsigned);
static Sem in_ready, slot_free, scene_ready;
static void *args[4];
static unsigned puts, gets;
static struct { const Scene *scene; unsigned us; } out[2];

#define ADD(field, v) __atomic_fetch_add(&lh_stats.field, (v), __ATOMIC_RELAXED)

/* Before clearing the fixed buffer (lists_start), wait for drawing to release the previous scene, which may
 * still read it. */
static void before_clear(void) { sem_wait(&slot_free); sem_post(&slot_free); }

static void loop(void) {
    for (unsigned n = 0;; n++) {
        unsigned long long t0 = now_us();
        sem_wait(&in_ready);
        unsigned long long t1 = now_us();
        sem_wait(&slot_free);                   /* The set from two frames ago is no longer being drawn */
        unsigned long long t2 = now_us();
        const Scene *s = job(args[n & 3], n & 1);
        unsigned long long t3 = now_us(), us = t3 - t2;
        out[n & 1].scene = s, out[n & 1].us = (unsigned)us;
        memcpy(lh_warnings[n & 1], lists_warnings, sizeof lists_warnings);
        ADD(frames, 1), ADD(work_us, us), ADD(wait_in_us, t1 - t0), ADD(wait_slot_us, t2 - t1);
        if (us > __atomic_load_n(&lh_stats.worst_us, __ATOMIC_RELAXED)) __atomic_store_n(&lh_stats.worst_us, us, __ATOMIC_RELAXED);
        sem_post(&scene_ready);
    }
}

#ifdef __vita__
static int thread(SceSize size, void *arg) { (void)size; (void)arg; loop(); return 0; }
static int spawn(void) {
    for (int core = 3; core >= 2; core--) {
        SceUID t = sceKernelCreateThread("lists", thread, 0x10000100 + 1, 0x40000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) >= 0) return lh_core = core, 1;
        sceKernelDeleteThread(t);
    }
    return 0;
}
#else
static void *thread(void *arg) {
    (void)arg;
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    loop();
    return NULL;
}
static int spawn(void) { pthread_t t; return !pthread_create(&t, NULL, thread, NULL) && !pthread_detach(t); }
#endif

int lh_start(const Scene *(*run)(void *, unsigned)) {
    if (!(gfx_flags & GFX_POOL) || !sem_make(&in_ready, 0) || !sem_make(&slot_free, 2) || !sem_make(&scene_ready, 0)) return 0;
    job = run;
    lists_before_clear = before_clear;
    if (spawn()) return 1;
    lists_before_clear = 0;
    return 0;
}

void lh_put(void *arg) { args[puts++ & 3] = arg; sem_post(&in_ready); }

const Scene *lh_get(unsigned *slot, unsigned *us) {
    unsigned long long t = now_us();
    sem_wait(&scene_ready);
    ADD(draw_wait_us, now_us() - t);
    unsigned k = gets++ & 1;
    if (slot) *slot = k;
    if (us) *us = out[k].us;
    return out[k].scene;
}

void lh_release(void) { sem_post(&slot_free); }
