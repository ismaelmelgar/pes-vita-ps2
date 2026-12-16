/* Minimal EE kernel for translated code: threads, semaphores, interrupts and virtual time. */
#ifndef KERNEL_H
#define KERNEL_H
#include "ee.h"

/* System-dependent part (os.c): one system thread per PS2 thread, with only one running. */
typedef struct OsThread OsThread;
OsThread *os_thread(void (*fn)(void *), void *arg);   /* fn NULL: the calling thread. Otherwise starts on its first turn */
void os_switch(OsThread *from, OsThread *to);         /* Yield to `to` and wait to regain execution */

/* Time in instructions, as in the interpreter: tools/boot.py advances it at each instruction and handles
 * interrupts at backward jumps. The translated code only keeps ee_delta = clock - ee_alarm (mod 2^32): a block
 * adds its lines and a backward branch calls kernel_tick once it reaches 0, the same test as clock - alarm >=
 * 0. The clock is ee_alarm + ee_delta (kernel.c). With EE_CLOCK_REG (vita/boot/build.sh) ee_delta lives in r10
 * and every unit is compiled with -ffixed-r10; each EE thread has its own stack and saved registers
 * (runtime/os.c), so kernel.c hands it over at every switch. */
#if defined(EE_CLOCK_REG)
register u32 ee_delta asm("r10");
#else
extern _Thread_local u32 ee_delta;       /* per thread: the split worker keeps its own (vita/boot/boot_split.c) */
#endif
extern u32 ee_alarm;
void kernel_tick(EE *c);
#define EE_TICK(c, n) do { if ((s32)(ee_delta += (n)) >= 0) kernel_tick(c); } while (0)
/* A busy-wait that only an interrupt can end (SPIN in tools/boot.py), at its backward branch before EE_TICK: the whole turns of n
 * lines left before the tick, at once. */
#define EE_SPIN(n) do { if ((s32)ee_delta < 0) ee_delta += ((u32)-(s32)ee_delta + (n) - 1) / (n) * (n); } while (0)
#define EE_DI(c) ((c)->cop0[12] &= ~0x10000u)
#define EE_EI(c) ((c)->cop0[12] |= 0x10000u, ee_alarm += ee_delta, ee_delta = 0)     /* alarm = clock */

void kernel_run(u8 *ram, void (*start)(EE *)) __attribute__((noreturn));
void kernel_write(EE *c, u32 a);                      /* After writing a hardware register */
void kernel_store(EE *c, u32 a, u64 v, unsigned n);   /* ST outside the RAM (runtime/boot.h): stores n bytes of v, then kernel_write */
void kernel_irq(u32 func, u32 a0, u32 a1, u32 gp);    /* Pending call: deliver as soon as interrupts are enabled */
void kernel_delay(void);                              /* Sleep the thread until the next vblank */
void kernel_stop(const char *why, u32 a) __attribute__((noreturn));
void kernel_status(void);
extern u32 kernel_vblanks, kernel_switches;   /* vblanks and EE thread switches since boot */
/* Optional observer before DMA completion: receives its registers still intact. */
extern void (*kernel_dma)(EE *, unsigned, u32, u32, u32, u32, u32);
/* Optional sceSifSetDma observer (EE -> IOP): source in EE RAM, destination in IOP RAM and byte count. */
extern void (*kernel_sif_dma)(EE *, u32 src, u32 dst, u32 size);
/* Optional µs clock (NULL: no timing): wall time per EE thread, in interrupts and thread switches. */
extern u64 (*kernel_clock_us)(void);
void kernel_times(unsigned frames);
/* Running totals since boot, never reset (boot.c's per-frame detail takes differences): real time in interrupt handlers and
 * in thread switches (with kernel_clock_us), and per handler, in order of first delivery, its deliveries and EE instructions. */
extern u64 kernel_irq_us, kernel_switch_us;
typedef struct { u32 func, n, clock; } KernelIrqStat;
#define KERNEL_IRQ_STATS 16
extern KernelIrqStat kernel_irq_stats[KERNEL_IRQ_STATS];
/* Optional: pending external work (reads on another thread). Checked each vblank; with wait = 1, if all
 * threads have waited for more than one vblank, wait for completion instead of advancing time. */
extern void (*kernel_log_sync)(void);                  /* after the last fflush before _Exit: waits until the log is on disk */
extern void (*kernel_poll)(int wait);                   /* Write the average per frame since the previous call and reset */

/* Optional: 1 if the ready thread that starts at func only spins (an idle loop with no work): the time then jumps to the
 * next vblank instead of running it. Each spin costs a thread switch, ~21 µs on the Vita. */
extern int (*kernel_idle)(u32 func);
int kernel_sema_waiters(u32 sema);                    /* threads blocked in WaitSema on it */
int boot_hook(EE *c, u32 pc);                         /* Program hook: 1 if it replaces the game function */
#endif
