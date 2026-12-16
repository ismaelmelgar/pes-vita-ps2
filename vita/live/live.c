/* Live match: one game main-loop iteration (0x1201B0) per frame, with simulated screen refresh. Collect
 * VIF1/GIF DMA transfers by following their chains, as capture() in tools/measure_gfx.py. Same protocol as
 * tools/live.py, which checks against the interpreter. */
#include <fenv.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stdio.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#else
#include <pthread.h>
#endif
#include "live.h"
#include "disc.h"
#include "copies.h"
#include "transition.h"
#include "split.h"
#include "detail.h"
#include "../audio/sfx.h"
#include "../audio/voz.h"
#include "../audio/adxt.h"

#define VBLANK 0x14AA30u               /* Refresh handler: counts at 0x3E9830 and calls its 8 notifications */
#define FRAME_SKIP 0x4FDC12u           /* 3: do not wait for screen refresh inside 0x1210E0 */
#define FRAME_VBLANKS 0x4FDC11u        /* Refreshes per frame awaited by the game */
#define LOGIC_OFF 0x3F77A4u            /* If nonzero, the main loop does not call logic */
#define MATCH_FPS 0x591BE4u            /* Match frames per second: 50 or 60 */

LiveStats live_stats;
static EE cpu;
extern void prof_ee_dispatch(EE *restrict c, u32 a);
static void (*dispatch)(EE *restrict, u32) = ee_dispatch;
void live_profile_select(int enabled) { dispatch = enabled ? prof_ee_dispatch : ee_dispatch; }
/* Sampling profiler: one thread only; its counters cannot handle two. */
void live_split(int enabled) { split_init(&cpu, enabled && dispatch == ee_dispatch); }
static int disc_async;                 /* Reads on the disc thread */
static u8 scratch[0x4000], hw[0x10000], gs[0x2000], none[16];
static u32 pending;                    /* Last CHCR accessed: the write follows ee_ptr */
static Lists *out, spr_in, vif0_in;
static jmp_buf trap;
static u32 trap_pc;
static u64 (*timer_us)(void), phase_us[LIVE_PHASES], copy_us, copy_wait_base;
static LiveCopies frame_copies;
static int copy_all = 1;                   /* copiacola (live.h) */
void live_copy_queue(int all) { copy_all = all != 0; }
static u32 copy_min = COPIES_KNOWN_MIN;    /* copiamin (live.h) */
static u64 small_bytes, small_blocks, small_frames;
void live_copy_min(unsigned bytes) { copy_min = bytes; }
/* One frame fits in the list buffer: 32-bit counters in the hot loop. */
static struct { u32 bytes, blocks, source[3], sync[LIVE_SYNCS], releases, release_waits, release_all; } copy_volume;
#define HISTOGRAM 10
#define WORST 20
static unsigned histogram[3][HISTOGRAM];
static LiveFrame worst_frames[WORST];   /* Worst to best; frame 0: free */
/* Drawn frames split by DMA volume: area-like (crowded box, set pieces seen from the taker: 1.9 MB against ~1.05 MB in open
 * play on the Mac) or not, to tell whether core 0 or core 1 limits them. */
