/* Profile-driven live match engine: one main-loop lap per frame with simulated vblank, DMA capture,
 * async copies, file/DMA queues, SPU2 SFX, and CRI ADXT voice/chant streaming.
 * All game-specific addresses come from game_profile.h (generated from profiles/<game>.json).
 * Reuses live.h, disc.c, copies.c, transition.c, split.c, lists.c, sfx.c, voz.c from pes6-vita.
 */
#include <fenv.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stdio.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#else
#include <pthread.h>
#endif
#include "game_profile.h"
#include "live.h"
#include "disc.h"
#include "copies.h"
#include "transition.h"
#include "split.h"
#include "sfx.h"
#include "voz.h"

#define CROWD_GROUP 5u
#define LOD_CALM 25u

LiveStats live_stats;
u32 live_file_trap[4];          /* request, resource, archive, reader of the last refused disc read */
char live_file_trap_name[32];
static EE cpu;
static void (*dispatch)(EE *restrict, u32) = ee_dispatch;
void live_profile_select(int enabled) { (void)enabled; dispatch = ee_dispatch; }
void live_split(int enabled) { split_init(&cpu, enabled && dispatch == ee_dispatch); }

static int disc_async;
static u8 scratch[0x4000], hw[0x10000], gs[0x2000], none[16];
static u32 pending;
static Lists *out, spr_in, vif0_in;
static jmp_buf trap;
static u32 trap_pc;
static u64 (*timer_us)(void), phase_us[LIVE_PHASES], copy_us, copy_wait_base;
static LiveCopies frame_copies;
static int copy_all = 1;
void live_copy_queue(int all) { copy_all = all != 0; }
/* copiamin= in debug.txt (LIVE_COPIAMIN on the Mac): blocks under it are copied at the kick instead of queued. pes6-vita measured
 * 187 KB/frame copied on core 0 with the wide camera at 128 B (42 KB before): live.txt prints the bytes so a console log decides. */
static u32 copy_min = COPIES_KNOWN_MIN;
static u64 small_bytes, small_blocks, small_frames;
void live_copy_min(unsigned bytes) { copy_min = bytes; }

static struct { u32 bytes, blocks, source[3], sync[LIVE_SYNCS], releases, release_waits, release_all; } copy_volume;
#define HISTOGRAM 10
#define WORST 20
static unsigned histogram[3][HISTOGRAM];
static LiveFrame worst_frames[WORST];
static u32 frames_run;
void live_timer(u64 (*microseconds)(void)) { timer_us = microseconds; copies_timer(microseconds); }
static u64 copy_cost(void) { return copy_us + copies_stats.wait_us - copy_wait_base; }

/* What the logic thread is doing, for the stall report in live.txt: 0 between frames, 1 + phase in a step of the game,
 * WHERE_* otherwise. Written without locks: the reader only needs the last value. */
enum { WHERE_FILES = 0x10, WHERE_DMA_JOBS, WHERE_VOZ, WHERE_COPIES = 0x20, WHERE_DISC = 0x30 };
static volatile u32 live_where;

static void wait_copies(unsigned reason, u32 mark) {
    u32 where = live_where;
    live_where = WHERE_COPIES + reason;
    u64 before = copies_stats.wait_us, w0 = copies_stats.waits;
    copies_wait_until(mark);
    frame_copies.wait_us[reason] += copies_stats.wait_us - before;
    if (reason == LIVE_WAIT_RELEASE && copies_stats.waits != w0) copy_volume.release_waits++;
    live_where = where;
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
    static const char *names[LIVE_PHASES] = {
        "VBlank", "Memory", "Logic", "Draw", "Send", "Counters", "DMA list copy", "End-of-frame queues"
    };
    u64 frames = live_stats.timed_frames;
    fprintf(file, "Phases excluding DMA copy (%llu frames):\n", (unsigned long long)frames);
    for (unsigned i = 0; i < LIVE_PHASES; i++)
        fprintf(file, "  %s: %.3f ms avg, %.3f worst\n", names[i],
                frames ? live_stats.time[i].total / 1000.0 / frames : 0, live_stats.time[i].worst / 1000.0);
    fprintf(file, "Disc reads (%s): %u, %.1f ms total, %.1f worst; waits %u, %.1f ms\n",
            disc_async ? "async" : "sync", live_stats.disc_reads, live_stats.disc_us / 1000.0,
            live_stats.disc_worst_us / 1000.0, live_stats.disc_waits, live_stats.disc_wait_us / 1000.0);
    double n = frames ? frames : 1;   /* core 1's "copy wait and lists.c" split as PES6's live.txt: waiting for the copy thread, then the rest is lists.c */
    fprintf(file, "Copies: core 1 waited for the copy thread %.3f ms/frame (worst %.3f); copy thread (core %d) work %.3f + busy wait %.3f ms/frame\n",
            copies_reader_us() / n / 1000.0, copies_reader_worst_us() / 1000.0, copies_core(), copies_work_us() / n / 1000.0, copies_spin_us() / n / 1000.0);
    u64 sync = 0;
    for (int j = 0; j < LIVE_SYNCS; j++) sync += live_stats.copies.sync[j];
    double f = small_frames ? small_frames : 1;
    fprintf(file, "Core-0 DMA copies: %.0f bytes/frame synchronous; blocks under copiamin=%u copied at the kick %.0f bytes in %.1f blocks/frame\n",
            sync / n, (unsigned)copy_min, small_bytes / f, small_blocks / f);
    split_report(file, frames);
}

