/* Boot drawing; preserve VIF1/GIF order and share shaders with Vita. */
#ifdef __vita__
#include <vitaGL.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#else
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../runtime/kernel.h"
#include "../gfx/scene.h"
#include "../live/copies.h"
#include "draw.h"
#include "transition.h"
#include "detail.h"
#include "sound.h"
#include "../audio/voz.h"
/* Frame submissions: channel (0 VIF1, 1 GIF), size and data. Two on Vita: the game fills one while core 1
 * draws the other. fence: copies (copies.c) still writing into data when the buffer is handed over; the draw
 * thread waits for them. index: each send's own copies and the copied ranges with their hash, as in
 * vita/live/live.c (copies_draw). */
typedef struct { u32 *data; size_t words, cap; unsigned sends, frame, scene; u32 fence; CopiesIndex index; } Buffer;
static Buffer bufs[2], *buf = bufs;
static int copier;                         /* 1: what the DMA reads from the EE RAM is copied by the copy thread (copies.c) */
static u8 *ram;                            /* EE RAM, from boot_draw_frame */
int boot_copy_queue = 1, boot_publico = -1;
/* copiamin= in debug.txt (BOOT_COPIAMIN on the Mac): chain blocks under it are copied at the kick instead of queued (0: queue
 * all). boot.txt prints the bytes copied that way, so a console log decides the threshold. */
unsigned boot_copy_min = COPIES_KNOWN_MIN;
static u64 small_bytes, small_blocks;
unsigned boot_lod = 1, boot_lod_ms = 22;  /* on by default since 1.0 (capped at level 2, 33399d5) */
#ifdef __vita__
unsigned boot_pausas = TRANSITION_PAUSE_MS;
#endif
/* Core 0 waits for the copy thread, by reason (µs, with kernel_clock_us): the previous frame's copies before the draw phase
 * (0x120E80), at the end of a frame in the menus, after a frame without drawing, before 0x139150 releases a packet block,
 * before growing the buffer and before a disc read. */
enum { WAIT_DRAW, WAIT_MENU, WAIT_SKIP, WAIT_RELEASE, WAIT_ROOM, WAIT_DISC, WAITS };
static u64 wait_us[WAITS], wait_total_us;   /* wait_total_us: never reset (boot_draw_counts) */
static u32 last_fence;                     /* copies.c mark when the last frame was handed over */
#define MATCH_SCENE 8u                 /* Match; never skip a menu frame */
#define ENTRY_SCENE 9u                 /* walk onto the pitch, before the match */
static u64 clock_us(void) { return kernel_clock_us ? kernel_clock_us() : 0; }
static void wait_copies(int reason, u32 mark) {
    u64 before = copies_stats.wait_us;
    copies_wait_until(mark);
    wait_us[reason] += copies_stats.wait_us - before;
    wait_total_us += copies_stats.wait_us - before;
}
static u8 vu0_data[4096];
static u32 vu0_top;
static void vif0(const void *data, size_t bytes) {
    const u32 *p = data, *end = p + bytes / 4;
    while (p < end) {
        u32 code = *p++, cmd = code >> 24 & 127, num = code >> 16 & 255, imm = code & 0xFFFF;
        if (!num) num = 256;
        if (cmd == 0x04) vu0_top = imm;
        else if (cmd == 0x4A) {
            if ((size_t)(end - p) < num * 2) kernel_stop("unsupported or truncated VIF0", code);
            p += num * 2;
        } else if (cmd == 0x60 || cmd == 0x69 || cmd == 0x6D) {
            u32 parts = cmd == 0x60 ? 1 : cmd == 0x69 ? 3 : 4, bits = cmd == 0x60 ? 32 : 16;
            u32 words = (parts * bits * num + 31) / 32, at = (imm & 255) * 16;
            if ((size_t)(end - p) < words || at + num * 16 > sizeof vu0_data) kernel_stop("unsupported or truncated VIF0", code);
            const u8 *src = (const u8 *)p;
            for (u32 i = 0; i < num; i++) {
                u32 v[4] = {0};
                for (u32 j = 0; j < parts; j++) {
                    if (bits == 32) memcpy(v + j, src + (i * parts + j) * 4, 4);
                    else { s16 x; memcpy(&x, src + (i * parts + j) * 2, 2); v[j] = imm & 0x4000 ? (u16)x : (s32)x; }
                }
                if (parts == 1) v[1] = v[2] = v[3] = v[0];
                memcpy(vu0_data + at + i * 16, v, 16);
            }
            p += words;
        } else if (cmd == 0x14) {
            if ((imm != 0 && imm != 2) || vu0_top >= 255) kernel_stop("unsupported or truncated VIF0", code);
            float scale = 1;
            if (imm == 2) memcpy(&scale, vu0_data + (vu0_top + 1) * 16, 4);
            for (u32 i = 0; i <= vu0_top; i++) for (u32 j = 0; j < 3; j++) {
                s32 v; memcpy(&v, vu0_data + i * 16 + j * 4, 4);
                float f = v / 16.0f;
                if (imm == 2) f = ee_mul(f, scale);
                memcpy(vu0_data + i * 16 + j * 4, &f, 4);
            }
        } else if (cmd != 0 && cmd != 0x10 && cmd != 0x11 && cmd != 0x13) kernel_stop("unsupported or truncated VIF0", code);
    }
}