#define AREA_BYTES 1500000u
static struct { u64 frames, core0, lists, scene, swap, shown, wakes; } by_volume[2];
static u32 frames_run;
void live_timer(u64 (*microseconds)(void)) { timer_us = microseconds; copies_timer(microseconds); }
static u64 copy_cost(void) { return copy_us + copies_stats.wait_us - copy_wait_base; }
static void wait_copies(unsigned reason, u32 mark) {
    u64 before = copies_stats.wait_us, w0 = copies_stats.waits;
    copies_wait_until(mark);
    frame_copies.wait_us[reason] += copies_stats.wait_us - before;
    if (reason == LIVE_WAIT_RELEASE && copies_stats.waits != w0) copy_volume.release_waits++;
}
static inline __attribute__((always_inline)) int note_copy(const u8 *from, u32 n) {
    if (!n) return 2;
    copy_volume.bytes += n; copy_volume.blocks++;
    uintptr_t p = (uintptr_t)from;
    int kind = p >= (uintptr_t)cpu.ram && p - (uintptr_t)cpu.ram < 32u << 20 ? 0 :
               p >= (uintptr_t)scratch && p - (uintptr_t)scratch < sizeof scratch ? 1 : 2;
    copy_volume.source[kind] += n;
    return kind;
}
void live_times(FILE *file) {
    static const char *names[LIVE_PHASES] = {"Refresh (0x14AA30)", "Memory (0x153E20)", "Logic (0x17A3C0)",
        "Drawing (0x120E80)", "Submission (0x1210E0)", "Counters (0x120450)", "DMA list copy", "End-of-frame queues"};
    u64 frames = live_stats.timed_frames;
    fprintf(file, "Phases excluding separately measured DMA copies (%llu frames):\n", (unsigned long long)frames);
    for (unsigned i = 0; i < LIVE_PHASES; i++)
        fprintf(file, "%s: %.3f ms average, %.3f worst\n", names[i],
                frames ? live_stats.time[i].total / 1000.0 / frames : 0, live_stats.time[i].worst / 1000.0);
    fprintf(file, "Small DMA blocks copied on core 0 at the kick (under copiamin=%u B): %.0f bytes/frame in %.1f blocks\n",
            (unsigned)copy_min, small_bytes / (double)(small_frames ? small_frames : 1), small_blocks / (double)(small_frames ? small_frames : 1));
    fprintf(file, "Disc reads (%s): %u, %.1f ms total, %.1f worst; game waited %u times, %.1f ms total, %.1f worst\n",
            disc_async ? "on another thread" : "immediate", live_stats.disc_reads, live_stats.disc_us / 1000.0, live_stats.disc_worst_us / 1000.0,
            live_stats.disc_waits, live_stats.disc_wait_us / 1000.0, live_stats.disc_wait_worst_us / 1000.0);
    const LiveCopies copied = live_stats.copies, copy_max = live_stats.copy_worst;
    const LiveCopies *cp = &copied, *cw = &copy_max;
    u64 measured_copy = live_stats.time[LIVE_COPY].total;
    u64 copying = measured_copy > cp->wait_total_us ? measured_copy - cp->wait_total_us : 0;
    double count = frames ? frames : 1;
    int ccore = copies_core();
    u64 core0 = 0;
    for (int j = 0; j < LIVE_SYNCS; j++) core0 += cp->sync[j];
    fprintf(file, "Copied DMA: %.0f bytes/frame (max %llu), %.1f blocks; core 0 %.0f bytes, copy thread (core %d, prio %+d, including tag words) %.0f bytes in %.1f blocks\n",
            cp->bytes / count, (unsigned long long)cw->bytes, cp->blocks / count,
            core0 / count, ccore, copies_prio(), cp->queued_bytes / count, cp->queued_blocks / count);
    fprintf(file, "DMA source: EE RAM %.0f, scratchpad %.0f, other/headers %.0f bytes/frame; destination: VIF1/GIF lists\n",
            cp->source[0] / count, cp->source[1] / count, cp->source[2] / count);
    fprintf(file, "Core-0 copies (copiacola=%d), by reason: chain in packet arena %.0f, excluded from queue by copiacola=0 %.0f, normal submission %.0f, scratchpad %.0f, headers/VU0/no thread %.0f bytes/frame (max %llu, %llu, %llu, %llu, %llu)\n",
            copy_all, cp->sync[LIVE_SYNC_ARENA] / count, cp->sync[LIVE_SYNC_OLD] / count, cp->sync[LIVE_SYNC_NORMAL] / count, cp->sync[LIVE_SYNC_SCRATCH] / count, cp->sync[LIVE_SYNC_OTHER] / count,
            (unsigned long long)cw->sync[LIVE_SYNC_ARENA], (unsigned long long)cw->sync[LIVE_SYNC_OLD], (unsigned long long)cw->sync[LIVE_SYNC_NORMAL],
            (unsigned long long)cw->sync[LIVE_SYNC_SCRATCH], (unsigned long long)cw->sync[LIVE_SYNC_OTHER]);
    fprintf(file, "Core-0 copies: collection/synchronous %.3f ms/frame; wait %.3f ms (max %.3f per frame), %.1f barriers and %.1f notifications/frame\n",
            copying / count / 1000.0,
            cp->wait_total_us / count / 1000.0, cw->wait_total_us / 1000.0, cp->waits / count, cp->wakes / count);
    fprintf(file, "Copy waits: release %.3f, grow %.3f, files %.3f, end %.3f, queue full %.3f ms/frame\n",
            cp->wait_us[LIVE_WAIT_RELEASE] / count / 1000.0, cp->wait_us[LIVE_WAIT_ROOM] / count / 1000.0,
            cp->wait_us[LIVE_WAIT_FILES] / count / 1000.0, cp->wait_us[LIVE_WAIT_END] / count / 1000.0,
            cp->wait_us[LIVE_WAIT_QUEUE] / count / 1000.0);
    fprintf(file, "Copy waits per thread: core 0 %.3f ms/frame (previous frame before drawing %.3f, send buffer reuse %.3f); "
            "reader of the sends (lists.c: draw thread, or lists thread with lhilos) %.3f ms/frame, worst %.3f\n",
            cp->wait_total_us / count / 1000.0, cp->wait_us[LIVE_WAIT_END] / count / 1000.0, cp->wait_us[LIVE_WAIT_REUSE] / count / 1000.0,
            copies_reader_us() / count / 1000.0, copies_reader_worst_us() / 1000.0);
    fprintf(file, "Byte-threshold notifications: %.1f/frame; releases: %llu total (%.1f/frame), %llu waiting (%.1f/frame), %llu without their block / waiting for all (%.1f/frame)\n",
            cp->batches / count,
            (unsigned long long)cp->releases, cp->releases / count,
            (unsigned long long)cp->release_waits, cp->release_waits / count,
            (unsigned long long)cp->release_all, cp->release_all / count);
    fprintf(file, "Copy thread (core %d, prio %+d): work %.3f ms/frame, spin wait %.3f ms/frame (%.0f iterations/frame, limit 131072, slices of 16384)\n",
            ccore, copies_prio(), copies_work_us() / count / 1000.0, copies_spin_us() / count / 1000.0, cp->idle_spins / count);
    split_report(file, frames);
    for (int k = 1; k >= 0; k--) {
        double n = by_volume[k].frames ? by_volume[k].frames : 1;
        fprintf(file, "%s (DMA %s 1.5 MB): %llu frames; core 0 %.3f ms; core 1 lists.c %.3f + OpenGL %.3f + swap %.3f ms; "
                "copy-thread wakes %.1f/frame; shown every %.3f ms\n", k ? "Area-like frames" : "Other drawn frames", k ? ">=" : "<",
                (unsigned long long)by_volume[k].frames, by_volume[k].core0 / n / 1000.0, by_volume[k].lists / n / 1000.0,
                by_volume[k].scene / n / 1000.0, by_volume[k].swap / n / 1000.0, by_volume[k].wakes / n, by_volume[k].shown / n / 1000.0);
    }
    if (!worst_frames[0].frame) return;
    static const char *rows[3] = {"Core 0 (phases and copy)", "Core 1 (lists.c, OpenGL and buffer swap)", "Interval between shown frames"};
    fprintf(file, "Drawn-frame histogram, in ms (<5 5-10 10-15 15-20 20-25 25-30 30-40 40-60 60-100 >100):\n");
    for (int r = 0; r < 3; r++) {
        fprintf(file, "%s:", rows[r]);
        for (int i = 0; i < HISTOGRAM; i++) fprintf(file, " %u", histogram[r][i]);
        fputc('\n', file);
    }
    fprintf(file, "Worst frames (game frame, preceding undrawn frames; ms: refresh memory logic draw send counters copy queues | "
            "undrawn | lists.c opengl swap | interval; uploaded textures, KB; new vertices; DMA bytes, core-2 bytes, copy wait ms):\n");
    for (int i = 0; i < WORST && worst_frames[i].frame; i++) {
        const LiveFrame *f = worst_frames + i;
        fprintf(file, "%u, %u;", f->frame, f->skipped);
        for (int c = 0; c < LIVE_COLUMNS; c++) fprintf(file, "%s %.1f", c == LIVE_SKIP || c == LIVE_LISTS || c == LIVE_SHOWN ? " |" : "", f->us[c] / 1000.0);
        fprintf(file, "; %u, %u; %u; %llu, %llu, %.3f\n", f->textures, f->tex_kb, f->vertices,
                (unsigned long long)f->copies.bytes, (unsigned long long)f->copies.queued_bytes, f->copies.wait_total_us / 1000.0);
    }
}

