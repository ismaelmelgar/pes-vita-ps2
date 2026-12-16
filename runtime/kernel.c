/* Minimal EE kernel. Same replies as tools/boot_trace.py, the interpreter reference. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include "kernel.h"

#define VBLANK 1000000u                /* Instructions between vblanks, as in boot_trace.py: at 80000 the match saw ~15 per frame */
#define IRQ_STACK 0xEC000u             /* PS2 kernel memory, free here */
#define THREADS 64

enum { FREE, STOPPED, READY, SLEEP, SEMA, DELAY };
typedef struct {
    EE ee;
    OsThread *os;
    jmp_buf top;
    u32 func, stack, size, gp, arg, sema;
    int state, prio, order, wakeups, suspended, restart;
    u32 turns, clock;
    u64 us, runs; u32 clock_seen;      /* Wall time with kernel_clock_us, turns and instructions, since kernel_times */
} Thread;

u32 ee_alarm, kernel_vblanks, kernel_switches;
#ifndef EE_CLOCK_REG
_Thread_local u32 ee_delta;
#endif
static u32 delta_handover;             /* ee_delta of the thread that gives up the turn, for the one that takes it (kernel.h) */
static inline u32 clock_now(void) { return ee_alarm + ee_delta; }
static inline void clock_set(u32 v) { ee_delta = v - ee_alarm; }
static inline void alarm_set(u32 a) { ee_delta += ee_alarm - a; ee_alarm = a; }   /* the clock stays */
void (*kernel_dma)(EE *, unsigned, u32, u32, u32, u32, u32);
void (*kernel_sif_dma)(EE *, u32, u32, u32);
u64 (*kernel_clock_us)(void);
void (*kernel_poll)(int wait);
void (*kernel_log_sync)(void);
int (*kernel_idle)(u32 func);
static u64 mark, handoff, irq_us, switch_us, irqs, switches, vblanks_counted;  /* mark: when timing began for the running thread */
static Thread threads[THREADS], *cur;  /* Index is the identifier; 0 is unused */
static struct { int used, count; } semas[256];
static struct { u32 kind, cause, func, arg, gp; } handlers[32];
static struct { u32 func, a0, a1, gp; } queue[64];
static u32 queue_in, queue_out, handler_count, next_vblank, idle, stat, vsync_flag, vsync_csr;
static u32 since;
static int irq, resched, first, last;  /* Queue order: first decreases and last increases, to enter at the front or back */
static u32 irq_function;
/* Per handler: deliveries and EE instructions (no clock reads: on the Vita each one is a system call); kernel.h */
KernelIrqStat kernel_irq_stats[KERNEL_IRQ_STATS];
u64 kernel_irq_us, kernel_switch_us;
#define irq_stats kernel_irq_stats
static u8 *ram, scratch[0x4000], hw[0x10000], gs[0x2000], none[16];

static u32 word(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static void put(u8 *p, u32 v) { memcpy(p, &v, 4); }

void kernel_status(void) {
    static const char *names[] = {"", "stopped", "ready", "sleeping", "semaphore", "waiting"};
    for (int i = 1; i < THREADS; i++) {
        Thread *t = threads + i;
        if (t->state) printf("  thread %d: %08x priority %d, %u turns, %u instructions, %s%s\n", i, t->func, t->prio, t->turns,
                             t->clock + (t == cur ? clock_now() - since : 0), t == cur ? "activo" : names[t->state], t->suspended ? " suspended" : "");
    }
}

void kernel_stop(const char *why, u32 a) {
    printf("STOP: %s %08x; thread %d, ra %08x, %u vblanks\n", why, a, (int)(cur - threads), cur ? (u32)cur->ee.r[31] : 0, kernel_vblanks);
    kernel_status();
    fflush(stdout);
    if (kernel_log_sync) kernel_log_sync();
    _Exit(1);
}
void ee_trap(EE *c, u32 pc) {
    printf("registers: a0 %08x a1 %08x a2 %08x a3 %08x sp %08x gp %08x\n", (u32)c->r[4], (u32)c->r[5],
           (u32)c->r[6], (u32)c->r[7], (u32)c->r[29], (u32)c->r[28]);
#ifndef __vita__
    const char *path = getenv("BOOT_DUMP");
    if (path) {
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(c->ram, 1, 32 << 20, f); fclose(f); }
    }
#endif
    kernel_stop("unknown target or unsupported instruction at", pc);
}

