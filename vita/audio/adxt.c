/* Shared CRI ADXT bridge for live and boot; voz.c supplies native playback. */
#include "adxt.h"
#include "voz.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define TRACKS 0x583330u
#define RAM_SIZE (32u << 20)

static int pending[VOZ_CHANNELS];
static uint8_t req_mode[VOZ_CHANNELS];
static uint32_t req_ofst[VOZ_CHANNELS], req_fsize[VOZ_CHANNELS], req_mem[VOZ_CHANNELS];
static uint32_t sync_tick;
static int trace;
static char req_name[VOZ_CHANNELS][64];

static uint32_t word(const uint8_t *ram, uint32_t a) { uint32_t v; memcpy(&v, ram + a, 4); return v; }
static void put(uint8_t *ram, uint32_t a, uint32_t v) { memcpy(ram + a, &v, 4); }

static int ram_str(const uint8_t *ram, uint32_t a, char *dst, size_t max) {
    if (!a || a >= RAM_SIZE || !max) return 0;
    size_t lim = RAM_SIZE - a, n = 0;
    if (lim > max - 1) lim = max - 1;
    while (n < lim && ram[a + n]) dst[n] = (char)ram[a + n], n++;
    dst[n] = 0;
    return n > 0;
}

/* Extracts the EE RAM buffer and upper size bound from an ADXT_StartMem (pmode 2) SJMEM handle at adxt+20. */
static int mem_stream(const uint8_t *ram, uint32_t adxt, uint32_t *addr, uint32_t *max_bytes) {
    uint32_t sj = word(ram, adxt + 20);
    if (!sj || sj >= RAM_SIZE - 28) return 0;
    uint32_t buf = word(ram, sj + 20), sz = word(ram, sj + 24);
    if (!buf || buf >= RAM_SIZE - 0x20 || sz < 0x20) return 0;
    if (sz > RAM_SIZE - buf) sz = RAM_SIZE - buf;
    *addr = buf;
    *max_bytes = sz;
    return 1;
}

static void progress(uint8_t *ram, uint32_t adxt, int ch, uint32_t total, int ended) {
    uint32_t samples, rate;
    if (!voz_progress(ch, &samples, &rate)) return;
    uint32_t sjd = word(ram, adxt + 4);
    if (!sjd || sjd > RAM_SIZE - 56) return;
    /* ADXSJD_GetNumDecSmpl (0x162888) and the position used by ADXT_GetTime. */
    put(ram, sjd + 44, samples);
    put(ram, sjd + 52, samples);
    /* CRI still prepares its decoder in boot; do not skip its header state. */
    if (ended) ram[sjd + 1] = 3;  // ADXSJD_STAT_DECEND, after the mixer drains the tail.
    uint32_t adx = word(ram, sjd + 4);
    if (!adx || adx > RAM_SIZE - 140) return;
    put(ram, adx + 20, rate);      // ADXB_GetSfreq (0x1585A8)
    put(ram, adx + 24, total);     // ADXT_GetNumSmpl (0x1661A8 -> 0x158658)
    put(ram, adx + 136, samples);  // ADXB cumulative decoded samples
}

static uint32_t track(const uint8_t *ram, int ch) {
    uint32_t adxt = word(ram, TRACKS + (uint32_t)ch * 4);
    return adxt && adxt < RAM_SIZE - 200 ? adxt : 0;
}

void adxt_reset(void) {
    memset(pending, 0, sizeof pending);
    memset(req_mode, 0, sizeof req_mode);
    memset(req_ofst, 0, sizeof req_ofst);
    memset(req_fsize, 0, sizeof req_fsize);
    memset(req_mem, 0, sizeof req_mem);
    memset(req_name, 0, sizeof req_name);
    sync_tick = 0;
    trace = getenv("VOZ_TRACE") != NULL;
}

void adxt_resume(uint8_t *ram) {
    for (int ch = 0; ch < VOZ_CHANNELS; ch++) {
        uint32_t adxt = track(ram, ch);
        if (!adxt) continue;
        int16_t vol; memcpy(&vol, ram + adxt + 64, 2);
        voz_params(ch, vol, ram[adxt + 114]);
        if (ram[adxt + 1] == 3) {
            uint8_t pmode = ram[adxt + 2];
            uint32_t adxb = word(ram, adxt + 4), skip = adxb && adxb < RAM_SIZE - 48 ? word(ram, adxb + 44) : 0;
            if (pmode == 2) {
                uint32_t addr, max_bytes;
                if (mem_stream(ram, adxt, &addr, &max_bytes) && voz_start_mem(ch, ram + addr, max_bytes, skip))
                    req_mode[ch] = pmode, req_mem[ch] = addr, req_ofst[ch] = 0, req_fsize[ch] = 0;
            } else {
                char fn[64];
                uint32_t ofst = word(ram, adxt + 188), fsize = word(ram, adxt + 192);
                if (ram_str(ram, word(ram, adxt + 180), fn, sizeof fn) && voz_start(ch, fn, ofst, fsize, skip)) {
                    req_mode[ch] = pmode, req_ofst[ch] = ofst, req_fsize[ch] = fsize, req_mem[ch] = 0;
                    strcpy(req_name[ch], fn);
                }
            }
            if (trace) fprintf(stderr, "ADX tick=0 ch=%d resume mode=%u skip=%u\n", ch, pmode, skip);
        }
    }
}

