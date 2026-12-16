// ADX streaming (S_SOUND.AFS commentary, 0_SOUND.AFS music/chants) from the ISO.
// Each channel uses a 32 KB ring: the I/O thread reads ISO blocks without blocking logic or the mixer;
// The mixer decodes ADX blocks (18 bytes/channel = 32 samples) and resamples 24->48 kHz with 4-point cubic interpolation.
#include "voz.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#endif

#define RING_SIZE 32768u
#define RING_MASK (RING_SIZE - 1u)
#define REFILL_CHUNK 16384u

enum { CH_IDLE = 0, CH_LOADING = 1, CH_PLAYING = 2, CH_STOPPED = 3 };

typedef struct {
    int active;
    const uint8_t *mem;            // non-NULL for in-memory ADX (ADXT_StartMem); NULL reads from the ISO
    uint64_t iso_off;
    uint32_t bytes, skip, seq;
} VozReq;

typedef struct {
    // Request published by the game thread (protected by req_lock on Vita; never blocked by the mixer).
    VozReq want;
    uint32_t want_seq;             // Atomic: new pending command for the mixer and I/O
    uint32_t logic_seq;            // Game thread only
    int logic_active;              // Game thread only
    int vol_db10, paused;          // Atomic: volume in 0,1 dB and pause (0/1)

    // Load and playback state (handoff through phase: IDLE/STOPPED <-> LOADING -> PLAYING -> STOPPED).
    int phase;                     // Atomic: ownership of ring[] and the decoder
    uint32_t cur_seq, loaded_seq, ended_seq;
    uint32_t mixed_samples;       // Atomic publication from the mixer to the game thread.
    uint32_t mix_fraction, skip_tail; // Mixer-owned source-rate clock and sub-block resume offset.
    int load_err;

    // ADX header (written in CH_LOADING before publishing CH_PLAYING).
    int nch, rate, k1, k2, ainf_vol, loop;
    uint32_t data_off, total_samples, loop_beg, loop_pos, loop_end, loop_end_byte;
    const uint8_t *file_mem;       // non-NULL for in-memory ADX; NULL for ISO streams
    uint64_t file_iso_off;
    uint32_t file_bytes, file_pos; // I/O thread only
    int eof;                       // Atomic: I/O thread reached the end (if !loop)

    // SPSC ring: w_pos only I/O, r_pos only mixer.
    uint8_t ring[RING_SIZE];
    uint32_t w_pos, r_pos;

    // Decoder and resampler state (mixer only after CH_PLAYING).
    int dec_ready;
    int h[2][2];
    int16_t blk[2][32];
    uint32_t dec_k, done;
    int16_t win[4][2];             // 4-sample window for Catmull-Rom (24->48 kHz) or linear interpolation
    int half;
    uint32_t step, frac;
    int last_db10, gain;           // Q14 (16384 = 0 dB)
} VozCh;

VozStats voz_stats;
static VozCh channels[VOZ_CHANNELS];
static struct { const char *name; uint64_t off, len; } afs[3] = {
    {"0_SOUND.AFS", 0, 0}, {"S_SOUND.AFS", 0, 0}, {"0_TEXT.AFS", 0, 0}
};
static int iso_ready;

#ifdef __vita__
#include "../resume_io.h"
static VitaReadFile iso_file = {.fd = -1};
static SceUID io_sema = -1, io_tid = -1;
static SceKernelLwMutexWork req_lock;
static int req_lock_init;
static volatile int io_quit;
#else
static FILE *iso_fp;
#endif

static uint32_t le32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int clamp16(int x) { return x > 32767 ? 32767 : x < -32768 ? -32768 : x; }

