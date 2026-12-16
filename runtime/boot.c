/* PES6 boot translated to C from the ELF entry, using the user's ISO and an IOP with fixed replies. Same
 * protocol as tools/boot_trace.py (--press): compared by tools/boot.py. Usage: boot RUTA.iso [FRAMES] */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include "kernel.h"
#include "card.h"
#ifdef __vita__
#include "../vita/resume_io.h"
#include <psp2/kernel/processmgr.h>
#else
#include <time.h>
#endif
#ifdef BOOT_GFX
#include "../vita/boot/draw.h"
#include "../vita/boot/sound.h"
#include "../vita/live/transition.h"
#endif

#define FRAME 0x153E20u                /* Main-loop step that reads the controller */
#define SCENE 0x510FD0u
#define ATTRACT 0x3E983Cu              /* With 0, the title plays a video first */
#define FAKE_SERVER 0xF0000u

#ifdef __vita__
static VitaReadFile iso = {.fd = -1};
#else
static FILE *iso;
#endif
static u8 *ram;
static u32 frames, max_frames = 1400, scene = ~0u, ids = 2, reads, read_bytes, modules;
static int skip;                       /* Undrawn frame: Vita is running late (boot_draw_frame) */

/* Wall time per main-loop phase, as in live.txt (with kernel_clock_us: on Vita, or BOOT_TIMES on the Mac).
 * Includes work by other EE threads while the phase waits; kernel_times provides the per-thread breakdown. */
enum { P_MEMORY, P_LOGIC, P_DRAW, P_SEND, P_COUNTERS, P_IOP, P_DISC, P_PHASES };
static const char *const PHASES[P_PHASES] = {"memoria y mando (0x153E20)", "logic (0x17A3C0)", "draw (0x120E80)",
    "send (0x1210E0)", "counters (0x120450)", "simulated IOP (sceSifCallRpc)", "disc reads (within IOP)"};
static u64 phase_us[P_PHASES], disc_wait_us;
/* The worst core-0 frames of each block (from the end of the pacing in boot_draw_frame to the next frame's start), split by phase:
 * on the Vita the main menu had frames of 700 ms outside every phase. Snapshots of running totals, taken at each frame's start
 * and end: a few dozen loads per frame. F_HELD: frames presented by the setup pauses, inside the logic. */
enum { F_WAIT = P_PHASES, F_LOG, F_HELD, F_COLLECT, F_COPY_WAIT, F_COPY_BYTES, F_COPY_BLOCKS, F_IRQ, F_SWITCH, F_SWITCHES, F_READS,
       F_READ_BYTES, F_HANDLER, F_SUMS = F_HANDLER + KERNEL_IRQ_STATS };
