/* Profile-driven EE boot harness from the user's ISO with simulated kernel/IOP.
 * Reuses kernel.h, card.c, os.c, and vita/boot/{draw,sound}.c from the shared core;
 * all game-specific addresses come from game_profile.h (generated from profiles/<game>.json).
 * Usage: boot PATH.iso [FRAMES]
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kernel.h"
#include "card.h"
#include "game_profile.h"
#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#else
#include <time.h>
#endif
#ifdef BOOT_GFX
#include "draw.h"
#include "sound.h"
#endif

#ifdef __vita__
static SceUID iso = -1;
#else
static FILE *iso;
#endif
static u8 *ram;
static u32 frames, max_frames = 1400, scene = ~0u, ids = 2, reads, read_bytes, modules;
static int skip;                       /* skipped draw frame when running behind */

enum { P_MEMORY, P_LOGIC, P_DRAW, P_SEND, P_COUNTERS, P_IOP, P_DISC, P_PHASES };
static const char *const PHASES[P_PHASES] = {
    "memory and pad", "logic", "draw", "send", "counters", "simulated IOP (sceSifCallRpc)", "disc reads (in IOP)"
};
static u64 phase_us[P_PHASES], disc_wait_us;
/* The worst core-0 frame of each block (from the end of the pacing in boot_draw_frame to the next frame's start), split by phase,
 * as pes6-vita runtime/boot.c. Snapshots of the running sums. */
