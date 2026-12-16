// Reimplementation of audio.irx match commands (driver analysis in docs/AUDIO.md, section 5):
// Sound table (SdDt), programs and samples (Sony HD), KDT1 sequencer at 120 Hz and 48 PS-ADPCM voices with ADSR.
// Volume, pan and pitch calculations follow the driver step by step; SPU envelope and interpolation are approximate.
#include "sfx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEQS 32
#define TICK (SFX_RATE / 120)          // The driver runs on an 8.334 µs timer: 120 iterations per second
#define OFF 4

typedef struct {
    uint32_t cmd, ssa, addr, loop, frac, step, pitch;
    int16_t blk[28];
    int k, flags, h1, h2, prev, cur;
    int phase, env, cnt, st, cyc, dec, ex; uint16_t a1, a2;     // SPU envelope
    int vol, pan, L, R;                  // Note volume and pan (as in voice+8 and voice+6) and final volumes
    int rate, semi, up, dn;              // Sample rate, pitch in 1/128 semitones without bend, bend ranges
    int seq, trk, chan, note, group;
} Voice;

typedef struct { uint32_t off, pos, wait, first, done, chan, note; } Track;
typedef struct {
    const uint8_t *d; uint32_t n, cmd; int on, ntr, ndone, vol, loop, saved_done, jump;
    Track t[16], save[16];
    struct { int prog, vol, expr, pan, bend; } ch[16];
    int p2[4];
} Seq;

static const uint8_t *sdt[8], *hd[8];
static uint32_t sdt_n[8], hd_n[8];
static uint8_t spu[2 << 20];
static struct { int sdt, hd; uint32_t base; } slots[8];
static struct { int cur, lo, hi, vol1, vol2, pan, pitch, pex; } groups[8];
static int gvol[2], paused;
static Voice vc[SFX_VOICES];
static Seq seqs[SEQS];
static uint8_t seq_res[SEQS];
static int seq_next, tick_left;
static uint32_t queue[256][4];
static volatile unsigned q_in, q_out;
static uint32_t trace_frame, trace_ticks;
#ifndef __vita__
static FILE *trace_fp;
static int trace_checked;
#endif

static FILE *trace_out(void) {
#ifdef __vita__
    return NULL;
#else
    if (!trace_checked) {
        trace_checked = 1;
        const char *p = getenv("SFX_TRACE");
        if (p && p[0]) trace_fp = (!strcmp(p, "1") || !strcmp(p, "-")) ? stderr : fopen(p, "w");
    }
    return trace_fp;
#endif
}

static void trace_seqs(FILE *f) {
    int nv = 0;
    for (int k = 0; k < SFX_VOICES; k++) if (vc[k].phase != OFF) nv++;
    fprintf(f, " | v=%d seqs=[", nv);
    int first = 1;
    for (int i = 0; i < SEQS; i++) if (seqs[i].on) {
        fprintf(f, "%s%d:%08x(id=%u)", first ? "" : " ", i, seqs[i].cmd, seqs[i].cmd & 0x3ffu);
        first = 0;
    }
    fprintf(f, "]\n");
    fflush(f);
}

void sfx_set_frame(uint32_t frame) { trace_frame = frame; }

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static int rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static int clamp(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }

void sfx_init(void) {
    memset(vc, 0, sizeof vc); memset(seqs, 0, sizeof seqs); for (int i = 0; i < 8; i++) slots[i].sdt = slots[i].hd = -1;
    for (int i = 0; i < SFX_VOICES; i++) vc[i].phase = OFF;
    // Voice groups measured in IOP RAM of all 5 saves (set by command 0x22000031 when loading the match)
    static const uint8_t range[8][3] = {
        {0, 0x27, 0}, {0x2c, 0x2f, 1}, {0x28, 0x28, 0}, {0x2f, 0x2f, 0},
        {0x2f, 0x2f, 0}, {0x2a, 0x2b, 1}, {0x29, 0x29, 0}, {0, 0x2f, 0}
    };
    for (int g = 0; g < 8; g++) groups[g] = (typeof(groups[0])){range[g][0], range[g][0], range[g][1], 0x7f, 0x7f, 0x40, 0, range[g][2]};
    gvol[0] = 0x70; gvol[1] = 0x78;      // 0x141236 and 0x14123a in the saves
    memset(seq_res, 0, sizeof seq_res);
    seq_res[0] = seq_res[1] = seq_res[2] = 1; // Reserved slots (+0x594 in IOP RAM of all 5 saves)
    paused = 0;
    seq_next = tick_left = 0; q_in = q_out = 0;
    trace_ticks = 0;
}

