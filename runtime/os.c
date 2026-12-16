/* The Vita runs EE threads as SceFiber contexts (or OS threads, below); the host uses coroutines (only one EE thread runs at a time).
 * Host coroutines have 1 MB stacks and save callee-saved registers instead of waiting on OS semaphores.
 * kernel.c owns scheduling and hands ee_delta over after every switch, including the first turn and restart.
 * The Vita uses SceFiber rather than a raw stack-pointer swap (a malloc stack is outside the thread's registered bounds). */
#include <stdlib.h>
#include <string.h>
#include "kernel.h"

#ifdef __vita__
#include <malloc.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/fiber.h>
#include <psp2/sysmodule.h>

/* EE threads are SceFiber contexts on the game thread (os_fibers, the default): libfiber switches stacks the way the kernel
 * accepts, instead of ~32 µs per switch with two semaphores (vita31 boot.txt: 8.7 switches, 0.28 ms per match frame).
 * The calling thread (fn NULL) is not a fiber: it enters one with sceFiberRun and a fiber gives it back with
 * sceFiberReturnToThread. os_fibers = 0 (debug.txt fibers=0, vita/boot/main.c) or a libfiber that does not load keeps one
 * SceKernel thread per EE thread with a turn semaphore, as before. */
#define STACK (1u << 20)
int os_fibers = 1;
struct OsThread { SceFiber fiber; SceUID turn; int is_fiber; void (*fn)(void *); void *arg; };
static void fiber_entry(SceUInt32 arg, SceUInt32 run) {
    (void)run;
    OsThread *t = (OsThread *)arg;
    t->fn(t->arg);
    kernel_stop("An EE thread returned from its function", 0);
}
static int start(SceSize size, void *arg) {
    (void)size;
    OsThread *t = *(OsThread **)arg;
    sceKernelWaitSema(t->turn, 1, NULL);
    t->fn(t->arg);
    return 0;
}
OsThread *os_thread(void (*fn)(void *), void *arg) {
    static int fibers = -1;            /* decided once, by the first call (the calling thread's) */
    if (fibers < 0) fibers = os_fibers && sceSysmoduleLoadModule(SCE_SYSMODULE_FIBER) >= 0;
    OsThread *t = memalign(8, sizeof *t);
    if (!t) kernel_stop("Out of memory for an EE thread", 0);
    memset(t, 0, sizeof *t);
    t->fn = fn; t->arg = arg;
    if (fibers) {
        if (!fn) return t;
        void *stack = memalign(8, STACK);
        if (!stack) kernel_stop("Out of memory for an EE fiber stack", 0);
        int r = _sceFiberInitializeImpl(&t->fiber, "EE", fiber_entry, (SceUInt32)t, stack, STACK, NULL);
        if (r < 0) kernel_stop("Cannot create an EE fiber", r);
        t->is_fiber = 1;
        return t;
    }
    t->turn = sceKernelCreateSema("EE turn", 0, 0, 1, NULL);
    if (t->turn < 0) kernel_stop("Cannot create an EE turn semaphore", t->turn);
    if (fn) {
        SceUID id = sceKernelCreateThread("EE", start, 0x10000100, STACK, 0, 0x10000, NULL);
        if (id < 0 || sceKernelStartThread(id, sizeof t, &t) < 0) kernel_stop("Cannot start an EE thread", id);
    }
    return t;
}
void os_switch(OsThread *from, OsThread *to) {
    int r;
    if (to->is_fiber) r = from->is_fiber ? sceFiberSwitch(&to->fiber, 0, NULL) : sceFiberRun(&to->fiber, 0, NULL);
    else if (from->is_fiber) r = sceFiberReturnToThread(0, NULL);
    else { sceKernelSignalSema(to->turn, 1); sceKernelWaitSema(from->turn, 1, NULL); return; }
    if (r < 0) kernel_stop("EE fiber switch failed", r);
}
#else
#define STACK (1u << 20)
struct OsThread { void *sp; void (*fn)(void *); void *arg; };

void os_switch_stack(void **save, void *to);
static __attribute__((used, noreturn)) void os_first(OsThread *t) {
    t->fn(t->arg);
    kernel_stop("an EE thread returned from its function", 0);
}

