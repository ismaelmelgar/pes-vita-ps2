/* Live match on Vita: game logic on core 0, lists.c on 1 (with lhilos=1, core 3: lhilos.c), vitaGL drawing on
 * 1, with two submission buffers. Read live-ram.bin, live-spr.bin, live-vram.bin and pes6.iso from
 * ux0:data/pes6vita/ (tools/live.py); write live.txt every 150 frames and on exit, with phase times, fps and
 * pacing. Logic produces a game frame every 20 ms (16,7 with hz=60 in debug.txt) on the console clock; when
 * late, advance undrawn frames to prevent slow motion. All buttons reach the game: exit with the PS button,
 * closing the application. */
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#define VITA_RESUME_IMPLEMENTATION
#include "../resume.h"
#include "../resume_audio.h"
#include <vitaGL.h>
#include "../aspect.h"
#include <vitashark.h>
#include "debugScreen.h"
#include "live.h"
#include "lhilos.h"
#include "split.h"
#include "copies.h"
#include "profile.h"
#include "transition.h"
#include "../audio/sfx.h"
#include "../audio/voz.h"
#include "../gfx/scene.h"

#define DIR "ux0:data/pes6vita/"
unsigned int _newlib_heap_size_user = 128 << 20;

static u8 *ram, *spr, *vram;
static Lists sends[2];
static SceUID free_sema, ready_sema;
static volatile u32 trapped;
static volatile int quit;
static int debug_loaded, profile_requested, vsync, sfx_enabled = 1, voz_enabled = 1, split_requested = 0;   /* Draw preparation on one core by default: split=1 broke skeletons on the Vita (vita35); debug.txt split=1 enables it. */
static int split_core_req = 2, split_prio_req = -1, copy_core_req = 2, copy_prio_req = 0;   /* splitcore/copycore (2|3) and splitprio/copyprio (offset from 0x10000100) */
static unsigned batch = TRANSITION_BATCH;      /* tandas=K in debug.txt: steps per transition batch; 0, all at once */
static unsigned pause_ms = TRANSITION_PAUSE_MS; /* pausas=MS in debug.txt: hold inside long setups after MS; 0, no pauses */
static unsigned hz = 50;                       /* Game frames per second: 50 (PAL, saved value) or 60 */
static int publico = -1;                       /* publico=N: spectators 0-3 (0, no crowd drawn); -1, saved value */
static unsigned lod = 1, lod_ms = 22;                 /* lod=N: players N levels less detailed; lodms=M, only for frames over M ms */
static unsigned copy_min = COPIES_KNOWN_MIN;        /* copiamin=N in debug.txt (live.h) */
static int copy_queue = 1;                     /* copiacola=0 in debug.txt: only references of 1 KB or more go to the copy thread (live.h) */
static int lhilos = 0;                         /* lhilos=1 in debug.txt: lists.c on core 3, pipelined with drawing (one extra frame of latency; lhilos.h) */
static u32 traps[2];                           /* Trap per buffer: the list thread may lag one frame behind logic */
static volatile unsigned game_frames, skipped, lost;
static SceUInt64 logic_us, logic_worst;
static LiveFrame meta[2];                      /* Per-buffer frame breakdown: started by logic, finished by drawing */
static u64 microseconds(void) { return sceKernelGetProcessTimeWide(); }

/* Effects (sfx.c) and ADX commentary/chants (voz.c) mixed on one thread (core 3 with CapUnlocker; otherwise 2). */
#define SFX_GRAIN 1024                         /* 21,3 ms at 48 kHz (as in vita/audio/main.c) */
static u64 sfx_mix_us, sfx_mix_worst, voz_mix_us, voz_mix_worst, audio_blocks;
static volatile int audio_port_err;
static int sfx_ready, voz_ready, audio_ready, audio_core;
static SceUID audio_tid = -1;
static int audio_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    VitaAudioPort audio = {.port = -1};
    static int16_t bufs[2][SFX_GRAIN * 2];
    int turn = 0;
    u64 sworst = 0, vworst = 0;
    while (!quit) {
        if (!vita_audio_ready(&audio, SFX_GRAIN, SFX_RATE)) { audio_port_err = audio.port; continue; }
        int16_t *out = bufs[turn ^= 1];
        if (sfx_ready) {
            SceUInt64 t = sceKernelGetProcessTimeWide();
            sfx_mix(out, SFX_GRAIN);
            t = sceKernelGetProcessTimeWide() - t;
            __atomic_fetch_add(&sfx_mix_us, t, __ATOMIC_RELAXED);
            if (t > sworst) { sworst = t; __atomic_store_n(&sfx_mix_worst, sworst, __ATOMIC_RELAXED); }
        } else memset(out, 0, SFX_GRAIN * 4);
        if (voz_ready) {
            SceUInt64 t = sceKernelGetProcessTimeWide();
            voz_mix(out, SFX_GRAIN);
            t = sceKernelGetProcessTimeWide() - t;
            __atomic_fetch_add(&voz_mix_us, t, __ATOMIC_RELAXED);
            if (t > vworst) { vworst = t; __atomic_store_n(&voz_mix_worst, vworst, __ATOMIC_RELAXED); }
        }
        __atomic_fetch_add(&audio_blocks, 1, __ATOMIC_RELAXED);
        vita_audio_output(&audio, out);
    }
    if (audio.port >= 0) sceAudioOutReleasePort(audio.port);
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