#define WORST 8                        /* frames kept per block, worst first */
typedef struct { u64 us, part[F_SUMS]; u32 frame, scene, sends, bytes, skipped; } Worst;
static Worst worst[WORST];
static u64 log_us, log_worst_us, frame_begin, frame_seen[F_SUMS];
static void frame_sums(u64 *to) {
    memcpy(to, phase_us, sizeof phase_us); to[F_WAIT] = disc_wait_us, to[F_LOG] = log_us;
#ifdef BOOT_GFX
    to[F_HELD] = transition_held_us;
    BootDrawCounts d;
    boot_draw_counts(&d);
    to[F_COLLECT] = d.collect_us, to[F_COPY_WAIT] = d.copy_wait_us, to[F_COPY_BYTES] = d.copy_bytes, to[F_COPY_BLOCKS] = d.copy_blocks;
#else
    to[F_HELD] = to[F_COLLECT] = to[F_COPY_WAIT] = to[F_COPY_BYTES] = to[F_COPY_BLOCKS] = 0;
#endif
    to[F_IRQ] = kernel_irq_us, to[F_SWITCH] = kernel_switch_us, to[F_SWITCHES] = kernel_switches;
    to[F_READS] = reads, to[F_READ_BYTES] = read_bytes;
    for (int k = 0; k < KERNEL_IRQ_STATS; k++) to[F_HANDLER + k] = kernel_irq_stats[k].n;
}
static u64 now_us(void);
static void frame_end(u32 frame, u32 at_scene) {
    if (!kernel_clock_us || !frame_begin) return;
    u64 us = now_us() - frame_begin;
    if (us <= worst[WORST - 1].us) return;
    int k = WORST - 1;
    for (; k > 0 && us > worst[k - 1].us; k--) worst[k] = worst[k - 1];
    Worst *w = worst + k;
    u64 sums[F_SUMS];
    frame_sums(sums);
    w->us = us, w->frame = frame, w->scene = at_scene, w->skipped = skip, w->sends = w->bytes = 0;
    for (int i = 0; i < F_SUMS; i++) w->part[i] = sums[i] - frame_seen[i];
#ifdef BOOT_GFX
    BootDrawCounts d;
    boot_draw_counts(&d);
    w->sends = d.sends, w->bytes = d.bytes;
#endif
}
static void frame_start(void) { if (kernel_clock_us) frame_begin = now_us(), frame_sums(frame_seen); }
static u8 inside[P_PHASES];
static u64 now_us(void) {
#ifdef __vita__
    return sceKernelGetProcessTimeWide();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000 + (u64)t.tv_nsec / 1000;
#endif
}
/* Run the whole function through its hook (which reenters without timing) and record its time. 0 without a
 * clock. */
static int timed(EE *c, u32 pc, int k) {
    if (!kernel_clock_us || inside[k]) return 0;
    inside[k] = 1;
    u64 t = now_us();
    ee_dispatch(c, pc);
    phase_us[k] += now_us() - t;
    inside[k] = 0;
    return 1;
}
static void log_flush(void) {
    u64 t = kernel_clock_us ? now_us() : 0;
    fflush(stdout);
    if (kernel_clock_us) t = now_us() - t, log_us += t, log_worst_us = t > log_worst_us ? t : log_worst_us;
}
/* The per-event costs behind the kernel lines of boot.txt: each interrupt delivery reads the clock twice and copies the EE
 * context twice (kernel.c, deliver), each thread switch reads it four times. Measured once, at start. */
