/* Profile-driven PS Vita entry point for the live match app (ux0:data/pes5vita/).
 * Reads live-ram.bin, live-spr.bin, live-vram.bin, and pes5.iso from ux0:data/pes5vita/.
 * Reuses lists.c, scene.h, sfx.c, voz.c, disc.c, copies.c, transition.c, split.c, lhilos.c from pes6-vita.
 */
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <vitaGL.h>
#include <vitashark.h>
#include "debugScreen.h"
#include "game_profile.h"
#include "live.h"
#include "lhilos.h"
#include "split.h"
#include "copies.h"
#include "transition.h"
#include "sfx.h"
#include "voz.h"
#include "scene.h"
#define VITA_RESUME_IMPLEMENTATION
#include "../resume.h"           /* pes6-vita/vita/resume.h: suspend/resume generation used by disc.c */
#include "../aspect.h"           /* pes6-vita/vita/aspect.h: 16:9 or 4:3 (panoramico= / aspect= in debug.txt) */

extern u32 live_file_trap[4];
extern char live_file_trap_name[32];

#define DIR "ux0:data/" PROF_GAME "vita/"
#define ISO_PATH DIR PROF_GAME ".iso"
unsigned int _newlib_heap_size_user = 128 << 20;

static u8 *ram, *spr, *vram;
static Lists sends[2];
static SceUID free_sema, ready_sema;
static volatile u32 trapped;
static volatile int quit;
static int vsync, sfx_enabled = 1, voz_enabled = 1;
static unsigned hz = 50, lod, lod_ms;
static int publico = -1, copy_queue = 1, lhilos = 0;
static unsigned copy_min = COPIES_KNOWN_MIN;
void live_copy_min(unsigned bytes);   /* live.c */
static int split_requested = 0;                   /* split=1 in debug.txt: animation and skeletons on core 2 (split.c); off by default as pes6-vita 597dcc7 (split=1 broke skeletons on the Vita) */
/* tandas=K in debug.txt: present a frame every K transition steps (0, never). PES5 default 4, not PES6's 8: a PES5 step costs
 * ~5.6 ms on the Vita (live.txt), so 8 steps between images were ~45 ms in the fades (0xA22A00 runs up to 128 per frame). */
#define PES5_BATCH 4
static unsigned batch = PES5_BATCH;
static unsigned pause_ms = TRANSITION_PAUSE_MS;   /* pausas=MS in debug.txt: hold long setups after MS ms (0, never) */
static u32 traps[2];
static volatile unsigned game_frames, skipped, lost;
static SceUInt64 logic_us, logic_worst;
static LiveFrame meta[2];
static u64 microseconds(void) { return sceKernelGetProcessTimeWide(); }
void live_where_report(FILE *file);

/* Stall report: what each thread is doing when no frame comes out (a black or frozen screen without a trap). */
static volatile int main_where, logic_holding;
static volatile SceUInt64 last_swap;
static volatile unsigned frames_shown, blank_frames, last_blank, last_draws, last_vertices;
static SceUInt64 draw_us[3];                      /* core 1 per frame: copy wait and lists.c, OpenGL, buffer swap */
static SceUInt64 gpu_us, gpu_frames, copy_wait_us;   /* copy_wait_us: core 1 waiting inside live_draw for the copy thread */               /* glFinish once every 60 frames, as PES6 live: "GPU (espera hasta acabar)" */
static const char *const MAIN_WHERE[] = {"start", "waiting for the logic thread", "lists.c", "GPU draw", "buffer swap", "pad and log"};

#define SFX_GRAIN 1024
static u64 audio_blocks;
static volatile int audio_port_err;
static int sfx_ready, voz_ready, audio_ready, audio_core;
static SceUID audio_tid = -1;

static int audio_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, SFX_GRAIN, SFX_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) { audio_port_err = port; return 0; }
    static int16_t bufs[2][SFX_GRAIN * 2];
    int turn = 0;
    while (!quit) {
        int16_t *out = bufs[turn ^= 1];
        if (sfx_ready) sfx_mix(out, SFX_GRAIN); else memset(out, 0, SFX_GRAIN * 4);
        if (voz_ready) voz_mix(out, SFX_GRAIN);
        __atomic_fetch_add(&audio_blocks, 1, __ATOMIC_RELAXED);
        sceAudioOutOutput(port, out);
    }
    sceAudioOutReleasePort(port);
    return 0;
}

