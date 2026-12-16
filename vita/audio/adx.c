#include "adx.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint32_t be32(const uint8_t *p) { return p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t *p) { return p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]; }

int afs_open(afs_t *a, const char *path) {
    uint8_t h[8];
    memset(a, 0, sizeof *a);
    if (!(a->f = fopen(path, "rb"))) return -1;
    if (fread(h, 1, 8, a->f) != 8 || memcmp(h, "AFS", 4) || !(a->n = le32(h + 4)) || a->n > 1 << 20) goto bad;
    uint8_t *t = malloc(a->n * 8);
    a->e = malloc(a->n * 8);
    if (!t || !a->e || fread(t, 8, a->n, a->f) != a->n) { free(t); goto bad; }
    for (uint32_t i = 0; i < a->n; i++) { a->e[i][0] = le32(t + i * 8); a->e[i][1] = le32(t + i * 8 + 4); }
    free(t);
    return 0;
bad:
    afs_close(a);
    return -1;
}

uint8_t *afs_read(afs_t *a, uint32_t i, uint32_t *size) {
    if (i >= a->n || !a->e[i][1]) return NULL;
    uint8_t *b = malloc(a->e[i][1]);
    if (b && (fseek(a->f, a->e[i][0], SEEK_SET) || fread(b, 1, a->e[i][1], a->f) != a->e[i][1])) { free(b); b = NULL; }
    if (b) *size = a->e[i][1];
    return b;
}

void afs_close(afs_t *a) { if (a->f) fclose(a->f); free(a->e); memset(a, 0, sizeof *a); }

int adx_open(adx_t *x, const uint8_t *d, uint32_t n) {
    memset(x, 0, sizeof *x);
    if (n < 0x20 || d[0] != 0x80 || d[1] || d[4] != 3 || d[5] != 18 || d[6] != 4 || d[7] < 1 || d[7] > 2) return -1;
    uint32_t off = (d[2] << 8 | d[3]) + 4;
    if (off > n || (d[0x13] & 8)) return -1;  // Encrypted: no
    x->d = d; x->n = n; x->ch = d[7]; x->rate = be32(d + 8); x->samples = be32(d + 12);
    x->pos = off;
    // High-pass predictor coefficients (identical to tools/audio_afs.py).
    double cut = d[0x10] << 8 | d[0x11];
    double a = M_SQRT2 - cos(2 * M_PI * cut / x->rate), b = M_SQRT2 - 1, c = (a - sqrt((a + b) * (a - b))) / b;
    x->k1 = (int)(c * 8192); x->k2 = (int)(c * c * -4096);
    // Version 3 loop: 0x1C active, 0x20 initial sample, 0x24 initial byte, 0x28 final sample.
    if (d[0x12] == 3 && n >= 0x2C && be32(d + 0x1C) == 1) {
        x->loop = 1; x->loop_beg = be32(d + 0x20); x->loop_pos = be32(d + 0x24); x->loop_end = be32(d + 0x28);
        if (x->loop_beg >= x->loop_end || x->loop_pos < off || x->loop_pos > n || x->loop_end > x->samples) x->loop = 0;
    }
    x->k = 32;  // Force reading the first block
    return 0;
}

// Decode the next block for all channels; 0 for an end block or no more data.
static int next_block(adx_t *x) {
    if (x->pos + 18u * x->ch > x->n) return 0;
    for (int c = 0; c < x->ch; c++) {
        const uint8_t *b = x->d + x->pos + 18 * c;
        int scale = b[0] << 8 | b[1];
        if (scale & 0x8000) return 0;
        int h1 = x->h[c][0], h2 = x->h[c][1];
        for (int i = 0; i < 32; i++) {
            int v = (b[2 + i / 2] >> (i & 1 ? 0 : 4)) & 15;
            if (v & 8) v -= 16;
            int s = v * scale + ((x->k1 * h1 + x->k2 * h2) >> 12);
            s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
            x->blk[c][i] = s; h2 = h1; h1 = s;
        }
        x->h[c][0] = h1; x->h[c][1] = h2;
    }
    x->pos += 18 * x->ch;
    x->k = 0;
    return 1;
}

uint32_t adx_decode(adx_t *x, int16_t *out, uint32_t frames) {
    uint32_t got = 0;
    while (got < frames) {
        if (x->loop && x->done == x->loop_end) {   // Shortcut: history is reset to zero rather than restored
            x->pos = x->loop_pos; x->done = x->loop_beg; memset(x->h, 0, sizeof x->h);
            if (!next_block(x)) break;
            x->k = x->loop_beg % 32;  // The loop may begin midway through a block
        }
        if (x->done >= x->samples) break;
        if (x->k >= 32 && !next_block(x)) { x->done = x->samples; break; }
        for (int c = 0; c < x->ch; c++) out[got * x->ch + c] = x->blk[c][x->k];
        x->k++; x->done++; got++;
    }
    return got;
}

int16_t pcm_at(const int16_t *pcm, uint32_t frames, uint64_t pos, int c) {
    static float fir[32][16];       // Hann-windowed sinc: 32 positions between two samples
    if (!fir[0][7])
        for (int p = 31; p >= 0; p--) {
            float sum = 0;
            for (int t = 0; t < 16; t++) {
                double x = t - 7 - p / 32.0;
                sum += fir[p][t] = (x ? sin(M_PI * x) / (M_PI * x) : 1) * (0.5 + 0.5 * cos(M_PI * x / 8));
            }
            for (int t = 0; t < 16; t++) fir[p][t] /= sum;
        }
    const float *h = fir[pos >> 11 & 31];
    float v = 0;
    int64_t k = (int64_t)(pos >> 16) - 7;
    for (int t = 0; t < 16; t++, k++) if (k >= 0 && k < frames) v += h[t] * pcm[k * 2 + c];
    return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)lrintf(v);
}