static int iso_read(uint64_t off, void *dst, uint32_t bytes) {
#ifdef __vita__
    SceUInt64 t0 = sceKernelGetProcessTimeWide();
    if (!vita_file_read(&iso_file, (SceOff)off, dst, bytes)) return 0;
    uint64_t dt = sceKernelGetProcessTimeWide() - t0;
    __atomic_fetch_add(&voz_stats.reads, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&voz_stats.read_bytes, bytes, __ATOMIC_RELAXED);
    __atomic_fetch_add(&voz_stats.read_us, dt, __ATOMIC_RELAXED);
    if (dt > __atomic_load_n(&voz_stats.read_worst_us, __ATOMIC_RELAXED))
        __atomic_store_n(&voz_stats.read_worst_us, dt, __ATOMIC_RELAXED);
    return 1;
#else
    if (!iso_fp || fseeko(iso_fp, (off_t)off, SEEK_SET) || fread(dst, 1, bytes, iso_fp) != bytes) return 0;
    voz_stats.reads++;
    voz_stats.read_bytes += bytes;
    return 1;
#endif
}

static void lock_req(void) {
#ifdef __vita__
    sceKernelLockLwMutex(&req_lock, 1, NULL);
#endif
}
static void unlock_req(void) {
#ifdef __vita__
    sceKernelUnlockLwMutex(&req_lock, 1);
#endif
}
static void io_wake(void) {
#ifdef __vita__
    if (io_sema >= 0) sceKernelSignalSema(io_sema, 1);
#endif
}

static int source_read(const uint8_t *mem, uint64_t iso_off, uint32_t pos, void *dst, uint32_t bytes) {
    if (mem) { memcpy(dst, mem + pos, bytes); return 1; }
    return iso_read(iso_off + pos, dst, bytes);
}

// Read up to `want` bytes from the channel's current file into the ring (wrap the ADX loop if ch->loop).
static uint32_t io_fill_ring(VozCh *c, uint32_t want) {
    uint32_t w = c->w_pos, r = __atomic_load_n(&c->r_pos, __ATOMIC_ACQUIRE);
    uint32_t space = RING_SIZE - (w - r);
    if (want > space) want = space;
    uint32_t total = 0;
    uint32_t end_byte = c->loop ? c->loop_end_byte : c->file_bytes;
    while (want > 0) {
        if (c->file_pos >= end_byte) {
            if (c->loop) c->file_pos = c->loop_pos;
            else { __atomic_store_n(&c->eof, 1, __ATOMIC_RELEASE); break; }
        }
        uint32_t avail_file = end_byte - c->file_pos;
        uint32_t idx = w & RING_MASK;
        uint32_t contig = RING_SIZE - idx;
        uint32_t n = want;
        if (n > avail_file) n = avail_file;
        if (n > contig) n = contig;
        if (!source_read(c->file_mem, c->file_iso_off, c->file_pos, c->ring + idx, n)) {
            __atomic_store_n(&c->eof, 1, __ATOMIC_RELEASE);
            break;
        }
        c->file_pos += n;
        w += n;
        want -= n;
        total += n;
    }
    if (total) __atomic_store_n(&c->w_pos, w, __ATOMIC_RELEASE);
    if (!c->loop && c->file_pos >= end_byte) __atomic_store_n(&c->eof, 1, __ATOMIC_RELEASE);
    return total;
}