static void calibrate(void) {
    static EE from, to;
    u64 t = now_us(), sink = 0;
    for (int i = 0; i < 10000; i++) sink += now_us();
    u64 reads = now_us() - t;
    t = now_us();
    for (int i = 0; i < 10000; i++) { from.r[1] = (u32)i; to = from; __asm__ volatile("" : : "r"(&to) : "memory"); }
    u64 copies = now_us() - t;
    printf("Kernel event costs on this machine: clock read %.3f us, EE context copy (%u bytes) %.3f us (%llu)\n",
           reads / 10000.0, (unsigned)sizeof(EE), copies / 10000.0, (unsigned long long)(sink & 1));
}
void boot_split_report(void);   /* vita/boot/boot_split.c */
static void times(unsigned n) {
    printf("Main-loop phases over %u frames (ms per frame, core-0 wall time):", n);
    for (int k = 0; k < P_PHASES; k++) printf("%s %s %.3f", k ? ";" : "", PHASES[k], phase_us[k] / 1000.0 / n);
    printf("; waiting for a read on another thread %.3f\n", disc_wait_us / 1000.0 / n);
    printf("boot.txt writes on core 0 (outside the phases): %.3f ms/frame, worst %.3f\n", log_us / 1000.0 / n, log_worst_us / 1000.0);
    for (int k = 0; k < WORST && worst[k].us; k++) {
        const Worst *w = worst + k;
        const u64 *f = w->part;
        u64 phases = 0;
        for (int i = P_MEMORY; i <= P_COUNTERS; i++) phases += f[i];
        if (!k)    /* the line earlier boot.txt files had */
            printf("Worst core-0 frame of these %u: game frame %u (scene %u), %.3f ms: memory %.3f, logic %.3f, draw %.3f, send %.3f, "
                   "IOP %.3f (disc %.3f), waiting for a read %.3f, boot.txt %.3f, outside the phases %.3f (sound, other EE threads, kernel); "
                   "of the logic, %.3f held in setup pauses (pausas=)\n",
                   n, w->frame, w->scene, w->us / 1000.0, f[P_MEMORY] / 1000.0, f[P_LOGIC] / 1000.0, f[P_DRAW] / 1000.0,
                   f[P_SEND] / 1000.0, f[P_IOP] / 1000.0, f[P_DISC] / 1000.0, f[F_WAIT] / 1000.0, f[F_LOG] / 1000.0,
                   (double)(s64)(w->us - phases - f[F_LOG]) / 1000.0, f[F_HELD] / 1000.0);
        printf("Slow frame %d/%d: game frame %u (scene %u%s), %.3f ms: memory %.3f, logic %.3f (%.3f held in setup pauses), draw %.3f "
               "(DMA collection %.3f, %u sends, %u bytes), send %.3f, counters %.3f, IOP %.3f (disc %.3f, %llu reads, %llu bytes), "
               "waiting for a read %.3f, boot.txt %.3f, outside the phases %.3f; inside all of these: copy waits %.3f, copies queued "
               "%llu bytes in %llu blocks, interrupts %.3f (handler/deliveries:",
               k + 1, WORST, w->frame, w->scene, w->skipped ? ", not drawn" : "", w->us / 1000.0, f[P_MEMORY] / 1000.0,
               f[P_LOGIC] / 1000.0, f[F_HELD] / 1000.0, f[P_DRAW] / 1000.0, f[F_COLLECT] / 1000.0, w->sends, w->bytes,
               f[P_SEND] / 1000.0, f[P_COUNTERS] / 1000.0, f[P_IOP] / 1000.0, f[P_DISC] / 1000.0, (unsigned long long)f[F_READS],
               (unsigned long long)f[F_READ_BYTES], f[F_WAIT] / 1000.0, f[F_LOG] / 1000.0,
               (double)(s64)(w->us - phases - f[F_LOG]) / 1000.0, f[F_COPY_WAIT] / 1000.0, (unsigned long long)f[F_COPY_BYTES],
               (unsigned long long)f[F_COPY_BLOCKS], f[F_IRQ] / 1000.0);
        for (int i = 0; i < KERNEL_IRQ_STATS; i++)
            if (f[F_HANDLER + i]) printf(" %06x/%llu", kernel_irq_stats[i].func, (unsigned long long)f[F_HANDLER + i]);
        printf("), thread switches %.3f (%llu)", f[F_SWITCH] / 1000.0, (unsigned long long)f[F_SWITCHES]);
#ifdef BOOT_GFX
        char note[256];
        if (boot_draw_frame_note(w->frame, note, sizeof note)) printf("; drawing side: %s", note);
#endif
        printf("\n");
    }
    /* the running sums restart: the frame under way keeps its own share from here */
    disc_wait_us = log_us = log_worst_us = 0;
    memset(worst, 0, sizeof worst);
    memset(phase_us, 0, sizeof phase_us);
    if (frame_begin) frame_sums(frame_seen);
#ifdef BOOT_GFX
    boot_draw_times(n);
#endif
    kernel_times(n);
    boot_split_report();
}
static struct { u32 client, server; } servers[64];

static u8 *mem(u32 a) { return ram + (a & 0x1FFFFFF); }
static u32 rd(u32 a) { u32 v; memcpy(&v, mem(a), 4); return v; }
static void wr(u32 a, u32 v) { memcpy(mem(a), &v, 4); }
static const char *str(u32 a) { static char s[161]; memcpy(s, mem(a), 160); s[160] = 0; return s; }

