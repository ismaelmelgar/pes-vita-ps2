/* Boot from the user's ISO: no saves or exported RAM required. */
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#define VITA_RESUME_IMPLEMENTATION
#include "../resume.h"
#include <vitaGL.h>
#include "../aspect.h"
#include <vitashark.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/reent.h>
#include "debugScreen.h"
#include "../../runtime/ee.h"
#include "../../runtime/kernel.h"
#include "draw.h"
#include "sound.h"
#include "transition.h"

unsigned int _newlib_heap_size_user = 128 << 20;
static u8 axes[4] = {128,128,128,128};
void boot_analog(unsigned char *to) { memcpy(to, axes, 4); }
static const struct { unsigned vita; u16 ds2; } BUTTONS[] = {
    {SCE_CTRL_SELECT, 1 << 0}, {SCE_CTRL_START, 1 << 3}, {SCE_CTRL_UP, 1 << 4}, {SCE_CTRL_RIGHT, 1 << 5}, {SCE_CTRL_DOWN, 1 << 6},
    {SCE_CTRL_LEFT, 1 << 7}, {SCE_CTRL_LTRIGGER, 1 << 10}, {SCE_CTRL_RTRIGGER, 1 << 11}, {SCE_CTRL_TRIANGLE, 1 << 12},
    {SCE_CTRL_CIRCLE, 1 << 13}, {SCE_CTRL_CROSS, 1 << 14}, {SCE_CTRL_SQUARE, 1 << 15}};
/* Controls missing from Vita, on rear-panel quadrants viewed from the front: L2/R2 above, L3/R3 below. */
static const u16 BACK[2][2] = {{1 << 8, 1 << 9}, {1 << 1, 1 << 2}};

unsigned boot_vita_buttons(void) {
    SceCtrlData pad;
    SceTouchData touch;
    u16 down = 0;
    sceCtrlPeekBufferPositive(0, &pad, 1);
    for (unsigned i = 0; i < sizeof BUTTONS / sizeof *BUTTONS; i++)
        if (pad.buttons & BUTTONS[i].vita) down |= BUTTONS[i].ds2;
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &touch, 1) > 0)    /* Rear panel: x 0-1919, y 108-889 */
        for (unsigned i = 0; i < touch.reportNum; i++) down |= BACK[touch.report[i].y >= 499][touch.report[i].x >= 960];
    axes[0] = pad.rx; axes[1] = pad.ry; axes[2] = pad.lx; axes[3] = pad.ly;
    return down;
}


int boot_video_init(void) {
    if (shark_init(NULL) < 0 && shark_init("ur0:data/external/libshacccg.suprx") < 0) return 0;
    vglInitExtended(0, 960, 544, 16 << 20, SCE_GXM_MULTISAMPLE_NONE);
    vglWaitVblankStart(0);
    return 1;
}

/* ux0:data/pes6vita/debug.txt: «sfx=0» and «voz=0» disable effects and commentary/music; «tandas=K» splits
 * match transitions into K-step batches (0: all at once, as before). pausas, copiacola, copiamin=N, publico, lod and lodms
 * work as in vita/live (README); split (off by default, as in vita/live; vita/boot/boot_split.c) and
 * split_check=N work as in vita/live; splitcore, splitprio and lhilos are not available here. hz=60 runs the
 * game at 60 frames per second (one every 16.7 ms). The rest is ignored. */
extern int boot_split_on;   /* vita/boot/boot_split.c */
extern unsigned boot_hz;    /* runtime/boot.c: hz=60 runs the game at 60 frames per second */
void split_check_config(unsigned every);   /* vita/live/split.c */
extern int os_fibers;       /* runtime/os.c: fibers=0 runs the EE threads as SceKernel threads with semaphores, as before */
static void options(void) {
    FILE *f = fopen("ux0:data/pes6vita/debug.txt", "r");
    char line[256];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "#")] = 0;
        for (char *w = strtok(line, " \t\r\n,"); w; w = strtok(NULL, " \t\r\n,")) {
            char *eq = strchr(w, '=');
            int on = !eq || eq[1] != '0';
            if (eq) *eq = 0;
            if (!strcmp(w, "sfx")) sound_sfx = on;
            if (!strcmp(w, "voz")) sound_voz = on;
            if (!strcmp(w, "tandas")) boot_tandas = eq ? (unsigned)atoi(eq + 1) : boot_tandas;
            if (!strcmp(w, "pausas")) boot_pausas = eq ? (unsigned)atoi(eq + 1) : on ? TRANSITION_PAUSE_MS : 0;
            if (!strcmp(w, "copiacola")) boot_copy_queue = on;
            if (!strcmp(w, "copiamin")) boot_copy_min = eq ? (unsigned)atoi(eq + 1) : 128;   /* draw.c: blocks under N bytes copied at the kick (0: queue all) */
            if (!strcmp(w, "publico")) boot_publico = eq ? atoi(eq + 1) : -1;
            if (!strcmp(w, "lod")) boot_lod = eq ? (unsigned)atoi(eq + 1) : on;
            if (!strcmp(w, "split")) boot_split_on = on;
            if (!strcmp(w, "split_check")) split_check_config(eq ? (unsigned)atoi(eq + 1) : 1);
            if (!strcmp(w, "fibers")) os_fibers = on;
            if (!strcmp(w, "panoramico")) aspect_set(on);
            if (!strcmp(w, "aspect") && eq && (!strcmp(eq + 1, "4:3") || !strcmp(eq + 1, "16:9"))) aspect_set(!strcmp(eq + 1, "16:9"));
            if (!strcmp(w, "hz")) boot_hz = eq && atoi(eq + 1) == 60 ? 60 : 50;
            if (!strcmp(w, "lodms")) boot_lod_ms = eq ? (unsigned)atoi(eq + 1) : 25;
        }
    }
    fclose(f);
}