static int enabled;

/* Room for n more words (plus 4 trailing zero words that lists.c may read). */
static u32 *room(size_t n) {
    if (buf->words + n + 4 > buf->cap) {
        size_t cap = (buf->words + n + 4) * 2;
        if (cap > 16u << 20) kernel_stop("excessive DMA capture", cap);
        if (copier > 0) wait_copies(WAIT_ROOM, copies_mark());
        u32 *next = realloc(buf->data, cap * 4);
        if (!next) kernel_stop("out of memory for DMA", cap);
        buf->data = next, buf->cap = cap;
    }
    return buf->data + buf->words;
}

static void append(const void *p, size_t n) {
    if (n & 3) kernel_stop("unaligned DMA", n);
    copy(room(n / 4), p, n); buf->words += n / 4;
    memset(buf->data + buf->words, 0, 16);
}

static const void *source(EE *c, u32 a, u32 n) {
    if (a >= 0x11004000u && a < 0x11005000u) {
        u32 at = a - 0x11004000u;
        if (n > sizeof vu0_data - at) kernel_stop("DMA outside VU0", a);
        return vu0_data + at;
    }
    int spr = a >> 31 || a >> 28 == 7;
    u32 at = a & (spr ? 0x3FFF : 0x1FFFFFF), size = spr ? 0x4000 : 32u << 20;
    if (n > size - at) kernel_stop("DMA outside memory", a);
    return (spr ? c->spr : c->ram) + at;
}

/* later: VIF1/GIF, read while drawing; VIF0 and scratchpad data are used immediately. As live.c's chain: the
 * cursor and capacity stay local across the per-block queue and hash calls, one room check per block, the 4
 * zero words lists.c may read past the end written once, and no hash-slot call for blocks under
 * COPIES_KNOWN_MIN (it refuses them). */