/* ---- Read-only ISO 9660 ---- */

static int open_iso(const char *path) {
#ifdef __vita__
    return vita_file_open(&iso, path);
#else
    return (iso = fopen(path, "rb")) != NULL;
#endif
}

static int sectors(u32 lsn, u32 n, void *to) {
#ifdef __vita__
    return vita_file_read(&iso, (SceOff)lsn * 2048, to, n * 2048);
#else
    return !fseeko(iso, (off_t)lsn * 2048, SEEK_SET) && fread(to, 2048, n, iso) == n;
#endif
}

/* Find a path such as «\IOP\SIO2MAN.IRX;1». Return its sector and set *size, or return 0. */
static u32 find(const char *path, u32 *size) {
    u8 pvd[2048], dir[2048];
    if (!sectors(16, 1, pvd) || memcmp(pvd + 1, "CD001", 5)) return 0;
    u32 lsn, len;
    memcpy(&lsn, pvd + 158, 4); memcpy(&len, pvd + 166, 4);
    for (const char *part = path; *part;) {
        while (*part == '\\') part++;
        size_t n = strcspn(part, "\\;");
        u32 found = 0;
        for (u32 at = 0; at < len && !found; at += 2048) {
            if (!sectors(lsn + at / 2048, 1, dir)) return 0;
            for (u32 i = 0; i < 2048 && dir[i] && i + dir[i] <= 2048; i += dir[i]) {
                u32 k = strcspn((char *)dir + i + 33, ";"), m = dir[i + 32];
                if (m < k) k = m;
                if (k != n) continue;
                u32 j = 0;
                while (j < n && toupper(part[j]) == dir[i + 33 + j]) j++;
                if (j == n) { memcpy(&lsn, dir + i + 2, 4); memcpy(&len, dir + i + 10, 4); found = 1; break; }
            }
        }
        if (!found) return 0;
        part += n;
        if (*part == ';') break;
    }
    *size = len;
    return lsn;
}

/* ---- Reads on another thread, as on the IOP: the game continues and completion is delivered when finished
 * (kernel_poll). One at a time, in order; an immediate disc user waits for the pending read first. On the Mac,
 * only with BOOT_DISC_ASYNC: reads are immediate by default to keep two runs identical. ---- */

static struct { u32 lsn, n, buf, result, end, arg, gp; } job;
static volatile int disc_state;        /* 0 libre, 1 leyendo, 2 hecha, 3 fallida */
static int disc_async;
static void disc_run(void) { __atomic_store_n(&disc_state, sectors(job.lsn, job.n, mem(job.buf)) ? 2 : 3, __ATOMIC_RELEASE); }
#ifdef __vita__
static SceUID disc_sema;
static int disc_thread(SceSize size, void *arg) { (void)size; (void)arg; for (;;) { sceKernelWaitSema(disc_sema, 1, NULL); disc_run(); } return 0; }
static void disc_wake(void) { sceKernelSignalSema(disc_sema, 1); }
static int disc_start(void) {
    if ((disc_sema = sceKernelCreateSema("disc", 0, 0, 1, NULL)) < 0) return 0;
    for (int core = 3; core >= 2; core--) {           /* Core 3 with CapUnlocker; otherwise core 2, shared with copies */
        SceUID t = sceKernelCreateThread("disc", disc_thread, 0x10000100, 0x4000, 0, 0x10000 << core, NULL);
        if (t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0) return 1;
        if (t >= 0) sceKernelDeleteThread(t);
    }
    return 0;
}
#else
#include <pthread.h>
static pthread_mutex_t disc_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t disc_cond = PTHREAD_COND_INITIALIZER;
static int disc_posted;
static void *disc_thread(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&disc_lock);
        while (!disc_posted) pthread_cond_wait(&disc_cond, &disc_lock);
        disc_posted = 0;
        pthread_mutex_unlock(&disc_lock);
        disc_run();
    }
    return NULL;
}
static void disc_wake(void) { pthread_mutex_lock(&disc_lock); disc_posted = 1; pthread_cond_signal(&disc_cond); pthread_mutex_unlock(&disc_lock); }
static int disc_start(void) { pthread_t t; return !pthread_create(&t, NULL, disc_thread, NULL); }
#endif

