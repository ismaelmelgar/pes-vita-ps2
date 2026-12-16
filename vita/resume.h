/* Suspend notifications only publish a generation. Resource owners recover on their own threads. */
#ifndef PES6_VITA_RESUME_H
#define PES6_VITA_RESUME_H
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>

unsigned vita_resume_generation(void);

/* Also handles a backwards clock, and suspension inside a pacing sleep or transition. */
static inline void vita_resume_deadline(SceUInt64 *due, SceUInt64 now, SceUInt64 period, unsigned *generation) {
    unsigned current = vita_resume_generation();
    if (*generation != current || (*due > now && *due - now > period)) *due = now;
    *generation = current;
}

#ifdef VITA_RESUME_IMPLEMENTATION
static unsigned resume_generation;
static int resume_started;
unsigned vita_resume_generation(void) { return __atomic_load_n(&resume_generation, __ATOMIC_ACQUIRE); }
static int resume_callback(int id, int count, int flags, void *arg) {
    (void)id; (void)count; (void)arg;
    if (flags & (SCE_POWER_CB_SYSTEM_RESUME | SCE_POWER_CB_APP_RESUME | SCE_POWER_CB_AFTER_SYSTEM_RESUME))
        __atomic_fetch_add(&resume_generation, 1, __ATOMIC_RELEASE);
    return 0;
}
static int resume_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    SceUID cb = sceKernelCreateCallback("resume", 0, resume_callback, NULL);
    int ok = cb >= 0 && scePowerRegisterCallback(cb) >= 0;
    __atomic_store_n(&resume_started, ok ? 1 : -1, __ATOMIC_RELEASE);
    if (!ok) { if (cb >= 0) sceKernelDeleteCallback(cb); return 0; }
    for (;;) sceKernelDelayThreadCB(1000000);
    return 0;
}
static int vita_resume_start(void) {
    SceUID tid = sceKernelCreateThread("resume", resume_thread, 0x10000100 - 2, 0x2000, 0, 0, NULL);
    if (tid < 0) return 0;
    if (sceKernelStartThread(tid, 0, NULL) < 0) { sceKernelDeleteThread(tid); return 0; }
    while (!__atomic_load_n(&resume_started, __ATOMIC_ACQUIRE)) sceKernelDelayThread(1000);
    return resume_started > 0;
}
#endif
#endif