#if defined(__arm__)
/* Saves r4-r11, lr and d8-d15 on the current stack, stores sp in *save, switches to the other stack and restores its set. */
__attribute__((naked)) void os_switch_stack(void **save, void *to) {
    __asm__ volatile("push {r4-r11, lr}\n\tvpush {d8-d15}\n\tmov r2, sp\n\tstr r2, [r0]\n\tmov sp, r1\n\t"
                     "vpop {d8-d15}\n\tpop {r4-r11, pc}\n");
}
/* First turn: the popped pc lands here with the OsThread in r4. */
__attribute__((naked)) static void os_start(void) { __asm__ volatile("mov r0, r4\n\tb os_first\n"); }
enum { FRAME_WORDS = 8 + 16 + 1 };     /* r4-r11, d8-d15, pc */
static void *first_frame(OsThread *t, u8 *top) {
    u32 *sp = (u32 *)(((uintptr_t)top & ~7u) - 8 - FRAME_WORDS * 4);  /* 8-byte aligned once the frame is popped */
    memset(sp, 0, FRAME_WORDS * 4);
    sp[16] = (u32)(uintptr_t)t;                                        /* r4 */
    sp[24] = (u32)(uintptr_t)os_start;                                 /* pc, with the Thumb bit */
    return sp;
}
#elif defined(__aarch64__)
__attribute__((naked)) void os_switch_stack(void **save, void *to) {
    __asm__ volatile("sub sp, sp, #160\n\t"
                     "stp x19, x20, [sp, #0]\n\tstp x21, x22, [sp, #16]\n\tstp x23, x24, [sp, #32]\n\tstp x25, x26, [sp, #48]\n\t"
                     "stp x27, x28, [sp, #64]\n\tstp x29, x30, [sp, #80]\n\tstp d8, d9, [sp, #96]\n\tstp d10, d11, [sp, #112]\n\t"
                     "stp d12, d13, [sp, #128]\n\tstp d14, d15, [sp, #144]\n\tmov x9, sp\n\tstr x9, [x0]\n\tmov sp, x1\n\t"
                     "ldp x19, x20, [sp, #0]\n\tldp x21, x22, [sp, #16]\n\tldp x23, x24, [sp, #32]\n\tldp x25, x26, [sp, #48]\n\t"
                     "ldp x27, x28, [sp, #64]\n\tldp x29, x30, [sp, #80]\n\tldp d8, d9, [sp, #96]\n\tldp d10, d11, [sp, #112]\n\t"
                     "ldp d12, d13, [sp, #128]\n\tldp d14, d15, [sp, #144]\n\tadd sp, sp, #160\n\tret\n");
}
#ifdef __APPLE__
__attribute__((naked)) static void os_start(void) { __asm__ volatile("mov x0, x19\n\tb _os_first\n"); }
#else
__attribute__((naked)) static void os_start(void) { __asm__ volatile("mov x0, x19\n\tb os_first\n"); }
#endif
static void *first_frame(OsThread *t, u8 *top) {
    u64 *sp = (u64 *)(((uintptr_t)top & ~(uintptr_t)15) - 160);
    memset(sp, 0, 160);
    sp[0] = (u64)(uintptr_t)t;                                         /* x19 */
    sp[11] = (u64)(uintptr_t)os_start;                                 /* x30 */
    return sp;
}
#else
#error "os.c: stack switch only for 32-bit ARM (Vita) and arm64 (Mac)"
#endif

OsThread *os_thread(void (*fn)(void *), void *arg) {
    OsThread *t = calloc(1, sizeof *t);
    if (!t) kernel_stop("out of memory for a thread", 0);
    t->fn = fn; t->arg = arg;
    if (fn) {
        u8 *stack = malloc(STACK);
        if (!stack) kernel_stop("out of memory for a thread stack", 0);
        t->sp = first_frame(t, stack + STACK);
    }
    return t;
}

void os_switch(OsThread *from, OsThread *to) { os_switch_stack(&from->sp, to->sp); }
#endif