static void chain(EE *c, u32 at, int tags, int later) {
    u32 calls[8], depth = 0;
    size_t words = buf->words, cap = buf->cap;
    u32 *data = buf->data;
    for (unsigned guard = 0; guard < 1u << 20; guard++) {
        u32 t[4]; memcpy(t, source(c, at, 16), 16);
        unsigned kind = t[0] >> 28 & 7, n = (t[0] & 0xFFFF) * 16;
        int ref = kind == 0 || kind == 3 || kind == 4;
        const u8 *from = source(c, ref ? t[1] : at + 16, n);
        if (__builtin_expect(words + n / 4 + 2 + 4 > cap, 0)) {
            buf->words = words;
            room(n / 4 + 2);
            data = buf->data, cap = buf->cap;
        }
        u32 *to = data + words;
        /* As in live.c (chain): the copy thread takes everything read from the EE RAM except data inside the chain in the packet
         * arena; with copiacola=0, only references of 1 KB or more. With the data in the chain, the tag words (just before it,
         * at + 8) go in the same job. */
        int arena = !ref && copies_in_arena(c->ram, from);
        /* Blocks under COPIES_KNOWN_MIN (three in four in PES5's match, mostly 64-127 B) are copied here: queuing one cost core 0
         * more than copying it, and they get no mesh-cache hash anyway. */
        if (later && n && n >= boot_copy_min && from >= c->ram && from < c->ram + (32u << 20) && (boot_copy_queue ? !arena : ref && n >= 1024)) {
            if (tags && !ref) from -= 8, n += 8;
            else if (tags) *to++ = t[2], *to++ = t[3];
            u32 *payload = to + (tags && !ref ? 2 : 0), size = (t[0] & 0xFFFF) * 16;
            copy_later_hash(to, from, n, payload, size & ~15u,
                            size < COPIES_KNOWN_MIN ? NULL : copies_index_known(&buf->index, (u32)(payload - data), size));
        } else {
            if (tags) *to++ = t[2], *to++ = t[3];
            if (later && n && n < boot_copy_min && boot_copy_queue && !arena && from >= c->ram && from < c->ram + (32u << 20))
                small_bytes += n, small_blocks++;
            copy(to, from, n);
        }
        words = to - data + n / 4;
        n = (t[0] & 0xFFFF) * 16;
        at += ref ? 16 : 16 + n;
        if (kind == 0 || kind == 7) break;
        if (kind == 2) at = t[1];
        else if (kind == 5) {
            if (depth == 8) kernel_stop("DMA stack exhausted", at);
            calls[depth++] = at; at = t[1];
        } else if (kind == 6) {
            if (!depth) break;
            at = calls[--depth];
        }
        if (guard + 1 == 1u << 20) kernel_stop("cyclic DMA chain", at);
    }
    buf->words = words;
    memset(data + words, 0, 16);
}

/* Core 0 walking and copying the DMA chains of VIF1/GIF (live.txt "Copia listas DMA"): here it happens inside the phases and the
 * interrupt handlers that start each send, so boot.txt reports it apart (µs, with kernel_clock_us). */
static u64 collect_us, collect_sends, collect_total_us;   /* collect_total_us: never reset (boot_draw_counts) */
static void dma_chain(EE *c, unsigned channel, u32 chcr, u32 madr, u32 qwc, u32 tadr, u32 sadr);
static void dma(EE *c, unsigned channel, u32 chcr, u32 madr, u32 qwc, u32 tadr, u32 sadr) {
    if (channel != 1 && channel != 2) { dma_chain(c, channel, chcr, madr, qwc, tadr, sadr); return; }
    u64 t = clock_us();
    dma_chain(c, channel, chcr, madr, qwc, tadr, sadr);
    u64 spent = clock_us() - t;
    collect_us += spent, collect_total_us += spent, collect_sends++;
}
static void dma_chain(EE *c, unsigned channel, u32 chcr, u32 madr, u32 qwc, u32 tadr, u32 sadr) {
    if (channel == 8) { /* scratchpad a RAM */
        u32 n = qwc * 16;
        if (n > 0x4000 - sadr) kernel_stop("scratchpad DMA too large", n);
        memcpy((void *)source(c, madr & 0x1FFFFFF, n), c->spr + sadr, n);
        return;
    }
    if (channel != 0 && channel != 1 && channel != 2 && channel != 9) return;
    size_t at = buf->words;
    u32 head[2] = {channel == 2, 0};
    int later = (channel == 1 || channel == 2) && copier > 0;
    if (channel == 1 || channel == 2) append(head, 8);
    size_t begin = buf->words;
    if (chcr >> 2 & 3) chain(c, tadr, chcr >> 6 & 1, later);
    else append(source(c, madr, qwc * 16), qwc * 16);
    if (channel == 0) {
        vif0(buf->data + begin, (buf->words - begin) * 4); buf->words = at;
    } else if (channel == 9) {
        size_t n = (buf->words - begin) * 4;
        if (n > 0x4000 - sadr) kernel_stop("DMA to scratchpad too large", n);
        memcpy(c->spr + sadr, buf->data + begin, n); buf->words = at;
    } else {
        buf->data[at + 1] = (buf->words - begin) * 4; buf->sends++;   /* copy_later wakes the thread every 32 KB, as in live */
        if (later && !copies_index_send(&buf->index, (u32)at)) wait_copies(WAIT_ROOM, copies_mark());   /* no room for its mark */
    }
}