/* ux0:data/pes6vita/settings.txt: what the start menu chose last time (aspect=16:9 or aspect=4:3), written by this app only. */
#define SETTINGS "ux0:data/pes6vita/settings.txt"
static void settings_load(void) {
    FILE *f = fopen(SETTINGS, "r");
    char line[64];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "aspect=4:3", 10)) aspect_set(0);
        if (!strncmp(line, "aspect=16:9", 11)) aspect_set(1);
    }
    fclose(f);
}

/* Start menu, before any drawing thread: 16:9 or 4:3 (aspect_set must run before boot_draw_setup). It replaces the old 2 s
 * splash: with no input the game starts after 3 s with the saved choice; up/down/left/right switch (and stop the countdown),
 * X or START starts once released. Buttons already held at launch are ignored until released. */
static void start_menu(void) {
    enum { START = 1 << 3, UP = 1 << 4, RIGHT = 1 << 5, DOWN = 1 << 6, LEFT = 1 << 7, CROSS = 1 << 14, TICKS = 150 };
    int wide = aspect_wide, ticks = TICKS, shown = -1;
    unsigned held = boot_vita_buttons();
    psvDebugScreenPrintf("\nScreen (up/down: change, X or START: play)\n");
    for (;;) {
        int seconds = (ticks + 49) / 50;
        if (shown != wide * 8 + seconds) {
            shown = wide * 8 + seconds;
            /* Save/restore the cursor: every redraw writes the same three fixed-width rows over the last ones */
            psvDebugScreenPrintf("\e[s%s 16:9 widescreen \e[0m\n%s 4:3 original   \e[0m\n", wide ? "\e[30;47m>" : " ", wide ? " " : "\e[30;47m>");
            if (seconds) psvDebugScreenPrintf("Starting in %d s\e[u", seconds);
            else psvDebugScreenPrintf("                \e[u");
        }
        unsigned now = boot_vita_buttons(), press = now & ~held;
        held = now;
        if (press & (UP | DOWN | LEFT | RIGHT)) wide = !wide, ticks = 0;
        if (press & (CROSS | START) || (ticks && !--ticks)) break;
        sceKernelDelayThread(20000);
    }
    while (boot_vita_buttons() & (CROSS | START)) sceKernelDelayThread(20000);
    psvDebugScreenPrintf("\n\n\n");
    aspect_set(wide);
    FILE *f = fopen(SETTINGS ".tmp", "w");
    int saved = f && fprintf(f, "aspect=%s\n", wide ? "16:9" : "4:3") >= 0;
    if (f && fclose(f) != 0) saved = 0;
    if (saved && rename(SETTINGS ".tmp", SETTINGS) != 0) saved = 0;
    if (!saved) {
        remove(SETTINGS ".tmp");
        psvDebugScreenPrintf("Warning: cannot save %s\n", SETTINGS);
    }
}

int boot_main(int argc, char **argv);
/* Remain on screen until START: boot failures appear here rather than as system errors. */
static int fail(int code, const char *why) {
    psvDebugScreenInit();
    psvDebugScreenPrintf("No se puede arrancar (error %d).\n%s\nRegistro: ux0:data/pes6vita/boot.txt\nSTART: exit\n", code, why);
    while (boot_vita_buttons() & 8) sceKernelDelayThread(20000);
    while (!(boot_vita_buttons() & 8)) sceKernelDelayThread(20000);
    sceKernelExitProcess(code);
    return code;
}

static const char *const WHY[] = {
    [1] = "Missing ux0:data/pes6vita/pes6.iso or not the European PES6 ISO (SLES-54362).",
    [2] = "Argumentos incorrectos.",
    [3] = "Out of memory for PS2 RAM (32 MB).",
    [4] = "The ISO executable is not the expected one.",
    [5] = "Cannot start drawing: missing ur0:data/external/libshacccg.suprx or vitaGL failed.",
    [6] = "cannot write boot.txt: check folder, permissions and space",
};