static int parse_adx_header(VozCh *c, const uint8_t *h, uint32_t hlen) {
    if (hlen < 0x20 || h[0] != 0x80 || h[1] || h[4] != 3 || h[5] != 18 || h[6] != 4 || h[7] < 1 || h[7] > 2) return 0;
    uint32_t off = ((uint32_t)h[2] << 8 | h[3]) + 4;
    if (off >= c->file_bytes || (h[0x13] & 8)) return 0;
    c->data_off = off;
    c->nch = h[7];
    c->rate = (int)be32(h + 8);
    c->total_samples = be32(h + 12);
    if (c->rate < 4000 || c->rate > 96000 || !c->total_samples) return 0;

    // High-pass predictor coefficients (same formula as vita/audio/adx.c).
    double cut = (uint32_t)h[0x10] << 8 | h[0x11];
    double a = M_SQRT2 - cos(2.0 * M_PI * cut / c->rate), b = M_SQRT2 - 1.0;
    double coeff = (a - sqrt((a + b) * (a - b))) / b;
    c->k1 = (int)(coeff * 8192.0);
    c->k2 = (int)(coeff * coeff * -4096.0);

    // Version 3 (0x1C) and version 4 (0x24, used throughout 0_SOUND.AFS) loops.
    c->loop = 0;
    uint32_t base = h[0x12] == 3 ? 0x1Cu : h[0x12] == 4 ? 0x24u : 0u;
    if (base && hlen >= base + 20 && be32(h + base) == 1) {
        uint32_t lb = be32(h + base + 4), lp = be32(h + base + 8), le = be32(h + base + 12), lep = be32(h + base + 16);
        uint32_t bsz = 18u * (uint32_t)c->nch;
        if (lb < le && le <= c->total_samples && lp >= off && lep > lp && lep <= c->file_bytes) {
            lep = lp + ((lep - lp) / bsz) * bsz;
            if (lep > lp) {
                c->loop = 1; c->loop_beg = lb; c->loop_pos = lp; c->loop_end = le; c->loop_end_byte = lep;
            }
        }
    }

    // Optional AINF tag: volume in tenths of dB at +24 (e.g. -18 commentary, -20 chants, -110 PA).
    c->ainf_vol = 0;
    uint32_t limit = off < hlen ? off : hlen;
    for (uint32_t p = 0x20; p + 26 <= limit; p += 4) {
        if (h[p] == 'A' && h[p + 1] == 'I' && h[p + 2] == 'N' && h[p + 3] == 'F') {
            c->ainf_vol = (int16_t)((uint16_t)h[p + 24] << 8 | h[p + 25]);
            break;
        }
    }
    return 1;
}

static void io_start_channel(VozCh *c, const VozReq *req) {
    c->file_mem = req->mem;
    c->file_iso_off = req->iso_off;
    c->file_bytes = req->bytes;
    c->r_pos = c->w_pos = 0;
    c->eof = 0;
    c->dec_ready = 0;
    c->load_err = 0;

    static uint8_t hdr[4096];
    uint32_t hlen = req->bytes < sizeof hdr ? req->bytes : (uint32_t)sizeof hdr;
    if (!source_read(c->file_mem, req->iso_off, 0, hdr, hlen) || !parse_adx_header(c, hdr, hlen)) {
        c->load_err = 1;
        c->cur_seq = req->seq;
        __atomic_store_n(&c->loaded_seq, req->seq, __ATOMIC_RELEASE);
        __atomic_store_n(&c->phase, CH_IDLE, __ATOMIC_RELEASE);
        return;
    }

    uint32_t bsz = 18u * (uint32_t)c->nch;
    if (c->file_mem) {
        /* ADXT_StartMem passes an upper bound (e.g. 0x40000000 clamped to RAM end): bound by the ADX header's payload size. */
        uint64_t end = (uint64_t)c->data_off + ((uint64_t)c->total_samples + 31u) / 32u * bsz;
        if (c->loop && c->loop_end_byte > end) end = c->loop_end_byte;
        if (end < c->file_bytes) c->file_bytes = (uint32_t)end;
    }
    uint32_t skip = req->skip;
    if (skip >= c->total_samples) {
        if (c->loop && c->loop_end > c->loop_beg) skip = c->loop_beg + (skip - c->loop_beg) % (c->loop_end - c->loop_beg);
        else {
            __atomic_store_n(&c->mixed_samples, c->total_samples, __ATOMIC_RELAXED);
            c->cur_seq = req->seq;
            __atomic_store_n(&c->loaded_seq, req->seq, __ATOMIC_RELEASE);
            __atomic_store_n(&c->ended_seq, req->seq, __ATOMIC_RELEASE);
            __atomic_store_n(&c->phase, CH_IDLE, __ATOMIC_RELEASE);
            return;
        }
    }
    __atomic_store_n(&c->mixed_samples, skip, __ATOMIC_RELAXED);
    c->mix_fraction = 0;
    c->skip_tail = skip % 32u;
    uint32_t blk = skip / 32u;
    c->file_pos = c->data_off + blk * bsz;
    c->done = blk * 32u;
    if (c->file_pos >= (c->loop ? c->loop_end_byte : c->file_bytes)) {
        if (c->loop) { c->file_pos = c->loop_pos; c->done = c->loop_beg; }
        else {
            __atomic_store_n(&c->mixed_samples, c->total_samples, __ATOMIC_RELAXED);
            c->cur_seq = req->seq;
            __atomic_store_n(&c->loaded_seq, req->seq, __ATOMIC_RELEASE);
            __atomic_store_n(&c->ended_seq, req->seq, __ATOMIC_RELEASE);
            __atomic_store_n(&c->phase, CH_IDLE, __ATOMIC_RELEASE);
            return;
        }
    }

    // Initial preload: up to 31 KB (most S_SOUND commentary fits in one read).
    io_fill_ring(c, RING_SIZE - 1024u);
    c->cur_seq = req->seq;
    __atomic_fetch_add(&voz_stats.clips, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&c->loaded_seq, req->seq, __ATOMIC_RELEASE);
    __atomic_store_n(&c->phase, CH_PLAYING, __ATOMIC_RELEASE);
}