void adxt_sync(uint8_t *ram) {
    sync_tick++;
    for (int ch = 0; ch < VOZ_CHANNELS; ch++) {
        uint32_t adxt = track(ram, ch);
        if (!adxt) continue;
        uint8_t stat = ram[adxt + 1], pmode = ram[adxt + 2];
        int16_t vol; memcpy(&vol, ram + adxt + 64, 2);
        voz_params(ch, vol, ram[adxt + 114]);
        uint32_t total = 0;
        int st = voz_state(ch, &total);
        int changed = 0;
        if (stat == 3 && st != 0) {
            if (pmode != req_mode[ch]) changed = 1;
            else if (pmode == 2) {
                uint32_t addr = 0, max_bytes = 0;
                changed = mem_stream(ram, adxt, &addr, &max_bytes) && addr != req_mem[ch];
            } else {
                char fn[64] = "";
                ram_str(ram, word(ram, adxt + 180), fn, sizeof fn);
                changed = word(ram, adxt + 188) != req_ofst[ch] || word(ram, adxt + 192) != req_fsize[ch]
                    || strcmp(fn, req_name[ch]);
            }
        }
        if (stat == 0) {
            pending[ch] = 0;
            if (st != 0) voz_stop(ch);
        } else if (stat == 1 || stat == 2 || (stat == 3 && (st == 0 || changed))) {
            /* ADXT_StartMem (pmode 2, e.g. Edit menu music loaded from 0_TEXT.AFS into EE RAM) leaves adxt+180/+188/+192
             * pointing at the previous AFS track and stores its data in the SJMEM handle at adxt+20; CRI's own thread
             * parses that in-memory header between laps, advancing stat 1 -> 2 -> 3 before we see stat 1. */
            int start_ok = 0, need_start = !pending[ch] || pmode != req_mode[ch];
            if (pmode == 2) {
                uint32_t addr = 0, max_bytes = 0;
                if (!mem_stream(ram, adxt, &addr, &max_bytes)) {
                    if (stat != 3) ram[adxt + 1] = 6;
                    pending[ch] = 0;
                    continue;
                }
                if (need_start || addr != req_mem[ch]) {
                    start_ok = voz_start_mem(ch, ram + addr, max_bytes, 0);
                    if (start_ok) {
                        pending[ch] = 1, req_mode[ch] = pmode, req_mem[ch] = addr, req_ofst[ch] = 0, req_fsize[ch] = 0;
                        st = voz_state(ch, &total);
                        if (trace) fprintf(stderr, "ADX tick=%u ch=%d start memory=%08x samples=%u\n", sync_tick, ch, addr, total);
                    } else {
                        if (stat != 3) ram[adxt + 1] = 6;
                        pending[ch] = 0;
                        continue;
                    }
                }
            } else {
                uint32_t ofst = word(ram, adxt + 188), fsize = word(ram, adxt + 192);
                char fn[64] = "";
                int named = ram_str(ram, word(ram, adxt + 180), fn, sizeof fn);
                if (need_start || ofst != req_ofst[ch] || fsize != req_fsize[ch] || strcmp(fn, req_name[ch])) {
                    start_ok = named && voz_start(ch, fn, ofst, fsize, 0);
                    if (start_ok) {
                        pending[ch] = 1, req_mode[ch] = pmode, req_ofst[ch] = ofst, req_fsize[ch] = fsize, req_mem[ch] = 0;
                        strcpy(req_name[ch], fn);
                        st = voz_state(ch, &total);
                        if (trace) fprintf(stderr, "ADX tick=%u ch=%d start file=%s offset=%u sectors=%u samples=%u\n", sync_tick, ch, fn, ofst, fsize, total);
                    } else {
                        if (stat != 3) ram[adxt + 1] = 6;
                        pending[ch] = 0;
                        continue;
                    }
                }
            }
            if (st == 2) ram[adxt + 1] = 3, pending[ch] = 0;                              // ADXT_STAT_PLAYING
            else if (st == 3) ram[adxt + 1] = 5, pending[ch] = 0;                         // ADXT_STAT_PLAYEND
            else if (st < 0) ram[adxt + 1] = 6, pending[ch] = 0;                          // ADXT_STAT_ERROR
        } else if (stat == 3 || stat == 4) {
            pending[ch] = 0;
            if (st == 3) ram[adxt + 1] = 5;
        }
        if (ram[adxt + 1] >= 3 && ram[adxt + 1] <= 5) progress(ram, adxt, ch, total, st == 3);
        if (trace && stat != 5 && ram[adxt + 1] == 5) {
            uint32_t samples = 0, rate = 0;
            voz_progress(ch, &samples, &rate);
            fprintf(stderr, "ADX tick=%u ch=%d PLAYEND samples=%u total=%u rate=%u\n", sync_tick, ch, samples, total, rate);
        }
    }
}

/* The PS2RNA_GetTime body in this ELF returns zero without an IOP reply.
 * Replace its ADXT callers while native playback is active; retain the translated
 * path for silent interpreter comparisons and channels not owned by voz.c. */
int adxt_time(uint8_t *ram, uint32_t adxt, uint32_t count, uint32_t scale, int virtual_time) {
    if (!adxt || !count || !scale || count > RAM_SIZE - 4 || scale > RAM_SIZE - 4) return 0;
    for (int ch = 0; ch < VOZ_CHANNELS; ch++) {
        if (track(ram, ch) != adxt) continue;
        uint32_t samples, rate;
        if (!voz_progress(ch, &samples, &rate)) return 0;
        uint8_t stat = ram[adxt + 1];
        if (stat != 3 && stat != 4 && stat != 5) return 0;
        uint32_t units = virtual_time ? word(ram, 0x384CA8) : rate;
        if (!units) units = rate;
        put(ram, count, (uint32_t)((uint64_t)samples * units / rate) + word(ram, adxt + 136));
        put(ram, scale, units);
        return 1;
    }
    return 0;
}