/* Frame cost per core; worst frames are ordered by the slowest core. */
static u32 core_us(const LiveFrame *f, int core) {
    u32 t = 0;
    for (int c = core ? LIVE_LISTS : 0; c < (core ? LIVE_SHOWN : LIVE_PHASES); c++) t += f->us[c];
    return t;
}
static u32 frame_cost(const LiveFrame *f) { u32 a = core_us(f, 0) + f->us[LIVE_SKIP], b = core_us(f, 1); return a > b ? a : b; }
void live_note(const LiveFrame *f) {
    u32 ms[3] = {core_us(f, 0) / 1000, core_us(f, 1) / 1000, f->us[LIVE_SHOWN] / 1000};
    int area = f->copies.bytes >= AREA_BYTES;
    by_volume[area].frames++, by_volume[area].core0 += core_us(f, 0), by_volume[area].lists += f->us[LIVE_LISTS];
    by_volume[area].scene += f->us[LIVE_SCENE], by_volume[area].swap += f->us[LIVE_SWAP], by_volume[area].shown += f->us[LIVE_SHOWN];
    by_volume[area].wakes += f->copies.wakes;
    static const u32 edges[HISTOGRAM - 1] = {5, 10, 15, 20, 25, 30, 40, 60, 100};
    for (int r = 0; r < 3; r++) {
        int i = 0;
        while (i < HISTOGRAM - 1 && ms[r] >= edges[i]) i++;
        histogram[r][i]++;
    }
    int at = WORST;
    while (at > 0 && (!worst_frames[at - 1].frame || frame_cost(&worst_frames[at - 1]) < frame_cost(f))) at--;
    if (at == WORST) return;
    memmove(worst_frames + at + 1, worst_frames + at, (WORST - 1 - at) * sizeof *worst_frames);
    worst_frames[at] = *f;
}
static u8 vu0_data[4096];
static u32 vu0_top;
static void vif0(const void *data, size_t bytes);
static int disc_enabled, pumping, sfx_enabled, voz_enabled;
static u8 *sfx_banks[6];                    /* sdt0-3 and hd0-1 must remain alive while sfx.c plays */
static void files(int wait);
static void dma_jobs(void);
extern unsigned lru_outside_work;          /* native.c: game code ran outside the caller (native_tex.c LRU miss) */
extern int lru_outside_tracked;
extern unsigned lru_list_work;             /* native.c: bumped to rebuild its 0x1493F0 key index */
static void voz_sync(void);

static u32 sfx_u32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }

/* Extract the first dPDT subentry from a 0_TEXT.AFS aPDT member (docs/AUDIO.md, section 5). */
static u8 *sfx_read_bank(u32 member, u32 *out_size) {
    u64 offset; u32 bytes;
    u8 hdr[0x80];
    if (!live_disc_resource("0_TEXT.AFS", member, &offset, &bytes) || bytes < sizeof hdr) return NULL;
    if (!live_disc_read(offset, hdr, sizeof hdr)) return NULL;
    if (memcmp(hdr, "aPDT", 4) || memcmp(hdr + 0x40, "dPDT", 4)) return NULL;
    u32 sub_size = sfx_u32(hdr + 0x44), sub_off = sfx_u32(hdr + 0x4C);
    if (!sub_size || sub_off > bytes || sub_size > bytes - sub_off) return NULL;
    u8 *buf = malloc(sub_size);
    if (!buf) return NULL;
    if (!live_disc_read(offset + sub_off, buf, sub_size)) { free(buf); return NULL; }
    *out_size = sub_size;
    return buf;
}

int live_sfx_init(void) {
    static const u32 sdt_ids[4] = {6832, 6833, 6834, 6838}, hd_ids[2] = {6841, 6845};
    static const struct { u32 id, addr; } bd[2] = {{6840, 0x5400}, {6844, 0x24600}};
    static const int slots[8][3] = {{0, 0, 0x5400}, {1, 1, 0x24600}, {2, 1, 0x24600}, {3, -1, 0},
        {-1, 1, 0x24600}, {-1, 1, 0x24600}, {-1, 1, 0x24600}, {3, 1, 0x24600}};
    sfx_enabled = 0;
    for (int i = 0; i < 6; i++) { free(sfx_banks[i]); sfx_banks[i] = NULL; }
    if (!disc_enabled) return 0;
    sfx_init();
    for (int i = 0; i < 4; i++) {
        u32 n;
        sfx_banks[i] = sfx_read_bank(sdt_ids[i], &n);
        if (!sfx_banks[i] || sfx_sdt(i, sfx_banks[i], n)) goto fail;
    }
    for (int i = 0; i < 2; i++) {
        u32 n;
        sfx_banks[4 + i] = sfx_read_bank(hd_ids[i], &n);
        if (!sfx_banks[4 + i] || sfx_hd(i, sfx_banks[4 + i], n)) goto fail;
    }
    for (int i = 0; i < 2; i++) {
        u32 n;
        u8 *d = sfx_read_bank(bd[i].id, &n);
        int err = !d || sfx_bd(bd[i].addr, d, n);
        free(d);
        if (err) goto fail;
    }
    for (int i = 0; i < 8; i++) sfx_slot(i, slots[i][0], slots[i][1], slots[i][2]);
    /* Stadium murmur (sequence 101) was already playing in IOP RAM when the match was saved. */
    static const u32 murmur[4] = {0x86081065u, 0x007f0040u, 0x00000001u, 0u};
    sfx_command(murmur);
    sfx_enabled = 1;
    return 1;
fail:
    for (int i = 0; i < 6; i++) { free(sfx_banks[i]); sfx_banks[i] = NULL; }
    return 0;
}