static void voz_io_poll(void) {
    for (int i = 0; i < VOZ_CHANNELS; i++) {
        VozCh *c = &channels[i];
        int ph = __atomic_load_n(&c->phase, __ATOMIC_ACQUIRE);
#ifndef __vita__
        // On the Mac (single thread), stop immediately if a new command arrives during playback.
        if (ph == CH_PLAYING && c->want_seq != c->cur_seq) {
            c->phase = CH_STOPPED;
            ph = CH_STOPPED;
        }
#endif
        if (ph == CH_IDLE || ph == CH_STOPPED) {
            lock_req();
            VozReq req = c->want;
            int has_new = req.seq != c->cur_seq;
            if (has_new) {
                if (req.active) __atomic_store_n(&c->phase, CH_LOADING, __ATOMIC_RELEASE);
                else { c->cur_seq = req.seq; __atomic_store_n(&c->phase, CH_IDLE, __ATOMIC_RELEASE); }
            } else if (ph == CH_STOPPED) {
                __atomic_store_n(&c->phase, CH_IDLE, __ATOMIC_RELEASE);
            }
            unlock_req();
            if (has_new && req.active) io_start_channel(c, &req);
        } else if (ph == CH_PLAYING) {
            if (!__atomic_load_n(&c->eof, __ATOMIC_ACQUIRE)) {
                uint32_t r = __atomic_load_n(&c->r_pos, __ATOMIC_ACQUIRE);
                if (c->w_pos - r < RING_SIZE / 2u) io_fill_ring(c, REFILL_CHUNK);
            }
        }
    }
}

#ifdef __vita__
static int voz_io_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    while (!io_quit) {
        sceKernelWaitSema(io_sema, 1, NULL);
        if (io_quit) break;
        voz_io_poll();
    }
    return 0;
}
#endif

static void close_iso(void) {
#ifdef __vita__
    vita_file_close(&iso_file);
#else
    if (iso_fp) fclose(iso_fp);
    iso_fp = NULL;
#endif
}