static u32 core_us(const LiveFrame *f, int core) {
    u32 t = 0;
    for (int c = core ? LIVE_LISTS : 0; c < (core ? LIVE_SHOWN : LIVE_PHASES); c++) t += f->us[c];
    return t;
}
static u32 frame_cost(const LiveFrame *f) { u32 a = core_us(f, 0) + f->us[LIVE_SKIP], b = core_us(f, 1); return a > b ? a : b; }
void live_note(const LiveFrame *f) {
    u32 ms[3] = {core_us(f, 0) / 1000, core_us(f, 1) / 1000, f->us[LIVE_SHOWN] / 1000};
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
static u8 *sfx_banks[6];
static int voz_req_pending[VOZ_CHANNELS];
static u32 voz_req_ofst[VOZ_CHANNELS], voz_req_fsize[VOZ_CHANNELS];
static void files(int wait);
static void dma_jobs(void);
static void voz_sync(void);
extern unsigned lru_outside_work;          /* pes6-vita native.c: game code ran outside the caller (native_tex.c LRU miss) */
extern int lru_outside_tracked;

static u32 sfx_u32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }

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
    static const u32 sdt_ids[4] = {PROF_SFX_SDT0, PROF_SFX_SDT1, PROF_SFX_SDT2, PROF_SFX_SDT3};
    static const u32 hd_ids[2] = {PROF_SFX_HD0, PROF_SFX_HD1};
    static const struct { u32 id, addr; } bd[2] = {{PROF_SFX_BD0_ID, PROF_SFX_BD0_ADDR}, {PROF_SFX_BD1_ID, PROF_SFX_BD1_ADDR}};
    static const int slots[8][3] = {
        {0, 0, PROF_SFX_BD0_ADDR}, {1, 1, PROF_SFX_BD1_ADDR}, {2, 1, PROF_SFX_BD1_ADDR}, {3, -1, 0},
        {-1, 1, PROF_SFX_BD1_ADDR}, {-1, 1, PROF_SFX_BD1_ADDR}, {-1, 1, PROF_SFX_BD1_ADDR}, {3, 1, PROF_SFX_BD1_ADDR}
    };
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
    if (sfx_enabled && address == PROF_HOOK_SIF_CALL_RPC && (u32)R(4) == PROF_SIF_AUDIO_CLIENT) {
        u32 at = (u32)R(7) & 0x1FFFFFFu, size = (u32)R(8);
        if (size > (32u << 20) - at) size = (32u << 20) - at;
        for (u32 i = 0; i + 16 <= size; i += 16) {
            u32 w[4];
            memcpy(w, c->ram + at + i, sizeof w);
            /* PES5 sends play commands (types 2-9) with w[1] = w[2] = 0: volume 0 in sfx.c. Same defaults as runtime/boot.c. */
            u32 type = w[0] >> 25 & 15;
            if (type >= 2 && type <= 9 && !w[1] && !w[2]) { w[1] = 0x007f0040u; w[2] = 0x00000001u; }
            sfx_set_frame(frames_run);
            sfx_command(w);
            live_stats.sfx_cmds++;
        }
    }
    if (disc_enabled && (address == PROF_LIVE_FILE_WAIT1 || address == PROF_LIVE_FILE_WAIT2)) {
        if (!pumping) files(1);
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
/* A frame limiter busy-wait (tools/live.py) that turns this many times in one frame waits for a vblank that only comes between
 * frames: the game left the match for the menus, which live does not run. */
static u32 spin_turns;
void live_spin(EE *c) { if (++spin_turns > 1u << 20) ee_trap(c, PROF_LIVE_FRAME_LIMITER); }
void ee_trap(EE *c, u32 pc) { if (c == split_cpu || (c == split_check_cpu && c)) split_trap(c, pc); trap_pc = pc; live_stats.trap_ra = (u32)c->r[31]; longjmp(trap, 1); }

static u32 reg(u32 a) { u32 v; memcpy(&v, hw + (a & 0xFFFF), 4); return v; }

static inline const u8 *source(u32 a, u32 *n) {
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

static inline u32 *room(Lists *o, size_t n) {
    if (o->words + n + 4 > o->cap) {
        size_t cap = (o->words + n + 4) * 2;
        wait_copies(LIVE_WAIT_ROOM, copies_mark());
        u32 *p = realloc(o->data, cap * 4);
        if (!p) { live_stats.overflow++; return NULL; }
        o->data = p, o->cap = cap;
    }
    return o->data + o->words;
}

static u32 last_fence;
static int copier;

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

/* Copied ranges with the hash the copy thread takes of them (lists_known: a cached mesh is not reread), as pes6-vita live.c. */
static inline u64 *known_slot(Lists *o, const u32 *at, u32 bytes) {
    return bytes < COPIES_KNOWN_MIN ? NULL : copies_index_known(&o->index, (u32)(at - o->data), bytes);   /* it refuses smaller ones */
}

static void chain(Lists *o, u32 tadr, int tags) {
    u32 calls[8], depth = 0, kind = 1;
    /* As pes6-vita live.c: only the producer uses this buffer until the send is published, so its cursor and capacity stay in
     * registers across the per-block queue and hash calls, with one room check per block. */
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
        int arena = !by_ref && (u32)(from - cpu.ram) - PROF_DMA_ARENA < 0x40000u;
        /* Blocks under copy_min (COPIES_KNOWN_MIN by default; most are 64-127 B, three in four) are copied here: queuing one cost
         * core 0 more than copying it, and they get no mesh-cache hash anyway. Copying at the kick is the reference behaviour. */
        if (queued && origin == 0 && size && size >= copy_min && (copy_all ? !arena : by_ref && size >= 1024)) {
            if (tags && !by_ref && from - 8 >= cpu.ram) copy_later_hash(to, from - 8, size + 8, to + 2, size & ~15u, known_slot(o, to + 2, size)), to += 2;
            else { if (tags) *to++ = tag[2], *to++ = tag[3]; copy_later_hash(to, from, size, to, size & ~15u, known_slot(o, to, size)); }
        } else {
            if (tags) *to++ = tag[2], *to++ = tag[3];
            if (output && size && size < copy_min && origin == 0 && copy_all && !arena) small_bytes += size, small_blocks++;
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

static __attribute__((noinline)) void kick(u32 a) {
    u32 v = reg(a) & ~0x100u, madr = reg(a + 0x10), qwc = reg(a + 0x20) & 0xFFFF, tadr = reg(a + 0x30), sadr = reg(a + 0x80) & 0x3FF0;
    memcpy(hw + (a & 0xFFFF), &v, 4);
    if (a == 0x1000D000u) {
        u32 n = qwc * 16 < 0x4000 - sadr ? qwc * 16 : 0x4000 - sadr;
        u8 *to = (u8 *)source(madr & 0x1FFFFFF, &n);
        memcpy(to, scratch + sadr, n);
        return;
    }
    Lists *o = a == 0x10008000u ? &vif0_in : a == 0x1000D400u ? &spr_in : a == 0x10009000u || a == 0x1000A000u ? out : NULL;
    if (!o) { live_stats.other_dma++; return; }
    u64 begin = o == out && timer_us ? timer_us() : 0, waits = copies_stats.wait_us;
    size_t at = o->words;
    u32 head[2] = {a == 0x1000A000u, 0};
    if (o == out) put(o, head, 8);
    size_t start = o->words;
    if (v >> 2 & 3) chain(o, tadr, v >> 6 & 1); else put_ram(o, madr, qwc * 16);
    if (o == &vif0_in) {
        vif0(o->data, o->words * 4);
        o->words = 0;
    } else if (o == &spr_in) {
        size_t n = (o->words - start) * 4;
        memcpy(scratch + sadr, o->data + start, n < 0x4000u - sadr ? n : 0x4000u - sadr);
        o->words = 0;
    } else if (o->words > start) {
        o->data[at + 1] = (o->words - start) * 4;
        if (!copies_index_send(&o->index, (u32)at))
            wait_copies(LIVE_WAIT_ROOM, copies_mark());   /* no room for its mark: its copies are done before going on */
    } else o->words = at;
    if (o == out && timer_us) copy_us += timer_us() - begin - (copies_stats.wait_us - waits);
}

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
    ram[PROF_FRAME_SKIP] = 3;
}

void live_hz(unsigned hz) { cpu.ram[PROF_MATCH_FPS] = (u8)hz; }

static int publico = -1;
static unsigned lod_shift, lod_ms, lod_active, lod_calm;
void live_publico(int n) {
    if (n < 0) return;
    publico = n > 3 ? 3 : n;
    cpu.ram[PROF_ATTENDANCE] = cpu.ram[PROF_ATTENDANCE + 1] = (u8)publico;
}
int live_crowd(EE *c) { return publico == 0 && (u32)R(4) == CROWD_GROUP; }
void live_lod(unsigned shift, unsigned ms) { lod_shift = shift > 4 ? 4 : shift; lod_ms = ms; lod_active = !ms; lod_calm = 0; }
void live_lod_frame(u64 us) {
    if (!lod_ms) return;
    if (us > lod_ms * 1000ull) lod_active = 1, lod_calm = 0;
    else if (lod_active && us * 5 < lod_ms * 4000ull) { if (++lod_calm >= LOD_CALM) lod_active = 0, lod_calm = 0; }
    else lod_calm = 0;
}
u32 live_lod_bias(void) { return lod_active ? lod_shift * 4 : 0; }

/* Stale poses (pes6-vita 3df0d5a, the same code as its vita/live/detail.c, which pes5live does not link because of its PES6
 * crowd and LOD globals): the pose loop 0x27D550 (PES6 0x27AB50) reads last frame's visibility, so a model entering the view
 * at a replay camera cut would be drawn once with an old pose. matched_live.stale_pose in the profile records each iteration
 * at the two pose gates (posed 0) and at 0x27D740 (posed 1); body and shadow skip a model not posed this frame.
 * live_pose_frame (0x1536A0, first step of every frame) forgets the record. */
static struct { u32 node, posed; } pose[24];
int live_stale_off;                    /* LIVE_STALE_OFF=1 on the Mac: draw stale poses as the game does */
void live_pose_frame(void) { memset(pose, 0, sizeof pose); }
void live_pose(u32 iteration, u32 node, u32 posed) { if (iteration < 24) pose[iteration].node = node, pose[iteration].posed = posed; }
int live_stale(EE *c, u32 model) {
    for (int i = 0; i < 24 && !live_stale_off; i++) {
        u32 node = pose[i].node, m;
        if (!node) continue;
        memcpy(&m, c->ram + ((node + 16) & 0x1FFFFFFu), 4);
        if (m + 0x50 == model) return !pose[i].posed;
    }
    return 0;
}

static void call(u32 entry) {
    EE *c = &cpu;
    ee_w32sx(c, 28, PROF_START_GP); ee_w32sx(c, 29, 0x1FFF000); ee_w32sx(c, 31, 0x01FFFFF0u);
    dispatch(c, entry);
    flush();
}

static void timed_call(u32 entry, unsigned phase) {
    live_where = 1 + phase;
    u64 begin = timer_us ? timer_us() : 0, before = copy_cost() + transition_held_us;
    call(entry);
    if (timer_us) {
        u64 elapsed = timer_us() - begin, copying = copy_cost() + transition_held_us - before;
        phase_us[phase] += elapsed > copying ? elapsed - copying : 0;
    }
}

static void file_call(u32 entry, u32 a, u32 b, u32 d) {
    EE *c = &cpu;
    ee_w32sx(c, 4, a); ee_w32sx(c, 5, b); ee_w32sx(c, 6, d);
    ee_w32sx(c, 28, PROF_START_GP); ee_w32sx(c, 29, 0x1FF0000); ee_w32sx(c, 31, 0x01FFFFF0);
    dispatch(c, entry);
}

static u32 ram_word(u32 a) { u32 v; memcpy(&v, cpu.ram + a, 4); return v; }
static void ram_set(u32 a, u32 v) { memcpy(cpu.ram + a, &v, 4); }

static int ram_str(u32 a, char *dst, size_t max) {
    if (!a || a >= (32u << 20) || !max) return 0;
    size_t lim = (32u << 20) - a;
    if (lim > max - 1) lim = max - 1;
    size_t n = 0;
    while (n < lim && cpu.ram[a + n]) dst[n] = (char)cpu.ram[a + n], n++;
    dst[n] = 0;
    return n > 0;
}

static void voz_set_nsmpl(u32 adxt, u32 total_samples) {
    u32 adxb = ram_word(adxt + 4);
    if (!adxb || adxb >= (32u << 20) - 8) return;
    u32 adx = ram_word(adxb + 4);
    if (!adx || adx >= (32u << 20) - 28) return;
    ram_set(adx + 24, total_samples);
}

int live_voz_init(const char *iso_path) {
    voz_enabled = 0;
    memset(voz_req_pending, 0, sizeof voz_req_pending);
    memset(voz_req_ofst, 0, sizeof voz_req_ofst);
    memset(voz_req_fsize, 0, sizeof voz_req_fsize);
    if (!cpu.ram || !voz_init(iso_path)) return 0;
    for (int ch = 0; ch < VOZ_CHANNELS; ch++) {
        u32 adxt = ram_word(PROF_ADXT_TRACKS + (u32)ch * 4);
        if (!adxt || adxt >= (32u << 20) - 200) continue;
        s16 vol; memcpy(&vol, cpu.ram + adxt + 64, 2);
        voz_params(ch, vol, cpu.ram[adxt + 114]);
        if (cpu.ram[adxt + 1] == 3) {
            char fn[64];
            u32 fn_ptr = ram_word(adxt + 180), ofst = ram_word(adxt + 188), fsize = ram_word(adxt + 192);
            u32 adxb = ram_word(adxt + 4), skip = (adxb && adxb < (32u << 20) - 48) ? ram_word(adxb + 44) : 0;
            if (ram_str(fn_ptr, fn, sizeof fn)) voz_start(ch, fn, ofst, fsize, skip);
        }
    }
    voz_enabled = 1;
    return 1;
}

void live_voz_stop(void) { voz_enabled = 0; voz_shutdown(); }

static void voz_sync(void) {
    if (!voz_enabled) return;
    for (int ch = 0; ch < VOZ_CHANNELS; ch++) {
        u32 adxt = ram_word(PROF_ADXT_TRACKS + (u32)ch * 4);
        if (!adxt || adxt >= (32u << 20) - 200) continue;
        u8 stat = cpu.ram[adxt + 1];
        s16 vol; memcpy(&vol, cpu.ram + adxt + 64, 2);
        voz_params(ch, vol, cpu.ram[adxt + 114]);
        u32 total = 0;
        int st = voz_state(ch, &total);
        if (stat == 0) {
            voz_req_pending[ch] = 0;
            if (st != 0) voz_stop(ch);
        } else if (stat == 1 || stat == 2) {
            u32 fn_ptr = ram_word(adxt + 180), ofst = ram_word(adxt + 188), fsize = ram_word(adxt + 192);
            if (!voz_req_pending[ch] || ofst != voz_req_ofst[ch] || fsize != voz_req_fsize[ch]) {
                char fn[64];
                if (ram_str(fn_ptr, fn, sizeof fn) && voz_start(ch, fn, ofst, fsize, 0)) {
                    voz_req_pending[ch] = 1;
                    voz_req_ofst[ch] = ofst;
                    voz_req_fsize[ch] = fsize;
                    st = voz_state(ch, &total);
                } else {
                    cpu.ram[adxt + 1] = 6;
                    voz_req_pending[ch] = 0;
                    continue;
                }
            }
            if (st == 2) { voz_set_nsmpl(adxt, total); cpu.ram[adxt + 1] = 3; voz_req_pending[ch] = 0; }
            else if (st == 3) { cpu.ram[adxt + 1] = 5; voz_req_pending[ch] = 0; }
            else if (st < 0) { cpu.ram[adxt + 1] = 6; voz_req_pending[ch] = 0; }
        } else if (stat == 3) {
            voz_req_pending[ch] = 0;
            if (st == 3) cpu.ram[adxt + 1] = 5;
        }
    }
}

static u32 release_mark(u32 release) {
    copy_volume.releases++;
    u32 node = ram_word(PROF_DMA_ARENA_LIST);
    u32 list_base = PROF_DMA_ARENA_LIST & ~0xFFFu;
    for (unsigned guard = 0; node - list_base < (PROF_DMA_ARENA_LIST - list_base) && guard < 256; guard++, node = ram_word(node + 4)) {
        u32 at = release - PROF_DMA_ARENA, log2 = cpu.ram[node + 12];
        if (ram_word(node + 8) != at) continue;
        if (log2 > 18 || at >= 0x40000u || (1u << log2) > 0x40000u - at) break;
        return copies_reading(cpu.ram + release, 1u << log2);
    }
    copy_volume.release_all++;
    return copies_mark();
}

static void dma_jobs(void) {
    static int busy;
    if (busy || !ram_word(PROF_DMA_QUEUE)) return;
    busy = 1; lru_outside_work++;
    EE saved = cpu;
    for (unsigned guard = 0; guard < 4096; guard++) {
        u32 node = ram_word(PROF_DMA_QUEUE);
        if (!node) { cpu = saved; busy = 0; return; }
        u32 release = cpu.ram[node + 7] ? ram_word(node + 8) : 0;
        cpu.ram[node + 7] = 0;
        ram_set(PROF_DMA_QUEUE, ram_word(node));
        if (!ram_word(PROF_DMA_QUEUE)) ram_set(PROF_DMA_QUEUE + 4u, 0);
        ram_set(node, ram_word(PROF_DMA_FREE));
        ram_set(PROF_DMA_FREE, node);
        if (ram_word(PROF_DMA_QUEUE)) {
            ee_w32sx(&cpu, 4, PROF_DMA_QUEUE); ee_w32sx(&cpu, 28, PROF_START_GP);
            ee_w32sx(&cpu, 29, 0x1FF4000); ee_w32sx(&cpu, 31, 0x01FFFFF0);
            dispatch(&cpu, PROF_LIVE_DMA_KICK_NEXT);
        }
        if (release) {
            wait_copies(LIVE_WAIT_RELEASE, release_mark(release));
            ee_w32sx(&cpu, 4, release); ee_w32sx(&cpu, 29, 0x1FF4000);
            ee_w32sx(&cpu, 31, 0x01FFFFF0);
            dispatch(&cpu, PROF_HOOK_DMA_RELEASE_BUF);
        }
    }
    ee_trap(&cpu, PROF_ENTRY_DMA_JOB_THREAD);
}

static struct { u64 offset; u8 *to; u32 bytes, req; } disc_job;
static volatile int disc_state;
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
    for (int core = 3; core >= 2; core--) {
        SceUID t = sceKernelCreateThread("disc", disc_thread, 0x10000100, 0x4000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) >= 0) { disc_core = core; return 1; }
        sceKernelDeleteThread(t);
    }
    return 0;
}
#else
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

static void disc_finish(void) {
    u32 req = disc_job.req;
    if (disc_reading()) {
        u32 where = live_where;
        live_where = WHERE_DISC;
        u64 begin = timer_us ? timer_us() : 0;
        while (disc_reading()) __asm__ volatile("yield");
        if (timer_us) {
            u64 t = timer_us() - begin;
            live_stats.disc_wait_us += t;
            if (t > live_stats.disc_wait_worst_us) live_stats.disc_wait_worst_us = t;
        }
        live_stats.disc_waits++;
        live_where = where;
    }
    disc_job.req = 0;
    if (disc_state != 2) ee_trap(&cpu, 0x1147F0u);
    cpu.ram[req + 133] = 0;
    live_stats.disc_reads++; live_stats.disc_bytes += disc_job.bytes;
    file_call(PROF_LIVE_FILE_QUEUE_SET_STATE, req, cpu.ram[req + 133] == 1 ? 0 : 3, 0);
}

static int file_work(int wait) {
    return (disc_job.req ? wait || !disc_reading() : ram_word(PROF_FILE_QUEUE) != 0)
        || ram_word(PROF_FILE_QUEUE + 0x10u) || ram_word(PROF_FILE_QUEUE + 0x18u);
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
        else if (!disc_job.req && (req = ram_word(PROF_FILE_QUEUE))) {
            file_call(PROF_LIVE_FILE_QUEUE_SET_STATE, req, 2, 0);
            if (!cpu.ram[req + 134]) {
                u32 bytes; u64 offset;
                u32 resource = ram_word(req + 84), index = resource >> 16 & 7;
                u32 archive = ram_word(PROF_ADXF_REG + index * 4);
                if (archive >= (32u << 20) - 272 || ram_word(req + 120) != PROF_LIVE_FILE_READ_AFS ||
                    !live_disc_resource((char *)cpu.ram + archive + 16, resource & 0xFFFF, &offset, &bytes)) {
                    /* Not reproduced on the Mac: keep what was asked for the log (live.txt / stdout). */
                    live_file_trap[0] = req, live_file_trap[1] = resource, live_file_trap[2] = archive, live_file_trap[3] = ram_word(req + 120);
                    if (archive < (32u << 20) - 272) ram_str(archive + 16, live_file_trap_name, sizeof live_file_trap_name);
                    ee_trap(&cpu, PROF_LIVE_FILE_READ_AFS);
                }
                file_call(PROF_LIVE_FILE_QUEUE_ALLOC, req, 0, bytes);
                u32 dest = ram_word(req + 96);
                if (!dest || dest >= 32u << 20 || bytes > (32u << 20) - dest) ee_trap(&cpu, 0x1147F0u);
                disc_job.offset = offset, disc_job.to = cpu.ram + dest, disc_job.bytes = bytes, disc_job.req = req;
                disc_state = 1;
                if (disc_async) disc_wake(); else disc_run();
                continue;
            }
            file_call(PROF_LIVE_FILE_QUEUE_SET_STATE, req, cpu.ram[req + 133] == 1 ? 0 : 3, 0);
        } else if ((req = ram_word(PROF_FILE_QUEUE + 0x10u))) {
            file_call(ram_word(req + 124), req, 0, 0);
            if (ram_word(req + 128)) {
                /* PES5 merges the callback step into file_thread_decomp (0x17F710). */
                ram_set(req + 72, ram_word(req + 84));
                ram_set(req + 76, ram_word(req + 100));
                ram_set(req + 80, ram_word(req + 108));
                file_call(ram_word(req + 128), req + 8, 0, 0);
            }
            file_call(PROF_LIVE_FILE_QUEUE_SET_STATE, req, 0, 0);
        } else if ((req = ram_word(PROF_FILE_QUEUE + 0x18u))) {
            if (ram_word(req + 128)) {
                ram_set(req + 72, ram_word(req + 84));
                ram_set(req + 76, ram_word(req + 100));
                ram_set(req + 80, ram_word(req + 108));
                file_call(ram_word(req + 128), req + 8, 0, 0);
            }
            file_call(PROF_LIVE_FILE_QUEUE_SET_STATE, req, 0, 0);
        } else { cpu = saved; pumping = 0; return; }
    }
    ee_trap(&cpu, PROF_ENTRY_FILE_THREAD_READ);
}