int live_service(EE *c, u32 address) {
    if (getenv("LIVE_TRACE")) fprintf(stderr, "service %08x: %08x %08x %08x %08x %08x (ra %08x)\n", address,
        (u32)R(4), (u32)R(5), (u32)R(6), (u32)R(7), (u32)R(8), (u32)R(31));
    if (sfx_enabled && address == 0x1092A8u && (u32)R(4) == 0x58C690u) {
        u32 at = (u32)R(7) & 0x1FFFFFFu, size = (u32)R(8);
        if (size > (32u << 20) - at) size = (32u << 20) - at;
        for (u32 i = 0; i + 16 <= size; i += 16) {
            u32 w[4];
            memcpy(w, c->ram + at + i, sizeof w);
            sfx_set_frame(frames_run);
            sfx_command(w);
            live_stats.sfx_cmds++;
        }
    }
    if (disc_enabled && (address == 0x17FCA0 || address == 0x17FD00)) {
        if (!pumping) files(1);          /* The game waits: the current read must finish */
        ee_w32sx(c, 2, 0);
        return 1;
    }
    return 0;
}
void live_scratch(u8 *spr) { memcpy(spr, scratch, sizeof scratch); }
int live_disc(const char *path) {
    if (getenv("LIVE_DISC_ASYNC")) live_disc_async(1);
    return disc_enabled = live_disc_open(path);
}
/* A frame limiter busy-wait (tools/live.py LIMITER) that turns this many times in one frame waits for a vblank that only comes
 * between frames: the game left the match. */
static u32 spin_turns;
void live_spin(EE *c) { if (++spin_turns > 1u << 20) ee_trap(c, LIVE_LEFT_MATCH); }
void ee_trap(EE *c, u32 pc) { if (c == split_cpu || (c == split_check_cpu && c)) split_trap(c, pc); trap_pc = pc; live_stats.trap_ra = (u32)c->r[31]; longjmp(trap, 1); }

static u32 reg(u32 a) { u32 v; memcpy(&v, hw + (a & 0xFFFF), 4); return v; }

/* Memory read by DMA, clipped to its buffer. */
static inline const u8 *source(u32 a, u32 *n) {
    /* Packet tags and queued payloads normally come straight from EE RAM. */
    if (__builtin_expect(a < 32u << 20, 1)) {
        if (*n > (32u << 20) - a) *n = (32u << 20) - a;
        return cpu.ram + a;
    }
    if (a >= 0x11004000u && a < 0x11005000u) {
        u32 at = a - 0x11004000u;
        if (*n > sizeof vu0_data - at) *n = sizeof vu0_data - at;
        return vu0_data + at;
    }
    int spr = a >> 31 || a >> 28 == 7;
    u32 at = a & (spr ? 0x3FFF : 0x1FFFFFF), size = spr ? 0x4000 : 32u << 20;
    if (*n > size - at) *n = size - at;
    return (spr ? scratch : cpu.ram) + at;
}

/* Room for n trailing words, or NULL. */
static inline u32 *room(Lists *o, size_t n) {
    if (o->words + n + 4 > o->cap) {           /* +4: lists_vif may read slightly past the end */
        size_t cap = (o->words + n + 4) * 2;
        wait_copies(LIVE_WAIT_ROOM, copies_mark());
        u32 *p = realloc(o->data, cap * 4);
        if (!p) { live_stats.overflow++; return NULL; }
        o->data = p, o->cap = cap;
    }
    return o->data + o->words;
}

static u32 last_fence;                     /* copies.c mark at the end of the last frame */
static int copier;                         /* 0 not created, 1 running, -1 unavailable: copy here (copies.c) */

static void put(Lists *o, const void *data, u32 n) {
    u32 *to = room(o, (n + 3) / 4);
    if (!to) return;
    if (o == out) {
        int kind = note_copy(data, n);
        copy_volume.sync[kind == 0 && copier > 0 ? LIVE_SYNC_NORMAL : kind == 1 ? LIVE_SYNC_SCRATCH : LIVE_SYNC_OTHER] += n;
    }
    copy(to, data, n); o->words += (n + 3) / 4;
}

static void put_ram(Lists *o, u32 a, u32 n) { const u8 *p = source(a, &n); put(o, p, n); }

static inline u64 *known_slot(Lists *o, const u32 *at, u32 bytes) {
    /* Most bone/tag blocks are too small to cache: avoid an out-of-line call for each. */
    return bytes < COPIES_KNOWN_MIN ? NULL : copies_index_known(&o->index, (u32)(at - o->data), bytes);
}