int voz_init(const char *iso_path) {
    voz_shutdown();
    memset(channels, 0, sizeof channels);
    memset(&voz_stats, 0, sizeof voz_stats);
    for (int i = 0; i < 3; i++) afs[i].off = afs[i].len = 0;
    if (!iso_path) return 0;

#ifdef __vita__
    if (!vita_file_open(&iso_file, iso_path)) return 0;
#else
    iso_fp = fopen(iso_path, "rb");
    if (!iso_fp) return 0;
#endif

    // Locate 0_SOUND.AFS, S_SOUND.AFS and 0_TEXT.AFS in the ISO 9660 root directory.
    uint8_t sector[2048];
    if (!iso_read(16u * 2048u, sector, sizeof sector) || memcmp(sector + 1, "CD001", 5)) goto fail;
    uint32_t root = le32(sector + 158), size = le32(sector + 166);
    for (uint32_t at = 0; at < size; at += 2048) {
        if (!iso_read((uint64_t)root * 2048u + at, sector, sizeof sector)) goto fail;
        for (uint32_t i = 0; i < 2048 && sector[i]; i += sector[i]) {
            uint32_t n = sector[i];
            if (n < 34 || i + n > 2048) goto fail;
            uint32_t len = sector[i + 32];
            if (len > n - 33) goto fail;
            char name[256];
            for (uint32_t j = 0; j < len; j++) name[j] = (char)toupper(sector[i + 33 + j]);
            name[len] = 0;
            char *ver = strchr(name, ';');
            if (ver) *ver = 0;
            for (int j = 0; j < 3; j++) if (!strcmp(name, afs[j].name)) {
                afs[j].off = (uint64_t)le32(sector + i + 2) * 2048u;
                afs[j].len = le32(sector + i + 10);
            }
        }
    }
    if (!afs[0].off || !afs[1].off) goto fail;
    // Exclude header scans from match statistics.
    voz_stats.reads = 0; voz_stats.read_bytes = 0; voz_stats.read_us = 0; voz_stats.read_worst_us = 0;

#ifdef __vita__
    if (sceKernelCreateLwMutex(&req_lock, "voz_req", 0, 0, NULL) < 0) goto fail;
    req_lock_init = 1;
    io_sema = sceKernelCreateSema("voz_io", 0, 0, 16, NULL);
    if (io_sema < 0) goto fail;
    io_quit = 0;
    for (int core = 3; core >= 2; core--) {
        SceUID t = sceKernelCreateThread("voz_io", voz_io_thread, 0x10000100, 0x8000, 0, 0x10000 << core, NULL);
        if (t < 0) continue;
        if (sceKernelStartThread(t, 0, NULL) >= 0) { io_tid = t; voz_stats.io_core = core; break; }
        sceKernelDeleteThread(t);
    }
    if (io_tid < 0) goto fail;
#endif
    iso_ready = 1;
    return 1;
fail:
    voz_shutdown();
    return 0;
}

void voz_shutdown(void) {
    iso_ready = 0;
#ifdef __vita__
    if (io_tid >= 0) {
        io_quit = 1;
        io_wake();
        sceKernelWaitThreadEnd(io_tid, NULL, NULL);
        sceKernelDeleteThread(io_tid);
        io_tid = -1;
    }
    if (io_sema >= 0) { sceKernelDeleteSema(io_sema); io_sema = -1; }
    if (req_lock_init) { sceKernelDeleteLwMutex(&req_lock); req_lock_init = 0; }
#endif
    close_iso();
}

int voz_start(int ch, const char *archive, uint32_t ofst_sct, uint32_t fsize_sct, uint32_t skip_samples) {
    if (!iso_ready || ch < 0 || ch >= VOZ_CHANNELS || !archive || !fsize_sct) return 0;
    while (*archive == '\\' || *archive == '/') archive++;
    int idx = -1;
    for (int i = 0; i < 3; i++) if (!strcasecmp(archive, afs[i].name)) { idx = i; break; }
    if (idx < 0 || !afs[idx].off) return 0;
    uint64_t rel = (uint64_t)ofst_sct * 2048u;
    uint64_t bytes = (uint64_t)fsize_sct * 2048u;
    if (rel >= afs[idx].len) return 0;
    if (bytes > afs[idx].len - rel) bytes = afs[idx].len - rel;

    VozCh *c = &channels[ch];
    uint32_t seq = ++c->logic_seq;
    c->logic_active = 1;
    lock_req();
    c->want = (VozReq){1, NULL, afs[idx].off + rel, (uint32_t)bytes, skip_samples, seq};
    unlock_req();
    __atomic_store_n(&c->want_seq, seq, __ATOMIC_RELEASE);
    io_wake();
#ifndef __vita__
    voz_io_poll();
#endif
    return 1;
}

int voz_start_mem(int ch, const uint8_t *data, uint32_t max_bytes, uint32_t skip_samples) {
    if (!iso_ready || ch < 0 || ch >= VOZ_CHANNELS || !data || max_bytes < 0x20) return 0;
    VozCh *c = &channels[ch];
    uint32_t seq = ++c->logic_seq;
    c->logic_active = 1;
    lock_req();
    c->want = (VozReq){1, data, 0, max_bytes, skip_samples, seq};
    unlock_req();
    __atomic_store_n(&c->want_seq, seq, __ATOMIC_RELEASE);
    io_wake();
#ifndef __vita__
    voz_io_poll();
#endif
    return 1;
}