/* live.txt is written on another thread: opening/writing ux0 may take hundreds of ms and, from the draw
 * thread, also stalled logic (suspected freeze cause, not yet measured). Drawing formats the text in memory;
 * if the writer is busy, skip the report. */
static char report[32 << 10];
static size_t report_len;
static volatile int report_busy;
static SceUID report_sema;
static SceUInt64 report_worst, report_total_us;
static int report_core = -1;
static int report_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    for (;;) {
        sceKernelWaitSema(report_sema, 1, NULL);
        SceUInt64 t = sceKernelGetProcessTimeWide();
        FILE *f = fopen(DIR "live.txt", "w");
        if (f) fwrite(report, 1, report_len, f), fclose(f);
        t = sceKernelGetProcessTimeWide() - t;
        __atomic_fetch_add(&report_total_us, t, __ATOMIC_RELAXED);
        if (t > report_worst) report_worst = t;
        __atomic_store_n(&report_busy, 0, __ATOMIC_RELEASE);
    }
    return 0;
}
static int report_start(void) {
    if ((report_sema = sceKernelCreateSema("report", 0, 0, 1, NULL)) < 0) return 0;
    for (int core = 3; core >= 2; core--) {                /* As with the disc thread: core 3 with CapUnlocker, otherwise 2 */
        SceUID t = sceKernelCreateThread("report", report_thread, 0x10000100, 0x4000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) >= 0) { report_core = core; return 1; }
        sceKernelDeleteThread(t);
    }
    return 0;
}

static const struct { const char *name; unsigned bit; } DEBUG_OPTS[] = {
    {"pool", GFX_POOL}, {"map", GFX_POOL_MAP}, {"tex", GFX_TEX_CACHE},
    {"focus", GFX_FOCUS}, {"flat", GFX_FLAT}, {"state", GFX_STATE_CACHE}, {"bones22", GFX_BONES22}, {"tex8", GFX_TEX8},
    {"mesh", GFX_MESH_CACHE}};