void boot_draw_sync(void) { if (copier > 0) wait_copies(WAIT_DISC, copies_mark()); }
/* In the match and its entry, the memory and logic phases do not rewrite what the last frame's copies read; the draw phase does
 * (live, saves 01-05; boot, tools/boot.py up to the match with the copies as late as possible). So they finish meanwhile. */
void boot_draw_before(void) { if (copier > 0) wait_copies(WAIT_DRAW, last_fence); }
void boot_draw_release(u32 release) {
    int whole;
    if (copier > 0) wait_copies(WAIT_RELEASE, ram ? copies_release_mark(ram, release & 0x1FFFFFF, &whole) : copies_mark());
}
/* From times() in boot.c, every 150 game frames: the same per-thread copy waits as live.txt. */
void boot_draw_times(unsigned n) {
    static u64 reader_seen, bytes_seen, blocks_seen;
    if (copier <= 0 || !n) return;
    u64 core0 = 0, reader = copies_reader_us();
    for (int k = 0; k < WAITS; k++) core0 += wait_us[k];
    printf("Copy waits per thread: core 0 %.3f ms/frame (previous frame before drawing %.3f, end of a menu frame %.3f, after a frame "
           "without drawing %.3f, packet release %.3f, buffer growth %.3f, disc read %.3f); reader of the sends (lists.c) %.3f ms/frame, "
           "worst %.3f; copy thread (core %d) %.0f bytes/frame in %.1f blocks (copiacola=%d)\n", core0 / 1000.0 / n, wait_us[WAIT_DRAW] / 1000.0 / n,
           wait_us[WAIT_MENU] / 1000.0 / n, wait_us[WAIT_SKIP] / 1000.0 / n, wait_us[WAIT_RELEASE] / 1000.0 / n, wait_us[WAIT_ROOM] / 1000.0 / n, wait_us[WAIT_DISC] / 1000.0 / n,
           (reader - reader_seen) / 1000.0 / n, copies_reader_worst_us() / 1000.0, copies_core(),
           (double)(copies_stats.queued_bytes - bytes_seen) / n, (double)(copies_stats.queued_blocks - blocks_seen) / n, boot_copy_queue);
    printf("DMA collection on core 0 (VIF1/GIF chains walked and copied or queued, inside the phases and interrupts): %.3f ms/frame "
           "in %.1f sends\n", collect_us / 1000.0 / n, (double)collect_sends / n);
    printf("Small DMA blocks copied on core 0 at the kick (under copiamin=%u B): %.0f bytes/frame in %.1f blocks\n", boot_copy_min,
           (double)small_bytes / n, (double)small_blocks / n);
    small_bytes = small_blocks = 0;
    collect_us = collect_sends = 0;
    memset(wait_us, 0, sizeof wait_us);
    reader_seen = reader, bytes_seen = copies_stats.queued_bytes, blocks_seen = copies_stats.queued_blocks;
}

void boot_draw_counts(BootDrawCounts *to) {
    *to = (BootDrawCounts){collect_total_us, wait_total_us, copies_stats.queued_bytes, copies_stats.queued_blocks, buf->sends,
                           (unsigned)(buf->words * 4)};
}

/* The drawing side's share of each game frame, written by the thread that draws (core 1 on the Vita) and read by core 0 when it
 * prints the worst frames of a block: frame is stored last and checked again after the copy, so a slot being rewritten is skipped. */