static void chain(Lists *o, u32 tadr, int tags) {
    u32 calls[8], depth = 0, kind = 1;
    /* Only the producer uses this buffer until the send is published. Keep its cursor
     * and allocation in registers across the per-block queue/hash calls. */
    size_t words = o->words, capacity = o->cap;
    u32 *data = o->data;
    const int output = o == out, queued = output && copier > 0;
    for (unsigned guard = 0; kind != 0 && kind != 7 && guard < 1u << 20; guard++) {
        u32 tag[4], n = 16;
        memcpy(tag, source(tadr, &n), 16);
        u32 size = (tag[0] & 0xFFFF) * 16, by_ref = (kind = tag[0] >> 28 & 7) == 0 || kind == 3 || kind == 4;
        const u8 *from = source(by_ref ? tag[1] : tadr + 16, &size);
        if (__builtin_expect(words + size / 4 + 6 > capacity, 0)) {
            o->words = words;
            if (!room(o, size / 4 + 2)) return;
            data = o->data, capacity = o->cap;
        }
        u32 *to = data + words;
        int origin = output ? note_copy(from, size) : 2;
        /* The thread copies all EE RAM data except inline chain data in the packet arena (0x3FC880, see
         * release_mark): the game modifies some packets before release. For inline chain data, tag words share
         * the same job: in RAM they immediately precede it (tadr + 8). */
        int arena = !by_ref && copies_in_arena(cpu.ram, from);
        /* Blocks under copy_min (copiamin=, COPIES_KNOWN_MIN by default) are copied here, as boot/draw.c: queuing one cost core 0
         * more than copying it. */
        if (queued && origin == 0 && size && size >= copy_min && (copy_all ? !arena : by_ref && size >= 1024)) {
            if (tags && !by_ref && from - 8 >= cpu.ram) copy_later_hash(to, from - 8, size + 8, to + 2, size & ~15u, known_slot(o, to + 2, size)), to += 2;
            else { if (tags) *to++ = tag[2], *to++ = tag[3]; copy_later_hash(to, from, size, to, size & ~15u, known_slot(o, to, size)); }
        } else {
            if (tags) *to++ = tag[2], *to++ = tag[3];
            if (queued && origin == 0 && size && size < copy_min && (copy_all ? !arena : by_ref && size >= 1024)) small_bytes += size, small_blocks++;
            if (output && size) copy_volume.sync[!queued || origin == 2 ? LIVE_SYNC_OTHER : origin == 1 ? LIVE_SYNC_SCRATCH : arena ? LIVE_SYNC_ARENA : LIVE_SYNC_OLD] += size;
            copy(to, from, size);
        }
        words = to - data + size / 4;
        size = (tag[0] & 0xFFFF) * 16;
        tadr += by_ref ? 16 : 16 + size;
        if (kind == 2) tadr = tag[1];
        else if (kind == 5) { if (depth < 8) calls[depth++] = tadr; tadr = tag[1]; }
        else if (kind == 6) { if (!depth) break; tadr = calls[--depth]; }
    }
    o->words = words;
}

/* A CHCR write with STR requests a complete immediate transfer; STR returns to 0. */
static __attribute__((noinline)) void kick(u32 a) {
    u32 v = reg(a) & ~0x100u, madr = reg(a + 0x10), qwc = reg(a + 0x20) & 0xFFFF, tadr = reg(a + 0x30), sadr = reg(a + 0x80) & 0x3FF0;
    memcpy(hw + (a & 0xFFFF), &v, 4);
    if (a == 0x1000D000u) {                    /* Scratchpad to memory */
        u32 n = qwc * 16 < 0x4000 - sadr ? qwc * 16 : 0x4000 - sadr;
        u8 *to = (u8 *)source(madr & 0x1FFFFFF, &n);
        memcpy(to, scratch + sadr, n);
        return;
    }
    Lists *o = a == 0x10008000u ? &vif0_in : a == 0x1000D400u ? &spr_in : a == 0x10009000u || a == 0x1000A000u ? out : NULL;
    if (!o) { live_stats.other_dma++; return; }
    /* Two clock reads per submission, not per tag or memcpy block. */
    u64 begin = o == out && timer_us ? timer_us() : 0, waits = copies_stats.wait_us;
    size_t at = o->words;
    u32 head[2] = {a == 0x1000A000u, 0};
    if (o == out) put(o, head, 8);
    size_t start = o->words;
    if (v >> 2 & 3) chain(o, tadr, v >> 6 & 1); else put_ram(o, madr, qwc * 16);
    if (o == &vif0_in) {
        vif0(o->data, o->words * 4);
        o->words = 0;
    } else if (o == &spr_in) {                        /* Memory to scratchpad */
        size_t n = (o->words - start) * 4;
        memcpy(scratch + sadr, o->data + start, n < 0x4000u - sadr ? n : 0x4000u - sadr);
        o->words = 0;
    } else if (o->words > start) {
        o->data[at + 1] = (o->words - start) * 4;
        if (!copies_index_send(&o->index, (u32)at))
            wait_copies(LIVE_WAIT_ROOM, copies_mark());   /* no room for its mark: its copies are done before going on */
    } else o->words = at;                        /* No data: do not record */
    if (o == out && timer_us) copy_us += timer_us() - begin - (copies_stats.wait_us - waits);
}

/* Match VU0: two 16-instruction programs loaded by MPG. Convert xyz from 12.4 to float; entry 2 also scales
 * them. W keeps the vertex index used by the CPU when adding animation deltas. Independent of VU1 and lists.c:
 * the CPU reads this result through DMA9. */
static void vif0(const void *data, size_t bytes) {
    const u32 *p = data, *end = p + bytes / 4;
    while (p < end) {
        u32 code = *p++, cmd = code >> 24 & 127, num = code >> 16 & 255, imm = code & 0xFFFF;
        if (!num) num = 256;
        if (cmd == 0x04) vu0_top = imm;
        else if (cmd == 0x4A) {
            if ((size_t)(end - p) < num * 2) ee_trap(&cpu, 0x10008000);
            p += num * 2;
        } else if (cmd == 0x60 || cmd == 0x69 || cmd == 0x6D) {
            u32 parts = cmd == 0x60 ? 1 : cmd == 0x69 ? 3 : 4, bits = cmd == 0x60 ? 32 : 16;
            u32 words = (parts * bits * num + 31) / 32, at = (imm & 255) * 16;
            if ((size_t)(end - p) < words || at + num * 16 > sizeof vu0_data) ee_trap(&cpu, 0x10008000);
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
            if ((imm != 0 && imm != 2) || vu0_top >= 255) ee_trap(&cpu, 0x10008000);
            float scale = 1;
            if (imm == 2) memcpy(&scale, vu0_data + (vu0_top + 1) * 16, 4);
            for (u32 i = 0; i <= vu0_top; i++) for (u32 j = 0; j < 3; j++) {
                s32 v; memcpy(&v, vu0_data + i * 16 + j * 4, 4);
                float f = v / 16.0f;
                if (imm == 2) f = ee_mul(f, scale);
                memcpy(vu0_data + i * 16 + j * 4, &f, 4);
            }
            live_stats.vu0_runs++;
        } else if (cmd != 0 && cmd != 0x10 && cmd != 0x11 && cmd != 0x13) ee_trap(&cpu, 0x10008000);
    }
}

static inline __attribute__((always_inline)) void flush(void) {
    u32 offset = pending;
    if (!offset) return;
    pending = 0;
    u32 control; memcpy(&control, hw + offset, 4);
    if (control & 0x100) kick(0x10000000u | offset);
}