/* Deliver a completed read: bytes read and completion notice. With wait, wait for completion. */
static void disc_finish(int wait) {
    int state = __atomic_load_n(&disc_state, __ATOMIC_ACQUIRE);
    if (!state || (state == 1 && !wait)) return;
    if (state == 1) {
        u64 t = kernel_clock_us ? now_us() : 0;
        while ((state = __atomic_load_n(&disc_state, __ATOMIC_ACQUIRE)) == 1) __asm__ volatile("yield");
        if (kernel_clock_us) disc_wait_us += now_us() - t;
    }
    if (state == 3) kernel_stop("read outside ISO", job.lsn);
    disc_state = 0;
    wr(job.result, job.n * 2048);
    kernel_irq(job.end, job.arg, 0, job.gp);
}

/* The file threads' idle loop: 0x1812D0 (lowest priority, never blocks) wakes 0x17FEF0 through semaphore 2, which wakes
 * 0x180120 through semaphore 1, which wakes whoever waits on semaphore 0 (semaphores at 0x519E48), and both wait again.
 * With no job in channels 1-4 of Pes6File_Channels (0x519E20), nobody else on semaphore 0 and only those two waiting,
 * nothing changes until an interrupt; while a card operation keeps the game waiting this took ~13,700 thread switches
 * per vblank (docs/MEMORY_CARD.md). */
static int file_idle(u32 func) {
    if (func != 0x1812D0) return 0;
    for (u32 ch = 1; ch < 5; ch++) if (rd(0x519E20 + 8 * ch)) return 0;
    return !kernel_sema_waiters(rd(0x519E48)) && kernel_sema_waiters(rd(0x519E4C)) == 1 && kernel_sema_waiters(rd(0x519E50)) == 1;
}

/* ---- IOP: replies from boot_trace.py ---- */