void voz_stop(int ch) {
    if (!iso_ready || ch < 0 || ch >= VOZ_CHANNELS) return;
    VozCh *c = &channels[ch];
    uint32_t seq = ++c->logic_seq;
    c->logic_active = 0;
    lock_req();
    c->want = (VozReq){0, NULL, 0, 0, 0, seq};
    unlock_req();
    __atomic_store_n(&c->want_seq, seq, __ATOMIC_RELEASE);
    io_wake();
#ifndef __vita__
    voz_io_poll();
#endif
}

void voz_params(int ch, int vol_db10, int paused) {
    if (ch < 0 || ch >= VOZ_CHANNELS) return;
    __atomic_store_n(&channels[ch].vol_db10, vol_db10, __ATOMIC_RELAXED);
    __atomic_store_n(&channels[ch].paused, paused ? 1 : 0, __ATOMIC_RELAXED);
}

int voz_state(int ch, uint32_t *total_samples) {
    if (!iso_ready || ch < 0 || ch >= VOZ_CHANNELS) return 0;
    VozCh *c = &channels[ch];
    if (!c->logic_active) return 0;
    uint32_t seq = c->logic_seq;
    if (__atomic_load_n(&c->loaded_seq, __ATOMIC_ACQUIRE) == seq) {
        if (c->load_err) return -1;
        if (total_samples) *total_samples = c->total_samples;
        if (__atomic_load_n(&c->ended_seq, __ATOMIC_ACQUIRE) == seq) return 3;
        return 2;
    }
    return 1;
}

int voz_progress(int ch, uint32_t *samples, uint32_t *rate) {
    int st = voz_state(ch, NULL);
    if (st != 2 && st != 3) return 0;
    VozCh *c = &channels[ch];
    *samples = __atomic_load_n(&c->mixed_samples, __ATOMIC_ACQUIRE);
    *rate = (uint32_t)c->rate;
    return 1;
}

// ---- Decoder and mixer (audio thread only; no blocking or I/O on Vita) ----

// Decode 1 ADX block (18 * nch bytes = 32 samples) from the ring.
// Return: 1 = block ok, 0 = clip end, -1 = waiting for data (temporary underrun).
static int decode_block(VozCh *c) {
    if (!c->loop && c->done >= c->total_samples) return 0;
    uint32_t bsz = 18u * (uint32_t)c->nch;
    uint32_t w = __atomic_load_n(&c->w_pos, __ATOMIC_ACQUIRE);
    uint32_t avail = w - c->r_pos;
    if (avail < bsz) {
        if (__atomic_load_n(&c->eof, __ATOMIC_ACQUIRE)) return 0;
        __atomic_fetch_add(&voz_stats.underruns, 1, __ATOMIC_RELAXED);
        io_wake();
        return -1;
    }
    uint8_t raw[36];
    uint32_t idx = c->r_pos & RING_MASK;
    if (idx + bsz <= RING_SIZE) memcpy(raw, c->ring + idx, bsz);
    else {
        uint32_t first = RING_SIZE - idx;
        memcpy(raw, c->ring + idx, first);
        memcpy(raw + first, c->ring, bsz - first);
    }
    __atomic_store_n(&c->r_pos, c->r_pos + bsz, __ATOMIC_RELEASE);
    if (w - c->r_pos < RING_SIZE / 2u && !__atomic_load_n(&c->eof, __ATOMIC_ACQUIRE)) io_wake();

    for (int ch = 0; ch < c->nch; ch++) {
        const uint8_t *b = raw + 18 * ch;
        int scale = (int)b[0] << 8 | b[1];
        if (scale & 0x8000) return 0;
        int h1 = c->h[ch][0], h2 = c->h[ch][1];
        for (int i = 0; i < 32; i++) {
            int v = (b[2 + i / 2] >> (i & 1 ? 0 : 4)) & 15;
            if (v & 8) v -= 16;
            int s = clamp16(v * scale + ((c->k1 * h1 + c->k2 * h2) >> 12));
            c->blk[ch][i] = (int16_t)s;
            h2 = h1; h1 = s;
        }
        c->h[ch][0] = h1; c->h[ch][1] = h2;
    }
    c->dec_k = 0;
    return 1;
}