typedef struct { unsigned frame, draws, vertices, textures, texture_bytes, lists_us, wait_us, gl_us; } FrameNote;
static FrameNote notes[256];
static void note_frame(unsigned frame, const Scene *s, u64 lists_us, u64 wait_us, u64 gl_us) {
    FrameNote *n = notes + (frame & 255);
    __atomic_store_n(&n->frame, ~0u, __ATOMIC_RELEASE);
    unsigned count = 0, bytes = 0;
    for (unsigned i = 0; i < s->textures; i++) {
        const Texture *t = s->texture + i;
        if (t->pixels) count++, bytes += t->w * t->h * (t->palette ? 1 : 4) + (t->palette ? 1024 : 0);
    }
    n->draws = s->draws, n->vertices = s->vertices, n->textures = count, n->texture_bytes = bytes;
    n->lists_us = (unsigned)lists_us, n->wait_us = (unsigned)wait_us, n->gl_us = (unsigned)gl_us;
    __atomic_store_n(&n->frame, frame, __ATOMIC_RELEASE);
}
int boot_draw_frame_note(unsigned frame, char *out, unsigned long size) {
    const FrameNote *slot = notes + (frame & 255);
    if (__atomic_load_n(&slot->frame, __ATOMIC_ACQUIRE) != frame) return 0;
    FrameNote n = *slot;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&slot->frame, __ATOMIC_ACQUIRE) != frame) return 0;
    snprintf(out, size, "lists.c %.3f ms (plus %.3f waiting for copies), %u draws, %u vertices, %u textures uploaded (%u bytes), "
             "OpenGL load and draw %.3f ms", n.lists_us / 1000.0, n.wait_us / 1000.0, n.draws, n.vertices, n.textures, n.texture_bytes,
             n.gl_us / 1000.0);
    return 1;
}

/* Passes the sends through lists.c, each one once its own copies are done, and waits for fence (copies.c, copies_draw). */
static const Scene *lists(const Buffer *b, u32 fence) { return copies_draw(b->data, b->words, &b->index, fence); }

unsigned boot_buttons(unsigned frame, unsigned automatic) {
#ifdef __vita__
    (void)frame; (void)automatic;
    return boot_vita_buttons();
#else
    const char *p = getenv("BOOT_PRESS");
    if (!p) return automatic;
    unsigned buttons = 0, from, to, bits; int n;
    while (sscanf(p, "%u-%u:%x%n", &from, &to, &bits, &n) == 3) {
        if (frame >= from && frame <= to) buttons |= bits;
        p += n; if (*p != ',') break; p++;
    }
    return buttons;
#endif
}
#ifndef __vita__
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
#endif

#ifdef __vita__
/* As in vita/live/main.c: game (and EE threads) on core 0, lists.c and vitaGL on core 1, copies on core 2. One
 * game frame every 20 ms on the console clock: `due` advances one period per frame without drift. During a
 * match, when at least one frame late, up to MAX_SKIP consecutive undrawn frames (boot.c omits 0x120E80 and
 * 0x1210E0); a delay exceeding MAX_LAG frames (disc, system) is considered lost. */
#include "../resume.h"
/* The pace is the game's own frames per second: table 0x3C54C0 {60, 50} at the 50/60 Hz setting 0x529AA8 (0 is NTSC), so one game
 * frame every 20 ms, or 16.7 with hz=60 in debug.txt (runtime/boot.c) or the NTSC mode of the game's settings screen. */
#define FPS_TABLE 0x3C54C0u
#define VIDEO_MODE 0x529AA8u
static unsigned hz = 50;
#define PERIOD (1000000u / hz)
#define MAX_SKIP 2
#define MAX_LAG 12u
static SceUID free_sema, ready_sema;
static volatile unsigned game_frames, skipped, lost, logic_frames;
static volatile SceUInt64 logic_us, logic_worst;
static SceUInt64 now_us(void) { return sceKernelGetProcessTimeWide(); }

static SceUInt64 due, resumed;
static unsigned pace_generation;
unsigned boot_tandas = TRANSITION_BATCH;
/* Between transition batches (vita/live/transition.c), on the game thread: the previous image stays visible;
 * the batch counts as a pacing turn once its time has elapsed. Waiting does not count as game time in
 * boot.txt. */
static void hold(void) {
    SceUInt64 now = now_us();
    vita_resume_deadline(&due, now, PERIOD, &pace_generation);
    if (now >= due) {      /* No sleeping: nothing new is drawn while waiting (shorter black fades) */
        if (now - due >= MAX_LAG * PERIOD) due = now;
        due += PERIOD;
    }
    resumed += now_us() - now;
}