static void rpc(EE *c) {
    u64 begin = kernel_clock_us ? now_us() : 0;
    u32 client = (u32)R(4), fno = (u32)R(5), send = (u32)R(7), recv = (u32)R(9), rsize = (u32)R(10), end = (u32)R(11), server = 0;
    for (int i = 0; i < 64; i++) if (servers[i].client == client) server = servers[i].server;
    if (recv && rsize && server != 0x80000100) memset(mem(recv), 0, rsize);
    if (server == 0x80000900) { wr(recv, 0x310); wr(recv + 4, fno == 1 || fno == 2); }          /* No multitap */
    else if (server == 0x80000100 || server == 0x80000101) wr(recv + 12, rd(send) == 18 ? 0x400 : 1);
    else if (server == 0x90000200 && rsize) wr(recv, 0x1000 + ids++);                           /* CRI DTX: identificador */
    else if (server == 0x770) {                                                                 /* audio.irx: 16-byte commands */
#ifdef BOOT_GFX
        if (client == 0x58C690)
            for (u32 i = 0; i + 16 <= (u32)R(8); i += 16) { u32 w[4]; memcpy(w, mem(send + i), 16); sound_command(w); }
#endif
        if (rsize) wr(recv, fno == 0x22200027 ? 7 : 1);                                         /* 7: efectos listos */
    }
    else if (server == 0x80000400 && rsize) card_rpc(ram, fno, send, recv);                      /* memory card (runtime/card.c) */
    else if (server == 0x80000003 && (fno == 1 || fno == 4)) wr(recv, 0x100000 + ids++ * 0x1000);
    else if (server == 0x80000593 && rsize) wr(recv, fno == 3 ? 0x14 : fno == 4 ? 0 : 1);
    else if (server == 0x8000059A || server == 0x8000059C) wr(recv, 2);                        /* disco listo */
    else if (server == 0x80000597) {                                                            /* sceCdSearchFile */
        disc_finish(1);
        u32 size, lsn = find(str(send + 36), &size);
        printf("search %s %u\n", str(send + 36), lsn);
        if (lsn) { wr(send, lsn); wr(send + 4, size); wr(recv, 1); }
    } else if (server == 0x80000595 && fno == 1) {                                              /* sceCdRead */
        u32 lsn = rd(send), n = rd(send + 4), buf = rd(send + 8);
#ifdef BOOT_GFX
        boot_draw_sync();                                                                       /* The destination may be a partially copied submission */
#endif
        if ((buf & 0x1FFFFFF) + n * 2048 > 32u << 20) kernel_stop("read outside RAM", lsn);
        printf("read %u %u\n", lsn, n);
        reads++; read_bytes += n * 2048;
        if (disc_async && end) {
            disc_finish(1);
            job.lsn = lsn, job.n = n, job.buf = buf, job.result = rd(send + 20), job.end = end, job.arg = rd((u32)R(29)), job.gp = (u32)R(28);
            disc_state = 1;
            disc_wake();
            if (kernel_clock_us) phase_us[P_IOP] += now_us() - begin;
            return;
        }
        u64 t = kernel_clock_us ? now_us() : 0;
        if ((buf & 0x1FFFFFF) + n * 2048 > 32u << 20 || !sectors(lsn, n, mem(buf))) kernel_stop("read outside ISO or RAM", lsn);
        if (kernel_clock_us) phase_us[P_DISC] += now_us() - t;
        wr(rd(send + 20), n * 2048);
    }
    if (end) kernel_irq(end, rd((u32)R(29)), 0, (u32)R(28));     /* Completion notice, with its argument on the stack */
    if (kernel_clock_us) phase_us[P_IOP] += now_us() - begin;
}

static void finish(const char *why) {
#ifdef BOOT_GFX
    boot_draw_finish();
    sound_finish();
#endif
    printf("end: %s; %u laps, %u vblanks, scene %u, %u reads, %u B\n", why, frames, kernel_vblanks, scene, reads, read_bytes);
    boot_split_report();
    kernel_status();
    fflush(stdout);
    if (kernel_log_sync) kernel_log_sync();
    _Exit(0);
}

/* hz=60 (debug.txt on the Vita, BOOT_HZ=60 on the Mac): the game's frames-per-second table 0x3C54C0 = {NTSC 60, PAL 50}, indexed
 * by the 50/60 Hz setting 0x529AA8, gives 60 for PAL too. Every user of the table (the match's 0x591BE4, menu timers) then counts
 * time in 60 Hz frames while the video stays PAL (512 lines); the game's own NTSC mode (first menu) draws 448 lines, which
 * lists.c maps to the same 16:9 screen. vita/boot/draw.c paces by the same table. */
#define FPS_TABLE 0x3C54C0u
unsigned boot_hz = 50;

