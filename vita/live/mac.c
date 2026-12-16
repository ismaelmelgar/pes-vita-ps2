/* Mac live-match harness: built and run by tools/live.py. live-mac DIR FRAMES [--iso DISCO.iso] [--wav
 * SALIDA.wav] [--hz 50|60] [--skip N] [-p DESDE-HASTA:BOTONES]... [--hash] [-r RAM.bin] [-o SALIDA-%d.bmp
 * FRAME...] --hash prints a per-frame RAM digest (excluding temporary stack) and scratchpad digest.
 * LIVE_SPLIT=1: split (split.c), off by default. --hz 60 sets 60 match frames per second (live_hz); --skip N
 * advances every N-th frame without drawing, as on a late Vita frame. --tandas K splits transitions into
 * K-step batches (transition.h; 0, all at once); each batch prints «frame N: hold» with its time. --pausas MS
 * holds inside long setups once the frame slice exceeds MS (decimals allowed; 0, no pauses); also printed as
 * «frame N: hold». --wav dumps match effects (sfx.c) to 48 kHz stereo WAV (requires --iso). LIVE_PUBLICO=N,
 * LIVE_LOD=N and LIVE_LOD_MS=M match publico=, lod= and lodms= in debug.txt (vita/live/README.md);
 * LIVE_LOD_TOGGLE=K turns that lod on and off every K drawn frames (test).
 * LIVE_LHILOS=1, like lhilos=1: lists.c on a pthread (lhilos.c), concurrent with next-frame logic and
 * previous-frame OpenGL upload; drawn-frame lines appear after next-frame logic (that next frame's batch lines
 * appear earlier). Off by default. -p presses hexadecimal buttons on those frames, active high using
 * docs/CONTROLS.md bits (CROSS 4000, START 8). DIR contains ram.bin, spr.bin and vram.bin. Print submission
 * size and digest per frame; save requested frame images using the same code and shaders as Vita. With -r,
 * save RAM after the last frame. */
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <time.h>
#include "live.h"
#include "lhilos.h"
#include "profile.h"
#include "transition.h"
#include "../audio/sfx.h"
#include "../audio/voz.h"
#include "../gfx/scene.h"
#include "mac_bones.h"
/* Match game frames (game overlay): scoreboard shows this count times 5400 / (match minutes × 60 × fps). */
#define PLAY_FRAMES 0xCBCDF0u
static u64 microseconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* Transition batches: the frame that would be presented between them, with compute time since the previous one. */
static int current_frame;
static u8 *live_ram;
static u64 slice_start;
static void present(void) {
    u64 now = microseconds();
    printf("frame %d: hold %u (batches and pauses), step %u; %.2f ms\n", current_frame, transition_holds + transition_pauses + 1, *(u32 *)(live_ram + 0x591DC4),
           (now - slice_start) / 1000.0);
    slice_start = microseconds();
}

static void *load(const char *dir, const char *name, size_t size) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    void *p = calloc(1, size + 16);
    if (!f || fread(p, 1, size, f) != size) { fprintf(stderr, "cannot read %s\n", path); exit(1); }
    fclose(f);
    return p;
}

static const Scene *lists_job(void *arg, unsigned slot) { (void)slot; return live_draw(arg); }

static int save(const char *path) {
    static unsigned char pixels[WIDTH * HEIGHT * 4];
    glReadPixels(0, 0, WIDTH, HEIGHT, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
    for (size_t i = 3; i < sizeof pixels; i += 4) pixels[i] = 255;
    unsigned header[] = {0x4D420000, 54 + sizeof pixels, 0, 54, 40, WIDTH, HEIGHT, 32 << 16 | 1, 0, sizeof pixels, 0, 0, 0, 0};
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return 1; }
    fwrite((char *)header + 2, 1, 54, f);
    fwrite(pixels, 1, sizeof pixels, f);
    return fclose(f) != 0 || glGetError();
}