int boot_draw_setup(void) {
    if (!boot_video_init() || !scene_setup()) return 0;
    free_sema = sceKernelCreateSema("free", 0, 1, 2, NULL);      /* The buffer not being filled by the game */
    ready_sema = sceKernelCreateSema("ready", 0, 0, 2, NULL);
    copier = copies_start() ? 1 : -1;
    transition_setup(boot_tandas, hold, clock_us);
    transition_pause_us = boot_pausas * 1000;
    if (boot_lod) live_lod(boot_lod, boot_lod_ms);
    return free_sema >= 0 && ready_sema >= 0;
}

/* Newlib's stdio on VitaSDK has no internal locking: printing from core 1 while core 0 prints/flushes stdout corrupted
 * boot.txt (duplicated/garbled lines) and risked heap buffer corruption. Core 1 formats into draw_log and core 0 writes it. */
static char draw_log[2048];
static int draw_log_ready;

/* Main thread (core 1): draw each buffer delivered by the game and write boot.txt timings every 150 drawn
 * frames. */
void boot_draw_loop(void) {
    SceUInt64 lists_us = 0, lists_worst = 0, cpu = 0, gpu = 0, gpu_frames = 0, begin = now_us();
    unsigned frames = 0, last_game = 0, last_logic = 0, last_skipped = 0, last_lost = 0;
    SceUInt64 last_logic_us = 0;
    for (;;) {
        sceKernelWaitSema(ready_sema, 1, NULL);
        const Buffer *b = bufs + (frames & 1);
        SceUInt64 copies_before = copies_reader_us(), t0 = now_us();
        const Scene *s = lists(b, b->fence);
        SceUInt64 t1 = now_us();
        /* lists() waits for each send's copies as it goes: that wait is the reader's (boot_draw_times), not lists.c's */
        SceUInt64 copies_wait = copies_reader_us() - copies_before;
        t0 += copies_wait < t1 - t0 ? copies_wait : t1 - t0;
        lists_us += t1 - t0, lists_worst = t1 - t0 > lists_worst ? t1 - t0 : lists_worst;
        scene_load(s);
        scene_draw();
        unsigned sends = b->sends, frame = b->frame, scene = b->scene, draws = s->draws;
        note_frame(frame, s, t1 - t0, copies_wait, now_us() - t1);
        sceKernelSignalSema(free_sema, 1);              /* The scene is in OpenGL: return the buffer to the game */
        SceUInt64 t2 = now_us();
        /* Waiting for GPU completion every frame serializes GPU and CPU: measure only one out of every 60. */
        if (frames % 60 == 59) glFinish(), gpu += now_us() - t2, gpu_frames++;
        cpu += t2 - t1;
        frames++;
        vglSwapBuffers(GL_FALSE);
        if (frames % 150) continue;
        double seconds = (now_us() - begin) / 1e6;
        unsigned g = game_frames, l = logic_frames, k = skipped, o = lost;
        SceUInt64 lu = logic_us, lw = logic_worst;
        logic_worst = 0;
        if (!__atomic_load_n(&draw_log_ready, __ATOMIC_ACQUIRE)) {
            FILE *f = fmemopen(draw_log, sizeof draw_log, "w");
            if (f) {
                fprintf(f, "draw %u scene %u: %u submissions, %u batches\n", frame, scene, sends, draws);
                fprintf(f, "Pacing: %.1f frames per second; %u game frames (%.1f %% of real speed), %u undrawn to recover "
                           "lateness and %u lost to delays above %u ms\n", 150 / seconds, g - last_game, (g - last_game) * 100.0 / (seconds * hz),
                           k - last_skipped, o - last_lost, MAX_LAG * PERIOD / 1000);
                fprintf(f, "Core 0 (game and EE threads, per drawn frame): %.3f ms average, %.3f worst\n",
                           l > last_logic ? (lu - last_logic_us) / 1000.0 / (l - last_logic) : 0.0, lw / 1000.0);
                if (transition_holds || transition_pauses)
                    fprintf(f, "Transitions: batches of %u steps, %u frames presented between batches; setup pauses from %u ms (0: off), %u frames\n",
                               transition_batch, transition_holds, transition_pause_us / 1000, transition_pauses);
                if (sound_stats.blocks) fprintf(f, "Sound (core %d): mix %.3f ms average and %.3f worst per 1024-sample block (%.1f %% of core); "
                                                   "%u underruns out of %u blocks, %u from commentary/music; %u commands, %u ADX clips\n", sound_stats.core,
                                                   sound_stats.mix_us / 1000.0 / sound_stats.blocks, sound_stats.mix_worst_us / 1000.0,
                                                   sound_stats.mix_us * 100.0 / (sound_stats.blocks * (1e6 * 1024 / 48000)), sound_stats.underruns,
                                                   sound_stats.blocks, voz_stats.underruns, sound_stats.commands, voz_stats.clips);
                else if (sound_stats.port_error) fprintf(f, "Sound: no audio port (%d)\n", sound_stats.port_error);
                fprintf(f, "Core 1: lists.c %.3f ms average, %.3f worst; draw CPU %.3f ms; GPU (wait for completion) %.3f ms\n",
                           lists_us / 1000.0 / 150, lists_worst / 1000.0, cpu / 1000.0 / 150, gpu_frames ? gpu / 1000.0 / gpu_frames : 0.0);
                fclose(f);
                __atomic_store_n(&draw_log_ready, 1, __ATOMIC_RELEASE);
            }
        }
        last_game = g, last_logic = l, last_skipped = k, last_lost = o, last_logic_us = lu;
        lists_us = lists_worst = cpu = gpu = gpu_frames = 0;
        begin = now_us();
    }
}
#endif