int boot_hook(EE *c, u32 pc) {
    u32 v = 0;
    switch (pc) {
    case 0x108920: case 0x1094A8: case 0x1086A8: case 0x109580: case 0x1094E8: case 0x108048:  /* Remaining libsif functions and printf */
        v = pc == 0x1086A8;
        break;
    case 0x1090C8:                                                     /* sceSifBindRpc */
        for (int i = 0; i < 64; i++)
            if (!servers[i].client || servers[i].client == (u32)R(4)) { servers[i].client = (u32)R(4); servers[i].server = (u32)R(5); break; }
        wr((u32)R(4) + 0x24, FAKE_SERVER);
        break;
    case 0x1092A8: rpc(c); break;                                      /* sceSifCallRpc */
    case 0x10E338: printf("iop %s\n", str((u32)R(4))); v = ++modules; break;   /* _sceSifLoadModule */
    case 0x10EA90: printf("iop reboot %s\n", str((u32)R(4))); v = 1; break;  /* sceSifRebootIop */
    case 0x111F70: v = !(u32)R(4) && !(u32)R(5) ? 6 : 0; break;        /* scePadGetState: DualShock 2 on port 0 */
    case 0x111EF8: {                                                   /* scePadRead: alternating START and X, 4 frames out of every 40 */
        u16 buttons = frames % 40 < 4 ? (frames / 40 % 2 ? 1u << 14 : 1u << 3) : 0;
#ifdef BOOT_GFX
        buttons = boot_buttons(frames, buttons);
#endif
        u8 *p = mem((u32)R(6));
        memset(p, 0, 32);
        p[1] = 0x79; buttons = ~buttons; memcpy(p + 2, &buttons, 2); memset(p + 4, 0x80, 4);
#ifdef __vita__
        boot_analog(p + 4);
#endif
        v = !(u32)R(4) && !(u32)R(5) ? 32 : 0;
        break;
    }
    case 0x2D6860:
        /* The video step also runs 0x1B4570: it prepares resources and selects arena 5 for models. Skipping
         * the entire step leaves the default arena (1, 2 MB); it fills when teams load and subsequent
         * decompression writes to NULL. Skip only the video. */
        ee_dispatch(c, 0x1B4570);
        v = (u32)R(2);
        break;
    case 0x10FC90: {                                                   /* Write a kernel-mode word and return with eret */
        u32 a = (u32)R(4), x = (u32)R(5);
        memcpy(ee_ptr(c, a), &x, 4);
        if (a - 0x10000000u < 0x4000000u || a - 0xB0000000u < 0x4000000u) kernel_write(c, a);
        return 1;
    }
    case 0x1063D8: ee_w32sx(c, 2, 0); kernel_delay(); return 1;                 /* DelayThread: until the next vblank */
    case 0x1FCBE0: printf("module %u\n", (u32)R(4)); return 0;         /* Pes6Module_Load */
    case 0x120E80: case 0x1210E0:                                      /* Drawing and submission: nothing for an undrawn frame */
        if (skip) break;
#ifdef BOOT_GFX
        if (pc == 0x120E80 && !inside[P_DRAW]) boot_draw_before();    /* the last frame's copies, before their sources change */
#endif
        return timed(c, pc, pc == 0x120E80 ? P_DRAW : P_SEND);
    case 0x17A3C0: return timed(c, pc, P_LOGIC);
    case 0x120450: return timed(c, pc, P_COUNTERS);
    case 0x139150:                                                     /* Release a DMA submission buffer */
#ifdef BOOT_GFX
        boot_draw_release((u32)R(4));                                  /* only the copies reading that block */
#endif
        return 0;
    case FRAME:
        if (inside[P_MEMORY]) return 0;
        frame_end(frames, rd(SCENE));
#ifdef BOOT_GFX
        skip = boot_draw_frame(ram, frames, rd(SCENE));
        frame_start();
        sound_frame(ram);
#else
        frame_start();
#endif
        if (++frames > max_frames) finish("lap limit");
        wr(0x50D9C0, 6);                                               /* mando ya configurado (docs/CONTROLS.md) */
        ram[0x3E9838] |= 1;
        if (!rd(ATTRACT)) wr(ATTRACT, 1);
        if (rd(SCENE) != scene) printf("scene %u lap %u\n", scene = rd(SCENE), frames);
        if (kernel_clock_us && !(frames % 150)) times(150);
        /* On the Vita this only hands the text to boot.txt's writer thread (vita/boot/main.c); writing to ux0 from core 0 took
         * 5-10 ms, up to 68, once a second (vita32). */
        log_flush();
        return timed(c, pc, P_MEMORY);
    default: return 0;
    }
    ee_w32sx(c, 2, (s64)(s32)v);
    return 1;
}