/* ---- interrupciones ---- */

void kernel_irq(u32 func, u32 a0, u32 a1, u32 gp) {
    if (queue_in - queue_out == 64) kernel_stop("too many pending interrupts", func);
    u32 i = queue_in++ % 64;
    queue[i].func = func; queue[i].a0 = a0; queue[i].a1 = a1; queue[i].gp = gp;
    alarm_set(clock_now());
}

static void raise_irq(u32 kind, u32 cause) {
    for (u32 i = 0; i < handler_count; i++)
        if (handlers[i].kind == kind && handlers[i].cause == cause)
            kernel_irq(handlers[i].func, cause, handlers[i].arg, handlers[i].gp);
}

/* Handlers run on the current thread and return its registers intact. */
static void deliver(void) {
    EE *c = &cur->ee, keep = *c;
    irq = 1;
    u64 begin = kernel_clock_us ? kernel_clock_us() : 0;
    while (queue_out != queue_in) {
        u32 i = queue_out++ % 64;
        c->cop0[12] &= ~0x10001u;
        ee_w32sx(c, 4, queue[i].a0); ee_w32sx(c, 5, queue[i].a1); ee_w32sx(c, 28, queue[i].gp); ee_w32sx(c, 29, IRQ_STACK); ee_w32sx(c, 31, 0);
        irq_function = queue[i].func;
        u32 k = 0;
        while (k < 15 && irq_stats[k].func && irq_stats[k].func != irq_function) k++;
        irq_stats[k].func = irq_function, irq_stats[k].n++;
        u32 clock = clock_now();
        ee_dispatch(c, queue[i].func);
        irq_stats[k].clock += clock_now() - clock;
        *c = keep;
        irqs++;
    }
    if (kernel_clock_us) { u64 t = kernel_clock_us() - begin; irq_us += t; kernel_irq_us += t; mark += t; }   /* Does not count toward the thread */
    irq = 0;
    irq_function = 0;
}

/* ---- Hardware: instantaneous DMA (data through the observer), counters and vblank ---- */

static u8 *mmio(EE *c, u32 a) {
    (void)c;
    a &= 0x1FFFFFFF;
    if (a - 0x12000000u < sizeof gs) {
        if (a == 0x12001000) put(gs + 0x1000, 0xA | (kernel_vblanks & 1) << 13);   /* CSR: FINISH, VSINT and field */
        return gs + (a & 0x1FFF);
    }
    if (a - 0x10000000u >= sizeof hw) { memset(none, 0, sizeof none); return none; }
    u32 o = a & 0xFFFF;
    if (o == 0xF000) {                 /* INTC_STAT; a spinning waiter advances vblank */
        if (!(stat & 4)) next_vblank -= VBLANK / 50, alarm_set(clock_now());
        put(hw + o, stat);
    } else if (o == 0xE010) put(hw + o, 0);
    else if (o == 0 || o == 0x800) put(hw + o, clock_now() >> 9 & 0xFFFF);
    return hw + o;
}