/* Hardware registers: read the last value written, as in tools/measure_gfx.py. */
static u8 *mmio(EE *c, u32 a) {
    (void)c;
    flush();
    u32 offset = a - 0x10000000u;
    if (offset < sizeof hw) {
        if (offset - 0x8000u < 0x6000u && !(offset & 0xFF)) pending = offset;
        return hw + offset;
    }
    if (a - 0x12000000u < sizeof gs) return gs + (a & 0x1FFF);
    live_stats.other_io++, live_stats.last_io = a;
    if (getenv("LIVE_STRICT")) ee_trap(c, a);
    memset(none, 0, sizeof none);
    return none;
}

/* Controller without IOP (docs/CONTROLS.md): tools/live.py redirects scePadGetState (0x111F70) and scePadRead
 * (0x111EF8) here. Port 0, slot 0: state 6 and 32 DualShock 2 bytes with live_input. The rest follows game
 * code. */
volatile u8 live_input[6] = {0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80};
int live_pad(EE *c, int read) {
    if ((u32)R(4) || (u32)R(5)) return 0;
    if (read) {
        u8 pad[32] = {0, 0x79};
        for (int i = 0; i < 6; i++) pad[2 + i] = live_input[i];
        memcpy(ee_ptr(c, (u32)R(6)), pad, sizeof pad);
    }
    ee_w32sx(c, 2, read ? 32 : 6);
    return 1;
}

/* Kernel: without IOP, SIF transfers are already complete (sceSifDmaStat, 0x76, returns -1); 0x16DFE0 spins
 * waiting for it. Other calls do nothing, as in tests, and are counted by number. */
static void syscall(EE *c) {
    u32 n = (u32)R(3) & 0xFF;
    live_stats.syscalls[n]++;
    if (n == 0x76) ee_w32sx(c, 2, (u32)-1);
    if (disc_enabled && n == 0x42 && !pumping) files(0);
    if (disc_enabled && n == 0x42) dma_jobs();
}

void live_init(u8 *ram, const u8 *spr) {
    lru_outside_tracked = 1;
    EE *c = &cpu;
    memset(c, 0, sizeof *c);
    c->ram = ram; c->spr = scratch; c->io = none; c->mmio = mmio; c->syscall = syscall;
    c->host_io = 1;
    memcpy(scratch, spr, sizeof scratch);
    c->vf[0][3] = 1.0f; c->q = 1.0f;
    ram[FRAME_SKIP] = 3;
}

void live_hz(unsigned hz) { cpu.ram[MATCH_FPS] = (u8)hz; }

void live_publico(int n) { detail_publico(cpu.ram, n); }

static void call(u32 entry) {
    EE *c = &cpu;
    ee_w32sx(c, 28, 0x3EF370); ee_w32sx(c, 29, 0x1FFF000); ee_w32sx(c, 31, 0x01FFFFF0u);
    dispatch(c, entry);
    flush();
}

static void timed_call(u32 entry, unsigned phase) {
    u64 begin = timer_us ? timer_us() : 0, before = copy_cost() + transition_held_us;
    call(entry);
    if (timer_us) {                        /* Exclude waits between transition batches (transition.c) */
        u64 elapsed = timer_us() - begin, copying = copy_cost() + transition_held_us - before;
        phase_us[phase] += elapsed > copying ? elapsed - copying : 0;
    }
}

/* The three file threads are job queues. Drain in the same order as 0x180120 (read), 0x17FEF0 (decompress) and
 * 0x1812D0 (callback), using their state changes and translated callbacks. Only ADXF reads are resolved
 * without CRI/IOP, without sound. No need to preserve a blocked stack between jobs. Rejected alternative:
 * three native threads with semaphores and EE context switches. Only the read itself uses another thread
 * (disc_run), without translated code. */
static void file_call(u32 entry, u32 a, u32 b, u32 d) {
    EE *c = &cpu;
    ee_w32sx(c, 4, a); ee_w32sx(c, 5, b); ee_w32sx(c, 6, d);
    ee_w32sx(c, 28, 0x3EF370); ee_w32sx(c, 29, 0x1FF0000); ee_w32sx(c, 31, 0x01FFFFF0);
    dispatch(c, entry);
}

static u32 ram_word(u32 a) { u32 v; memcpy(&v, cpu.ram + a, 4); return v; }
static void ram_set(u32 a, u32 v) { memcpy(cpu.ram + a, &v, 4); }

/* Both applications share request identity, playback progress and PLAYEND handling. */
int live_voz_init(const char *iso_path) {
    voz_enabled = 0;
    adxt_reset();
    if (!cpu.ram || !voz_init(iso_path)) return 0;
    adxt_resume(cpu.ram);
    voz_enabled = 1;
    return 1;
}

void live_voz_stop(void) {
    voz_enabled = 0;
    voz_shutdown();
    adxt_reset();
}

static void voz_sync(void) {
    if (voz_enabled) adxt_sync(cpu.ram);
}

/* Before 0x139150 marks release for freeing, wait only for the last pending copy reading that block, from this
 * submission or another (copies_release_mark). */
static u32 release_mark(u32 release) {
    int whole;
    u32 mark = copies_release_mark(cpu.ram, release, &whole);
    copy_volume.releases++;
    copy_volume.release_all += whole;
    return mark;
}

/* Jobs delivered by the DMA handler to thread 0x145120: release the submission buffer on completion. Without
 * this consumer, the graphics arena eventually fills. */