/* _start (0x100008): BSS is already zeroed; the rest is its kernel and initialization calls. */
static void start(EE *c) {
    ee_w32sx(c, 28, 0x3EF370);
    ee_w32sx(c, 4, 0x3EF370); ee_w32sx(c, 5, 0x1FF8000); ee_w32sx(c, 6, 0x8000); ee_w32sx(c, 7, 0x3EB380); ee_w32sx(c, 8, 0x100220); ee_w32sx(c, 3, 0x3C);
    c->syscall(c);                                                     /* SetupThread */
    ee_w32sx(c, 29, R(2));
    ee_w32sx(c, 4, 0x1D8A800); ee_w32sx(c, 5, 0x3000); ee_w32sx(c, 3, 0x3D);
    c->syscall(c);                                                     /* SetupHeap */
    ee_dispatch(c, 0x10F6D8);
    ee_w32sx(c, 4, 0);
    ee_dispatch(c, 0x1055E0);
    EE_EI(c);
    ee_w32sx(c, 4, rd(0x3EB380)); ee_w32sx(c, 5, 0x3EB384);
    ee_dispatch(c, 0x1201B0);                                          /* main */
    kernel_stop("main returned", (u32)R(2));
}

#ifdef __vita__
int boot_main(int argc, char **argv) {
#else
int main(int argc, char **argv) {
#endif
    if (argc < 2) { fprintf(stderr, "usage: %s RUTA.iso [FRAMES]\n", argv[0]); return 2; }
    if (argc > 2) max_frames = (u32)atoi(argv[2]);
    u32 size, lsn;
    u8 *elf;
    if (!open_iso(argv[1]) || !(lsn = find("\\SLES_543.62;1", &size))) { fprintf(stderr, "%s: not the PES6 ISO\n", argv[1]); return 1; }
    ram = calloc(32 << 20, 1);
    elf = malloc(size + 2047);
    if (!ram || !elf) return 3;                                     /* Codes for vita/boot/main.c */
    if (!sectors(lsn, (size + 2047) / 2048, elf)) return 1;
    u32 phoff, entry; u16 phnum;
    memcpy(&entry, elf + 24, 4); memcpy(&phoff, elf + 28, 4); memcpy(&phnum, elf + 44, 2);
    for (u32 i = 0; i < phnum; i++) {
        u32 h[5];
        memcpy(h, elf + phoff + 32 * i, sizeof h);                     /* Type, offset, virtual address, physical address, size */
        if (h[4] && h[1] + h[4] <= size && h[2] + h[4] <= 32u << 20) memcpy(ram + h[2], elf + h[1], h[4]);
    }
    free(elf);
    if (entry != 0x100008) { fprintf(stderr, "unexpected entry %08x\n", entry); return 4; }
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
#ifdef __vita__
    card_root = "ux0:data/pes6vita";
#else
    card_root = getenv("BOOT_CARD");                                /* tools/boot.py: build/boot */
    if (getenv("BOOT_HZ")) boot_hz = atoi(getenv("BOOT_HZ")) == 60 ? 60 : 50;
#endif
    if (boot_hz == 60) ram[FPS_TABLE + 1] = 60;
#ifdef BOOT_GFX
    if (!boot_draw_init()) return 5;
#ifdef __vita__
    kernel_clock_us = now_us;
    disc_async = disc_start();
#else
    if (getenv("BOOT_TIMES")) kernel_clock_us = now_us;
    if (getenv("BOOT_DISC_ASYNC")) disc_async = disc_start();
#endif
    kernel_poll = disc_finish;
    if (kernel_clock_us) calibrate();
#endif
#ifdef BOOT_GFX
    sound_init(argv[1], sound_sfx, sound_voz);
#endif
    kernel_idle = file_idle;
    kernel_run(ram, start);
}