int sfx_sdt(int i, const uint8_t *d, uint32_t n) { if (i < 0 || i > 7 || n < 16 || memcmp(d, "SdDt", 4)) return -1; sdt[i] = d; sdt_n[i] = n; return 0; }
int sfx_hd(int i, const uint8_t *d, uint32_t n) { if (i < 0 || i > 7 || n < 0x40 || memcmp(d, "IECSsreV", 8)) return -1; hd[i] = d; hd_n[i] = n; return 0; }
int sfx_bd(uint32_t addr, const uint8_t *d, uint32_t n) { if (addr > sizeof spu || n > sizeof spu - addr) return -1; memcpy(spu + addr, d, n); return 0; }
void sfx_slot(int slot, int s, int h, uint32_t base) { slots[slot & 7].sdt = s; slots[slot & 7].hd = h; slots[slot & 7].base = base; }

// Entry i in an HD block (programs, sample sets, samples or VAG): offset+0x10+4i. NULL if out of bounds.
static const uint8_t *hd_item(int h, int chunk, int i) {
    const uint8_t *d = hd[h];
    uint32_t c = rd32(d + chunk), n = hd_n[h];
    if (c + 0x14 + 4 * (uint32_t)i > n || (uint32_t)i > rd32(d + c + 0xc)) return NULL;
    uint32_t o = c + rd32(d + c + 0x10 + 4 * i);
    return o + 0x30 <= n ? d + o : NULL;
}

// ---- SPU: envelope and samples ----

// Envelope phase using SPU rate rules (7-bit rate: shift and step).
static void set_phase(Voice *v, int p) {
    int r = 0;
    v->phase = p; v->cnt = 0;
    if (p == 0) r = v->a1 >> 8 & 0x7f, v->dec = 0, v->ex = v->a1 >> 15;
    if (p == 1) r = (v->a1 >> 4 & 15) * 4, v->dec = 1, v->ex = 1;
    if (p == 2) r = v->a2 >> 6 & 0x7f, v->dec = v->a2 >> 14 & 1, v->ex = v->a2 >> 15;
    if (p == 3) r = (v->a2 & 31) * 4, v->dec = 1, v->ex = v->a2 >> 5 & 1;
    int sh = r >> 2;
    v->st = (v->dec ? -8 + (r & 3) : 7 - (r & 3)) * (sh < 11 ? 1 << (11 - sh) : 1);
    v->cyc = 1 << (sh > 11 ? sh - 11 : 0);
}

static void env_tick(Voice *v) {
    if (++v->cnt < (v->ex && !v->dec && v->env > 0x6000 ? v->cyc * 4 : v->cyc)) return;
    v->cnt = 0;
    v->env = clamp(v->env + (v->ex && v->dec ? v->st * v->env >> 15 : v->st), 0, 0x7fff);
    if (v->phase == 0 && v->env == 0x7fff) set_phase(v, 1);
    else if (v->phase == 1 && v->env <= ((v->a1 & 15) + 1) * 0x800) set_phase(v, 2);
    else if ((v->phase == 3 || (v->phase == 2 && v->dec)) && !v->env) v->phase = OFF;
}