static void dma_jobs(void) {
    static int busy;
    if (busy || !ram_word(0x502F8C)) return;     /* Every SignalSema reaches here: no work, no EE copy */
    busy = 1; lru_outside_work++;
    EE saved = cpu;
    for (unsigned guard = 0; guard < 4096; guard++) {
        u32 node = ram_word(0x502F8C);
        if (!node) { cpu = saved; busy = 0; return; }
        u32 release = cpu.ram[node + 7] ? ram_word(node + 8) : 0;
        cpu.ram[node + 7] = 0;
        ram_set(0x502F8C, ram_word(node));
        if (!ram_word(0x502F8C)) ram_set(0x502F90, 0);
        ram_set(node, ram_word(0x503028));
        ram_set(0x503028, node);
        if (ram_word(0x502F8C)) {
            ee_w32sx(&cpu, 4, 0x502F8C); ee_w32sx(&cpu, 28, 0x3EF370);
            ee_w32sx(&cpu, 29, 0x1FF4000); ee_w32sx(&cpu, 31, 0x01FFFFF0);
            dispatch(&cpu, 0x145200);
        }
        if (release) {
            wait_copies(LIVE_WAIT_RELEASE, release_mark(release));
            ee_w32sx(&cpu, 4, release); ee_w32sx(&cpu, 29, 0x1FF4000);
            ee_w32sx(&cpu, 31, 0x01FFFFF0);
            dispatch(&cpu, 0x139150);
        }
    }
    ee_trap(&cpu, 0x145120);
}

/* Disc reads on another thread, as on the IOP: the game continues while reading, with delivery at the next
 * queue pump. One read at a time in queue order, so the file is not shared. Without a thread (default Mac
 * harness, or creation failure), read immediately as before, like the tools/live.py interpreter. */
static struct { u64 offset; u8 *to; u32 bytes, req; } disc_job;
static volatile int disc_state;            /* 1 leyendo, 2 hecha, 3 fallida */
static int disc_core = -1;
static void disc_run(void) {
    u64 begin = timer_us ? timer_us() : 0;
    int ok = live_disc_read(disc_job.offset, disc_job.to, disc_job.bytes);
    if (timer_us) {
        u64 t = timer_us() - begin;
        live_stats.disc_us += t;
        if (t > live_stats.disc_worst_us) live_stats.disc_worst_us = t;
    }
    __atomic_store_n(&disc_state, ok ? 2 : 3, __ATOMIC_RELEASE);
}
#ifdef __vita__
static SceUID disc_sema;
static int disc_thread(SceSize size, void *arg) { (void)size; (void)arg; for (;;) { sceKernelWaitSema(disc_sema, 1, NULL); disc_run(); } return 0; }
static void disc_wake(void) { sceKernelSignalSema(disc_sema, 1); }
static int disc_start(void) {
    if ((disc_sema = sceKernelCreateSema("disc", 0, 0, 1, NULL)) < 0) return 0;
    /* Core 3 if enabled by CapUnlocker (as in profile.c); otherwise 2, shared with the copy thread. */
    for (int core = 3; core >= 2; core--) {
        SceUID t = sceKernelCreateThread("disc", disc_thread, 0x10000100, 0x4000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) >= 0) { disc_core = core; return 1; }
        sceKernelDeleteThread(t);
    }
    return 0;
}
#else
/* Unnamed semaphore: concurrent harnesses would share a named one. */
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
void live_disc_async(int enabled) { if (enabled && !disc_async) disc_async = disc_start(); }
int live_disc_core(void) { return disc_async ? disc_core : -1; }
static int disc_reading(void) { return __atomic_load_n(&disc_state, __ATOMIC_ACQUIRE) == 1; }

/* Deliver the read as 0x180120 completed it; the game waits if unfinished. */
static void disc_finish(void) {
    u32 req = disc_job.req;
    if (disc_reading()) {
        u64 begin = timer_us ? timer_us() : 0;
        while (disc_reading()) __asm__ volatile("yield");
        if (timer_us) {
            u64 t = timer_us() - begin;
            live_stats.disc_wait_us += t;
            if (t > live_stats.disc_wait_worst_us) live_stats.disc_wait_worst_us = t;
        }
        live_stats.disc_waits++;
    }
    disc_job.req = 0;
    if (disc_state != 2) ee_trap(&cpu, 0x1147B0);
    cpu.ram[req + 133] = 0;
    live_stats.disc_reads++; live_stats.disc_bytes += disc_job.bytes;
    file_call(0x17EDD0, req, cpu.ram[req + 133] == 1 ? 0 : 3, 0);
}

/* Work exists: a read to deliver (finished, or awaited by the game), a read to start or either of the other
 * queues. */
static int file_work(int wait) {
    return (disc_job.req ? wait || !disc_reading() : ram_word(0x519E28) != 0) || ram_word(0x519E38) || ram_word(0x519E40);
}

static void files(int wait) {
    if (!disc_enabled || pumping || !file_work(wait)) return;
    lru_outside_work++;                        /* game code runs: native_tex.c drops its cached LRU miss */
    wait_copies(LIVE_WAIT_FILES, copies_mark());
    EE saved = cpu;
    pumping = 1;
    for (unsigned guard = 0; guard < 4096; guard++) {
        u32 req;
        if (disc_job.req && (wait || !disc_reading())) disc_finish();
        else if (!disc_job.req && (req = ram_word(0x519E28))) {
            file_call(0x17EDD0, req, 2, 0);
            if (!cpu.ram[req + 134]) {
                u32 bytes; u64 offset;
                u32 resource = ram_word(req + 84), index = resource >> 16 & 7;
                u32 archive = ram_word(0x3785D8 + index * 4);
                /* The save's ADXF registry controls mapping: id 1 is 0_TEXT in these matches, although
                 * ROMLIST.DIR lists it third. */
                if (archive >= (32u << 20) - 272 || ram_word(req + 120) != 0x180620 ||
                    !live_disc_resource((char *)cpu.ram + archive + 16, resource & 0xFFFF, &offset, &bytes)) ee_trap(&cpu, 0x180620);
                file_call(0x17F560, req, 0, bytes);
                u32 dest = ram_word(req + 96);
                if (!dest || dest >= 32u << 20 || bytes > (32u << 20) - dest) ee_trap(&cpu, 0x1147B0);
                disc_job.offset = offset, disc_job.to = cpu.ram + dest, disc_job.bytes = bytes, disc_job.req = req;
                disc_state = 1;
                if (disc_async) disc_wake(); else disc_run();
                continue;                  /* Without a thread, the next iteration delivers it immediately */
            }
            file_call(0x17EDD0, req, cpu.ram[req + 133] == 1 ? 0 : 3, 0);
        } else if ((req = ram_word(0x519E38))) {
            file_call(ram_word(req + 124), req, 0, 0);
            file_call(0x17EDD0, req, ram_word(req + 128) ? 4 : 0, 0);
        } else if ((req = ram_word(0x519E40))) {
            if (ram_word(req + 128)) {
                ram_set(req + 72, ram_word(req + 84));
                ram_set(req + 76, ram_word(req + 100));
                ram_set(req + 80, ram_word(req + 108));
                file_call(ram_word(req + 128), req + 8, 0, 0);
            }
            file_call(0x17EDD0, req, 0, 0);
        } else { cpu = saved; pumping = 0; return; }
    }
    ee_trap(&cpu, 0x180120);
}