static int audio_start(void) {
    for (int core = 3; core >= 2; core--) {
        SceUID t = sceKernelCreateThread("audio", audio_thread, 0x10000100, 0x10000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) >= 0) { audio_tid = t; audio_core = core; return 1; }
        sceKernelDeleteThread(t);
    }
    return 0;
}

static void read_debug_flags(void) {
    FILE *f = fopen(DIR "debug.txt", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "#")] = 0;
        for (char *w = strtok(line, " \t\r\n,"); w; w = strtok(NULL, " \t\r\n,")) {
            char *eq = strchr(w, '=');
            int on = !eq || eq[1] != '0';
            if (eq) *eq = 0;
            if (!strcmp(w, "vsync")) vsync = on;
            if (!strcmp(w, "sfx")) sfx_enabled = on;
            if (!strcmp(w, "voz")) voz_enabled = on;
            if (!strcmp(w, "panoramico")) aspect_set(on);
            if (!strcmp(w, "aspect") && eq && (!strcmp(eq + 1, "4:3") || !strcmp(eq + 1, "16:9"))) aspect_set(!strcmp(eq + 1, "16:9"));
            if (!strcmp(w, "hz")) hz = eq && atoi(eq + 1) == 60 ? 60 : 50;
            if (!strcmp(w, "publico")) publico = eq ? atoi(eq + 1) : -1;
            if (!strcmp(w, "lod")) lod = eq ? (unsigned)atoi(eq + 1) : (unsigned)on;
            if (!strcmp(w, "lodms")) lod_ms = eq ? (unsigned)atoi(eq + 1) : 25;
            if (!strcmp(w, "lhilos")) lhilos = on;
            if (!strcmp(w, "copiacola")) copy_queue = on;
            if (!strcmp(w, "copiamin")) copy_min = eq ? (unsigned)atoi(eq + 1) : COPIES_KNOWN_MIN;   /* blocks under N bytes copied at the kick (0: queue all) */
            if (!strcmp(w, "split")) split_requested = on;
            if (!strcmp(w, "split_check")) split_check_config(eq ? (unsigned)atoi(eq + 1) : 1);   /* every N-th split job rerun serially and compared (split.c) */
            if (!strcmp(w, "tandas")) batch = eq ? (unsigned)atoi(eq + 1) : on ? PES5_BATCH : 0;
            if (!strcmp(w, "pausas")) pause_ms = eq ? (unsigned)atoi(eq + 1) : on ? TRANSITION_PAUSE_MS : 0;
        }
    }
    fclose(f);
}

static int start_pressed(void) {
    SceCtrlData pad;
    sceCtrlPeekBufferPositive(0, &pad, 1);
    return (pad.buttons & SCE_CTRL_START) != 0;
}

static const struct { unsigned vita; u16 ds2; } BUTTONS[] = {
    {SCE_CTRL_SELECT, 1 << 0}, {SCE_CTRL_START, 1 << 3}, {SCE_CTRL_UP, 1 << 4}, {SCE_CTRL_RIGHT, 1 << 5},
    {SCE_CTRL_DOWN, 1 << 6}, {SCE_CTRL_LEFT, 1 << 7}, {SCE_CTRL_LTRIGGER, 1 << 10}, {SCE_CTRL_RTRIGGER, 1 << 11},
    {SCE_CTRL_TRIANGLE, 1 << 12}, {SCE_CTRL_CIRCLE, 1 << 13}, {SCE_CTRL_CROSS, 1 << 14}, {SCE_CTRL_SQUARE, 1 << 15}
};
static const u16 BACK[2][2] = {{1 << 8, 1 << 9}, {1 << 1, 1 << 2}};

static void read_pad(void) {
    SceCtrlData pad;
    SceTouchData touch;
    u16 down = 0;
    sceCtrlPeekBufferPositive(0, &pad, 1);
    for (unsigned i = 0; i < sizeof BUTTONS / sizeof *BUTTONS; i++)
        if (pad.buttons & BUTTONS[i].vita) down |= BUTTONS[i].ds2;
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &touch, 1) > 0)
        for (unsigned i = 0; i < touch.reportNum; i++)
            down |= BACK[touch.report[i].y >= 499][touch.report[i].x >= 960];
    u8 now[6] = {(u8)~down, (u8)(~down >> 8), pad.rx, pad.ry, pad.lx, pad.ly};
    for (int i = 0; i < 6; i++) live_input[i] = now[i];
}