void kernel_write(EE *c, u32 a) {
    (void)c;
    a &= 0x1FFFFFFF;
    u32 o = a & 0xFFFF, v = word(hw + o);
    if (a >> 16 != 0x1000) return;
    if (o == 0xF000) { stat &= ~v; return; }
    static const u16 chcr[] = {0x8000, 0x9000, 0xA000, 0xB000, 0xB400, 0xC000, 0xC400, 0xC800, 0xD000, 0xD400};
    int channel = 9;
    while (channel >= 0 && chcr[channel] != o) channel--;
    if (channel >= 0 && v & 0x100) {
        if (kernel_dma) kernel_dma(c, channel, v, word(hw + o + 0x10), word(hw + o + 0x20) & 0xFFFF,
                                   word(hw + o + 0x30), word(hw + o + 0x80) & 0x3FF0);
        put(hw + o, v & ~0x100u);
        raise_irq(1, (u32)channel);
    }
}

void kernel_store(EE *c, u32 a, u64 v, unsigned n) {
    /* Mostly the scratchpad (the match's draw functions): fixed-size copies, no libc memcpy with a variable size. */
    u8 *p = (a >> 28) == 7 ? c->spr + (a & 0x3FFF) : ee_ptr(c, a);
    switch (n) {
    case 1: *p = (u8)v; break;
    case 2: { u16 h = (u16)v; memcpy(p, &h, 2); break; }
    case 4: { u32 w = (u32)v; memcpy(p, &w, 4); break; }
    default: memcpy(p, &v, 8);
    }
    if (a - 0x10000000u < 0x4000000u || a - 0xB0000000u < 0x4000000u) kernel_write(c, a);
}

int kernel_sema_waiters(u32 sema) {
    int n = 0;
    for (Thread *x = threads + 1; x < threads + THREADS; x++) n += x->state == SEMA && x->sema == sema;
    return n;
}

static void wake(Thread *t) { t->state = READY; t->order = ++last; resched = 1; }

static void vblank(void) {
    kernel_vblanks++;
    vblanks_counted++;
    stat |= 0xC;
    if (vsync_flag) put(ee_ptr(&cur->ee, vsync_flag), 1);
    if (vsync_csr) put(ee_ptr(&cur->ee, vsync_csr), 0xA | (kernel_vblanks & 1) << 13);
    vsync_flag = vsync_csr = 0;
    next_vblank = clock_now() + VBLANK;
    for (Thread *t = threads; t < threads + THREADS; t++) if (t->state == DELAY) wake(t);
    raise_irq(0, 2); raise_irq(0, 3);
    if (kernel_poll) kernel_poll(0);
}

/* ---- hilos ---- */

/* Switch to the highest-priority ready thread. If none, advance time to the next vblank. */
static void schedule(void) {
    Thread *me = cur, *best;
    for (;;) {
        resched = 0; best = NULL;
        for (Thread *t = threads + 1; t < threads + THREADS; t++)
            if (t->state == READY && !t->suspended && (!best || t->prio < best->prio || (t->prio == best->prio && t->order < best->order))) best = t;
        /* a game idle loop with nothing to do only spins until an interrupt: as if no thread were ready */
        int spin = best && kernel_idle && queue_in == queue_out && kernel_idle(best->func);
        if (best && !spin) break;
        if (kernel_poll && idle > 1) kernel_poll(1);
        if (++idle > 600 && !spin) kernel_stop("all threads waiting", 0);
        clock_set(next_vblank);
        vblank();
        if (cur->ee.cop0[12] & 0x10000) deliver();
    }
    idle = 0;
    if (best != me) {
        if (me->state == READY) me->order = --first;   /* The preempted thread returns first among its priority */
        me->clock += clock_now() - since; since = clock_now();
        cur = best;
        kernel_switches++;
        best->turns++;
        best->runs++;
        cur->ee.cop0[12] |= 0x10001;
        alarm_set(clock_now());
        if (kernel_clock_us) handoff = kernel_clock_us(), me->us += handoff - mark;
        delta_handover = ee_delta;
        os_switch(me->os, best->os);
        ee_delta = delta_handover;
        if (kernel_clock_us) { mark = kernel_clock_us(); switch_us += mark - handoff; kernel_switch_us += mark - handoff; switches++; }  /* handoff: set by the thread yielding its turn */
    }
    if (me->restart) longjmp(me->top, 1);
}