#ifndef __vita__
/* BOOT_TANDAS=K on the Mac: log each batch with the match step counter (0x591DC4) to compare with and without
 * batching. */
static void present(void) { u32 step; memcpy(&step, ram + 0x591DC4, 4); printf("batch %u: step %u\n", transition_holds + 1, step); }
#endif

int boot_draw_init(void) {
    static unsigned char empty[4 << 20];
#ifdef __vita__
    enabled = 1;
#else
    enabled = getenv("BOOT_IMAGES") != NULL;
#endif
    if (!enabled) return 1;
    lists_init(empty);
#ifndef __vita__
    if (!gl_setup()) return 0;
    copier = copies_start() ? 1 : -1;
    /* BOOT_PAUSAS=MS (decimals allowed) needs the clock (BOOT_TIMES); neither changes the state, so the runs stay identical. */
    if (getenv("BOOT_TANDAS") || getenv("BOOT_PAUSAS"))
        transition_setup(getenv("BOOT_TANDAS") ? (unsigned)atoi(getenv("BOOT_TANDAS")) : 0, present, clock_us);
    if (getenv("BOOT_PAUSAS")) transition_pause_us = (unsigned)(atof(getenv("BOOT_PAUSAS")) * 1000 + 0.5);
    if (getenv("BOOT_COPIAMIN")) boot_copy_min = (unsigned)atoi(getenv("BOOT_COPIAMIN"));
    if (getenv("BOOT_COPIACOLA")) boot_copy_queue = atoi(getenv("BOOT_COPIACOLA")) != 0;
    if (getenv("BOOT_PUBLICO")) boot_publico = atoi(getenv("BOOT_PUBLICO"));
    if (getenv("BOOT_LOD")) live_lod((unsigned)atoi(getenv("BOOT_LOD")), 0);    /* without lodms: time would change the runs */
#endif
    copies_timer(clock_us);
    kernel_dma = dma;
    return 1;
}