/* Read ux0:data/pes6vita/debug.txt to toggle drawing features without recompiling. */
static void read_debug_flags(void) {
    FILE *f = fopen(DIR "debug.txt", "r");
    if (!f) return;
    debug_loaded = 1;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        for (char *c = p; *c; c++) if (*c == '#') { *c = 0; break; }
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
            if (!*p) break;
            char *start = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ',') p++;
            if (*p) *p++ = 0;
            if (!strcmp(start, "default")) { gfx_flags = GFX_DEFAULT; continue; }
            if (!strcmp(start, "base")) { gfx_flags = GFX_BONES22; continue; }
            int on = 1;
            const char *name = start;
            char *eq = strchr(start, '=');
            if (eq) *eq = 0, on = eq[1] != '0';
            else if (!strncmp(start, "no_", 3)) name = start + 3, on = 0;
            if (!strcmp(name, "profile")) profile_requested = on;
            if (!strcmp(name, "vsync")) vsync = on;
            if (!strcmp(name, "sfx")) sfx_enabled = on;
            if (!strcmp(name, "voz")) voz_enabled = on;
            if (!strcmp(name, "tandas")) batch = eq ? (unsigned)atoi(eq + 1) : TRANSITION_BATCH;
            if (!strcmp(name, "pausas")) pause_ms = eq ? (unsigned)atoi(eq + 1) : on ? TRANSITION_PAUSE_MS : 0;
            if (!strcmp(name, "split")) split_requested = on;
            if (!strcmp(name, "split_check")) split_check_config(eq ? (unsigned)atoi(eq + 1) : 1);
            if (!strcmp(name, "splitcore") && eq) split_core_req = atoi(eq + 1);
            if (!strcmp(name, "splitprio") && eq) split_prio_req = atoi(eq + 1);
            if (!strcmp(name, "copycore") && eq) copy_core_req = atoi(eq + 1);
            if (!strcmp(name, "copyprio") && eq) copy_prio_req = atoi(eq + 1);
            if (!strcmp(name, "panoramico")) aspect_set(on);
            if (!strcmp(name, "aspect") && eq && (!strcmp(eq + 1, "4:3") || !strcmp(eq + 1, "16:9"))) aspect_set(!strcmp(eq + 1, "16:9"));
            if (!strcmp(name, "hz")) hz = eq && atoi(eq + 1) == 60 ? 60 : 50;
            if (!strcmp(name, "publico")) publico = eq ? atoi(eq + 1) : -1;
            if (!strcmp(name, "lod")) lod = eq ? (unsigned)atoi(eq + 1) : on;
            if (!strcmp(name, "lodms")) lod_ms = eq ? (unsigned)atoi(eq + 1) : 25;
            if (!strcmp(name, "lhilos")) lhilos = on;
            if (!strcmp(name, "copiacola")) copy_queue = on;
            if (!strcmp(name, "copiamin")) copy_min = eq ? (unsigned)atoi(eq + 1) : COPIES_KNOWN_MIN;
            for (unsigned i = 0; i < sizeof DEBUG_OPTS / sizeof *DEBUG_OPTS; i++)
                if (!strcmp(name, DEBUG_OPTS[i].name))
                    gfx_flags = on ? gfx_flags | DEBUG_OPTS[i].bit : gfx_flags & ~DEBUG_OPTS[i].bit;
        }
    }
    fclose(f);
}

static int start_pressed(void) {
    SceCtrlData pad;
    sceCtrlPeekBufferPositive(0, &pad, 1);
    return pad.buttons & SCE_CTRL_START;
}

/* Vita to DualShock 2 (docs/CONTROLS.md, active-high bits). D-pad, buttons, L, R, START, SELECT and sticks map
 * directly. */
static const struct { unsigned vita; u16 ds2; } BUTTONS[] = {
    {SCE_CTRL_SELECT, 1 << 0}, {SCE_CTRL_START, 1 << 3}, {SCE_CTRL_UP, 1 << 4}, {SCE_CTRL_RIGHT, 1 << 5}, {SCE_CTRL_DOWN, 1 << 6},
    {SCE_CTRL_LEFT, 1 << 7}, {SCE_CTRL_LTRIGGER, 1 << 10}, {SCE_CTRL_RTRIGGER, 1 << 11}, {SCE_CTRL_TRIANGLE, 1 << 12},
    {SCE_CTRL_CIRCLE, 1 << 13}, {SCE_CTRL_CROSS, 1 << 14}, {SCE_CTRL_SQUARE, 1 << 15}};
/* Controls missing from Vita, on rear-panel quadrants viewed from the front: L2/R2 above, L3/R3 below. */
static const u16 BACK[2][2] = {{1 << 8, 1 << 9}, {1 << 1, 1 << 2}};

static void read_pad(void) {
    SceCtrlData pad;
    SceTouchData touch;
    u16 down = 0;
    sceCtrlPeekBufferPositive(0, &pad, 1);
    for (unsigned i = 0; i < sizeof BUTTONS / sizeof *BUTTONS; i++)
        if (pad.buttons & BUTTONS[i].vita) down |= BUTTONS[i].ds2;
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &touch, 1) > 0)    /* Rear panel: x 0-1919, y 108-889 */
        for (unsigned i = 0; i < touch.reportNum; i++) down |= BACK[touch.report[i].y >= 499][touch.report[i].x >= 960];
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
    if (!f || !p || fread(p, 1, size, f) != size) fail("Missing or incomplete (see README):", path);
    fclose(f);
    return p;
}

/* Core 0: one game frame per free buffer, at its scheduled time. The game counts time in frames (PS2 waits for
 * refresh and slows when late), so this clock sets pacing: `due` advances one period per frame without drift.
 * Delays below SKIP_LAG frames are recovered by subsequent frames starting without waiting. Above that,
 * advance one undrawn frame (~4,5 ms instead of ~20) before each drawn frame, and two only above 2 × SKIP_LAG:
 * spread a spike instead of a three-frame jump. Delays above MAX_LAG frames (disc read, system pause) are
 * considered lost rather than recovered at once. Average speed remains real time. */