static void block(int why) {
    if (irq) kernel_stop("blocking inside an interrupt", (u32)why);
    cur->state = why;
    schedule();
}
void kernel_delay(void) { block(DELAY); }

void kernel_times(unsigned frames) {
    if (!kernel_clock_us || !frames) return;
    u64 now = kernel_clock_us();
    cur->us += now - mark, mark = now;
    cur->clock += clock_now() - since, since = clock_now();
    printf("EE threads (ms, turns and thousands of EE instructions per frame):");
    for (int i = 1; i < THREADS; i++) {
        Thread *t = threads + i;
        if (t->us || t->runs) printf(" %d:%06x %.3f/%.1f/%.0f", i, t->func, t->us / 1000.0 / frames, (double)t->runs / frames,
                                     (t->clock - t->clock_seen) / 1000.0 / frames);
        t->us = t->runs = 0, t->clock_seen = t->clock;
    }
    printf("\nKernel: interrupts %.3f ms (%.1f per frame), thread switches %.3f ms (%.1f per frame), %.1f vblanks per frame\n",
           irq_us / 1000.0 / frames, (double)irqs / frames, switch_us / 1000.0 / frames, (double)switches / frames, (double)vblanks_counted / frames);
    printf("Interrupt handlers (deliveries and thousands of EE instructions per frame):");
    static KernelIrqStat shown[KERNEL_IRQ_STATS];   /* the totals at the last report */
    for (int k = 0; k < KERNEL_IRQ_STATS && irq_stats[k].func; k++) {
        if (irq_stats[k].n != shown[k].n)
            printf(" %06x %.1f/%.2f", irq_stats[k].func, (double)(irq_stats[k].n - shown[k].n) / frames,
                   (u32)(irq_stats[k].clock - shown[k].clock) / 1000.0 / frames);
        shown[k] = irq_stats[k];
    }
    printf("\n");
    irq_us = switch_us = irqs = switches = vblanks_counted = 0;
}

void kernel_tick(EE *c) {
    if (irq) return;
    if ((s32)(clock_now() - next_vblank) >= 0) vblank();
    if (c->cop0[12] & 0x10000) deliver();
    alarm_set(queue_in != queue_out && c->cop0[12] & 0x10000 ? clock_now() : next_vblank);
    if (resched) schedule();
}

static void syscall(EE *);
static void start_regs(Thread *t) {
    EE *c = &t->ee;
    memset(c, 0, sizeof *c);
    c->ram = ram; c->spr = scratch; c->io = none; c->mmio = mmio; c->syscall = syscall;
    c->vf[0][3] = 1.0f; c->q = 1.0f;
    c->cop0[12] = 0x10001;             /* Status: EIE e IE */
    ee_w32sx(c, 4, t->arg); ee_w32sx(c, 28, t->gp); ee_w32sx(c, 29, (t->stack + t->size - 0x20) & ~15u);
}

static void thread_main(void *p) {
    Thread *t = p;
    if (kernel_clock_us) { mark = kernel_clock_us(); switch_us += mark - handoff; kernel_switch_us += mark - handoff; switches++; }
    ee_fpu_mode();
    setjmp(t->top);                    /* schedule() returns here when an already finished thread is restarted */
    ee_delta = delta_handover;         /* first turn, or longjmp restored an old r10 */
    t->restart = 0;
    start_regs(t);
    ee_dispatch(&t->ee, t->func);
    block(STOPPED);
}

void kernel_run(u8 *memory, void (*start)(EE *)) {
    ram = memory;
    cur = threads + 1;
    cur->os = os_thread(NULL, NULL);
    cur->state = READY; cur->prio = 1;
    next_vblank = ee_alarm = VBLANK;
    ee_delta = 0 - VBLANK;             /* clock 0 */
    ee_fpu_mode();
    start_regs(cur);
    start(&cur->ee);
    kernel_stop("the main thread finished", 0);
}

/* ---- Kernel calls ---- */

