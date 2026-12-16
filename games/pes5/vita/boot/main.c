/* Profile-driven PS Vita entry point for booting from the user's ISO (no PCSX2 save state required).
 * Reuses draw.c, sound.c, lists.c, sfx.c, voz.c, copies.c, transition.c, os.c, and card.c from pes6-vita;
 * all game paths and identifiers come from game_profile.h.
 */
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <vitaGL.h>
#include <vitashark.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "debugScreen.h"
#include "ee.h"
#include "game_profile.h"
#include "draw.h"
#include "sound.h"
#include "transition.h"
#define VITA_RESUME_IMPLEMENTATION
#include "../resume.h"           /* pes6-vita/vita/resume.h: suspend/resume generation used by draw.c and sound.c */
#include "../aspect.h"           /* pes6-vita/vita/aspect.h: 16:9 or 4:3 */

#define DATA_DIR "ux0:data/" PROF_GAME "vita"
#define ISO_PATH DATA_DIR "/" PROF_GAME ".iso"
#define LOG_PATH DATA_DIR "/boot.txt"
#define CFG_PATH DATA_DIR "/debug.txt"

unsigned int _newlib_heap_size_user = 128 << 20;
static u8 axes[4] = {128, 128, 128, 128};
void boot_analog(unsigned char *to) { memcpy(to, axes, 4); }

static const struct { unsigned vita; u16 ds2; } BUTTONS[] = {
    {SCE_CTRL_SELECT, 1 << 0}, {SCE_CTRL_START, 1 << 3}, {SCE_CTRL_UP, 1 << 4}, {SCE_CTRL_RIGHT, 1 << 5},
    {SCE_CTRL_DOWN, 1 << 6}, {SCE_CTRL_LEFT, 1 << 7}, {SCE_CTRL_LTRIGGER, 1 << 10}, {SCE_CTRL_RTRIGGER, 1 << 11},
    {SCE_CTRL_TRIANGLE, 1 << 12}, {SCE_CTRL_CIRCLE, 1 << 13}, {SCE_CTRL_CROSS, 1 << 14}, {SCE_CTRL_SQUARE, 1 << 15}
};
/* Back touch quadrants (viewed from front): top = L2/R2, bottom = L3/R3. */
static const u16 BACK[2][2] = {{1 << 8, 1 << 9}, {1 << 1, 1 << 2}};

unsigned boot_vita_buttons(void) {
    SceCtrlData pad;
    SceTouchData touch;
    u16 down = 0;
    sceCtrlPeekBufferPositive(0, &pad, 1);
    for (unsigned i = 0; i < sizeof BUTTONS / sizeof *BUTTONS; i++)
        if (pad.buttons & BUTTONS[i].vita) down |= BUTTONS[i].ds2;
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &touch, 1) > 0)
        for (unsigned i = 0; i < touch.reportNum; i++)
            down |= BACK[touch.report[i].y >= 499][touch.report[i].x >= 960];
    axes[0] = pad.rx; axes[1] = pad.ry; axes[2] = pad.lx; axes[3] = pad.ly;
    return down;
}

int boot_video_init(void) {
    if (shark_init(NULL) < 0 && shark_init("ur0:data/external/libshacccg.suprx") < 0) return 0;
    vglInitExtended(0, 960, 544, 16 << 20, SCE_GXM_MULTISAMPLE_NONE);
    vglWaitVblankStart(0);
    return 1;
}

/* Optional ux0:data/pes5vita/debug.txt flags: sfx, voz, tandas, pausas, copiacola, copiamin=N, publico, lod, lodms, split (off by default, as pes6-vita 597dcc7), split_check=N, fibers (on by default), log=0 (no timing lines in boot.txt), hz=60 (game at 60 frames per second, pes6-vita e73f087), panoramico=0 or aspect=4:3 (pes6-vita f6257ab). */
extern int boot_split_on;   /* boot_split.c */
void split_check_config(unsigned every);   /* split.c: every N-th split job rerun serially and compared */
extern unsigned boot_hz;    /* runtime/boot.c */
extern int os_fibers;       /* runtime/os.c (pes6-vita): fibers=0 runs the EE threads as SceKernel threads with semaphores */

static void options(void) {
    boot_tandas = 4;   /* PES5 default, as vita/live/main.c PES5_BATCH (tandas= overrides it) */
    boot_lod = 0;      /* off: PES5 has no level cap like PES6 0x1AAED8, and deep levels float the ball and stiffen arms (lod=1 turns it on) */
    FILE *f = fopen(CFG_PATH, "r");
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
            if (!strcmp(w, "copiamin")) { extern unsigned boot_copy_min; boot_copy_min = eq ? (unsigned)atoi(eq + 1) : 128; }   /* draw.c: blocks under N bytes copied at the kick (0: queue all) */
            if (!strcmp(w, "publico")) boot_publico = eq ? atoi(eq + 1) : -1;
            if (!strcmp(w, "lod")) boot_lod = eq ? (unsigned)atoi(eq + 1) : on;
            if (!strcmp(w, "split")) boot_split_on = on;
            if (!strcmp(w, "split_check")) split_check_config(eq ? (unsigned)atoi(eq + 1) : 1);
            if (!strcmp(w, "fibers")) os_fibers = on;
            if (!strcmp(w, "log")) { extern int boot_log; boot_log = on; }   /* runtime/boot.c: log=0, no timing lines every 150 frames */
            if (!strcmp(w, "panoramico")) aspect_set(on);
            if (!strcmp(w, "aspect") && eq && (!strcmp(eq + 1, "4:3") || !strcmp(eq + 1, "16:9"))) aspect_set(!strcmp(eq + 1, "16:9"));
            if (!strcmp(w, "hz")) boot_hz = eq && atoi(eq + 1) == 60 ? 60 : 50;
            if (!strcmp(w, "lodms")) boot_lod_ms = eq ? (unsigned)atoi(eq + 1) : 25;
        }
    }
    fclose(f);
}