u32 live_frame(Lists *o, int draw) {
    static u32 last_spin;
    copies_begin_frame();
    lru_list_work++;                           /* native.c rebuilds its LRU key index once per frame at least */
    transition_frame();
    spin_turns = 0;
    static const u32 steps[] = {0x153E20, 0x17A3C0, 0x120E80, 0x1210E0, 0x120450};   /* Memory, logic, drawing, submission, counters */
    volatile u32 result = 0;
    fenv_t env;
    if (!copier) copier = copies_start() ? 1 : -1;
    out = o;
    o->words = 0; copies_index_clear(&o->index);
    copy_us = 0; copy_wait_base = copies_stats.wait_us;
    CopiesStats copy_begin = copies_stats;
    memset(&frame_copies, 0, sizeof frame_copies);
    memset(&copy_volume, 0, sizeof copy_volume);
    wait_copies(LIVE_WAIT_REUSE, o->fence);   /* the reader already waited, unless the caller reuses the buffer at once */
    frames_run++; small_frames++;
    split_frame = frames_run;
    memset(phase_us, 0, sizeof phase_us);
    fegetenv(&env);
    ee_fpu_mode();
    if (!setjmp(trap)) {
        for (int k = cpu.ram[FRAME_VBLANKS] ? cpu.ram[FRAME_VBLANKS] : 1; k--;) timed_call(VBLANK, LIVE_VBLANK);
        for (unsigned i = 0; i < sizeof steps / sizeof *steps; i++)
            if ((steps[i] != 0x17A3C0 || !cpu.ram[LOGIC_OFF]) && (draw || (steps[i] != 0x120E80 && steps[i] != 0x1210E0))) {
                /* Measured on the Mac (saves 01-05): the refresh, memory and logic phases do not rewrite what the last frame's
                 * copies read; the draw phase does (packets near 0x43D000). So they finish while those phases run. */
                if (steps[i] == 0x120E80) wait_copies(LIVE_WAIT_END, last_fence);
                timed_call(steps[i], LIVE_MEMORY + i);
            }
        u64 begin = timer_us ? timer_us() : 0, before = copy_cost();
        files(0);
        if (disc_enabled) dma_jobs();
        voz_sync();
        if (timer_us) {
            u64 elapsed = timer_us() - begin, copying = copy_cost() - before;
            phase_us[LIVE_FILES] = elapsed > copying ? elapsed - copying : 0;
        }
    } else result = trap_pc ? trap_pc : 1;
    fesetenv(&env);
    if (!draw) wait_copies(LIVE_WAIT_END, copies_mark());   /* the next frame may run its logic without drawing again: not measured */
    u32 end[2] = {2, 0};
    put(o, end, 8);
    o->fence = last_fence = copies_mark();
    if (copier > 0) copies_wake();             /* the reader waits for them: the thread must not sleep on a short batch */
    if (timer_us && !result && draw) {
        phase_us[LIVE_COPY] = copy_cost();
        frame_copies.bytes = copy_volume.bytes; frame_copies.blocks = copy_volume.blocks;
        for (int j = 0; j < 3; j++) frame_copies.source[j] = copy_volume.source[j];
        for (int j = 0; j < LIVE_SYNCS; j++) frame_copies.sync[j] = copy_volume.sync[j];
        frame_copies.queued_bytes = copies_stats.queued_bytes - copy_begin.queued_bytes;
        frame_copies.queued_blocks = copies_stats.queued_blocks - copy_begin.queued_blocks;
        frame_copies.waits = copies_stats.waits - copy_begin.waits;
        frame_copies.wait_total_us = copies_stats.wait_us - copy_begin.wait_us;
        frame_copies.wakes = copies_stats.wakes - copy_begin.wakes;
        frame_copies.batches = copies_stats.batches - copy_begin.batches;
        u32 spins = copies_spin_mark();
        frame_copies.idle_spins = (u32)(spins - last_spin); last_spin = spins;
        frame_copies.releases = copy_volume.releases;
        frame_copies.release_waits = copy_volume.release_waits;
        frame_copies.release_all = copy_volume.release_all;
        frame_copies.wait_us[LIVE_WAIT_QUEUE] = copies_stats.queue_wait_us - copy_begin.queue_wait_us;
        u64 *total = (u64 *)&live_stats.copies, *worst = (u64 *)&live_stats.copy_worst;
        const u64 *last = (const u64 *)&frame_copies;
        for (unsigned j = 0; j < sizeof frame_copies / sizeof(u64); j++) { total[j] += last[j]; if (last[j] > worst[j]) worst[j] = last[j]; }
        live_stats.timed_frames++;
        memset(&live_stats.last, 0, sizeof live_stats.last);
        live_stats.last.frame = frames_run; live_stats.last.copies = frame_copies;
        for (unsigned i = 0; i < LIVE_PHASES; i++) live_stats.last.us[i] = (u32)phase_us[i];
        for (unsigned i = 0; i < LIVE_PHASES; i++) {
            live_stats.time[i].total += phase_us[i];
            if (phase_us[i] > live_stats.time[i].worst) live_stats.time[i].worst = phase_us[i];
        }
    }
    return result;
}

void live_ready(const Lists *in) { copies_wait_for(in->fence); }

/* Starts on the sends whose copies are done while the copy thread finishes the rest (copies.c, copies_draw). */
const Scene *live_draw(const Lists *in) { return copies_draw(in->data, in->words, &in->index, in->fence); }