static void fail(const char *message, const char *detail) {
    psvDebugScreenInit();
    psvDebugScreenPrintf("%s\n%s\n\nPress START to exit.\n", message, detail);
    while (!start_pressed()) sceKernelDelayThread(20000);
    sceKernelExitProcess(0);
}

static u8 *load(const char *path, size_t size) {
    FILE *f = fopen(path, "rb");
    u8 *p = calloc(1, size + 16);
    if (!f || !p || fread(p, 1, size, f) != size) fail("Missing or incomplete file:", path);
    fclose(f);
    return p;
}

#define SKIP_LAG 2
#define MAX_LAG (hz / 4)
static SceUInt64 due, period;
static unsigned pace_generation;

/* Held inside live_frame by a transition batch or a long setup (transition.c, live_transition/live_pause): nothing new is
 * drawn, the last image stays. Once a frame's time has gone by the hold counts as that frame, so the game does not catch up
 * afterwards. It no longer sleeps until the frame's deadline (pes6-vita does): a batch of 4 steps of the corner fade-out
 * (0xA22A00, ~384 steps) took ~10-16 ms and was padded to 20 ms, so the black lasted ~1.9 s instead of the steps' time. */
static void transition_wait(void) {
    logic_holding = 1;
    SceUInt64 now = sceKernelGetProcessTimeWide();
    vita_resume_deadline(&due, now, period, &pace_generation);
    if (now >= due) {
        if (now - due >= MAX_LAG * period) due = now;
        due += period;
    }
    logic_holding = 0;
}

/* The worst core-0 frames with their phases (live_times order) and the transition holds inside them, as PES6's "Peores frames". */
#define WORST 12
static struct { SceUInt64 t; unsigned frame, holds; u32 us[LIVE_PHASES]; } worst[WORST];
static void worst_add(SceUInt64 t, unsigned frame, unsigned holds) {
    int k = WORST - 1;
    if (t <= worst[k].t) return;
    for (; k > 0 && worst[k - 1].t < t; k--) worst[k] = worst[k - 1];
    worst[k].t = t, worst[k].frame = frame, worst[k].holds = holds;
    memcpy(worst[k].us, live_stats.last.us, sizeof worst[k].us);
}

static int logic_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    period = 1000000 / hz;
    due = sceKernelGetProcessTimeWide();
    for (unsigned i = 0; !quit; i++) {
        sceKernelWaitSema(free_sema, 1, NULL);
        SceUInt64 now = sceKernelGetProcessTimeWide();
        vita_resume_deadline(&due, now, period, &pace_generation);
        if (now < due) sceKernelDelayThread(due - now);
        now = sceKernelGetProcessTimeWide();
        vita_resume_deadline(&due, now, period, &pace_generation);
        if (now >= due && now - due >= MAX_LAG * period) lost += (now - due) / period, due = now;
        u32 r = 0, skips = 0;
        SceUInt64 start = sceKernelGetProcessTimeWide(), lag = start > due ? start - due : 0;
        for (int k = lag >= 2 * SKIP_LAG * period ? 2 : lag >= SKIP_LAG * period; k-- && !r;)
            r = live_frame(&sends[i & 1], 0), skipped++, skips++, game_frames++, due += period;
        due += period;
        u64 held = transition_held_us;
        unsigned holds = transition_holds + transition_pauses;
        if (!r) r = live_frame(&sends[i & 1], 1), game_frames++;
        SceUInt64 t = sceKernelGetProcessTimeWide() - start - (transition_held_us - held);
        worst_add(t, game_frames, transition_holds + transition_pauses - holds);
        live_lod_frame(t);
        logic_us += t;
        if (t > logic_worst) logic_worst = t;
        meta[i & 1] = live_stats.last; meta[i & 1].skipped = skips;
        traps[i & 1] = r;
        if (r) trapped = r;
        sceKernelSignalSema(ready_sema, 1);
        if (r) break;
    }
    return 0;
}

#ifndef GIT_HASH
#define GIT_HASH "unknown"   /* build.sh passes the git short hash */
#endif
#define APP_VERSION "pes5-vita 1.0 (" GIT_HASH ")"