/* Drawn frame awaiting its scene: save RAM-dependent data before logic advances (LIVE_LHILOS). */
typedef struct { int frame, buf; u32 sends, hash, vblank, counter, clock, trapped; size_t words; double ms; u64 mem; LiveFrame note; } Pending;
static int lhilos, hash_lines, out_first, out_argc, out_timings;
static const char *out_image;
static char **out_argv;
static int flush(Pending *f, Lists *buffers) {
    if (f->buf < 0) return 0;
    unsigned lists_us;
    u64 t0 = microseconds();
    const Scene *s = lhilos ? lh_get(NULL, &lists_us) : live_draw(buffers + f->buf);
    if (!lhilos) lists_us = (unsigned)(microseconds() - t0);
    int failed = 0;
    if (out_timings && !f->trapped) f->note.us[LIVE_LISTS] = lists_us, live_note(&f->note);
    if (out_image) scene_load(s);              /* For all frames: textures arrive only when changed */
    printf("frame %d: %u submissions, %zu bytes, digest %08x; %u batches, %u vertices; vblank %u, counter %u, clock %u; %.2f ms\n", f->frame, f->sends,
           f->words * 4, f->hash, s->draws, s->vertices, f->vblank, f->counter, f->clock, f->ms);
    if (hash_lines) printf("frame %d: memory %016llx\n", f->frame, (unsigned long long)f->mem);
    if (f->trapped) printf("trap: unknown target or unsupported instruction at %08x (ra %08x)\n", f->trapped, live_stats.trap_ra), failed = 1;
    for (int i = out_first; !f->trapped && i < out_argc; i++) {
        if (atoi(out_argv[i]) != f->frame) continue;
        char path[1024];
        snprintf(path, sizeof path, out_image, f->frame);
        scene_draw();
        failed |= save(path);
    }
    if (lhilos) lh_release();
    f->buf = -1;
    return failed;
}