enum { F_WAIT = P_PHASES, F_LOG, F_SUMS };
static u64 log_us, log_worst_us, frame_begin, frame_seen[F_SUMS], worst_us, worst_part[F_SUMS];
static u32 worst_frame, worst_scene;
static void frame_sums(u64 *to) { memcpy(to, phase_us, sizeof phase_us); to[F_WAIT] = disc_wait_us, to[F_LOG] = log_us; }
static u64 now_us(void);
static void frame_end(u32 frame, u32 at_scene) {
    if (!kernel_clock_us) return;
    u64 now = now_us(), sums[F_SUMS];
    frame_sums(sums);
    if (frame_begin && now - frame_begin > worst_us) {
        worst_us = now - frame_begin, worst_frame = frame, worst_scene = at_scene;
        for (int k = 0; k < F_SUMS; k++) worst_part[k] = sums[k] - frame_seen[k];
    }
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

static int timed(EE *c, u32 pc, int k) {
    if (!kernel_clock_us || inside[k]) return 0;
    inside[k] = 1;
    u64 t = now_us();
    ee_dispatch(c, pc);
    phase_us[k] += now_us() - t;
    inside[k] = 0;
    return 1;
}

int boot_log = 1;                            /* debug.txt log=0 (BOOT_LOG=0 on the Mac): no timing lines every 150 frames */
static void log_flush(void) {
    u64 t = kernel_clock_us ? now_us() : 0;
    fflush(stdout);
    if (kernel_clock_us) t = now_us() - t, log_us += t, log_worst_us = t > log_worst_us ? t : log_worst_us;
}
void boot_split_report(void);   /* boot_split.c (pes6-vita vita/boot) */
static void times(unsigned n) {
    printf("Main loop phases over %u frames (ms/frame, core 0 wall time):", n);
    for (int k = 0; k < P_PHASES; k++) printf("%s %s %.3f", k ? ";" : "", PHASES[k], phase_us[k] / 1000.0 / n);
    printf("; waiting for async read %.3f\n", disc_wait_us / 1000.0 / n);
    printf("boot.txt writes on core 0 (outside the phases): %.3f ms/frame, worst %.3f\n", log_us / 1000.0 / n, log_worst_us / 1000.0);
    if (worst_us) {
        u64 phases = 0;
        for (int k = P_MEMORY; k <= P_COUNTERS; k++) phases += worst_part[k];
        printf("Worst core-0 frame of these %u: game frame %u (scene %u), %.3f ms: memory %.3f, logic %.3f, draw %.3f, send %.3f, "
               "IOP %.3f (disc %.3f), waiting for a read %.3f, boot.txt %.3f, outside the phases %.3f (sound, other EE threads, kernel)\n",
               n, worst_frame, worst_scene, worst_us / 1000.0, worst_part[P_MEMORY] / 1000.0, worst_part[P_LOGIC] / 1000.0,
               worst_part[P_DRAW] / 1000.0, worst_part[P_SEND] / 1000.0, worst_part[P_IOP] / 1000.0, worst_part[P_DISC] / 1000.0,
               worst_part[F_WAIT] / 1000.0, worst_part[F_LOG] / 1000.0,
               (double)(s64)(worst_us - phases - worst_part[F_LOG]) / 1000.0);
    }
    /* the running sums restart: the frame under way keeps its own share from here */
    disc_wait_us = log_us = log_worst_us = worst_us = 0;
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

/* ---- Read-only ISO 9660 reader ---- */

static int open_iso(const char *path) {
#ifdef __vita__
    iso = sceIoOpen(path, SCE_O_RDONLY, 0);
    return iso >= 0;
#else
    return (iso = fopen(path, "rb")) != NULL;
#endif
}

static int sectors(u32 lsn, u32 n, void *to) {
#ifdef __vita__
    SceOff offset = (SceOff)lsn * 2048;
    if (sceIoLseek(iso, offset, SCE_SEEK_SET) != offset) return 0;
    u8 *p = to;
    for (u32 left = n * 2048; left;) {
        int got = sceIoRead(iso, p, left);
        if (got <= 0) return 0;
        p += got; left -= got;
    }
    return 1;
#else
    return !fseeko(iso, (off_t)lsn * 2048, SEEK_SET) && fread(to, 2048, n, iso) == n;
#endif
}

/* Case-insensitive ISO 9660 lookup (handles both uppercase vanilla and mixed-case rebuilt ISOs). */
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
                while (j < n && toupper((unsigned char)part[j]) == toupper((unsigned char)dir[i + 33 + j])) j++;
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

/* ---- Optional async disc read thread ---- */

static struct { u32 lsn, n, buf, result, end, arg, gp; } job;
static volatile int disc_state;        /* 0 idle, 1 reading, 2 done, 3 failed */
static int disc_async;
static void disc_run(void) { __atomic_store_n(&disc_state, sectors(job.lsn, job.n, mem(job.buf)) ? 2 : 3, __ATOMIC_RELEASE); }

#ifdef __vita__
static SceUID disc_sema;
static int disc_thread(SceSize size, void *arg) { (void)size; (void)arg; for (;;) { sceKernelWaitSema(disc_sema, 1, NULL); disc_run(); } return 0; }
static void disc_wake(void) { sceKernelSignalSema(disc_sema, 1); }
static int disc_start(void) {
    if ((disc_sema = sceKernelCreateSema("disc", 0, 0, 1, NULL)) < 0) return 0;
    for (int core = 3; core >= 2; core--) {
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

/* ---- Simulated IOP RPCs ---- */

static void rpc(EE *c) {
    u64 begin = kernel_clock_us ? now_us() : 0;
    u32 client = (u32)R(4), fno = (u32)R(5), send = (u32)R(7), recv = (u32)R(9), rsize = (u32)R(10), end = (u32)R(11), server = 0;
    for (int i = 0; i < 64; i++) if (servers[i].client == client) server = servers[i].server;
    if (recv && rsize && server != PROF_IOP_PAD0) memset(mem(recv), 0, rsize);
    if (server == PROF_IOP_MULTITAP) { wr(recv, 0x310); wr(recv + 4, fno == 1 || fno == 2); }
    else if (server == PROF_IOP_PAD0 || server == PROF_IOP_PAD1) wr(recv + 12, rd(send) == 18 ? 0x400 : 1);
    else if (server == PROF_IOP_CRI_DTX && rsize) wr(recv, 0x1000 + ids++);
    else if (server == PROF_IOP_AUDIO) {
#ifdef BOOT_GFX
        if (client == PROF_SIF_AUDIO_CLIENT)
            for (u32 i = 0; i + 16 <= (u32)R(8); i += 16) {
                u32 w[4];
                memcpy(w, mem(send + i), 16);
                /* PES5 sends play commands (types 2-9) with w[1] = w[2] = 0, which sfx.c mixes at volume 0;
                 * PES6 fills w[1] = (vol << 16) | pan, w[2] = (transpose << 16) | 1. Use vol 0x7F, centre pan. */
                u32 type = w[0] >> 25 & 15;
                if (type >= 2 && type <= 9 && !w[1] && !w[2]) { w[1] = 0x007f0040u; w[2] = 0x00000001u; }
                sound_command(w);
            }
#endif
        if (rsize) wr(recv, fno == 0x22200027 ? 7 : 1);
    }
    else if (server == PROF_IOP_MCSERV && rsize) card_rpc(ram, fno, send, recv);
    else if (server == PROF_IOP_ALLOC && (fno == 1 || fno == 4)) wr(recv, 0x100000 + ids++ * 0x1000);
    else if (server == PROF_IOP_CD_INIT && rsize) wr(recv, fno == 3 ? 0x14 : fno == 4 ? 0 : 1);
    else if (server == PROF_IOP_CD_READY1 || server == PROF_IOP_CD_READY2) wr(recv, 2);
    else if (server == PROF_IOP_CD_SEARCH) {
        disc_finish(1);
        u32 size, lsn = find(str(send + 36), &size);
        printf("search %s %u\n", str(send + 36), lsn);
        if (lsn) { wr(send, lsn); wr(send + 4, size); wr(recv, 1); }
    } else if (server == PROF_IOP_CD_READ && fno == 1) {
        u32 lsn = rd(send), n = rd(send + 4), buf = rd(send + 8);
#ifdef BOOT_GFX
        boot_draw_sync();
#endif
        if ((buf & 0x1FFFFFF) + n * 2048 > 32u << 20) kernel_stop("read outside EE RAM", lsn);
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
    if (end) kernel_irq(end, rd((u32)R(29)), 0, (u32)R(28));
    if (kernel_clock_us) phase_us[P_IOP] += now_us() - begin;
}

static void finish(const char *why) {
#ifdef BOOT_GFX
    boot_draw_finish();
    sound_finish();
#endif
    printf("done: %s; %u frames, %u vblanks, scene %u, %u reads, %u B\n", why, frames, kernel_vblanks, scene, reads, read_bytes);
    boot_split_report();
    kernel_status();
    fflush(stdout);
    _Exit(0);
}

#ifndef __vita__
/* macOS tools for the parity measures (docs/BOOT.md):
 * BOOT_STATE=FRAME:DIR writes live-ram.bin, live-spr.bin and live-vram.bin at the start of that game frame, a state live-mac runs
 *   (the same scene in boot and live). The GS memory is lists.c's, made visible as lists_vram by tools/boot.py on the Mac only.
 * BOOT_PROFILE=FROM:TO counts the calls of every function from game frame FROM to TO (tools/boot.py BOOT_PROFILE build, compiled
 *   with -finstrument-functions) and writes them to build/boot/boot-calls.txt (or BOOT_PROFILE_OUT): address in the boot executable and calls. */
extern int profile_active;
void profile_write(const char *path);
static void mac_tools(EE *c, u32 frame) {
    static long state = -1, from = -1, to = -1;
    static const char *dir;
    if (state < 0) {
        const char *s = getenv("BOOT_STATE"), *p = getenv("BOOT_PROFILE");
        state = s ? strtol(s, (char **)&dir, 10) : 0;
        if (dir && *dir == ':') dir++;
        if (p) from = strtol(p, (char **)&p, 10), to = *p == ':' ? strtol(p + 1, NULL, 10) : from;
    }
    if (from >= 0 && frame == (u32)from) profile_active = 1;
    if (from >= 0 && frame == (u32)to + 1) profile_active = 0, profile_write(getenv("BOOT_PROFILE_OUT") ? getenv("BOOT_PROFILE_OUT") : "build/boot/boot-calls.txt"), from = -1;
    if (state <= 0 || frame != (u32)state) return;
#ifdef BOOT_GFX
    extern unsigned char lists_vram[4 << 20];
    boot_draw_sync();
#endif
    char path[1024];
    struct { const char *name; const void *data; size_t size; } parts[] = {
        {"live-ram.bin", ram, 32u << 20}, {"live-spr.bin", c->spr, 0x4000},
#ifdef BOOT_GFX
        {"live-vram.bin", lists_vram, 4u << 20},
#endif
    };
    for (unsigned i = 0; i < sizeof parts / sizeof *parts; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, parts[i].name);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(parts[i].data, 1, parts[i].size, f) != parts[i].size) kernel_stop("BOOT_STATE: cannot write", i);
        fclose(f);
    }
    printf("state written at frame %u to %s\n", frame, dir);
}
#endif

int boot_hook(EE *c, u32 pc) {
    u32 v = 0;
    switch (pc) {
    case PROF_HOOK_SIF_INIT_RPC:
    case PROF_HOOK_SIF_CHECK_STAT_RPC:
    case PROF_HOOK_SIF_SYNC_IOP:
    case PROF_HOOK_SIF_RPC_OTHER1:
    case PROF_HOOK_SIF_RPC_OTHER2:
    case PROF_HOOK_PRINTF_STUB:
        v = pc == PROF_HOOK_SIF_SYNC_IOP;
        break;
    case PROF_HOOK_SIF_BIND_RPC:
        for (int i = 0; i < 64; i++)
            if (!servers[i].client || servers[i].client == (u32)R(4)) { servers[i].client = (u32)R(4); servers[i].server = (u32)R(5); break; }
        wr((u32)R(4) + 0x24, PROF_IOP_FAKE_SERVER);
        break;
    case PROF_HOOK_SIF_CALL_RPC: rpc(c); break;
    case PROF_HOOK_SIF_LOAD_MODULE:
        printf("iop %s\n", str((u32)R(4)));
        v = ++modules;
        break;
#ifdef PROF_HOOK_SIF_LOAD_MODULE_BUFFER
    case PROF_HOOK_SIF_LOAD_MODULE_BUFFER:
        printf("iop buffer %08x\n", (u32)R(4));
        v = ++modules;
        break;
#endif
    case PROF_HOOK_SIF_REBOOT_IOP: printf("iop reboot %s\n", str((u32)R(4))); v = 1; break;
    case PROF_HOOK_PAD_GET_STATE: v = !(u32)R(4) && !(u32)R(5) ? 6 : 0; break;
    case PROF_HOOK_PAD_READ: {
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
    case PROF_HOOK_VIDEO_BOOT_SKIP:
        /* Skip intro video playback while preserving the arena preparation step. */
        ee_dispatch(c, PROF_ENTRY_VIDEO_ARENA_PREP);
        v = (u32)R(2);
        break;
    case PROF_HOOK_KERNEL_WORD_WRITE: {
        u32 a = (u32)R(4), x = (u32)R(5);
        memcpy(ee_ptr(c, a), &x, 4);
        if (a - 0x10000000u < 0x4000000u || a - 0xB0000000u < 0x4000000u) kernel_write(c, a);
        return 1;
    }
    case PROF_HOOK_DELAY_THREAD: ee_w32sx(c, 2, 0); kernel_delay(); return 1;
    case PROF_HOOK_MODULE_LOAD: printf("module %u\n", (u32)R(4)); return 0;
    case PROF_HOOK_STEP2_DRAW:
    case PROF_HOOK_STEP3_SEND:
        if (skip) break;
#ifdef BOOT_GFX
        if (pc == PROF_HOOK_STEP2_DRAW && !inside[P_DRAW]) boot_draw_before();
#endif
        return timed(c, pc, pc == PROF_HOOK_STEP2_DRAW ? P_DRAW : P_SEND);
    case PROF_HOOK_STEP1_SCENE: return timed(c, pc, P_LOGIC);
    case PROF_HOOK_STEP4_COUNTERS: return timed(c, pc, P_COUNTERS);
    case PROF_HOOK_DMA_RELEASE_BUF:
#ifdef BOOT_GFX
        boot_draw_release((u32)R(4));
#endif
        return 0;
    case PROF_HOOK_STEP0_FRAME:
        if (inside[P_MEMORY]) return 0;
        frame_end(frames, rd(PROF_SCENE));
#ifdef BOOT_GFX
        skip = boot_draw_frame(ram, frames, rd(PROF_SCENE));
        frame_start();
        sound_frame(ram);
#else
        frame_start();
#endif
#ifndef __vita__
        mac_tools(c, frames);
#endif
        if (++frames > max_frames) finish("frame limit reached");
        wr(PROF_PAD_READY, 6);
        ram[PROF_PAD_INIT_FLAG] |= 1;
        if (!rd(PROF_ATTRACT)) wr(PROF_ATTRACT, 1);
        if (rd(PROF_SCENE) != scene) printf("scene %u frame %u\n", scene = rd(PROF_SCENE), frames);
        if (boot_log && kernel_clock_us && !(frames % 150)) times(150);
#ifdef __vita__
        /* boot.txt is on ux0: each write from core 0 costs ms (pes6-vita c2ae122); now one a second (kernel_stop and the exit
         * still flush). */
        if (!(frames % 50)) log_flush();
#else
        fflush(stdout);
#endif
        return timed(c, pc, P_MEMORY);
    default: return 0;
    }
    ee_w32sx(c, 2, (s64)(s32)v);
    return 1;
}

static void start(EE *c) {
    ee_w32sx(c, 28, PROF_START_GP);
    ee_w32sx(c, 4, PROF_START_GP);
    ee_w32sx(c, 5, PROF_START_STACK);
    ee_w32sx(c, 6, PROF_START_STACK_SIZE);
    ee_w32sx(c, 7, PROF_START_ARGS);
    ee_w32sx(c, 8, PROF_START_ROOT_FUNC);
    ee_w32sx(c, 3, 0x3C);
    c->syscall(c);                                                     /* SetupThread */
    ee_w32sx(c, 29, R(2));
    ee_w32sx(c, 4, PROF_START_HEAP);
    ee_w32sx(c, 5, PROF_START_HEAP_SIZE);
    ee_w32sx(c, 3, 0x3D);
    c->syscall(c);                                                     /* SetupHeap */
    ee_dispatch(c, PROF_START_CRT_INIT1);
    ee_w32sx(c, 4, 0);
    ee_dispatch(c, PROF_START_CRT_INIT2);
    EE_EI(c);
    ee_w32sx(c, 4, rd(PROF_START_ARGS));
    ee_w32sx(c, 5, PROF_START_ARGS + 4u);
    ee_dispatch(c, PROF_START_MAIN);
    kernel_stop("main returned", (u32)R(2));
}

/* hz=60 (debug.txt on the Vita, BOOT_HZ=60 on the Mac), as pes6-vita e73f087: the game's frames-per-second table {NTSC 60, PAL 50}
 * (PES5 0x38F308, PES6 0x3C54C0), indexed by the 50/60 Hz setting (PES5 0x4EAA60, PES6 0x529AA8), gives 60 for PAL too; the video
 * stays PAL and the patched draw.c paces by the same table. */
#define FPS_TABLE 0x38F308u
unsigned boot_hz = 50;

#ifdef __vita__
int boot_main(int argc, char **argv) {
#else
int main(int argc, char **argv) {
#endif
    if (argc < 2) { fprintf(stderr, "usage: %s PATH.iso [FRAMES]\n", argv[0]); return 2; }
    if (argc > 2) max_frames = (u32)atoi(argv[2]);
    u32 size, lsn;
    u8 *elf;
    if (!open_iso(argv[1]) || !(lsn = find("\\" PROF_ELF ";1", &size))) {
        fprintf(stderr, "%s: expected ISO containing %s\n", argv[1], PROF_ELF);
        return 1;
    }
    ram = calloc(32 << 20, 1);
    elf = malloc(size + 2047);
    if (!ram || !elf) return 3;
    if (!sectors(lsn, (size + 2047) / 2048, elf)) return 1;
    u32 phoff, entry; u16 phnum;
    memcpy(&entry, elf + 24, 4); memcpy(&phoff, elf + 28, 4); memcpy(&phnum, elf + 44, 2);
    for (u32 i = 0; i < phnum; i++) {
        u32 h[5];
        memcpy(h, elf + phoff + 32 * i, sizeof h);
        if (h[4] && h[1] + h[4] <= size && h[2] + h[4] <= 32u << 20) memcpy(ram + h[2], elf + h[1], h[4]);
    }
    free(elf);
    if (entry != PROF_ENTRY) { fprintf(stderr, "unexpected ELF entry %08x (expected %08x)\n", entry, PROF_ENTRY); return 4; }
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
#ifdef __vita__
    card_root = "ux0:data/" PROF_GAME "vita";
#else
    card_root = getenv("BOOT_CARD");
    if (getenv("BOOT_HZ")) boot_hz = atoi(getenv("BOOT_HZ")) == 60 ? 60 : 50;
    if (getenv("BOOT_LOG")) boot_log = atoi(getenv("BOOT_LOG"));
#ifdef BOOT_GFX
    if (getenv("BOOT_VOZ")) sound_voz = atoi(getenv("BOOT_VOZ"));   /* BOOT_VOZ=0: only the effects in BOOT_WAV */
#endif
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
#endif
#ifdef BOOT_GFX
    sound_init(argv[1], sound_sfx, sound_voz);
#endif
    kernel_run(ram, start);
}