// Next stereo sample at the source rate. Return 1 ok, 0 end, -1 underrun.
static int next_sample(VozCh *c, int16_t out[2]) {
    if (!c->loop && c->done >= c->total_samples) return 0;
    if (c->dec_k >= 32) {
        int r = decode_block(c);
        if (r <= 0) return r;
    }
    out[0] = c->blk[0][c->dec_k];
    out[1] = c->nch > 1 ? c->blk[1][c->dec_k] : out[0];
    c->dec_k++;
    c->done++;
    return 1;
}

static int calc_gain(int db10) {
    /* On PS2 SPU2, a centered sound in sfx.c has half amplitude (pan 64/128 = 0,5 = -6 dB): 8192 in Q14
     * matches commentary and chant levels to whistle, ball and crowd without clipping. */
    if (db10 <= -960) return 0;
    if (db10 >= 0) return 8192;
    int g = (int)lrintf(8192.0f * powf(10.0f, db10 / 200.0f));
    return g < 0 ? 0 : g > 8192 ? 8192 : g;
}

void voz_mix(int16_t *out, int frames) {
    if (!iso_ready || frames <= 0) return;
#ifndef __vita__
    voz_io_poll();
#endif
    for (int ch = 0; ch < VOZ_CHANNELS; ch++) {
        VozCh *c = &channels[ch];
        if (__atomic_load_n(&c->phase, __ATOMIC_ACQUIRE) != CH_PLAYING) continue;
        if (__atomic_load_n(&c->want_seq, __ATOMIC_ACQUIRE) != c->cur_seq) {
            __atomic_store_n(&c->phase, CH_STOPPED, __ATOMIC_RELEASE);
            io_wake();
            continue;
        }
        if (__atomic_load_n(&c->paused, __ATOMIC_RELAXED)) continue;

        if (!c->dec_ready) {
            memset(c->h, 0, sizeof c->h);
            memset(c->win, 0, sizeof c->win);
            c->dec_k = 32;
            c->half = 0;
            c->frac = 0;
            c->step = (uint32_t)(((uint64_t)c->rate << 16) / VOZ_RATE);
            c->last_db10 = -99999;
            c->gain = 0;
            /* Resume exactly, rather than replaying the beginning of the ADX block. */
            int16_t discarded[2];
            while (c->skip_tail && next_sample(c, discarded) > 0) c->skip_tail--;
            // Prime the 4-sample window (win[0]=win[1]=first sample).
            int r = next_sample(c, c->win[1]);
            if (r == 0) {
                __atomic_store_n(&c->ended_seq, c->cur_seq, __ATOMIC_RELEASE);
                __atomic_store_n(&c->phase, CH_STOPPED, __ATOMIC_RELEASE);
                io_wake();
                continue;
            }
            if (r < 0) continue;
            c->win[0][0] = c->win[1][0]; c->win[0][1] = c->win[1][1];
            if (next_sample(c, c->win[2]) <= 0) { c->win[2][0] = c->win[1][0]; c->win[2][1] = c->win[1][1]; }
            if (next_sample(c, c->win[3]) <= 0) { c->win[3][0] = c->win[2][0]; c->win[3][1] = c->win[2][1]; }
            c->dec_ready = 1;
        }

        int db10 = __atomic_load_n(&c->vol_db10, __ATOMIC_RELAXED) + c->ainf_vol;
        if (db10 != c->last_db10) { c->last_db10 = db10; c->gain = calc_gain(db10); }
        int gain = c->gain;

        uint32_t played = __atomic_load_n(&c->mixed_samples, __ATOMIC_RELAXED);
        int limit = frames, mixed = 0;
        if (!c->loop) {
            uint64_t remaining = (uint64_t)(c->total_samples - played) * VOZ_RATE - c->mix_fraction;
            uint64_t available = (remaining + c->rate - 1) / c->rate;
            if (available < (uint64_t)limit) limit = (int)available;
        }

        if (c->rate == 24000) {
            // Exact 24 -> 48 kHz: direct even sample, odd sample with 4-point Catmull-Rom (-1, 9, 9, -1)/16.
            for (int i = 0; i < limit; i++) {
                int sl, sr;
                if (!c->half) {
                    sl = c->win[1][0]; sr = c->win[1][1];
                    c->half = 1;
                } else {
                    int16_t nxt[2];
                    int r = next_sample(c, nxt);
                    if (r < 0) break;
                    if (!r) { nxt[0] = c->win[3][0]; nxt[1] = c->win[3][1]; }
                    sl = clamp16((-c->win[0][0] + 9 * (c->win[1][0] + c->win[2][0]) - c->win[3][0] + 8) >> 4);
                    sr = clamp16((-c->win[0][1] + 9 * (c->win[1][1] + c->win[2][1]) - c->win[3][1] + 8) >> 4);
                    if (gain) {
                        out[2 * i] = (int16_t)clamp16(out[2 * i] + ((sl * gain) >> 14));
                        out[2 * i + 1] = (int16_t)clamp16(out[2 * i + 1] + ((sr * gain) >> 14));
                    }
                    mixed++;
                    c->win[0][0] = c->win[1][0]; c->win[0][1] = c->win[1][1];
                    c->win[1][0] = c->win[2][0]; c->win[1][1] = c->win[2][1];
                    c->win[2][0] = c->win[3][0]; c->win[2][1] = c->win[3][1];
                    c->win[3][0] = nxt[0]; c->win[3][1] = nxt[1];
                    c->half = 0;
                    continue;
                }
                if (gain) {
                    out[2 * i] = (int16_t)clamp16(out[2 * i] + ((sl * gain) >> 14));
                    out[2 * i + 1] = (int16_t)clamp16(out[2 * i + 1] + ((sr * gain) >> 14));
                }
                mixed++;
            }
        } else {
            for (int i = 0; i < limit; i++) {
                int f = (int)(c->frac >> 1);
                int sl = c->win[1][0] + (((c->win[2][0] - c->win[1][0]) * f) >> 15);
                int sr = c->win[1][1] + (((c->win[2][1] - c->win[1][1]) * f) >> 15);
                if (gain) {
                    out[2 * i] = (int16_t)clamp16(out[2 * i] + ((sl * gain) >> 14));
                    out[2 * i + 1] = (int16_t)clamp16(out[2 * i + 1] + ((sr * gain) >> 14));
                }
                mixed++;
                c->frac += c->step;
                int ended = 0;
                while (c->frac >= 0x10000u) {
                    c->frac -= 0x10000u;
                    c->win[1][0] = c->win[2][0]; c->win[1][1] = c->win[2][1];
                    int r = next_sample(c, c->win[2]);
                    if (r == 0) {
                        c->win[2][0] = c->win[1][0]; c->win[2][1] = c->win[1][1];
                    }
                    if (r < 0) { ended = 1; break; }
                }
                if (ended) break;
            }
        }
        uint64_t elapsed = (uint64_t)mixed * c->rate + c->mix_fraction;
        played += (uint32_t)(elapsed / VOZ_RATE);
        c->mix_fraction = (uint32_t)(elapsed % VOZ_RATE);
        if (!c->loop && played >= c->total_samples) played = c->total_samples;
        __atomic_store_n(&c->mixed_samples, played, __ATOMIC_RELEASE);
        /* Decoder exhaustion is lookahead; PLAYEND belongs to the last output sample. */
        if (!c->loop && played == c->total_samples) {
            __atomic_store_n(&c->ended_seq, c->cur_seq, __ATOMIC_RELEASE);
            __atomic_store_n(&c->phase, CH_STOPPED, __ATOMIC_RELEASE);
            io_wake();
        }
    }
}