static SceUInt64 begin;
static void write_report(unsigned stalled_s) {
    unsigned frames = frames_shown;
    double seconds = (sceKernelGetProcessTimeWide() - begin) / 1e6;
    FILE *f = fopen(DIR "live.txt", "w");
    if (!f) return;
    fputs(APP_VERSION "\n", f);
    u32 vb = 0; memcpy(&vb, ram + PROF_VBLANK_CNT, 4);
    fprintf(f, "%u frames in %.1f s (%.1f fps), %u game frames, %u skipped, %u lost\n",
            frames, seconds, seconds > 0 ? frames / seconds : 0.0, game_frames, skipped, lost);
    if (stalled_s)
        fprintf(f, "STALLED: no frame for %u s. Main thread: %s; logic thread %s\n", stalled_s,
                MAIN_WHERE[main_where], logic_holding ? "holding a transition or pause" : "running");
    if (stalled_s) live_where_report(f);
    fprintf(f, "Logic core 0: %.3f ms avg, %.3f worst; vblanks %u; sfx %u cmds\n",
            frames ? logic_us / 1000.0 / frames : 0.0, logic_worst / 1000.0, vb, live_stats.sfx_cmds);
    fprintf(f, "Draw core 1: copy wait %.3f + lists.c %.3f + OpenGL %.3f + swap %.3f ms per frame\n", frames ? copy_wait_us / 1000.0 / frames : 0.0,
            frames ? (draw_us[0] - (copy_wait_us < draw_us[0] ? copy_wait_us : draw_us[0])) / 1000.0 / frames : 0.0,
            frames ? draw_us[1] / 1000.0 / frames : 0.0, frames ? draw_us[2] / 1000.0 / frames : 0.0);
    fprintf(f, "GPU (wait until done, 1 frame in 60): %.3f ms\n", gpu_frames ? gpu_us / 1000.0 / gpu_frames : 0.0);
    fprintf(f, "Last frame: %u draws, %u vertices; frames without draws: %u (last at frame %u)\n",
            last_draws, last_vertices, blank_frames, last_blank);
    if (trapped == PROF_LIVE_FRAME_LIMITER)
        fprintf(f, "Left the match: the frame limiter (%08x) waits for a vblank; pes5live only runs the match, not the menus\n", (unsigned)trapped);
    else if (trapped) fprintf(f, "Trap at %08x (ra %08x)\n", (unsigned)trapped, (unsigned)live_stats.trap_ra);
    if (trapped == PROF_LIVE_FILE_READ_AFS)
        fprintf(f, "Refused read: request %08x, resource %08x, archive %08x \"%s\", reader %08x\n", (unsigned)live_file_trap[0],
                (unsigned)live_file_trap[1], (unsigned)live_file_trap[2], live_file_trap_name, (unsigned)live_file_trap[3]);
    fprintf(f, "Options (debug.txt): split=%d tandas=%u pausas=%u lod=%u lodms=%u publico=%d copiacola=%d copiamin=%u sfx=%d voz=%d hz=%u vsync=%d\n",
            split_requested, batch, pause_ms, lod, lod_ms, publico, copy_queue, copy_min, sfx_enabled, voz_enabled, hz, vsync);
    fprintf(f, "Aspect: %s\n", aspect_wide ? "16:9" : "4:3");
    fprintf(f, "Transition frames: %u (tandas=%u)\n", transition_holds, batch);
    fprintf(f, "Pauses in long setups: %u (pausas=%u ms); natives %s\n", transition_pauses, pause_ms,
#if defined(EE_FAST_FPU) && !defined(EE_NO_NATIVE)
            "on");
#else
            "off");
#endif
    live_times(f);
    fprintf(f, "Worst frames (game frame: core 0 ms = vblank memory logic draw send counters copy queues; transition holds and pauses):\n");
    for (int k = 0; k < WORST && worst[k].t; k++) {
        fprintf(f, "  %u: %.1f =", worst[k].frame, worst[k].t / 1000.0);
        for (unsigned i = 0; i < LIVE_PHASES; i++) fprintf(f, " %.1f", worst[k].us[i] / 1000.0);
        fprintf(f, "; %u\n", worst[k].holds);
    }
    fclose(f);
}

/* Writes the report once per stall of more than 3 s, then again if frames resume and stop again. */
static int watchdog_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    unsigned reported_at = ~0u;
    while (!quit) {
        sceKernelDelayThread(1000000);
        SceUInt64 since = sceKernelGetProcessTimeWide() - last_swap;
        if (since < 3000000 || frames_shown == reported_at) continue;
        reported_at = frames_shown;
        write_report((unsigned)(since / 1000000));
    }
    return 0;
}