/* DATA_DIR/settings.txt: what the start menu chose last time (aspect=16:9 or aspect=4:3), written by this app only
 * (pes6-vita b21814c, b082681). */
#define SETTINGS DATA_DIR "/settings.txt"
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

#ifndef GIT_HASH
#define GIT_HASH "unknown"   /* build.sh passes the git short hash */
#endif
#define APP_VERSION "Pro Evolution Soccer 5 for Vita 1.0 (" GIT_HASH ")"

static int fail(int code, const char *why) {
    psvDebugScreenInit();
    psvDebugScreenPrintf("Cannot start (error %d).\n%s\nLog: %s\nPress START to exit.\n", code, why, LOG_PATH);
    while (boot_vita_buttons() & 8) sceKernelDelayThread(20000);     /* a START still held does not close the message at once */
    while (!(boot_vita_buttons() & 8)) sceKernelDelayThread(20000);
    sceKernelExitProcess(code);
    return code;
}

static const char *const WHY[] = {
    [1] = "Missing " ISO_PATH " or not a PAL PES5 ISO (" PROF_ELF ").",
    [2] = "Invalid arguments.",
    [3] = "Out of memory for PS2 EE RAM (32 MB).",
    [4] = "Unexpected ELF entry point in ISO.",
    [5] = "Graphics init failed: missing ur0:data/external/libshacccg.suprx or vitaGL error.",
    [6] = "Cannot write " LOG_PATH ": check the folder, permissions and free space.",
};

/* boot.txt is written by its own thread (core 3, or 2), as pes6-vita vita/boot/main.c: the fflush once a second on core 0
 * wrote to ux0 itself and took 240-1300 ms there in 299fe94 (boot.txt grew past 70 KB). stdout keeps its stdio buffer; its
 * newlib write function only copies into this ring. Unlike pes6-vita, core 0 never waits for room: with the ring full the
 * text is dropped and counted, and a line says so once there is room again. kernel_log_sync waits for the disk before _Exit. */
#define LOG_RING (256u << 10)
static char log_ring[LOG_RING];
static unsigned log_head, log_tail, log_dropped;   /* bytes ever put (core 0), written (writer thread) and dropped */
static SceUID log_sema = -1;
static int log_fd;
extern void (*kernel_log_sync)(void);
static int log_copy(const char *p, unsigned n) {
    unsigned head = log_head;
    if (n > LOG_RING - (head - __atomic_load_n(&log_tail, __ATOMIC_ACQUIRE))) return 0;
    for (unsigned done = 0; done < n;) {
        unsigned k = n - done, end = LOG_RING - (head + done) % LOG_RING;
        if (k > end) k = end;
        memcpy(log_ring + (head + done) % LOG_RING, p + done, k);
        done += k;
    }
    __atomic_store_n(&log_head, head + n, __ATOMIC_RELEASE);
    return 1;
}
static int log_put(struct _reent *r, void *cookie, const char *p, int n) {
    (void)r; (void)cookie;
    if (log_dropped) {
        char note[64];
        int k = snprintf(note, sizeof note, "[boot.txt: %u bytes dropped, the writer was behind]\n", log_dropped);
        if (log_copy(note, (unsigned)k)) log_dropped = 0;
    }
    if (log_dropped || !log_copy(p, (unsigned)n)) log_dropped += (unsigned)n;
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

static int game_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    char *args[] = {PROF_GAME "boot", ISO_PATH, "2147483647", NULL};
    int result = boot_main(3, args);
    fflush(stdout);
    if (kernel_log_sync) kernel_log_sync();
    return fail(result, result > 0 && result < 6 ? WHY[result] : "Unexpected translated game stop.");
}

int main(void) {
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    psvDebugScreenInit();
    psvDebugScreenPrintf(APP_VERSION "\n");
    psvDebugScreenPrintf("PES5: booting from user ISO (" ISO_PATH ")\nMemory card: " DATA_DIR "/mc0; intro videos skipped\nExperimental build\n");
    settings_load();
    options();                                         /* debug.txt panoramico=/aspect= preselect over settings.txt */
    start_menu();
    if (!freopen(LOG_PATH, "w", stdout)) return fail(6, WHY[6]);
    freopen(LOG_PATH, "a", stderr);
    log_start();
    printf(APP_VERSION "\n");
    printf("Aspect: %s\n", aspect_wide ? "16:9" : "4:3");
    if (!vita_resume_start()) printf("resume: cannot register the power callback\n");
    scePowerSetArmClockFrequency(444);
    scePowerSetGpuClockFrequency(222);
    if (!boot_draw_setup()) return fail(5, WHY[5]);
    /* Game & EE threads on core 0; this thread draws on core 1 (draw.c). */
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x20000);
    SceUID game = sceKernelCreateThread("game", game_thread, 0x10000100, 2 << 20, 0, 0x10000, NULL);
    if (game < 0 || sceKernelStartThread(game, 0, NULL) < 0) return fail(7, "Cannot create game thread.");
    boot_draw_loop();
    return 0;
}