static void log_sync(void);

static int game_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    char *args[] = {"pes6boot", "ux0:data/pes6vita/pes6.iso", "2147483647", NULL};
    int result = boot_main(3, args);
    fflush(stdout);
    log_sync();
    return fail(result, result > 0 && result < 6 ? WHY[result] : "Unexpected translated-game failure.");
}

/* boot.txt is written by its own thread (core 3, or 2), as live.txt: a write to ux0 from core 0 took 5-10 ms and up to 68 ms
 * (vita32). stdout keeps its stdio buffer; its newlib write function only copies into this ring, in order. Before _Exit,
 * kernel_log_sync waits until the ring is on disk. Only core 0 prints to stdout (draw.c hands its text over). */
#define LOG_RING (256u << 10)
static char log_ring[LOG_RING];
static unsigned log_head, log_tail;            /* bytes ever put (core 0) and written (writer thread) */
static SceUID log_sema = -1;
static int log_fd;
static int log_put(struct _reent *r, void *cookie, const char *p, int n) {
    (void)r; (void)cookie;
    for (int done = 0; done < n;) {
        unsigned head = log_head, room = LOG_RING - (head - __atomic_load_n(&log_tail, __ATOMIC_ACQUIRE));
        if (!room) { sceKernelSignalSema(log_sema, 1); sceKernelDelayThread(1000); continue; }
        unsigned k = (unsigned)(n - done), end = LOG_RING - head % LOG_RING;
        if (k > room) k = room;
        if (k > end) k = end;
        memcpy(log_ring + head % LOG_RING, p + done, k);
        __atomic_store_n(&log_head, head + k, __ATOMIC_RELEASE);
        done += (int)k;
    }
    sceKernelSignalSema(log_sema, 1);
    return n;
}
static int log_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    for (;;) {
        sceKernelWaitSema(log_sema, 1, NULL);
        unsigned tail = log_tail, head;
        while ((head = __atomic_load_n(&log_head, __ATOMIC_ACQUIRE)) != tail) {
            unsigned k = head - tail, end = LOG_RING - tail % LOG_RING;
            if (k > end) k = end;
            write(log_fd, log_ring + tail % LOG_RING, k);
            __atomic_store_n(&log_tail, tail += k, __ATOMIC_RELEASE);
        }
    }
    return 0;
}
static void log_sync(void) {
    while (__atomic_load_n(&log_tail, __ATOMIC_ACQUIRE) != log_head) sceKernelSignalSema(log_sema, 1), sceKernelDelayThread(1000);
}
/* Without the thread (none could start), stdout writes to the file directly, as before. */
static void log_start(void) {
    if ((log_sema = sceKernelCreateSema("boot.txt", 0, 0, 1, NULL)) < 0) return;
    for (int core = 3; core >= 2; core--) {
        SceUID t = sceKernelCreateThread("boot.txt", log_thread, 0x10000100, 0x4000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) < 0) { sceKernelDeleteThread(t); continue; }
        fflush(stdout);
        log_fd = fileno(stdout);
        stdout->_write = log_put;
        kernel_log_sync = log_sync;
        return;
    }
}

#ifndef GIT_HASH
#define GIT_HASH "unknown"   /* build.sh passes the git short hash */
#endif
#define APP_VERSION "pes6-vita 1.0 (" GIT_HASH ")"

int main(void) {
    if (!vita_resume_start()) return fail(7, "Cannot register the power callback.");
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    psvDebugScreenInit();
    psvDebugScreenPrintf(APP_VERSION "\n");
    psvDebugScreenPrintf("PES6: boot from your own ISO\nMemory card: ux0:data/pes6vita/mc0; videos skipped\nExperimental application\n");
    settings_load();
    options();                                         /* debug.txt panoramico=/aspect= preselect over settings.txt */
    start_menu();
    if (!freopen("ux0:data/pes6vita/boot.txt", "w", stdout)) return fail(6, WHY[6]);
    freopen("ux0:data/pes6vita/boot.txt", "a", stderr);
    log_start();
    printf(APP_VERSION "\n");
    printf("Aspect: %s\n", aspect_wide ? "16:9" : "4:3");
    scePowerSetArmClockFrequency(444);                 /* As in vita/live */
    scePowerSetGpuClockFrequency(222);
    if (!boot_draw_setup()) return fail(5, WHY[5]);
    /* Game and EE threads on core 0; this thread draws on core 1 (draw.c). */
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x20000);
    SceUID game = sceKernelCreateThread("game", game_thread, 0x10000100, 2 << 20, 0, 0x10000, NULL);
    if (game < 0 || sceKernelStartThread(game, 0, NULL) < 0) return fail(7, "Cannot create the game thread.");
    boot_draw_loop();
    return 0;
}