int main(void) {
    if (!vita_resume_start()) fail("Cannot register the power callback", "");
    ram = load(DIR "live-ram.bin", 32 << 20);
    spr = load(DIR "live-spr.bin", 0x4000);
    vram = load(DIR "live-vram.bin", 4 << 20);
    if (shark_init(NULL) < 0 && shark_init("ur0:data/external/libshacccg.suprx") < 0)
        fail("Cannot load libshacccg.suprx", "Expected in ur0:data/external/");
    scePowerSetArmClockFrequency(444);
    scePowerSetGpuClockFrequency(222);
    vglInitExtended(0, WIDTH, HEIGHT, 16 << 20, SCE_GXM_MULTISAMPLE_NONE);
    read_debug_flags();
    int ready = scene_setup();
    lists_init(vram);
    live_init(ram, spr);
    if (hz == 60) live_hz(60);
    live_publico(publico);
    live_copy_queue(copy_queue);
    live_copy_min(copy_min);
    if (lod) live_lod(lod, lod_ms);
    vglWaitVblankStart(vsync);
    live_split(split_requested);
    live_timer(microseconds);
    transition_setup(batch, transition_wait, microseconds);   /* step loop of 0xA1F4E0, the PES5 twin of 0xBEA590 */
    transition_pause_us = pause_ms * 1000;
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    read_pad();
    if (!live_disc(ISO_PATH)) fail("Missing or unreadable ISO:", ISO_PATH);
    if (sfx_enabled) sfx_ready = live_sfx_init();
    if (voz_enabled) voz_ready = live_voz_init(ISO_PATH);
    if (sfx_ready || voz_ready) audio_ready = audio_start();
    live_disc_async(1);
    free_sema = sceKernelCreateSema("free", 0, 2, 2, NULL);
    ready_sema = sceKernelCreateSema("ready", 0, 0, 2, NULL);
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x20000);
    SceUID logic = sceKernelCreateThread("logic", logic_thread, 0x10000100, 2 << 20, 0, 0x10000, NULL);
    if (logic < 0 || sceKernelStartThread(logic, 0, NULL) < 0) fail("Cannot create logic thread", "");

    begin = last_swap = sceKernelGetProcessTimeWide();
    SceUID watchdog = sceKernelCreateThread("watchdog", watchdog_thread, 0x10000100, 0x4000, 0, 0, NULL);
    if (watchdog >= 0) sceKernelStartThread(watchdog, 0, NULL);
    unsigned frames = 0;
    for (int done = 0; !done;) {
        main_where = 1;
        sceKernelWaitSema(ready_sema, 1, NULL);
        main_where = 2;
        SceUInt64 t0 = sceKernelGetProcessTimeWide(), copies_before = copies_reader_us();
        /* no live_ready: live_draw starts on the sends already copied while the copy thread finishes the rest, as PES6 */
        const Scene *s = live_draw(&sends[frames & 1]);
        copy_wait_us += copies_reader_us() - copies_before;
        u32 trap = traps[frames & 1];
        last_draws = s->draws, last_vertices = s->vertices;
        if (!s->draws) blank_frames++, last_blank = frames;
        main_where = 3;
        SceUInt64 t1 = sceKernelGetProcessTimeWide();
        if (ready) scene_load(s), scene_draw();
        else { glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }
        sceKernelSignalSema(free_sema, 1);
        frames_shown = ++frames;
        main_where = 4;
        SceUInt64 t2 = sceKernelGetProcessTimeWide();
        if (frames % 60 == 59) glFinish(), gpu_us += sceKernelGetProcessTimeWide() - t2, gpu_frames++;
        vglSwapBuffers(GL_FALSE);
        last_swap = sceKernelGetProcessTimeWide();
        draw_us[0] += t1 - t0, draw_us[1] += t2 - t1, draw_us[2] += last_swap - t2;
        main_where = 5;
        read_pad();
        done = trap != 0;
        if (!done && frames % 150) continue;
        write_report(0);
    }
    if (trapped == PROF_LIVE_FRAME_LIMITER) {
        quit = 1;
        fail("The match is over: pes5live only runs the match, not the menus.", "Use pes5boot to go back to the menus.");
    }
    quit = 1;
    sceKernelSignalSema(free_sema, 2);
    sceKernelWaitThreadEnd(logic, NULL, NULL);
    if (audio_tid >= 0) sceKernelWaitThreadEnd(audio_tid, NULL, NULL);
    if (voz_ready) live_voz_stop();
    sceKernelExitProcess(0);
}