// Next PS-ADPCM sample: 16-byte blocks (filter and shift, flags, 28 nibbles).
static int next(Voice *v) {
    static const int f[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    if (v->k == 28) {
        if (v->flags & 1) {                      // Sample end: loop or silence, as on the SPU
            if (!(v->flags & 2)) { v->phase = OFF; return 0; }
            v->addr = v->loop;
        }
        const uint8_t *b = spu + (v->addr & ((2 << 20) - 16));
        int sh = b[0] & 15, f0 = f[b[0] >> 4 > 4 ? 4 : b[0] >> 4][0], f1 = f[b[0] >> 4 > 4 ? 4 : b[0] >> 4][1];
        v->flags = b[1];
        if (v->flags & 4) v->loop = v->addr;
        for (int i = 0; i < 28; i++) {
            int n = (int16_t)((b[2 + i / 2] >> (i & 1 ? 4 : 0)) << 12) >> (sh > 12 ? 15 : sh);
            int s = clamp(n + ((v->h1 * f0 + v->h2 * f1) >> 6), -32768, 32767);
            v->blk[i] = s; v->h2 = v->h1; v->h1 = s;
        }
        v->addr += 16; v->k = 0;
    }
    return v->blk[v->k++];
}

// ---- Driver calculations ----

// SPU pitch (4096 = 48 kHz) from 1/128 semitones, as in 0x12B554: table-based 2^(x/1536) and rate/48000.
static void set_pitch(Voice *v) {
    int b = v->seq >= 0 ? seqs[v->seq].ch[v->chan].bend : 0;
    int total = v->semi + groups[v->group].pitch + (b * (b >= 0 ? v->up : v->dn)) / 64;
    int d = total < 0 ? -total : total, oct = d / 1536, rem = d - oct * 1536;
    int64_t p = (int64_t)v->rate * (int)(4096 * exp2((total < 0 ? 1536 - rem : rem) / 1536.0)) * 0x057619f1 >> 42;
    p = total < 0 ? p >> (oct + 1) : p << (oct > 8 ? 8 : oct);
    v->pitch = p > 0x3fff ? 0x3fff : (uint32_t)p;
    v->step = v->pitch << 4;
}

// Final volume and pan, as in 0x12BD84 and 0x12BC50 (sequence, global, group and linear pan table).
static void set_volume(Voice *v) {
    int x = v->vol, p = v->pan, type = v->cmd >> 25 & 15;
    if (v->seq >= 0) {
        Seq *s = &seqs[v->seq];
        x = x * 0x1fc >> 9; x = x * s->ch[v->chan].vol >> 7; x = x * s->ch[v->chan].expr >> 7;
        x = x * s->vol >> 7; x = x * (0x1fc >> 2) >> 7;
        p += s->ch[v->chan].pan - 0x40;
    }
    x = x * gvol[type == 5 || type == 8 || type == 9 || type == 12 || type == 13] >> 7;
    x = x * groups[v->group].vol1 >> 7; x = x * groups[v->group].vol2 >> 7;
    p = clamp(p + groups[v->group].pan - 0x40, 0, 127);
    v->L = x * (127 - p) >> 7; v->R = x * p >> 7;
}

// Free group voice in round-robin order (0x12E290); groups 1, 5 and 6 steal the next voice if none is free.
static int alloc(int g) {
    int n = groups[g].hi - groups[g].lo + 1, c = groups[g].cur;
    for (int i = 0; i < n; i++) {
        c = c >= groups[g].hi ? groups[g].lo : c + 1;
        if (vc[c].phase == OFF) return groups[g].cur = c;
    }
    if (g != 1 && g != 5 && g != 6) return -1;
    return groups[g].cur = c >= groups[g].hi ? groups[g].lo : c + 1;
}

// Note: traverse program splits and matching sample-set samples, one voice per sample (0x12EC40).
static void note_on(uint32_t cmd, int prog, int note, int vel, const int *p2, int seq, int trk) {
    int h = slots[cmd >> 18 & 7].hd;
    if (h < 0 || h > 7 || !hd[h]) return;
    const uint8_t *pg = hd_item(h, 0x24, prog);
    if (!pg) return;
    for (int i = 0; i < pg[4]; i++) {
        const uint8_t *sp = pg + rd32(pg) + 20 * i, *ss;
        if (sp + 20 > hd[h] + hd_n[h] || note < sp[2] || note > sp[4] || !(ss = hd_item(h, 0x28, rd16(sp)))) continue;
        if (vel < ss[1] || vel > ss[2]) continue;
        for (int j = 0; j < ss[3] && j < 16; j++) {
            const uint8_t *sm = hd_item(h, 0x2c, rd16(ss + 4 + 2 * j)), *vg;
            if (!sm || vel < sm[2] || vel > sm[4] || !(vg = hd_item(h, 0x30, sm[0]))) continue;
            int n = alloc(cmd >> 15 & 7);
            if (n < 0) continue;
            Voice *v = &vc[n];
            v->cmd = cmd; v->seq = seq; v->trk = trk; v->chan = seq >= 0 ? (int)seqs[seq].t[trk].chan : 0;
            v->note = note; v->group = cmd >> 15 & 7;
            v->ssa = v->addr = v->loop = slots[cmd >> 18 & 7].base + rd32(vg);
            v->rate = rd16(vg + 4);
            v->semi = (note + (int16_t)((int8_t)pg[8] + p2[2]) + (int8_t)sp[0x12] - sm[0xb]) * 128
                      + (int8_t)pg[9] + (int8_t)sp[0x13] + (int8_t)sm[0xc];
            v->up = rd16(sp + 8) >> 7 & 0x7f; v->dn = rd16(sp + 6) >> 7 & 0x7f;
            v->pan = clamp((int8_t)pg[7] + (int8_t)sp[0x11] + (int8_t)sm[0xd] - 0x80, 0, 127) + p2[1] - 0x40;
            int x = (int8_t)pg[6] * (int8_t)sp[0x10] >> 7;
            x = (uint32_t)(x * (int8_t)sm[0x10]) >> 7;
            x = x > 127 ? 127 : x;
            x = ((x << 14) - x) >> 7;
            x = (int16_t)(x * vel >> 7); x = (x & 0xffff) * 0x7f >> 7; x = (x & 0xffff) * p2[0] >> 7;
            v->vol = x & 0xffff;
            v->a1 = rd16(sm + 0x12); v->a2 = rd16(sm + 0x14);
            set_pitch(v); set_volume(v);
            v->k = 28; v->flags = 0; v->h1 = v->h2 = v->prev = v->cur = 0; v->frac = 0; v->env = 0;
            set_phase(v, 0);
        }
    }
}

static void key_off(Voice *v) { if (v->phase < 3) set_phase(v, 3); }

// ---- Secuenciador KDT1 (0x12D624) ----------------------------------------------------------------------------

static void seq_stop(int i) {
    seqs[i].on = 0;
    for (int k = 0; k < SFX_VOICES; k++) if (vc[k].phase != OFF && vc[k].cmd == seqs[i].cmd) key_off(&vc[k]);
}

static void seq_start(uint32_t cmd, const uint8_t *e, uint32_t size, const int *p2) {
    int slot = cmd >> 10 & 31;
    if (size < 0x30 || memcmp(e + 0x20, "KDT1", 4)) return;
    if (slot < 30) {                     // Fixed slots 0..29 (0x1347ac in audio.irx): a new voice cuts the previous one
        if (seqs[slot].on) seq_stop(slot);
    } else {                             // Slots 30 and 31: round-robin over 0..30, skipping reserved and occupied slots (0x1345f8)
        slot = -1;
        for (int tries = 0; tries < 31; tries++) {
            seq_next = (seq_next + 1) % 31;
            if (!seq_res[seq_next] && !seqs[seq_next].on) { slot = seq_next; break; }
        }
        if (slot < 0) return;
    }
    Seq *s = &seqs[slot];
    const uint8_t *k = e + 0x20;
    memset(s, 0, sizeof *s);
    s->d = k; s->n = size - 0x20; s->cmd = (cmd & ~0x7c00u) | slot << 10; s->vol = e[0x10]; s->on = 1;
    s->ntr = rd16(k + 0xc) > 16 ? 16 : rd16(k + 0xc);
    for (int t = 0, off = 0x10 + 2 * rd16(k + 0xc); t < s->ntr; off += rd16(k + 0x10 + 2 * t), t++)
        s->t[t] = (Track){off, 0, 0, 1, 0, 0, 0};
    for (int c = 0; c < 16; c++) s->ch[c].vol = s->ch[c].expr = 0x7f, s->ch[c].pan = 0x40;
    memcpy(s->p2, p2, sizeof s->p2);
}

static int seq_byte(Seq *s, Track *t) {
    uint32_t a = t->off + t->pos++;
    if (a >= s->n) { t->done = 1; return 0xff; }   // Truncated data: consider the track finished
    return s->d[a];
}

static void seq_update(Seq *s, int chan, int pitch) {
    for (int k = 0; k < SFX_VOICES; k++)
        if (vc[k].phase != OFF && vc[k].seq == s - seqs && vc[k].cmd == s->cmd && vc[k].chan == chan) { if (pitch) set_pitch(&vc[k]); else set_volume(&vc[k]); }
}

static void seq_off(Seq *s, int trk, int note) {
    for (int k = 0; k < SFX_VOICES; k++)
        if (vc[k].phase != OFF && vc[k].cmd == s->cmd && vc[k].note == note && vc[k].trk == trk) key_off(&vc[k]);
}

// Track events until a value byte without bit 7. Notes: note and velocity (0 = release). Commands: 0x80 | code.
static void seq_events(Seq *s, int i) {
    Track *t = &s->t[i];
    int v;
    do {
        int b = seq_byte(s, t), c = b & 0x7f;
        if (!(b & 0x80)) {
            v = seq_byte(s, t);
            if (v & 0x7f) note_on(s->cmd, s->ch[t->chan].prog, b, v & 0x7f, s->p2, s - seqs, i); else seq_off(s, i, b);
            t->note = b;
            continue;
        }
        if (c == 0x7f) {
            v = 0x7f; t->done = 1;
            if (++s->ndone >= s->ntr) {
                s->on = 0;
                FILE *tf = trace_out();
                if (tf) { fprintf(tf, "f=%u t=%u END slot=%d cmd=%08x id=%u", trace_frame, trace_ticks, (int)(s - seqs), s->cmd, s->cmd & 0x3ffu); trace_seqs(tf); }
            }
            continue;
        }
        if (c == 0x4a || c == 0x4b) { seq_off(s, i, t->note); v = c == 0x4a ? 0x7f : 0x80; continue; }
        v = seq_byte(s, t);
        if (c == 0x46) t->chan = v & 15;
        else if (c == 0x49) s->ch[t->chan].prog = v & 0x7f;
        else if (c == 0x48) { s->ch[t->chan].bend = ((v & 0x7f) - 0x40) << 7; seq_update(s, t->chan, 1); }
        else if (c == 0x07 || c == 0x0b || c == 0x0a) {   // Controllers: volume, expression and pan
            s->ch[t->chan].vol = c == 7 ? v & 0x7f : s->ch[t->chan].vol;
            s->ch[t->chan].expr = c == 0x0b ? v & 0x7f : s->ch[t->chan].expr;
            s->ch[t->chan].pan = c == 0x0a ? v & 0x7f : s->ch[t->chan].pan;
            seq_update(s, t->chan, 0);
        } else if (c == 0x63 && (v & 0x7f) == 0x14) {     // NRPN 0x14: loop start (repeats its own marker)
            memcpy(s->save, s->t, sizeof s->t); s->saved_done = s->ndone; s->loop = 1; s->save[i].pos -= 2;
        } else if (c == 0x63 && (v & 0x7f) == 0x1e && s->loop) {   // NRPN 0x1E: loop end
            memcpy(s->t, s->save, sizeof s->t); s->ndone = s->saved_done; s->jump = 1;
            return;
        }
        // 0x4C/0x4D (tempo) change nothing in the match's fixed-tempo mode
    } while ((v & 0x80) && !t->done && s->on);
}

// One driver iteration: 8 steps out of 480 per quarter note at 120 per minute (0x134AE4 * 2 / 0x134AE8 in the saves).
static void seq_tick(Seq *s) {
    for (int it = 0; it < 8 && s->on; it++)
        for (int i = 0; i < s->ntr && s->on; i++) {
            Track *t = &s->t[i];
            if (t->done || (t->wait && --t->wait)) continue;
            while (!t->wait && !t->done && s->on && !s->jump) {
                if (t->first) { int b, d = 0; do d = d << 7 | ((b = seq_byte(s, t)) & 0x7f); while (b & 0x80 && !t->done); t->wait = d; t->first = 0; }
                else { seq_events(s, i); if (!s->jump) t->first = 1; }
            }
            if (s->jump) { s->jump = 0; break; }
        }
}

// ---- Commands ----

// Find sound id in an SdDt: «tvag» is a standalone note (program, note, velocity) and «tmid» is a KDT1 sequence.
static const uint8_t *sdt_find(int i, int id, uint32_t *size) {
    const uint8_t *d = sdt[i];
    uint32_t end = d ? rd32(d + 12) : 0;   // «sdtr» size
    end = end > sdt_n[i] ? sdt_n[i] : end;
    for (uint32_t o = 0x10; d && o + 0x20 <= end;) {
        uint32_t n = memcmp(d + o, "tvag", 4) ? rd32(d + o + 4) + 8 : 0x20;
        if ((int)rd32(d + o + 8) == id) { *size = n < end - o ? n : end - o; return d + o; }
        if (n < 0x20) break;
        o += n;
    }
    return NULL;
}

static void command(const uint32_t *w) {
    uint32_t cmd = w[0], a = w[1], b = w[2];
    int type = cmd >> 25 & 15, g = a >> 8 & 7;
    FILE *tf = trace_out();
    if (type >= 2 && type <= 9) {
        int p2[4] = {(int)(a >> 16), (int)(a & 0xffff), (int)(b >> 16), (int)(b & 0xffff)}, s = slots[cmd >> 18 & 7].sdt;
        uint32_t size;
        const uint8_t *e = s >= 0 && s < 8 ? sdt_find(s, cmd & 0x3ff, &size) : NULL;
        if (e && !memcmp(e, "tvag", 4)) note_on(cmd, e[0x10], e[0x11], e[0x12], p2, -1, 0);
        else if (e) seq_start(cmd, e, size, p2);
        if (tf) {
            fprintf(tf, "f=%u t=%u PLAY %08x %08x %08x %08x (ty=%d bk=%u g=%u sl=%u id=%u %s)",
                    trace_frame, trace_ticks, w[0], w[1], w[2], w[3], type, cmd >> 18 & 7, cmd >> 15 & 7, cmd >> 10 & 31, cmd & 0x3ff,
                    !e ? "MISS" : !memcmp(e, "tvag", 4) ? "tvag" : "tmid");
            trace_seqs(tf);
        }
        return;
    }
    int handled = 1;
    switch (cmd & 0x1fffffffu) {         // Bits 29-31 are the EE queue (0x82... / 0x22...); the driver uses the low 29 bits
    case 0x02000000:                     // Pause nonexempt groups (0x1333a4)
        paused = 1;
        break;
    case 0x02000001:                     // reanudar tras pausa (0x1333cc)
        paused = 0;
        break;
    case 0x02000002:                     // Resume by stopping nonexempt groups (0x1333f8)
        paused = 0;
        for (int i = 0; i < SEQS; i++) if (seqs[i].on && !groups[seqs[i].cmd >> 15 & 7].pex) seq_stop(i);
        for (int k = 0; k < SFX_VOICES; k++) if (vc[k].phase != OFF && !groups[vc[k].group].pex) key_off(&vc[k]);
        break;
    case 0x02000008: {                   // Stop sound a: distinguish tvag/tmid as in 0x131400 in audio.irx
        int s = slots[a >> 18 & 7].sdt;
        uint32_t size;
        const uint8_t *e = s >= 0 && s < 8 ? sdt_find(s, a & 0x3ff, &size) : NULL;
        if (e && !memcmp(e, "tvag", 4)) {
            for (int k = 0; k < SFX_VOICES; k++) if (vc[k].phase != OFF && vc[k].seq < 0 && vc[k].cmd == a) key_off(&vc[k]);
        } else if (e) {
            int sl = a >> 10 & 31;
            if (sl < 30) { if (seqs[sl].on) seq_stop(sl); }
            else for (int i = 0; i < 31; i++) if (seqs[i].on && (seqs[i].cmd & ~0x7c00u) == (a & ~0x7c00u)) seq_stop(i);
        }
        break;
    }
    case 0x02000005: case 0x02000117:    // Stop all (0x117: except bank 0)
    case 0x02000028: case 0x02000029:    // Stop all with fast release (0x13358c / 0x1336ac)
        for (int i = 0; i < SEQS; i++) if (seqs[i].on && ((cmd & 0x1ff) == 0x117 ? seqs[i].cmd >> 18 & 7 : 1)) seq_stop(i);
        for (int k = 0; k < SFX_VOICES; k++) if (vc[k].phase != OFF && ((cmd & 0x1ff) == 0x117 ? vc[k].cmd >> 18 & 7 : 1)) key_off(&vc[k]);
        break;
    case 0x02000006: case 0x02000007:    // Global volume (0 to 15, in eighths)
        gvol[cmd & 1] = (a > 15 ? 15 : a) << 3;
        for (int k = 0; k < SFX_VOICES; k++) if (vc[k].phase != OFF) set_volume(&vc[k]);
        break;
    case 0x02000009: groups[g].vol1 = a & 0xff; goto vol;
    case 0x0200000a: groups[g].vol2 = a & 0xff; goto vol;
    case 0x0200002d: groups[g].pan = a & 0xff;
    vol:
        for (int k = 0; k < SFX_VOICES; k++) if (vc[k].phase != OFF && vc[k].group == g) set_volume(&vc[k]);
        break;
    case 0x0200010f:                     // Pitch for group a&0xff, in 1/128 semitones (negative if (a>>8)&0xff is 1)
        groups[a & 7].pitch = (a >> 8 & 0xff) == 1 ? -(int)b : (int)b;
        for (int k = 0; k < SFX_VOICES; k++) if (vc[k].phase != OFF && vc[k].group == (int)(a & 7)) set_pitch(&vc[k]);
        break;
    case 0x02000031:                     // Group voices: (a>>16)&0xff, from (a>>8)&0xff to a&0xff
        g = a >> 16 & 7; groups[g].cur = groups[g].lo = a >> 8 & 0xff; groups[g].hi = a & 0xff;
        if (groups[g].hi >= SFX_VOICES || groups[g].lo > groups[g].hi) groups[g].lo = groups[g].cur = 0, groups[g].hi = SFX_VOICES - 1;
        break;
    default: handled = 0; break;
    }                                    // Shortcut: the rest (reverb, bank loading) makes no sound; add support if encountered
    if (tf) {
        fprintf(tf, "f=%u t=%u %s %08x %08x %08x %08x", trace_frame, trace_ticks, handled ? "CTRL" : "UNKN", w[0], w[1], w[2], w[3]);
        trace_seqs(tf);
    }
}

void sfx_command(const uint32_t w[4]) {
    if (q_in - q_out >= 256) {
        FILE *tf = trace_out();
        if (tf) { fprintf(tf, "f=%u t=%u DROP_QFULL %08x %08x %08x %08x\n", trace_frame, trace_ticks, w[0], w[1], w[2], w[3]); fflush(tf); }
        return;     // Full queue: drop the command, as if the driver were busy
    }
    memcpy(queue[q_in & 255], w, 16);
    __sync_synchronize();
    q_in++;
}

void sfx_mix(int16_t *out, int frames) {
    static int32_t acc[TICK * 2];
    while (frames > 0) {
        if (!tick_left) {                // Driver iteration: pending commands and sequences
            trace_ticks++;
            while (q_out != q_in) { __sync_synchronize(); command(queue[q_out & 255]); q_out++; }
            for (int i = 0; i < SEQS; i++)
                if (seqs[i].on && (!paused || groups[seqs[i].cmd >> 15 & 7].pex)) seq_tick(&seqs[i]);
            tick_left = TICK;
        }
        int n = frames < tick_left ? frames : tick_left;
        memset(acc, 0, n * 8);
        for (Voice *v = vc; v < vc + SFX_VOICES; v++) {
            if (v->phase == OFF || (paused && !groups[v->group].pex)) continue;
            for (int i = 0; i < n; i++) {
                // Shortcut: linear interpolation; SPU uses a 4-point Gaussian filter (slightly softer at high frequencies)
                for (v->frac += v->step; v->frac >= 0x10000 && v->phase != OFF; v->frac -= 0x10000) v->prev = v->cur, v->cur = next(v);
                if (v->phase == OFF) break;
                int s = v->prev + ((v->cur - v->prev) * (int)(v->frac >> 4) >> 12);
                env_tick(v);
                s = s * v->env >> 15;
                acc[2 * i] += s * v->L >> 14; acc[2 * i + 1] += s * v->R >> 14;
            }
        }
        for (int i = 0; i < 2 * n; i++) out[i] = clamp(acc[i], -32768, 32767);
        out += 2 * n; frames -= n; tick_left -= n;
    }
}

int sfx_voice(int i, uint32_t info[7]) {
    const Voice *v = &vc[i];
    if (i < 0 || i >= SFX_VOICES || v->phase == OFF) return 0;
    uint32_t x[7] = {v->cmd, v->pitch, v->L, v->R, v->ssa, v->a1, v->a2};
    memcpy(info, x, sizeof x);
    return 1;
}