static Thread *thread(u32 id) {
    if (!id) return cur;
    if (id >= THREADS || !threads[id].state) kernel_stop("nonexistent thread", id);
    return threads + id;
}

static void syscall(EE *c) {
    s32 code = (s32)R(3);
    u32 n = code < 0 ? -code : code, a = (u32)R(4), b = (u32)R(5), d = (u32)R(6), v = 0;
    Thread *t;
    u8 *p;
    if (n >= 0x41 && n <= 0x48 && (a >= 256 || !semas[a].used)) {
        printf("syscall %02x, handler %08x, argument %08x\n", n, irq_function, b);
        kernel_stop("nonexistent semaphore", a);
    }
    /* A deleted thread: KE_UNKNOWN_THID, as on the PS2. CRI's shutdown (switching to NTSC) wakes its threads until they exit. */
    if (((n >= 0x21 && n <= 0x2A && n != 0x22 && n != 0x23 && n != 0x24) || (n >= 0x30 && n <= 0x3A && n != 0x32))
        && a && a < THREADS && !threads[a].state) { ee_w32sx(c, 2, -406); return; }
    switch (n) {
    case 0x10: case 0x12: {                                            /* Add{Intc,Dmac}Handler */
        u32 kind = n == 0x12, i = 0;                                   /* The game registers the DMA handler every frame */
        while (i < handler_count && (handlers[i].kind != kind || handlers[i].cause != a || handlers[i].func != b)) i++;
        if (i == 32) kernel_stop("too many handlers", b);
        if (i == handler_count) {
            handlers[i].kind = kind; handlers[i].cause = a; handlers[i].func = b;
            handlers[i].arg = (u32)R(7); handlers[i].gp = (u32)R(28);
            handler_count++;
        }
        v = i + 1;
        break;
    }
    case 0x77:                                                         /* SifSetDma: {origen, destino, bytes, atributos} x b */
        for (u32 i = 0; kernel_sif_dma && i < b; i++) {
            u32 e[3];
            memcpy(e, ee_ptr(c, a + i * 16), sizeof e);
            kernel_sif_dma(c, e[0], e[1], e[2]);
        }
        v = 1;
        break;
    case 0x14: case 0x15: case 0x16: case 0x17: v = 1; break;
    case 0x20:                                                         /* CreateThread */
        for (v = 2; v < THREADS && threads[v].state; v++);
        if (v == THREADS) kernel_stop("too many threads", a);
        t = threads + v; p = ee_ptr(c, a);
        t->func = word(p + 4); t->stack = word(p + 8); t->size = word(p + 12); t->gp = word(p + 16); t->prio = (int)word(p + 20);
        t->wakeups = t->suspended = 0; t->state = STOPPED;
        break;
    case 0x22:                                                         /* StartThread */
        t = thread(a); v = a;
        if (t->state != STOPPED) kernel_stop("thread already running", a);
        if (!t->os) t->os = os_thread(thread_main, t);
        t->arg = b; t->restart = 1;
        wake(t);
        break;
    case 0x21: thread(a)->state = FREE; v = a; break;                  /* DeleteThread */
    case 0x25: thread(a)->state = STOPPED; v = a; break;               /* TerminateThread */
    case 0x23: block(STOPPED); break;                                  /* ExitThread */
    case 0x24: block(FREE); break;                                     /* ExitDeleteThread */
    case 0x29: case 0x2A:                                              /* ChangeThreadPriority */
        t = thread(a); v = (u32)t->prio; t->prio = (int)b; resched = 1;
        break;
    case 0x2B: case 0x2C:                                              /* RotateThreadReadyQueue: move the current thread to the end */
        v = a;
        if (cur->prio == (int)a && !irq) cur->order = ++last, resched = 1;
        break;
    case 0x2F: v = (u32)(cur - threads); break;
    case 0x30: case 0x31:                                              /* ReferThreadStatus */
        t = thread(a);
        v = t == cur ? 1 : t->state == STOPPED ? 0x10 : t->state == READY ? 2 : 4;
        /* SUSPEND, WAITSUSPEND, only while CRI's shutdown (switching to NTSC) waits for its threads to exit (0x37BA28 idle thread,
         * 0x37B9E8 thread 0x15F450, 0x1605C0): it resumes the thread on them. Elsewhere unchanged, so the PAL runs stay identical. */
        if (t->suspended && (v == 2 || v == 4) && (word(ram + 0x37BA28) || word(ram + 0x37B9E8))) v = v == 2 ? 8 : 12;
        if (b) {
            u32 info[] = {v, t->func, t->stack, t->size, t->gp, (u32)t->prio, (u32)t->prio};
            memcpy(ee_ptr(c, b), info, sizeof info);
        }
        break;
    case 0x32:                                                         /* SleepThread */
        if (cur->wakeups) cur->wakeups--;
        else block(SLEEP);
        break;
    case 0x33: case 0x34:                                              /* WakeupThread */
        t = thread(a); v = a;
        if (t->state == SLEEP) wake(t); else t->wakeups++;
        break;
    case 0x35: case 0x36: t = thread(a); v = (u32)t->wakeups; t->wakeups = 0; break;
    case 0x37: case 0x38: thread(a)->suspended = resched = 1; v = a; break;
    case 0x39: case 0x3A: thread(a)->suspended = 0; resched = 1; v = a; break;
    case 0x3C: cur->gp = a; v = b != ~0u ? b + d - 0x100 : 0x1FFF000; break;      /* SetupThread */
    case 0x3D: v = b != ~0u ? a + b : 0x1FD0000; break;                           /* SetupHeap */
    case 0x3E: v = 0x1FD0000; break;                                              /* EndOfHeap */
    case 0x40:                                                         /* CreateSema */
        for (v = 1; v < 256 && semas[v].used; v++);
        if (v == 256) kernel_stop("too many semaphores", a);
        semas[v].used = 1; semas[v].count = (int)word(ee_ptr(c, a) + 8);
        break;
    case 0x41: semas[a].used = 0; v = a; break;
    case 0x42: case 0x43:                                              /* SignalSema */
        t = NULL; v = a;
        for (Thread *x = threads + 1; x < threads + THREADS; x++)
            if (x->state == SEMA && x->sema == a && (!t || x->prio < t->prio)) t = x;
        if (t) wake(t); else semas[a].count++;
        break;
    case 0x44: case 0x45: case 0x46:                                   /* WaitSema, PollSema */
        v = a;
        if (semas[a].count > 0) semas[a].count--;
        else if (n == 0x44) { cur->sema = a; block(SEMA); }
        else v = ~0u;
        break;
    case 0x47: case 0x48: {                                            /* ReferSemaStatus: count and, at +12, waiting threads */
        u32 waiting = 0;
        for (Thread *x = threads + 1; x < threads + THREADS; x++) waiting += x->state == SEMA && x->sema == a;
        p = ee_ptr(c, b); v = a;
        put(p, (u32)semas[a].count); put(p + 12, waiting);
        break;
    }
    case 0x4B: put(ee_ptr(c, a), 0); break;                            /* GetOsdConfigParam */
    case 0x73: vsync_flag = a; vsync_csr = b; break;                   /* SetVSyncFlag */
    case 0x76: case 0x7A: v = ~0u; break;                              /* SifDmaStat, SifGetReg */
    case 0x7F: v = 32 << 20; break;                                    /* GetMemorySize */
    case 0x83: v = d == 0x10F540 ? 0x80010000 : 0x8000FF5C; break;     /* Sony alarm patch: searches the kernel */
    case 0x04: case 0x06: case 0x07: kernel_stop("the game exits or loads another executable", a);
    default: break;                                                    /* Zero, as in boot_trace.py */
    }
    ee_w32sx(c, 2, (s64)(s32)v);
    if (resched && !irq) schedule();
}