static int gl_setup(void) {
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint n;
    GLuint target, frame, depth;
    if (CGLChoosePixelFormat(attributes, &format, &n) || CGLCreateContext(format, NULL, &context)) return 0;
    CGLSetCurrentContext(context);
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH, HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, target, 0);
    glGenRenderbuffersEXT(1, &depth);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, depth);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT24, WIDTH, HEIGHT);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, depth);
    return scene_setup();
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    /* Optional raw per-model matrices; deliberately outside the measured frame time. */
    const char *bones_path = getenv("LIVE_BONE_DUMP");
    FILE *bones = bones_path ? fopen(bones_path, "wb") : NULL;
    if (bones_path && !bones) { perror(bones_path); return 1; }
    /* Complete DMA packets, after their copy fence, for byte-for-byte host checks. */
    const char *dma_path = getenv("LIVE_DMA_DUMP");
    FILE *dma_dump = dma_path ? fopen(dma_path, "wb") : NULL;
    if (dma_path && !dma_dump) { perror(dma_path); return 1; }
    if (argc < 3) { fputs("usage: live-mac DIR FRAMES [--iso DISCO.iso] [--wav SALIDA.wav] [--no-sfx] [--no-voz] [--hz 50|60] [--skip N] [--tandas K] [--pausas MS] [-p DESDE-HASTA:BOTONES]... [-r RAM.bin] [-o SALIDA-%d.bmp FRAME...]\n", stderr); return 1; }
    const char *ram_out = NULL, *image = NULL, *disc = NULL, *wav_path = NULL;
    int frames = atoi(argv[2]), hash_ram = 0, done = 0, first_image = argc, failed = 0, timings = 0, presses = 0, profile = 0, hz = 50, skip = 0, batch = TRANSITION_BATCH, wav_sfx = 1, wav_voz = 1;
    double pause_ms = TRANSITION_PAUSE_MS;
    struct { int from, to; unsigned buttons; } press[64];
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "-r") && i + 1 < argc) ram_out = argv[++i];
        else if (!strcmp(argv[i], "--iso") && i + 1 < argc) disc = argv[++i];
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav_path = argv[++i];
        else if (!strcmp(argv[i], "--no-sfx")) wav_sfx = 0;
        else if (!strcmp(argv[i], "--no-voz")) wav_voz = 0;
        else if (!strcmp(argv[i], "--timings")) timings = 1;
        else if (!strcmp(argv[i], "--hz") && i + 1 < argc) hz = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--skip") && i + 1 < argc) skip = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--tandas") && i + 1 < argc) batch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--pausas") && i + 1 < argc) pause_ms = atof(argv[++i]);
        else if (!strcmp(argv[i], "--profile")) profile = 1;
        else if (!strcmp(argv[i], "--hash")) hash_ram = 1;
        else if (!strcmp(argv[i], "-p") && i + 1 < argc && presses < 64) {
            if (sscanf(argv[++i], "%d-%d:%x", &press[presses].from, &press[presses].to, &press[presses].buttons) != 3) { fprintf(stderr, "-p %s: FROM-TO:BUTTONS\n", argv[i]); return 1; }
            presses++;
        }
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) { image = argv[++i]; first_image = i + 1; break; }
    }
    u8 *ram = load(argv[1], "ram.bin", 32 << 20), *spr = load(argv[1], "spr.bin", 0x4000);
    lists_init(load(argv[1], "vram.bin", 4 << 20));
    if (image && !gl_setup()) { fputs("no OpenGL or shaders failed to compile\n", stderr); return 1; }
    if (hz != 50 && hz != 60) { fputs("--hz: 50 or 60\n", stderr); return 1; }
    live_init(ram, spr);
    live_ram = ram;
    transition_setup(batch, present, microseconds);
    transition_pause_us = (unsigned)(pause_ms * 1000 + 0.5);
    if (hz == 60) live_hz(60);
    /* Like publico= and lod= in Vita debug.txt (live.h); unchanged without variables. */
    if (getenv("LIVE_PUBLICO")) live_publico(atoi(getenv("LIVE_PUBLICO")));
    if (getenv("LIVE_COPIAMIN")) live_copy_min((unsigned)atoi(getenv("LIVE_COPIAMIN")));   /* copiamin= of the Vita */
    if (getenv("LIVE_COPIACOLA")) live_copy_queue(atoi(getenv("LIVE_COPIACOLA")));   /* 0: previous copy split (live.h) */
    if (getenv("LIVE_LOD")) live_lod((unsigned)atoi(getenv("LIVE_LOD")), getenv("LIVE_LOD_MS") ? (unsigned)atoi(getenv("LIVE_LOD_MS")) : 0);
    if (getenv("LIVE_LOD_TOGGLE")) live_lod_toggle((unsigned)atoi(getenv("LIVE_LOD_TOGGLE")));   /* test: lod on and off every N drawn frames */
    if (profile) {
        if (!profile_start()) { fputs("cannot start profiler\n", stderr); return 1; }
        live_profile_select(1);
    }
    live_split(getenv("LIVE_SPLIT") && atoi(getenv("LIVE_SPLIT")));   /* LIVE_SPLIT=1: split across two threads (off by default) */
    if (timings) live_timer(microseconds);
    if (disc && !live_disc(disc)) { fprintf(stderr, "cannot open ISO: %s\n", disc); return 1; }
    FILE *wav = NULL;
    u64 sfx_mix_us = 0, voz_mix_us = 0;
    u32 wav_samples = 0;
    int sfx_peak = 0, sfx_on = 0, voz_on = 0;
    if (wav_path) {
        if (!disc) { fputs("--wav requires --iso\n", stderr); return 1; }
        if (wav_sfx && !live_sfx_init()) { fputs("cannot load sound banks from ISO\n", stderr); return 1; }
        sfx_on = wav_sfx;
        if (wav_voz && !live_voz_init(disc)) { fputs("cannot open ISO for ADX streaming\n", stderr); return 1; }
        voz_on = wav_voz;
        wav = fopen(wav_path, "wb");
        if (!wav) { perror(wav_path); return 1; }
        fwrite("RIFF\0\0\0\0WAVEfmt \x10\0\0\0\1\0\2\0\x80\xbb\0\0\0\xee\2\0\4\0\x10\0data\0\0\0\0", 1, 44, wav);
    }
    static Lists buffers[2];
    lhilos = getenv("LIVE_LHILOS") && atoi(getenv("LIVE_LHILOS"));
    if (lhilos && !lh_start(lists_job)) { fputs("LIVE_LHILOS: cannot create thread (requires GFX_POOL)\n", stderr); return 1; }
    hash_lines = hash_ram, out_image = image, out_first = first_image, out_argc = argc, out_argv = argv, out_timings = timings;
    Pending prev = {.buf = -1}, cur;
    double total = 0;
    for (int frame = 1; frame <= frames; frame++) {
        unsigned down = 0;
        for (int i = 0; i < presses; i++) if (frame >= press[i].from && frame <= press[i].to) down |= press[i].buttons;
        live_input[0] = ~down, live_input[1] = ~down >> 8;
        current_frame = frame;
        u64 start = slice_start = microseconds();
        if (profile) profile_begin();
        int draw = !skip || frame % skip;
        int b = prev.buf == 0;                  /* Buffer not being read by the list thread */
        Lists *lists = buffers + b;
        u32 trapped = live_frame(lists, draw);
        if (trapped == LIVE_LEFT_MATCH) {       /* not a failure: the game went to the menus, which live does not run */
            printf("frame %d: left the match: the frame limiter %08x waits for a vblank (live only runs the match)\n", frame, trapped);
            break;
        }
        u64 elapsed = microseconds() - start;
        if (bones) bones_frame(bones, ram, (u32)frame);
        if (draw) live_lod_frame(elapsed);
        if (profile) profile_end(elapsed);
        double ms = (microseconds() - slice_start) / 1000.0;   /* Since the last batch, if any */
        total += ms, done++;
        if (wav) {
            int n = SFX_RATE / hz;
            static int16_t pcm[SFX_RATE / 50 * 2];
            if (sfx_on) {
                u64 t0 = microseconds();
                sfx_mix(pcm, n);
                sfx_mix_us += microseconds() - t0;
            } else memset(pcm, 0, (size_t)n * 4);
            if (voz_on) {
                u64 t0 = microseconds();
                voz_mix(pcm, n);
                voz_mix_us += microseconds() - t0;
            }
            for (int i = 0; i < n * 2; i++) {
                int v = pcm[i] < 0 ? -pcm[i] : pcm[i];
                if (v > sfx_peak) sfx_peak = v;
            }
            if (fwrite(pcm, 4, n, wav) != (size_t)n) failed = 1;
            wav_samples += (u32)n;
        }
        live_ready(lists);                      /* the copy thread may still be writing into it */
        if (dma_dump) {
            u32 header[2] = {(u32)frame, (u32)lists->words};
            if (fwrite(header, sizeof header, 1, dma_dump) != 1 ||
                fwrite(lists->data, 4, lists->words, dma_dump) != lists->words) {
                failed = 1;
                break;
            }
        }
        u32 hash = 2166136261u, sends = 0;
        for (size_t i = 0; i < lists->words; i++) hash = (hash ^ lists->data[i]) * 16777619u;
        for (const u32 *p = lists->data; p[0] != 2; p += 2 + p[1] / 4) sends++;
        if (!draw) {
            failed |= flush(&prev, buffers);
            printf("frame %d: undrawn, %u submissions; vblank %u, counter %u, clock %u; %.2f ms\n", frame, sends, *(u32 *)(ram + 0x3E9830),
                   *(u32 *)(ram + 0x3F7790), *(u32 *)(ram + PLAY_FRAMES), ms);
            if (trapped) { printf("trap: unknown target or unsupported instruction at %08x (ra %08x)\n", trapped, live_stats.trap_ra); failed = 1; break; }
            continue;
        }
        cur = (Pending){frame, b, sends, hash, *(u32 *)(ram + 0x3E9830), *(u32 *)(ram + 0x3F7790), *(u32 *)(ram + PLAY_FRAMES), trapped,
                        lists->words, ms, 0, live_stats.last};
        if (hash_ram) {                         /* RAM excluding temporary stack (0x1FEF000-0x1FFF000, as in test_frame.compare) and scratchpad */
            static u8 now_spr[0x4000];
            u64 h = 0;
            for (u32 a = 0; a < 32u << 20; a += 8) if (a - 0x1FEF000u >= 0x10000u) { u64 w; memcpy(&w, ram + a, 8); h = (h ^ w) * 0x100000001B3ull; }
            live_scratch(now_spr);
            for (u32 a = 0; a < sizeof now_spr; a += 8) { u64 w; memcpy(&w, now_spr + a, 8); h = (h ^ w) * 0x100000001B3ull; }
            cur.mem = h;
        }
        if (lhilos) lh_put(lists);              /* Convert while finishing the previous frame and advancing next-frame logic */
        failed |= flush(&prev, buffers);
        prev = cur;
        if (!lhilos || trapped) failed |= flush(&prev, buffers);
        if (trapped) { failed = 1; break; }
    }
    failed |= flush(&prev, buffers);
    printf("average %.2f ms per frame (logic, drawing and submission in C); DMA to other channels %u, other registers %u (last %08x)\n",
           total / done, live_stats.other_dma, live_stats.other_io, live_stats.last_io);
    printf("disc: %u reads, %llu bytes; VU0: %u runs\n", live_stats.disc_reads, (unsigned long long)live_stats.disc_bytes, live_stats.vu0_runs);
    if (wav) {
        u32 bytes = wav_samples * 4, riff = bytes + 36;
        fseek(wav, 4, SEEK_SET); fwrite(&riff, 4, 1, wav);
        fseek(wav, 40, SEEK_SET); fwrite(&bytes, 4, 1, wav);
        failed |= fclose(wav) != 0;
        double audio_s = (double)wav_samples / SFX_RATE;
        printf("sound: %.2f s -> %s; peak %d; sfx %u commands (%.2f ms/s); voz %u clips, %u reads (%llu KB, %.2f ms/s)\n",
               audio_s, wav_path, sfx_peak, live_stats.sfx_cmds, audio_s > 0 ? sfx_mix_us / 1000.0 / audio_s : 0.0,
               voz_stats.clips, voz_stats.reads, (unsigned long long)(voz_stats.read_bytes / 1024),
               audio_s > 0 ? voz_mix_us / 1000.0 / audio_s : 0.0);
        if (voz_on) live_voz_stop();
    }
    if (timings) live_times(stdout);
    for (int n = 0; n < 256; n++)
        if (live_stats.syscalls[n]) printf("kernel call %02x: %u times\n", n, live_stats.syscalls[n]);
    for (const Warning *w = lists_warnings; w < lists_warnings + WARNINGS && w->text; w++)
        printf("Warning: %s: %llx (%u times)\n", w->text, w->value, w->times);
    if (ram_out) {
        FILE *f = fopen(ram_out, "wb");
        failed |= !f || fwrite(ram, 1, 32 << 20, f) != 32u << 20;
        if (f) fclose(f);
        char path[1024];
        snprintf(path, sizeof path, "%s.spr", ram_out);
        live_scratch(spr);
        f = fopen(path, "wb");
        failed |= !f || fwrite(spr, 1, 0x4000, f) != 0x4000;
        if (f) fclose(f);
    }
    if (profile) {
        char path[1024]; snprintf(path, sizeof path, "%s/perfil.txt", argv[1]);
        profile_stop(); profile_write(path);
    }
    if (bones) failed |= fclose(bones) != 0;
    if (dma_dump) failed |= fclose(dma_dump) != 0;
    return failed;
}