#define SKIP_LAG 2
#define MAX_LAG (hz / 4)
static SceUInt64 due, period, slice_start;
static unsigned pace_generation;
/* Between transition batches (transition.c), inside live_frame: the previous image stays visible and counts as
 * a drawn pacing frame. Each batch is a frame for worst logic time. */
static void transition_wait(void) {
    SceUInt64 now = sceKernelGetProcessTimeWide(), t = now - slice_start;
    logic_worst = t > logic_worst ? t : logic_worst;
    vita_resume_deadline(&due, now, period, &pace_generation);
    /* Do not sleep until frame end: waiting draws nothing new, so padding every batch to 20 ms only lengthened
     * black fades. Count a held frame once its time has elapsed so it is not recovered later. */
    if (now >= due) {
        if (now - due >= MAX_LAG * period) due = now;
        due += period;
    }
    slice_start = sceKernelGetProcessTimeWide();
}
/* List thread (lhilos.c): convert a submission buffer, save its breakdown and return it to logic for refilling. */
static LiveFrame slot_meta[2];
static u32 slot_trap[2];
static const Scene *lists_job(void *arg, unsigned slot) {
    const Lists *in = arg;
    const Scene *s = live_draw(in);
    slot_meta[slot] = meta[in - sends], slot_trap[slot] = traps[in - sends];
    sceKernelSignalSema(free_sema, 1);
    return s;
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
        slice_start = start;
        for (int k = lag >= 2 * SKIP_LAG * period ? 2 : lag >= SKIP_LAG * period; k-- && !r;)
            r = live_frame(&sends[i & 1], 0), skipped++, skips++, game_frames++, due += period;
        due += period;
        SceUInt64 skip_us = sceKernelGetProcessTimeWide() - start;
        start += skip_us;
        if (profile_enabled) profile_begin();
        u64 held = transition_held_us;
        slice_start = start;
        if (!r) r = live_frame(&sends[i & 1], 1), game_frames++;
        SceUInt64 t = sceKernelGetProcessTimeWide() - start;
        live_lod_frame(t);
        if (profile_enabled) profile_end(t);
        if (profile_enabled) t = sceKernelGetProcessTimeWide() - start;
        SceUInt64 last = sceKernelGetProcessTimeWide() - slice_start;
        logic_us += t - (transition_held_us - held), logic_worst = last > logic_worst ? last : logic_worst;
        meta[i & 1] = live_stats.last, meta[i & 1].skipped = skips, meta[i & 1].us[LIVE_SKIP] = (u32)skip_us;
        traps[i & 1] = r;
        if (r) trapped = r;
        if (lhilos) lh_put(sends + (i & 1));
        else sceKernelSignalSema(ready_sema, 1);
        if (r) break;
    }
    return 0;
}

#ifndef GIT_HASH
#define GIT_HASH "unknown"   /* build.sh passes the git short hash */
#endif
#define APP_VERSION "pes6-vita 1.0 (" GIT_HASH ")"

