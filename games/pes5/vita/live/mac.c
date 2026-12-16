/* Profile-driven macOS host harness for the live match engine (tools/live.py).
 * Usage: live-mac DIR FRAMES [--iso PATH.iso] [--wav OUT.wav] [--hz 50|60] [-p FROM-TO:HEX]... [-o OUT-%d.bmp FRAME...]
 * DIR contains live-ram.bin (or ram.bin), live-spr.bin (or spr.bin), and live-vram.bin (or vram.bin).
 */
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <time.h>
#include "game_profile.h"
#include "live.h"
#include "copies.h"
#include "lhilos.h"
#include "transition.h"
#include "split.h"
#include "sfx.h"
#include "voz.h"
#include "scene.h"

static u64 microseconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void *load_state(const char *dir, const char *primary, const char *alt, size_t size) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, primary);
    FILE *f = fopen(path, "rb");
    if (!f && alt) {
        snprintf(path, sizeof path, "%s/%s", dir, alt);
        f = fopen(path, "rb");
    }
    void *p = calloc(1, size + 16);
    if (!f || fread(p, 1, size, f) != size) { fprintf(stderr, "cannot read %s/%s\n", dir, primary); exit(1); }
    fclose(f);
    return p;
}

static int save_bmp(const char *path) {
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

/* Batches on the Mac only count the frames they would present; LIVE_GAPS=MS also prints every interval between presented images
 * (frame ends and batch presents) longer than MS: what the player would see as a drop. */
static u64 gap_last;
static double gap_ms;
static int gap_frame;
static void gap_mark(const char *what) {
    u64 now = microseconds();
    if (gap_last && gap_ms > 0 && (now - gap_last) / 1000.0 > gap_ms) printf("gap %.2f ms before %s in frame %d\n", (now - gap_last) / 1000.0, what, gap_frame);
    gap_last = now;
}
static void present_none(void) { gap_mark("a batch present"); }

/* LIVE_PROFILE=FROM:TO (tools/live.py builds the translated code with -finstrument-functions): calls and inclusive time per EE
 * function in those frames, to build/live/live-calls.txt or LIVE_PROFILE_OUT (runtime/profile_mac.c). */
extern int profile_active;
void profile_write(const char *path);
__attribute__((weak)) int profile_active;
__attribute__((weak)) void profile_write(const char *path) { (void)path; }     /* batches on the Mac only count the frames they would present */

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) {
        fputs("usage: live-mac DIR FRAMES [--iso PATH.iso] [--wav OUT.wav] [--no-sfx] [--no-voz] [--hz 50|60] [-p FROM-TO:HEX]... [-o OUT-%d.bmp FRAME...]\n", stderr);
        return 1;
    }
    const char *image = NULL, *disc = NULL, *wav_path = NULL;
    int frames = atoi(argv[2]), first_image = argc, failed = 0, presses = 0, hz = 50, wav_sfx = 1, wav_voz = 1;
    struct { int from, to; unsigned buttons; } press[1024];
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--iso") && i + 1 < argc) disc = argv[++i];
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav_path = argv[++i];
        else if (!strcmp(argv[i], "--no-sfx")) wav_sfx = 0;
        else if (!strcmp(argv[i], "--no-voz")) wav_voz = 0;
        else if (!strcmp(argv[i], "--hz") && i + 1 < argc) hz = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-p") && i + 1 < argc && presses < 1024) {
            if (sscanf(argv[++i], "%d-%d:%x", &press[presses].from, &press[presses].to, &press[presses].buttons) != 3) return 1;
            presses++;
        } else if (!strcmp(argv[i], "-o") && i + 1 < argc) { image = argv[++i]; first_image = i + 1; break; }
    }
    u8 *ram = load_state(argv[1], "live-ram.bin", "ram.bin", 32 << 20);
    u8 *spr = load_state(argv[1], "live-spr.bin", "spr.bin", 0x4000);
    u8 *vram = load_state(argv[1], "live-vram.bin", "vram.bin", 4 << 20);
    lists_init(vram);
    if (image && !gl_setup()) { fputs("OpenGL or shader setup failed\n", stderr); return 1; }
    live_init(ram, spr);
    { void live_copy_min(unsigned); if (getenv("LIVE_COPIAMIN")) live_copy_min((unsigned)atoi(getenv("LIVE_COPIAMIN"))); }   /* copiamin= of the Vita */
    live_split(getenv("LIVE_SPLIT") && atoi(getenv("LIVE_SPLIT")));   /* LIVE_SPLIT=1: animation and skeletons on two threads */
    if (hz == 60) live_hz(60);
    extern int live_stale_off;
    live_stale_off = getenv("LIVE_STALE_OFF") && atoi(getenv("LIVE_STALE_OFF"));   /* draw stale poses, as the game does (live.c) */
    if (disc && !live_disc(disc)) { fprintf(stderr, "cannot open ISO: %s\n", disc); return 1; }
    if (disc && getenv("LIVE_DISC_ASYNC")) live_disc_async(1);
    if (getenv("LIVE_TIMES")) live_timer(microseconds);   /* LIVE_TIMES=1: per-phase times at the end, as live.txt */
    if (getenv("LIVE_TANDAS")) transition_setup((unsigned)atoi(getenv("LIVE_TANDAS")), present_none, microseconds);   /* as on the Vita: reads on their own thread */
    if (getenv("LIVE_PAUSAS")) transition_pause_us = (unsigned)atoi(getenv("LIVE_PAUSAS")) * 1000;   /* pausas=MS of the Vita (needs LIVE_TANDAS) */
    FILE *wav = NULL;
    int sfx_on = 0, voz_on = 0;
    u32 wav_samples = 0;
    if (wav_path && disc) {
        if (wav_sfx && live_sfx_init()) sfx_on = 1;
        if (wav_voz && live_voz_init(disc)) voz_on = 1;
        wav = fopen(wav_path, "wb");
        if (wav) fwrite("RIFF\0\0\0\0WAVEfmt \x10\0\0\0\1\0\2\0\x80\xbb\0\0\0\xee\2\0\4\0\x10\0data\0\0\0\0", 1, 44, wav);
    }
    static Lists buf;
    int skip_every = getenv("LIVE_SKIP") ? atoi(getenv("LIVE_SKIP")) : 0;   /* LIVE_SKIP=N: every Nth frame runs without drawing, as the Vita does when late */
    double total_ms = 0;
    u64 lists_us = 0;   /* live_draw: lists.c, core 1 on the Vita */
    int done = 0;
    for (int frame = 1; frame <= frames; frame++) {
        unsigned down = 0;
        for (int i = 0; i < presses; i++) if (frame >= press[i].from && frame <= press[i].to) down |= press[i].buttons;
        live_input[0] = ~down; live_input[1] = ~down >> 8;
        static int prof_from = -1, prof_to;
        if (prof_from < 0) prof_from = getenv("LIVE_PROFILE") && sscanf(getenv("LIVE_PROFILE"), "%d:%d", &prof_from, &prof_to) == 2 ? prof_from : 0;
        if (prof_from && frame == prof_from) profile_active = 1;
        static int poke_frame = -1; static unsigned poke_addr, poke_value, poke_size;
        if (poke_frame < 0) poke_frame = getenv("LIVE_POKE") && sscanf(getenv("LIVE_POKE"), "%d:%x:%x:%u", &poke_frame, &poke_addr, &poke_value, &poke_size) == 4 ? poke_frame : 0;
        if (frame == poke_frame && poke_size <= 4 && poke_addr + poke_size <= 32u << 20)   /* LIVE_POKE=FRAME:ADDR:VALUE:BYTES (hex address and value) writes EE RAM before that frame */
            memcpy(ram + poke_addr, &poke_value, poke_size);
        gap_frame = frame;
        if (gap_ms == 0) gap_ms = getenv("LIVE_GAPS") ? atof(getenv("LIVE_GAPS")) : -1;
        u64 t0 = microseconds();
        u32 trapped = skip_every > 1 && frame % skip_every == 0 ? live_frame(&buf, 0) : 0;
        if (!trapped) trapped = live_frame(&buf, 1);
        double ms = (microseconds() - t0) / 1000.0;
        gap_mark("the frame end");
        if (prof_from && frame == prof_to) {
            profile_active = 0;
            profile_write(getenv("LIVE_PROFILE_OUT") ? getenv("LIVE_PROFILE_OUT") : "build/live/live-calls.txt");
        }
        total_ms += ms; done++;
        if (wav) {
            int n = SFX_RATE / hz;
            static int16_t pcm[SFX_RATE / 50 * 2];
            if (sfx_on) sfx_mix(pcm, n); else memset(pcm, 0, (size_t)n * 4);
            if (voz_on) voz_mix(pcm, n);
            fwrite(pcm, 4, n, wav);
            wav_samples += (u32)n;
        }
        u64 lists_t0 = microseconds();
        const Scene *s = live_draw(&buf);
        lists_us += microseconds() - lists_t0;
        static int dump_frame = -1; static char dump_dir[900];
        if (dump_frame < 0) dump_frame = getenv("LIVE_DUMP") && sscanf(getenv("LIVE_DUMP"), "%d:%899s", &dump_frame, dump_dir) == 2 ? dump_frame : 0;
        if (frame == dump_frame) {   /* LIVE_DUMP=N:DIR writes a state directory after frame N (a new starting point) */
            static u8 now_spr[0x4000];
            live_scratch(now_spr);
            const struct { const char *name; const u8 *data; size_t size; } parts[] = {
                {"live-ram.bin", ram, 32 << 20}, {"live-spr.bin", now_spr, 0x4000}, {"live-vram.bin", vram, 4 << 20}};
            for (int i = 0; i < 3; i++) {
                char path[1024];
                snprintf(path, sizeof path, "%s/%s", dump_dir, parts[i].name);
                FILE *f = fopen(path, "wb");
                failed |= !f || fwrite(parts[i].data, 1, parts[i].size, f) != parts[i].size;
                if (f) fclose(f);
            }
        }
        if (image) scene_load(s);
        u32 vb = 0, cnt = 0;
        memcpy(&vb, ram + PROF_VBLANK_CNT, 4);
        memcpy(&cnt, ram + PROF_FRAME_COUNTER, 4);
        static double slow_ms = -1;
        if (slow_ms < 0) slow_ms = getenv("LIVE_SLOW") ? atof(getenv("LIVE_SLOW")) : 0;   /* LIVE_SLOW=MS: also print frames slower than MS */
        if (frame == 1 || frame % 50 == 0 || trapped || (slow_ms > 0 && ms > slow_ms))
        {
            printf("frame %d: %u draws, %u verts, vblank %u, counter %u; %.2f ms", frame, s->draws, s->vertices, vb, cnt, ms);
            if (getenv("LIVE_TIMES"))      /* phases of this frame in ms, in live_times order */
                for (unsigned i = 0; i < LIVE_PHASES; i++) printf("%s%.2f", i ? " " : " [", live_stats.last.us[i] / 1000.0);
            puts(getenv("LIVE_TIMES") ? "]" : "");
        }
        if (trapped == PROF_LIVE_FRAME_LIMITER) {
            printf("left the match: frame limiter %08x waits for a vblank (live only runs the match)\n", trapped);
            break;
        }
        if (trapped == PROF_LIVE_FILE_READ_AFS) {
            extern u32 live_file_trap[4];
            extern char live_file_trap_name[32];
            printf("refused read: request %08x, resource %08x, archive %08x \"%s\", reader %08x\n", live_file_trap[0], live_file_trap[1],
                   live_file_trap[2], live_file_trap_name, live_file_trap[3]);
        }
        if (trapped) {
            printf("trap: unknown target or unsupported instruction at %08x (ra %08x)\n", trapped, live_stats.trap_ra);
            failed = 1;
            break;
        }
        for (int i = first_image; i < argc; i++) {
            if (atoi(argv[i]) != frame) continue;
            char path[1024];
            snprintf(path, sizeof path, image, frame);
            scene_draw();
            failed |= save_bmp(path);
        }
    }
    if (getenv("LIVE_TIMES"))
        printf("Copies per frame: %.0f bytes in %.1f blocks, %.2f wakes, %.2f waits (%.3f ms), %.2f queue waits; copy thread work %.3f ms, spin %.3f ms, reader wait %.3f ms\n",
               (double)copies_stats.queued_bytes / done, (double)copies_stats.queued_blocks / done, (double)copies_stats.wakes / done,
               (double)copies_stats.waits / done, copies_stats.wait_us / 1000.0 / done, (double)copies_stats.queue_waits / done,
               copies_work_us() / 1000.0 / done, copies_spin_us() / 1000.0 / done, copies_reader_us() / 1000.0 / done);
    if (getenv("LIVE_TIMES")) live_times(stdout), printf("Core 1 lists.c (live_draw): %.3f ms/frame\n", done ? lists_us / 1000.0 / done : 0.0);
    printf("done: %d frames, avg %.2f ms/frame, disc %u reads (%llu B), vu0 %u, sfx %u cmds\n",
           done, done ? total_ms / done : 0.0, live_stats.disc_reads,
           (unsigned long long)live_stats.disc_bytes, live_stats.vu0_runs, live_stats.sfx_cmds);
    if (transition_holds) printf("transition frames %u\n", transition_holds);
    if (split_enabled()) split_report(stdout, (unsigned long long)done);
    if (getenv("LIVE_RAM_SUM")) {      /* FNV-1a of the EE RAM without the temporary stack (0x1FEF000-0x1FFF000, the split worker's, as PES6 --hash) */
        unsigned long long h = 1469598103934665603ull;
        for (size_t i = 0; i < 32u << 20; i++) if (i - 0x1FEF000u >= 0x10000u) h = (h ^ ram[i]) * 1099511628211ull;
        printf("ram sum %016llx\n", h);
    }
    if (wav) {
        u32 bytes = wav_samples * 4, riff = bytes + 36;
        fseek(wav, 4, SEEK_SET); fwrite(&riff, 4, 1, wav);
        fseek(wav, 40, SEEK_SET); fwrite(&bytes, 4, 1, wav);
        fclose(wav);
        if (voz_on) live_voz_stop();
    }
    for (const Warning *w = lists_warnings; w < lists_warnings + WARNINGS && w->text; w++)
        printf("Warning: %s: %llx (%u times)\n", w->text, w->value, w->times);
    return failed;
}