int boot_draw_frame(u8 *ee_ram, unsigned frame, unsigned scene) {
    if (!enabled) return 0;
    ram = ee_ram;
    /* Menus (scenes 2 and 4) rewrite some sources before their draw phase: 10 of 7200 frames changed with the copies as late as
     * possible, none in the entry and the match. Elsewhere the copies end with the frame, as before. */
    if (copier > 0 && scene != MATCH_SCENE && scene != ENTRY_SCENE) wait_copies(WAIT_MENU, copies_mark());
    detail_publico(ram, boot_publico);     /* the menus write it too: every frame (resident BSS) */
    copies_begin_frame();                  /* as live: the copy thread spins a bounded while before sleeping, fewer wakes */
#ifdef __vita__
    if (__atomic_load_n(&draw_log_ready, __ATOMIC_ACQUIRE)) {
        fputs(draw_log, stdout);              /* written with the rest, once a second (runtime/boot.c) */
        __atomic_store_n(&draw_log_ready, 0, __ATOMIC_RELEASE);
    }
    static int skipping, row;
    hz = ram[FPS_TABLE + (ram[VIDEO_MODE] != 0)] == 60 ? 60 : 50;
    /* A frame without drawing did not reach 0x120E80, and its buffer is reused at once. */
    if (skipping && copier > 0) wait_copies(WAIT_SKIP, copies_mark());
    SceUInt64 now = now_us();
    if (resumed && !skipping) {
        SceUInt64 t = now - resumed;
        logic_us += t, logic_frames++;
        if (t > logic_worst) logic_worst = t;
        live_lod_frame(t);
    }
    if (!skipping) {                       /* An undrawn frame submits nothing useful: discard it */
        buf->frame = frame, buf->scene = scene;
        buf->fence = last_fence = copies_mark();
        if (copier > 0) copies_wake();     /* the draw thread waits for them: the copy thread must not sleep on a short batch */
        sceKernelSignalSema(ready_sema, 1);
        buf = bufs + (buf == bufs);
        sceKernelWaitSema(free_sema, 1, NULL);
    }
    buf->words = 0, buf->sends = 0; copies_index_clear(&buf->index);
    now = now_us();
    vita_resume_deadline(&due, now, PERIOD, &pace_generation);
    if (!due) due = now;
    if (now >= due + MAX_LAG * PERIOD) lost += (now - due) / PERIOD, due = now;
    skipping = scene == MATCH_SCENE && row < MAX_SKIP && now >= due + PERIOD;
    if (skipping) row++, skipped++;
    else {
        row = 0;
        if (now < due) sceKernelDelayThread(due - now);
    }
    now = now_us();
    vita_resume_deadline(&due, now, PERIOD, &pace_generation);
    if (now > due && now - due >= MAX_LAG * PERIOD) due = now;
    due += PERIOD;
    game_frames++;
    resumed = now_us();
    transition_frame();
    return skipping;
#else
    if (copier > 0) { last_fence = copies_mark(); copies_wake(); }
    transition_frame();
    u64 t0 = clock_us(), waited = copies_reader_us();
    const Scene *s = lists(buf, copier > 0 ? last_fence : copies_mark());
    u64 t1 = clock_us();
    waited = copies_reader_us() - waited;
    scene_load(s);
    note_frame(frame, s, t1 - t0 > waited ? t1 - t0 - waited : 0, waited, clock_us() - t1);
    printf("draw %u scene %u: %u submissions, %zu bytes, %u batches, %u vertices\n", frame, scene, buf->sends, buf->words * 4, s->draws, s->vertices);
    const char *p = getenv("BOOT_IMAGES");
    while (*p) {
        char *end; unsigned target = strtoul(p, &end, 10);
        if (end == p) break;
        if (target == frame) {
            char path[1024];
            snprintf(path, sizeof path, "%s/frame-%04u.bmp", getenv("BOOT_OUTPUT") ? getenv("BOOT_OUTPUT") : "build/menus-dibujo", frame);
            scene_draw();
            if (save(path)) kernel_stop("cannot save image", frame);
        }
        p = *end == ',' ? end + 1 : end;
    }
    buf->words = 0, buf->sends = 0; copies_index_clear(&buf->index);
    return 0;
#endif
}

void boot_draw_finish(void) {
    if (!enabled) return;
    for (const Warning *w = lists_warnings; w < lists_warnings + WARNINGS && w->text; w++)
        printf("Warning: %s: %llx (%u times)\n", w->text, w->value, w->times);
}