int main(void) {
    if (!vita_resume_start()) fail("Cannot register the power callback", "");
    ram = load(DIR "live-ram.bin", 32 << 20);
    spr = load(DIR "live-spr.bin", 0x4000);
    vram = load(DIR "live-vram.bin", 4 << 20);
    int first = shark_init(NULL), second = first < 0 ? shark_init("ur0:data/external/libshacccg.suprx") : 0;
    if (first < 0 && second < 0) fail("Cannot load libshacccg.suprx", "Must be in ur0:data/");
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
    if (profile_requested) {
        if (!profile_start()) fail("Cannot start profiler", "Neither core 3 nor 2 is available");
        live_profile_select(1);
    }
    copies_config(copy_core_req, copy_prio_req);
    split_config(split_core_req, split_prio_req);
    live_split(split_requested);                /* Animation and skeletons on another core (split.c) */
    live_timer(microseconds);
    transition_setup(batch, transition_wait, microseconds);
    transition_pause_us = pause_ms * 1000;
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    read_pad();
    if (!live_disc(DIR "pes6.iso")) fail("User ISO is missing or unreadable", DIR "pes6.iso");
    if (sfx_enabled) sfx_ready = live_sfx_init();
    if (voz_enabled) voz_ready = live_voz_init(DIR "pes6.iso");
    if (sfx_ready || voz_ready) audio_ready = audio_start();
    live_disc_async(1);                         /* Reads on core 3, like the IOP; without a thread, read immediately */
    if (lhilos) lhilos = lh_start(lists_job);   /* Without GFX_POOL or a thread, use the draw thread */
    free_sema = sceKernelCreateSema("free", 0, 2, 2, NULL);
    ready_sema = sceKernelCreateSema("ready", 0, 0, 2, NULL);
    /* This draw thread uses core 1; logic uses core 0. */
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x20000);
    SceUID logic = sceKernelCreateThread("logic", logic_thread, 0x10000100, 2 << 20, 0, 0x10000, NULL);
    if (logic < 0 || sceKernelStartThread(logic, 0, NULL) < 0) fail("Cannot create logic thread", "");
    if (!report_start()) fail("Cannot create report thread", "");
    SceUInt64 lists_us = 0, lists_worst = 0, cpu = 0, gpu = 0, gpu_frames = 0, begin = sceKernelGetProcessTimeWide(), shown = begin;
    SceUInt64 draw_wait = 0, draw_since = begin;   /* Draw thread: submission wait (or scene wait with lhilos) */
    unsigned frames = 0, pool_gen = 0, pool_vertices = 0, slot = 0;
    static Warning warn_copy[WARNINGS];
    const Warning *warnings = lists_warnings;
    for (int done = 0; !done;) {
        const Scene *s;
        LiveFrame note;
        u32 trap;
        SceUInt64 tw = sceKernelGetProcessTimeWide(), t0, t1;
        if (lhilos) {
            unsigned us;
            s = lh_get(&slot, &us);
            t1 = sceKernelGetProcessTimeWide(), t0 = t1 - us, draw_wait += t1 - tw;
            note = slot_meta[slot], trap = slot_trap[slot];
            memcpy(warn_copy, lh_warnings[slot], sizeof warn_copy), warnings = warn_copy;   /* The slot is reused on release */
        } else {
            sceKernelWaitSema(ready_sema, 1, NULL);
            SceUInt64 copies_before = copies_reader_us();
            t0 = sceKernelGetProcessTimeWide(), draw_wait += t0 - tw;
            s = live_draw(&sends[frames & 1]);
            t1 = sceKernelGetProcessTimeWide();
            /* live_draw waits for each send's copies as it goes: that wait still counts as waiting for the sends, not lists.c */
            SceUInt64 copies_wait = copies_reader_us() - copies_before;
            if (copies_wait > t1 - t0) copies_wait = t1 - t0;
            t0 += copies_wait, draw_wait += copies_wait;
            note = meta[frames & 1], trap = traps[frames & 1];
        }
        lists_us += t1 - t0, lists_worst = t1 - t0 > lists_worst ? t1 - t0 : lists_worst;
        note.us[LIVE_LISTS] = (u32)(t1 - t0);
        for (unsigned k = 0; k < s->textures; k++)
            if (s->texture[k].pixels) note.textures++, note.tex_kb += s->texture[k].w * s->texture[k].h * (s->texture[k].palette ? 1 : 4) / 1024;
        note.vertices = s->pool_vertices - (s->pool_gen == pool_gen ? pool_vertices : 0);
        pool_gen = s->pool_gen, pool_vertices = s->pool_vertices;
        if (ready) scene_load(s), scene_draw();
        else { glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }
        if (lhilos) lh_release();                       /* The scene is in OpenGL: return its set to the list thread */
        else sceKernelSignalSema(free_sema, 1);         /* And the buffer to logic (with lhilos, the list thread returns it) */
        SceUInt64 t2 = sceKernelGetProcessTimeWide();
        /* Waiting for GPU completion every frame serialized GPU and CPU: measure only one out of every 60.
         * vitaGL has already copied the scene. */
        if (frames % 60 == 59) glFinish(), gpu += sceKernelGetProcessTimeWide() - t2, gpu_frames++;
        cpu += t2 - t1;
        frames++;
        SceUInt64 t3 = sceKernelGetProcessTimeWide();
        vglSwapBuffers(GL_FALSE);
        SceUInt64 t4 = sceKernelGetProcessTimeWide();
        note.us[LIVE_SCENE] = (u32)(t2 - t1), note.us[LIVE_SWAP] = (u32)(t4 - t3), note.us[LIVE_SHOWN] = (u32)(t4 - shown), shown = t4;
        if (!trap) live_note(&note);
        read_pad();
        done = trap != 0;
        if (!done && (frames % 150 || __atomic_load_n(&report_busy, __ATOMIC_ACQUIRE))) continue;
        if (profile_enabled) profile_write(DIR "perfil.txt");
        while (__atomic_load_n(&report_busy, __ATOMIC_ACQUIRE)) sceKernelDelayThread(1000);   /* Only on completion */
        double seconds = (sceKernelGetProcessTimeWide() - begin) / 1e6;
        FILE *f = fmemopen(report, sizeof report, "w");
        if (!f) continue;
        fputs(APP_VERSION "\n", f);
        fprintf(f, "%u frames in %.1f s: %.1f frames per second, at %dx%d, CPU %d MHz, GPU %d MHz\n", frames, seconds, frames / seconds,
                WIDTH, HEIGHT, scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency());
        fprintf(f, "Pacing: %u Hz, vsync %d; %u game frames (%.1f %% of real speed), %u drawn, %u undrawn to "
                "recover lateness (one per drawn frame at %u ms late, two at %u), %u lost to delays above %u ms\n", hz, vsync, game_frames, game_frames * 100.0 / (seconds * hz),
                frames, skipped, SKIP_LAG * 1000 / hz, 2 * SKIP_LAG * 1000 / hz, lost, MAX_LAG * 1000 / hz);
        fprintf(f, "Variant (%s): pool=%d map=%d tex=%d focus=%d flat=%d state=%d bones22=%d tex8=%d mesh=%d sfx=%d voz=%d split=%d splitcore=%d splitprio=%d copycore=%d copyprio=%d copiacola=%d copiamin=%u publico=%d lod=%u lodms=%u lhilos=%d (focus_shader=%s)\n",
                debug_loaded ? "debug.txt" : "default",
                !!(gfx_flags & GFX_POOL), !!(gfx_flags & GFX_POOL_MAP), !!(gfx_flags & GFX_TEX_CACHE),
                !!(gfx_flags & GFX_FOCUS), !!(gfx_flags & GFX_FLAT), !!(gfx_flags & GFX_STATE_CACHE),
                !!(gfx_flags & GFX_BONES22), !!(gfx_flags & GFX_TEX8), !!(gfx_flags & GFX_MESH_CACHE), sfx_enabled, voz_enabled,
                split_enabled(), split_enabled() ? split_core() : (split_core_req == 3 ? 3 : 2), split_prio(),
                copies_core() >= 0 ? copies_core() : (copy_core_req == 3 ? 3 : 2), copies_prio(), copy_queue, copy_min,
                publico, lod, lod_ms, lhilos, scene_focus_ready() ? "ok" : "off");
        fprintf(f, "Aspect: %s\n", aspect_wide ? "16:9" : "4:3");
        fprintf(f, "Game logic, drawing and submission (core 0): %.3f ms average, %.3f worst (per transition batch)\n", logic_us / 1000.0 / frames, logic_worst / 1000.0);
        fprintf(f, "Transitions: batches of %u steps (0: all at once), %u frames presented between batches; setup pauses from %u ms (0: off), %u frames\n",
                batch, transition_holds, pause_ms, transition_pauses);
        fprintf(f, "Sampling profiler: %d\n", profile_enabled);
        live_times(f);
        fprintf(f, "Lists to scene (lists.c, core %d): %.3f ms average, %.3f worst\n", lhilos ? lh_core : 1, lists_us / 1000.0 / frames, lists_worst / 1000.0);
        {
            SceUInt64 now = sceKernelGetProcessTimeWide();
            fprintf(f, "Draw thread (core 1): %.3f ms per frame working, %.3f waiting for %s\n", (now - draw_since - draw_wait) / 1000.0 / frames,
                    draw_wait / 1000.0 / frames, lhilos ? "scene" : "submissions");
            if (lhilos) {
                u64 n = __atomic_load_n(&lh_stats.frames, __ATOMIC_RELAXED);
                if (n) fprintf(f, "List thread (core %d): %.3f ms per frame working, %.3f worst; %.3f waiting for submissions and %.3f for a free scene\n", lh_core,
                               __atomic_load_n(&lh_stats.work_us, __ATOMIC_RELAXED) / 1000.0 / n, __atomic_load_n(&lh_stats.worst_us, __ATOMIC_RELAXED) / 1000.0,
                               __atomic_load_n(&lh_stats.wait_in_us, __ATOMIC_RELAXED) / 1000.0 / n, __atomic_load_n(&lh_stats.wait_slot_us, __ATOMIC_RELAXED) / 1000.0 / n);
            }
        }
        if (ready) fprintf(f, "Draw CPU: %.3f ms\nGPU (wait for completion): %.3f ms\n", cpu / 1000.0 / frames, gpu_frames ? gpu / 1000.0 / gpu_frames : 0.0);
        else fputs("Shaders failed to compile\n", f);
        fprintf(f, "Simulated refreshes: %u\n", *(u32 *)(ram + 0x3E9830));
        fprintf(f, "Disc: %u reads, %llu bytes; VU0: %u runs\n", live_stats.disc_reads,
                (unsigned long long)live_stats.disc_bytes, live_stats.vu0_runs);
        if (trapped == LIVE_LEFT_MATCH)
            fprintf(f, "Left the match: the frame limiter (%08x) waits for a vblank; pes6live only runs the match, not the menus\n", (unsigned)trapped);
        else if (trapped) fprintf(f, "Trap: unknown target or unsupported instruction at %08x\n", (unsigned)trapped);
        fprintf(f, "DMA to other channels %u, other registers %u (last %08x)\n", live_stats.other_dma, live_stats.other_io, (unsigned)live_stats.last_io);
        for (const Warning *w = warnings; w < warnings + WARNINGS && w->text; w++)
            fprintf(f, "Warning: %s: %llx (%u times)\n", w->text, w->value, w->times);
        {
            u64 blocks = __atomic_load_n(&audio_blocks, __ATOMIC_RELAXED);
            double block_us = 1000000.0 * SFX_GRAIN / SFX_RATE;
            if (!sfx_enabled) fputs("Sound (sfx): disabled\n", f);
            else if (!sfx_ready || !audio_ready || audio_port_err) fprintf(f, "Sound (sfx): not started (port %d)\n", audio_port_err);
            else {
                u64 busy = __atomic_load_n(&sfx_mix_us, __ATOMIC_RELAXED);
                u64 worst = __atomic_load_n(&sfx_mix_worst, __ATOMIC_RELAXED);
                fprintf(f, "Sound (sfx, core %d, block %d): %.3f ms average, %.3f worst (%.1f %% of core); %llu blocks, %u commands\n",
                        audio_core, SFX_GRAIN, blocks ? busy / 1000.0 / blocks : 0.0, worst / 1000.0,
                        blocks ? busy * 100.0 / (blocks * block_us) : 0.0, (unsigned long long)blocks, live_stats.sfx_cmds);
            }
            if (!voz_enabled) fputs("Commentary/music (voz): disabled\n", f);
            else if (!voz_ready || !audio_ready || audio_port_err) fprintf(f, "Commentary/music (voz): not started (port %d)\n", audio_port_err);
            else {
                u64 busy = __atomic_load_n(&voz_mix_us, __ATOMIC_RELAXED);
                u64 worst = __atomic_load_n(&voz_mix_worst, __ATOMIC_RELAXED);
                u32 clips = __atomic_load_n(&voz_stats.clips, __ATOMIC_RELAXED);
                u32 reads = __atomic_load_n(&voz_stats.reads, __ATOMIC_RELAXED);
                u64 rbytes = __atomic_load_n(&voz_stats.read_bytes, __ATOMIC_RELAXED);
                u64 rus = __atomic_load_n(&voz_stats.read_us, __ATOMIC_RELAXED);
                u64 rworst = __atomic_load_n(&voz_stats.read_worst_us, __ATOMIC_RELAXED);
                u32 uruns = __atomic_load_n(&voz_stats.underruns, __ATOMIC_RELAXED);
                fprintf(f, "Commentary/music (voz, mixer core %d, I/O core %d): %.3f ms average, %.3f worst (%.1f %% of core); "
                        "%u clips, %u reads (%llu KB, %.1f ms total, %.1f worst), %u waits\n",
                        audio_core, voz_stats.io_core, blocks ? busy / 1000.0 / blocks : 0.0, worst / 1000.0,
                        blocks ? busy * 100.0 / (blocks * block_us) : 0.0, clips, reads, (unsigned long long)(rbytes / 1024),
                        rus / 1000.0, rworst / 1000.0, uruns);
            }
        }
        fprintf(f, "live.txt writes (separate thread, core %d): %.1f ms worst\n", report_core, report_worst / 1000.0);
        {
            SceUInt64 now = sceKernelGetProcessTimeWide();
            double wall_us = seconds * 1e6;
            if (wall_us < 1.0) wall_us = 1.0;
            u64 draw_work = now - draw_since > draw_wait ? now - draw_since - draw_wait : 0;
            u64 cwork = copies_work_us(), cspin = copies_spin_us();
            u64 swork = split_enabled() ? split_work_us() : 0;
            u64 lhwork = lhilos ? __atomic_load_n(&lh_stats.work_us, __ATOMIC_RELAXED) : 0;
            u64 awork = audio_ready ? __atomic_load_n(&sfx_mix_us, __ATOMIC_RELAXED) + __atomic_load_n(&voz_mix_us, __ATOMIC_RELAXED) : 0;
            u64 viowork = voz_ready ? __atomic_load_n(&voz_stats.read_us, __ATOMIC_RELAXED) : 0;
            u64 dwork = live_stats.disc_us;
            u64 rwork = __atomic_load_n(&report_total_us, __ATOMIC_RELAXED);
            fprintf(f, "Work per core (ms/frame and %% of wall time over %.1f s):\n", seconds);
            for (int c = 0; c < 4; c++) {
                int any = 0;
                u64 cpu_sum = 0;
                fprintf(f, "  Core %d:", c);
                if (c == 0) {
                    fprintf(f, " logic(prio +0) %.3f ms (%.1f%%)", logic_us / 1000.0 / frames, logic_us * 100.0 / wall_us);
                    cpu_sum += logic_us; any = 1;
                }
                if (c == 1) {
                    fprintf(f, "%s draw(prio +0) %.3f ms (%.1f%%)", any ? "," : "", draw_work / 1000.0 / frames, draw_work * 100.0 / wall_us);
                    cpu_sum += draw_work; any = 1;
                }
                if (copies_core() == c) {
                    fprintf(f, "%s copies(prio %+d) %.3f ms (%.1f%%, spin wait %.3f ms / %.1f%%)", any ? "," : "",
                            copies_prio(), cwork / 1000.0 / frames, cwork * 100.0 / wall_us, cspin / 1000.0 / frames, cspin * 100.0 / wall_us);
                    cpu_sum += cwork + cspin; any = 1;
                }
                if (split_enabled() && split_core() == c) {
                    fprintf(f, "%s split(prio %+d) %.3f ms (%.1f%%)", any ? "," : "",
                            split_prio(), swork / 1000.0 / frames, swork * 100.0 / wall_us);
                    cpu_sum += swork; any = 1;
                }
                if (lhilos && lh_core == c) {
                    fprintf(f, "%s lists(prio +1) %.3f ms (%.1f%%)", any ? "," : "",
                            lhwork / 1000.0 / frames, lhwork * 100.0 / wall_us);
                    cpu_sum += lhwork; any = 1;
                }
                if (audio_ready && audio_core == c) {
                    fprintf(f, "%s audio(prio +0) %.3f ms (%.1f%%)", any ? "," : "",
                            awork / 1000.0 / frames, awork * 100.0 / wall_us);
                    cpu_sum += awork; any = 1;
                }
                if (voz_ready && voz_stats.io_core == c) {
                    fprintf(f, "%s voz_io(prio +0) %.3f ms I/O (%.1f%%)", any ? "," : "",
                            viowork / 1000.0 / frames, viowork * 100.0 / wall_us);
                    any = 1;
                }
                if (live_disc_core() == c) {
                    fprintf(f, "%s disc(prio +0) %.3f ms I/O (%.1f%%)", any ? "," : "",
                            dwork / 1000.0 / frames, dwork * 100.0 / wall_us);
                    any = 1;
                }
                if (report_core == c) {
                    fprintf(f, "%s report(prio +0) %.3f ms I/O (%.1f%%)", any ? "," : "",
                            rwork / 1000.0 / frames, rwork * 100.0 / wall_us);
                    any = 1;
                }
                if (!any) fputs(" idle", f);
                else if (c >= 2) fprintf(f, " | total CPU %.3f ms (%.1f%%)", cpu_sum / 1000.0 / frames, cpu_sum * 100.0 / wall_us);
                fputc('\n', f);
            }
        }
        report_len = ftell(f);
        fclose(f);
        report_busy = 1;
        sceKernelSignalSema(report_sema, 1);
    }
    while (__atomic_load_n(&report_busy, __ATOMIC_ACQUIRE)) sceKernelDelayThread(1000);
    if (trapped == LIVE_LEFT_MATCH) {
        quit = 1;
        fail("The match is over: pes6live only runs the match, not the menus.", "Use pes6boot to go back to the menus.");
    }
    quit = 1;
    sceKernelSignalSema(free_sema, 2);
    sceKernelWaitThreadEnd(logic, NULL, NULL);
    if (audio_tid >= 0) sceKernelWaitThreadEnd(audio_tid, NULL, NULL);
    if (voz_ready) live_voz_stop();
    if (profile_enabled) { profile_stop(); profile_write(DIR "perfil.txt"); }
    sceKernelExitProcess(0);
}