/* ee.h (tools/live.py dma_wait_retry): the DMA wait loop 0x144430 fires its interrupt at once instead of after 400 ticks
 * only when its next pass would find a slot still busy (the SignalSema just run may have freed it through dma_jobs) and the
 * SignalSema calls it skips would do nothing here, so the RAM is the same */
int live_spin_idle(void) {
    if (disc_enabled && ((!pumping && file_work(0)) || ram_word(PROF_DMA_QUEUE))) return 0;
    for (u32 i = 0; i < 10; i++)
        if (ram_word(PROF_DMA_WAIT_SLOTS + 12 * i)) return 1;
    return 0;
}

u32 live_frame(Lists *o, int draw) {
    static u32 last_spin;
    copies_begin_frame();
    transition_frame();
    spin_turns = 0;
    static const u32 steps[] = {
        PROF_HOOK_STEP0_FRAME, PROF_HOOK_STEP1_SCENE, PROF_HOOK_STEP2_DRAW,
        PROF_HOOK_STEP3_SEND, PROF_HOOK_STEP4_COUNTERS
    };
    volatile u32 result = 0;
    fenv_t env;
    if (!copier) copier = copies_start() ? 1 : -1;
    out = o;
    o->words = 0; copies_index_clear(&o->index);
    copy_us = 0; copy_wait_base = copies_stats.wait_us;
    CopiesStats copy_begin = copies_stats;
    memset(&frame_copies, 0, sizeof frame_copies);
    memset(&copy_volume, 0, sizeof copy_volume);
    wait_copies(LIVE_WAIT_REUSE, o->fence);
    frames_run++; small_frames++;
    split_frame = frames_run;
    memset(phase_us, 0, sizeof phase_us);
    fegetenv(&env);
    ee_fpu_mode();
    if (!setjmp(trap)) {
        for (int k = cpu.ram[PROF_FRAME_VBLANKS] ? cpu.ram[PROF_FRAME_VBLANKS] : 1; k--;)
            timed_call(PROF_LIVE_VBLANK_HANDLER, LIVE_VBLANK);
        for (unsigned i = 0; i < sizeof steps / sizeof *steps; i++)
            if ((steps[i] != PROF_HOOK_STEP1_SCENE || !cpu.ram[PROF_LOGIC_OFF])
                && (draw || (steps[i] != PROF_HOOK_STEP2_DRAW && steps[i] != PROF_HOOK_STEP3_SEND))) {
                if (steps[i] == PROF_HOOK_STEP2_DRAW) wait_copies(LIVE_WAIT_END, last_fence);
                timed_call(steps[i], LIVE_MEMORY + i);
            }
        u64 begin = timer_us ? timer_us() : 0, before = copy_cost();
        live_where = WHERE_FILES;
        files(0);
        live_where = WHERE_DMA_JOBS;
        if (disc_enabled) dma_jobs();
        live_where = WHERE_VOZ;
        voz_sync();
        if (timer_us) {
            u64 elapsed = timer_us() - begin, copying = copy_cost() - before;
            phase_us[LIVE_FILES] = elapsed > copying ? elapsed - copying : 0;
        }
    } else result = trap_pc ? trap_pc : 1;
    live_where = 0;
    fesetenv(&env);
    if (!draw) wait_copies(LIVE_WAIT_END, copies_mark());
    u32 end[2] = {2, 0};
    put(o, end, 8);
    o->fence = last_fence = copies_mark();
    if (copier > 0) copies_wake();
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

/* For live.txt when no frame comes out: where the logic thread is and the game's own counters. */
void live_where_report(FILE *file) {
    static const char *phases[LIVE_PHASES] = {"vblank", "memory", "logic", "draw", "send", "counters", "copy", "queues"};
    static const char *waits[] = {"release", "room", "files", "end", "queue", "reuse"};
    u32 w = live_where;
    char what[48];
    if (!w) snprintf(what, sizeof what, "between frames");
    else if (w <= LIVE_PHASES) snprintf(what, sizeof what, "game step: %s", phases[w - 1]);
    else if (w == WHERE_FILES) snprintf(what, sizeof what, "file queues");
    else if (w == WHERE_DMA_JOBS) snprintf(what, sizeof what, "DMA jobs");
    else if (w == WHERE_VOZ) snprintf(what, sizeof what, "commentary streams");
    else if (w == WHERE_DISC) snprintf(what, sizeof what, "waiting for a disc read");
    else if (w - WHERE_COPIES < sizeof waits / sizeof *waits) snprintf(what, sizeof what, "waiting for copies (%s)", waits[w - WHERE_COPIES]);
    else snprintf(what, sizeof what, "%x", (unsigned)w);
    u32 scene, vblanks, counter;
    memcpy(&scene, cpu.ram + PROF_SCENE, 4); memcpy(&vblanks, cpu.ram + PROF_VBLANK_CNT, 4); memcpy(&counter, cpu.ram + PROF_FRAME_COUNTER, 4);
    fprintf(file, "Logic thread: %s; frame %u, scene %u, game vblanks %u, game frames %u; disc job %08x state %d; copies waited %llu\n",
            what, (unsigned)frames_run, (unsigned)scene, (unsigned)vblanks, (unsigned)counter, (unsigned)disc_job.req, disc_state,
            (unsigned long long)copies_stats.waits);
}

void live_ready(const Lists *in) { copies_wait_for(in->fence); }

/* Starts on the sends whose copies are done while the copy thread finishes the rest, and skips rereading the meshes the copy thread
 * already hashed (copies.c copies_draw, CopiesIndex; pes6-vita 380d4dd). Before, it waited for every copy and lists.c reread all. */
const Scene *live_draw(const Lists *in) { return copies_draw(in->data, in->words, &in->index, in->fence); }
