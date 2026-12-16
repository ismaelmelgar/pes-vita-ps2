/* Native (NEON) hot game functions: see native.h. Leave EE registers as in the original. */
#include "native.h"
LruMiss lru_miss;                         /* last miss of 0x1493F0 (native.h), with or without natives */
unsigned lru_outside_work;
int lru_outside_tracked;
int lru_writing;
unsigned lru_list_work;
#ifdef LRU_WRITER_STATS
#include <stdio.h>
#endif
/* Entry (+1) and exit (-1) of a translated texture-module function (LRU_WRITERS hooks in tools/live.py) */
void lru_writer(u32 address, int d) {
    lru_outside_work++; lru_list_work++; lru_writing += d;
#ifdef LRU_WRITER_STATS
    static u32 seen[256]; static unsigned long n[256];
    if (d > 0) for (int i = 0; i < 256; i++) if (!seen[i] || seen[i] == address) {
        seen[i] = address;
        if (n[i]++, !(n[i] & (n[i] - 1))) fprintf(stderr, "LRU writer %08x: %lu calls\n", address, n[i]);
        break;
    }
#endif
}
#if defined(EE_FAST_FPU) && !defined(EE_NO_NATIVE)
#include <arm_neon.h>

#ifdef EE_HOST
/* sceVu0MulMatrix (0x103BB8) keeps its matrices in scratchpad: ~10,000 ee_ptr_slow calls per frame through ee_ptr.
 * Scratchpad and uncached aliases resolve inline, exactly as ee_ptr_slow does; the rest still goes there. */
static inline __attribute__((always_inline)) u8 *native_ptr(EE *restrict c, u32 a) {
    if (__builtin_expect(a < 0x2000000u, 1)) return c->ram + a;
    if ((a >> 28) == 7) return c->spr + (a & 0x3FFFu);
    if ((a >> 29) == 1 && (a & 0x0FFFFFFFu) < 0x2000000u) return c->ram + (a & 0x0FFFFFFFu);
    return ee_ptr_slow(c, a);
}
#define ee_ptr(c, a) native_ptr(c, a)
#endif

static inline float32x4_t ld(EE *restrict c, u32 a) { return vld1q_f32((const float *)ee_ptr(c, a & ~15u)); }
static inline void st(EE *restrict c, u32 a, float32x4_t v) { vst1q_f32((float *)ee_ptr(c, a & ~15u), v); }

/* sceVu0MulMatrix(a0, a1, a2): a0 = a1 · a2, by a2 rows; a0 may alias a1 or a2. */
void native_00103bb8(EE *restrict c) {
    u32 out = R(4), b = R(5), in = R(6);
    float32x4_t m0 = ld(c, b), m1 = ld(c, b + 16), m2 = ld(c, b + 32), m3 = ld(c, b + 48), v, acc, res;
    for (int i = 0; i < 4; i++, out += 16, in += 16) {
        v = ld(c, in);
        float32x2_t xy = vget_low_f32(v), zw = vget_high_f32(v);
        acc = vaddq_f32(vaddq_f32(vmulq_lane_f32(m0, xy, 0), vmulq_lane_f32(m1, xy, 1)), vmulq_lane_f32(m2, zw, 0));
        res = vaddq_f32(acc, vmulq_lane_f32(m3, zw, 1));
        st(c, out, res);
    }
    vst1q_f32(c->vf[4], m0); vst1q_f32(c->vf[5], m1); vst1q_f32(c->vf[6], m2); vst1q_f32(c->vf[7], m3);
    vst1q_f32(c->vf[8], v); vst1q_f32(c->vf[9], res); vst1q_f32(c->vacc, acc);
    R(4) = out; R(6) = in; R(7) = 0; c->r_hi[7] = 0;
}

/* CLIP flags for 4 corners (x, y, z, w component-wise). v > |w| and v < -|w| become |v| > |w| and v's sign:
 * same result, including NaN. vcgtq_f32 is unsuitable: GCC splits it into scalar comparisons. */
static inline uint32x4_t clip4(float32x4_t x, float32x4_t y, float32x4_t z, float32x4_t w) {
    uint32x4_t f = vdupq_n_u32(0);
    const float32x4_t v[3] = {x, y, z};
    for (int k = 0; k < 3; k++) {
        uint32x4_t out = vshrq_n_u32(vcagtq_f32(v[k], w), 31), neg = vshrq_n_u32(vreinterpretq_u32_f32(v[k]), 31);
        f = vorrq_u32(f, vshlq_u32(out, vreinterpretq_s32_u32(vaddq_u32(neg, vdupq_n_u32(2 * k)))));
    }
    return f;
}

/* Clip test for a box (a1: minimum/maximum) transformed by matrix a0: v0 = 1 if all 8 corners lie outside one
 * plane. Corners are component-wise (4 per vector), using VU0's operations and order; CLIP retains the last 4,
 * as on VU0. */
void native_00134120(EE *restrict c) {
    float32x4_t m4 = ld(c, R(4)), m5 = ld(c, R(4) + 16), m6 = ld(c, R(4) + 32), m7 = ld(c, R(4) + 48);
    float32x4_t lo = ld(c, R(5)), hi = ld(c, R(5) + 16);
    float32x4_t w7 = vmulq_n_f32(m7, c->vf[0][3]);
    /* Corner k: x from hi if k & 4, y if k & 2, z if k & 1; vector 0 = corners 0-3, vector 1 = 4-7 */
    float32x2_t ly = vdup_lane_f32(vget_low_f32(lo), 1), hy = vdup_lane_f32(vget_low_f32(hi), 1);
    float32x4_t y = vcombine_f32(ly, hy);
    float32x2_t z2 = vzip_f32(vget_high_f32(lo), vget_high_f32(hi)).val[0];
    float32x4_t z = vcombine_f32(z2, z2);
    float x0 = vgetq_lane_f32(lo, 0), x1 = vgetq_lane_f32(hi, 0);
#define COMP(j) \
    float32x4_t a##j = vaddq_f32(vaddq_f32(vdupq_n_f32(vgetq_lane_f32(w7, j)), vmulq_n_f32(z, vgetq_lane_f32(m6, j))), \
                                 vmulq_n_f32(y, vgetq_lane_f32(m5, j))); \
    float32x4_t p##j = vaddq_f32(a##j, vdupq_n_f32(vgetq_lane_f32(m4, j) * x0)); \
    float32x4_t q##j = vaddq_f32(a##j, vdupq_n_f32(vgetq_lane_f32(m4, j) * x1));
    COMP(0) COMP(1) COMP(2) COMP(3)
#undef COMP
    uint32x4_t f0 = clip4(p0, p1, p2, p3), f1 = clip4(q0, q1, q2, q3), both = vandq_u32(f0, f1);
    uint32x2_t pair = vand_u32(vget_low_u32(both), vget_high_u32(both));
    u32 all = vget_lane_u32(pair, 0) & vget_lane_u32(pair, 1);
    c->clip = vgetq_lane_u32(f1, 0) << 18 | vgetq_lane_u32(f1, 1) << 12 | vgetq_lane_u32(f1, 2) << 6 | vgetq_lane_u32(f1, 3);
    c->vf[1][0] = vgetq_lane_f32(q0, 3); c->vf[1][1] = vgetq_lane_f32(q1, 3);
    c->vf[1][2] = vgetq_lane_f32(q2, 3); c->vf[1][3] = vgetq_lane_f32(q3, 3);
    c->vacc[0] = vgetq_lane_f32(a0, 3); c->vacc[1] = vgetq_lane_f32(a1, 3);
    c->vacc[2] = vgetq_lane_f32(a2, 3); c->vacc[3] = vgetq_lane_f32(a3, 3);
    vst1q_f32(c->vf[4], m4); vst1q_f32(c->vf[5], m5); vst1q_f32(c->vf[6], m6); vst1q_f32(c->vf[7], m7);
    vst1q_f32(c->vf[8], lo); vst1q_f32(c->vf[9], hi);
    R(3) = all; R(2) = all != 0;
}

/* Pointer to [a, a + n) if entirely in RAM or scratchpad (with ee_ptr_slow aliases); otherwise NULL and use
 * ee_ptr per access in original order. Drawing packets are written in scratchpad: avoid ee_ptr_slow per word. */
static inline u8 *span(EE *restrict c, u32 a, u32 n) {
    if (a < 0x2000000u) return n <= 0x2000000u - a ? c->ram + a : NULL;
    if (a >> 28 == 7) return (a & 0x3FFF) + n <= 0x4000 ? c->spr + (a & 0x3FFF) : NULL;
    u32 p = a >= 0x80000000u ? a & 0x1FFFFFFFu : a >= 0x20000000u && a < 0x40000000u ? a & 0x0FFFFFFFu : ~0u;
    return p < 0x2000000u && n <= 0x2000000u - p ? c->ram + p : NULL;
}
static inline u32 sx(u32 v) { return (u32)((s32)v >> 31); }

/* 16-byte DMA tag: sd (64 bits), sw and sw, as in the original. */
static inline void tag(EE *restrict c, u32 a, u64 d0, u32 w2, u32 w3) {
    u8 *p = span(c, a, 16);
    if (p) { memcpy(p, &d0, 8); memcpy(p + 8, &w2, 4); memcpy(p + 12, &w3, 4); return; }
    memcpy(ee_ptr(c, a), &d0, 8); memcpy(ee_ptr(c, a + 8), &w2, 4); memcpy(ee_ptr(c, a + 12), &w3, 4);
}

/* 0x1440E0(a0, a1, a2, a3, t0): tag (0x30000000 | a1, a2, a3, t0) at a0 using four sw; v0 = a0 + 16. */
void native_001440e0(EE *restrict c) {
    u32 a = R(4), w[4] = {R(5) | 0x30000000u, R(6), R(7), R(8)};
    u8 *p = span(c, a, 16);
    if (p) memcpy(p, w, 16);
    else for (int i = 0; i < 4; i++) memcpy(ee_ptr(c, a + 4 * i), w + i, 4);
    R(3) = w[0]; R(2) = a + 16;
}

/* lq/sq of q quadwords, in order; the last remains intact in rt. */
static void quads(EE *restrict c, u32 s, u32 d, u32 q, int rt) {
    s &= ~15u; d &= ~15u;
    const u8 *ps = span(c, s, q * 16);
    u8 *pd = span(c, d, q * 16);
    uint32x4_t v = vdupq_n_u32(0);
    for (u32 i = 0; i < q; i++) {
        v = vld1q_u32((const u32 *)(ps ? ps + 16 * i : ee_ptr(c, s + 16 * i)));
        vst1q_u32((u32 *)(pd ? pd + 16 * i : ee_ptr(c, d + 16 * i)), v);
    }
    if (!q) return;
    c->r[rt] = vgetq_lane_u32(v, 0); c->r_hi[rt] = vgetq_lane_u32(v, 1);
    c->r_qhi[rt] = (u64)vgetq_lane_u32(v, 2) | (u64)vgetq_lane_u32(v, 3) << 32;
}

/* 0x144920(a0, a1 bytes, a2, a3, t0, t1, t2): tag (0x10000000 | quadwords + 1, a3, t0) at a0, followed by a1
 * bytes from a2 (in quadwords) and another tag (t1, t2, 0); v0 = end + 16. More than 128 bytes use groups of 8
 * quadwords with v1 (a3), the rest uses a0, as in the original: final registers match, including loop
 * registers. */
void native_00144920(EE *restrict c) {
    u32 n = R(5), a = R(4), dst = a + 16, r11 = 0, r1 = (s32)n > 0, r2 = n - 128;
    tag(c, a, (u64)((((n + 32) >> 4) - 1) | 0x10000000u), R(7), R(8));
    c->r_hi[2] = 0;
    if (!r1) c->r_hi[7] = sx(R(7));
    else {
        u32 r7 = n + 15;
        s32 r4 = (s32)r7 >= 0 ? (s32)r7 >> 4 : (s32)(r7 + 15) >> 4;
        if (r4 < 9) { R(4) = (u32)r4; c->r_hi[4] = sx((u32)r4); R(7) = r7; c->r_hi[7] = sx(r7); }
        else {
            if ((s32)n >= 0x7FFFFFF0) ee_trap(c, 0x144920);      /* The original would copy nothing: never happens */
            u32 k = 0;
            do k++; while ((s32)(128 * k) < (s32)r2);
            quads(c, R(6), dst, 8 * k, 7);
            r11 = 128 * k;
            R(4) = 0; c->r_hi[4] = 0; R(8) = 1; R(13) = 1; c->r_hi[13] = 0;
            R(6) += r11; c->r_hi[6] = sx(R(6));
        }
        r1 = (s32)r11 < (s32)n;
        if (r1) {
            u32 q = (n - r11 + 15) / 16;
            quads(c, R(6), dst + r11, q, 4);
            r11 += 16 * q;
            R(6) += 16 * q; c->r_hi[6] = sx(R(6));
        }
    }
    u32 end = dst + n, w[2] = {R(9), R(10)};
    u64 zero = 0;
    u8 *p = span(c, end, 16);
    if (p) { memcpy(p, w, 8); memcpy(p + 8, &zero, 8); }
    else { memcpy(ee_ptr(c, end), w, 4); memcpy(ee_ptr(c, end + 4), w + 1, 4); memcpy(ee_ptr(c, end + 8), &zero, 8); }
    R(1) = r1; R(11) = r11; R(12) = dst + r11; R(3) = end; R(2) = end + 16;
}

/* Search two LRU lists (0x50AD90 + a0·32 + i·68) for key a1 (+28), move its node to the front; v0 = node or 0. */
static __attribute__((noinline, cold)) void lru_find_slow(EE *restrict c) {
    u8 *const ram = c->ram;
    u32 base = 0x50AD90u + (R(4) << 5), r2 = 0, r3 = R(3), r4 = 0, r6 = 0, i = 0;
    u64 key = ee_r64(c, 5);
    u32 k32 = (u32)key;
    int match = key == (u64)(s64)(s32)k32, touched3 = 0;   /* Otherwise no extended 32-bit key matches */
    c->r_hi[8] = (u32)((s32)(R(4) << 5) >> 31); R(8) = R(4) << 5;
    R(7) = 0x50AD90u; c->r_hi[7] = 0; R(1) = 1;
    for (; i < 2; i++) {
        u32 list = base + i * 68;
        r4 = (u32)LD(s32, list + 32); r6 = list + 24;
        for (r2 = r4; r2; ) {
            touched3 = 1;
            if (r2 < 0x2000000u - 32) {           /* RAM node: no ee_ptr */
                memcpy(&r3, ram + r2 + 28, 4);
                if (match && r3 == k32) break;
                memcpy(&r2, ram + r2 + 12, 4);
            } else {
                r3 = (u32)LD(s32, r2 + 28);
                if (match && r3 == k32) break;
                r2 = (u32)LD(s32, r2 + 12);
            }
        }
        if (!r2) continue;
        if (r2 != r4) {
            u32 prev = (u32)LD(s32, r2 + 8), next = (u32)LD(s32, r2 + 12);
            r4 = prev;
            if (prev || next) {
                if (prev) ST(u32, prev + 12, next); else ST(u32, r6 + 8, next);
                if (next) ST(u32, next + 8, prev);
                ST(u32, r2 + 8, 0u); ST(u32, r2 + 12, 0u);
            }
            r3 = (u32)LD(s32, r6 + 8);
            ST(u32, r6 + 8, r2); ST(u32, r2 + 8, 0u); ST(u32, r2 + 12, r3);
            if (r3) ST(u32, r3 + 8, r2);
        }
        break;
    }
    R(9) = i; R(2) = r2;
    R(3) = r3; if (touched3) c->r_hi[3] = (u32)((s32)r3 >> 31);
    R(4) = r4; c->r_hi[4] = (u32)((s32)r4 >> 31);
    R(6) = r6; c->r_hi[6] = (u32)((s32)r6 >> 31);
}

/* Normal search uses extended 32-bit keys and RAM nodes. Separating it avoids checking key extension per node
 * and keeps ee_ptr accesses in one cold path. No index persists across calls: allocation and translated code
 * also modify lists when loading/freeing textures. Preserve the first match, even with repeated keys, and
 * validate every pointer before direct RAM access. */
static inline u32 lru_word(const u8 *ram, u32 a) { u32 v; memcpy(&v, ram + a, 4); return v; }
static inline void lru_put(u8 *ram, u32 a, u32 v) { memcpy(ram + a, &v, 4); }

/* Last miss of an armed window (native.h): a miss changes nothing, so the same lookup gives the same result until a
 * list of that kind changes. TexCache_Bind (native_tex.c) arms it only across code that leaves the lists alone. */
#ifdef LRU_MISS_CHECK
#include <stdio.h>
#include <stdlib.h>
#endif

static inline void lru_miss_apply(EE *restrict c, const LruMiss *m) {
    R(1) = 1; R(7) = 0x50AD90u; c->r_hi[7] = 0;
    R(8) = m->kind << 5; c->r_hi[8] = 0;
    R(9) = 2; R(2) = 0;
    if (m->touched) R(3) = m->last, c->r_hi[3] = (u32)((s32)m->last >> 31);
    R(4) = m->head; c->r_hi[4] = (u32)((s32)m->head >> 31);
    R(6) = m->list; c->r_hi[6] = 0;
}

/* Key index of both lists of each kind (LruSet), exact while no other code edits them. In a live match only
 * 0x1493F0 itself does (it reorders on a hit), which the index follows. Every translated function that may write
 * them bumps lru_list_work on entry and exit (LRU_WRITERS in tools/live.py), whoever runs it (also game code run
 * from a kernel call); live.c bumps it once per frame. A changed counter rebuilds the index on the next lookup.
 * Only where lru_outside_tracked (live): the boot app has no writer hooks. LRU_SET_CHECK walks anyway and compares. */
#ifndef LRU_SET_OFF
#define LRU_SET_OFF 0                     /* -DLRU_SET_OFF=1 always walks the lists */
#endif
#define LRU_SLOTS 256u
typedef struct { u32 key, node, i; } LruSlot;
typedef struct { unsigned work; int state; u32 tail[2]; LruSlot slot[LRU_SLOTS]; } LruSet;   /* state 0: stale, 1: ok, -1: unusable */
static LruSet lru_set[2];
static inline u32 lru_hash(u32 key) { return (key * 0x9E3779B1u) >> 24; }
static LruSlot *lru_slot(LruSet *s, u32 key) {
    for (u32 h = lru_hash(key);; h = (h + 1) & (LRU_SLOTS - 1))
        if (!s->slot[h].node || s->slot[h].key == key) return &s->slot[h];
}
static void lru_build(const u8 *ram, u32 kind) {
    LruSet *s = &lru_set[kind];
    memset(s->slot, 0, sizeof s->slot);
    s->work = lru_list_work; s->state = -1;
    u32 n = 0;
    for (u32 i = 0; i < 2; i++) {
        u32 list = 0x50ADA8u + (kind << 5) + i * 68, prev = 0;
        s->tail[i] = 0;
        for (u32 node = lru_word(ram, list + 8); node; prev = node, node = lru_word(ram, node + 12)) {
            /* RAM nodes, linked both ways, and keys that occur once (half the table at most), as the fast path assumes */
            if (node >= 0x2000000u - 32u || ++n > LRU_SLOTS / 2 || lru_word(ram, node + 8) != prev) return;
            LruSlot *e = lru_slot(s, lru_word(ram, node + 28));
            if (e->node) return;
            *e = (LruSlot){lru_word(ram, node + 28), node, i};
            s->tail[i] = node;
        }
    }
    s->state = 1;
}
/* The lookup through the index: the same registers and list moves as lru_find. 0 if the index is unusable. */
static int lru_indexed(EE *restrict c, u32 kind, u32 key) {
    LruSet *s = &lru_set[kind];
    u8 *const ram = c->ram;
    if (s->work != lru_list_work || !s->state) lru_build(ram, kind);
    if (s->state < 0) return 0;
    LruSlot *e = lru_slot(s, key);
    u32 node = e->node, i = node ? e->i : 2, list, head, last = R(3);
    int touched;
    if (!node) {
        list = 0x50ADA8u + (kind << 5) + 68;
        head = lru_word(ram, list + 8);
        touched = s->tail[0] || s->tail[1];
        if (s->tail[1]) last = lru_word(ram, s->tail[1] + 28);
        else if (s->tail[0]) last = lru_word(ram, s->tail[0] + 28);
        if (lru_miss.armed) lru_miss = (LruMiss){2, kind, key, touched, last, head, list};
    } else {
        list = 0x50ADA8u + (kind << 5) + i * 68;
        head = lru_word(ram, list + 8);
        touched = 1; last = key;
        if (node != head) {
            u32 prev = lru_word(ram, node + 8), next = lru_word(ram, node + 12);
            if (s->tail[i] == node) s->tail[i] = prev;
            head = prev;
            lru_put(ram, prev + 12, next);
            if (next) lru_put(ram, next + 8, prev);
            last = lru_word(ram, list + 8);       /* as lru_find: v1 ends as the old first node */
            lru_put(ram, list + 8, node); lru_put(ram, node + 8, 0); lru_put(ram, node + 12, last);
            if (last) lru_put(ram, last + 8, node);
        }
        if (lru_miss.armed && lru_miss.kind == kind) lru_miss.armed = 1;     /* as lru_find: a hit reorders */
    }
    R(1) = 1; R(7) = 0x50AD90u; c->r_hi[7] = 0;
    R(8) = kind << 5; c->r_hi[8] = 0;
    R(9) = i; R(2) = node;
    R(3) = last; if (touched) c->r_hi[3] = (u32)((s32)last >> 31);
    R(4) = head; c->r_hi[4] = (u32)((s32)head >> 31);
    R(6) = list; c->r_hi[6] = 0;
    return 1;
}

#ifdef LRU_SET_CHECK
#include <stdio.h>
#include <stdlib.h>
/* Every word either path may write: list heads and both links of every node, read along the lists */
static unsigned lru_links(const u8 *ram, u32 *out) {
    unsigned n = 0;
    for (u32 k = 0; k < 4; k++) {
        u32 list = 0x50ADA8u + (k >> 1 << 5) + (k & 1) * 68;
        out[n++] = list + 8;
        for (u32 node = lru_word(ram, list + 8), m = 0; node && node < 0x2000000u - 32u && m < 4096; node = lru_word(ram, node + 12), m++)
            out[n++] = node + 8, out[n++] = node + 12;
    }
    return n;
}
#endif

static void lru_find(EE *restrict c);
void native_001493f0(EE *restrict c) {
    const u32 kind = R(4), key = R(5);
    if (!LRU_SET_OFF && lru_outside_tracked && !lru_writing && kind <= 1 && c->r_hi[5] == (u32)((s32)key >> 31)) {
#ifdef LRU_SET_CHECK
        static u32 where[3 * 16384], before[3 * 16384], quick_ram[3 * 16384]; static EE start, quick; static unsigned long calls;
        unsigned n = lru_links(c->ram, where);
        for (unsigned j = 0; j < n; j++) before[j] = lru_word(c->ram, where[j]);
        start = *c; LruMiss miss = lru_miss;
        if (lru_set[kind].work != lru_list_work || !lru_set[kind].state) lru_build(c->ram, kind);
        if (lru_indexed(c, kind, key)) {
            quick = *c; LruMiss quick_miss = lru_miss;
            for (unsigned j = 0; j < n; j++) quick_ram[j] = lru_word(c->ram, where[j]), lru_put(c->ram, where[j], before[j]);
            *c = start; lru_miss = miss;
            lru_find(c);
            int bad = memcmp(&quick, c, sizeof *c) != 0 || memcmp(&quick_miss, &lru_miss, sizeof miss) != 0;
            for (unsigned j = 0; j < n; j++) bad |= quick_ram[j] != lru_word(c->ram, where[j]);
            /* the index after the move must equal a fresh one */
            static LruSet moved; moved = lru_set[kind]; lru_build(c->ram, kind);
            const LruSet *fresh = &lru_set[kind];
            bad |= moved.state != fresh->state || memcmp(moved.tail, fresh->tail, sizeof moved.tail);
            for (u32 j = 0; j < LRU_SLOTS; j++) {
                if (!!moved.slot[j].node != !!fresh->slot[j].node) bad = 1;
                if (!fresh->slot[j].node) continue;
                const LruSlot *m = lru_slot(&moved, fresh->slot[j].key);
                bad |= m->node != fresh->slot[j].node || m->i != fresh->slot[j].i;
            }
            if (bad) { fprintf(stderr, "0x1493F0: indexed lookup differs at call %lu (kind %u key %08x ra %08x)\n", calls, kind, key, start.r[31]); abort(); }
            if (calls++, !(calls & (calls - 1))) fprintf(stderr, "0x1493F0: %lu indexed lookups identical\n", calls);
            return;
        }
#else
        if (lru_indexed(c, kind, key)) return;
#endif
    }
    if (lru_miss.armed == 2 && lru_miss.kind == kind && lru_miss.key == key && c->r_hi[5] == (u32)((s32)key >> 31)) {
#ifdef LRU_MISS_CHECK
        static EE cached; static unsigned long hits;
        cached = *c; lru_miss_apply(c, &lru_miss);
        EE quick = *c; *c = cached;
        lru_miss.armed = 0; lru_find(c); lru_miss.armed = 2;
        if (memcmp(&quick, c, sizeof *c)) { fprintf(stderr, "0x1493F0: cached miss differs at hit %lu\n", hits); abort(); }
        if (hits++, !(hits & (hits - 1))) fprintf(stderr, "0x1493F0: %lu cached misses identical\n", hits);
#else
        lru_miss_apply(c, &lru_miss);
#endif
        return;
    }
    lru_find(c);
}

static void lru_find(EE *restrict c) {
    const u32 kind = R(4), key = R(5);
    if (__builtin_expect(kind > 1 || c->r_hi[5] != (u32)((s32)key >> 31), 0)) { if (lru_miss.armed) lru_miss.armed = 1; lru_find_slow(c); return; }
    u8 *const ram = c->ram;
    u32 node = 0, last = R(3), head = 0, list = 0, i;
    int touched = 0;
    for (i = 0; i < 2; i++) {
        list = 0x50ADA8u + (kind << 5) + i * 68;
        head = lru_word(ram, list + 8);
        for (node = head; node; node = lru_word(ram, node + 12)) {
            if (__builtin_expect(node >= 0x2000000u - 32u, 0)) { if (lru_miss.armed) lru_miss.armed = 1; lru_find_slow(c); return; }
            touched = 1;
            last = lru_word(ram, node + 28);
            if (last == key) break;
        }
        if (!node) continue;
        if (node != head) {
            u32 prev = lru_word(ram, node + 8), next = lru_word(ram, node + 12);
            if (__builtin_expect(prev >= 0x2000000u - 16u || next >= 0x2000000u - 12u, 0)) { if (lru_miss.armed) lru_miss.armed = 1; lru_find_slow(c); return; }
            head = prev;
            if (prev || next) {
                lru_put(ram, prev ? prev + 12 : list + 8, next);
                if (next) lru_put(ram, next + 8, prev);
                lru_put(ram, node + 8, 0); lru_put(ram, node + 12, 0);
            }
            last = lru_word(ram, list + 8);
            lru_put(ram, list + 8, node); lru_put(ram, node + 8, 0); lru_put(ram, node + 12, last);
            if (last) lru_put(ram, last + 8, node);
        }
        break;
    }
    if (lru_miss.armed) {
        if (!node) lru_miss = (LruMiss){2, kind, key, touched, last, head, list};
        else if (lru_miss.kind == kind) lru_miss.armed = 1;     /* a hit reorders that kind's lists */
    }
    R(1) = 1; R(7) = 0x50AD90u; c->r_hi[7] = 0;
    R(8) = kind << 5; c->r_hi[8] = 0;
    R(9) = i; R(2) = node;
    R(3) = last; if (touched) c->r_hi[3] = (u32)((s32)last >> 31);
    R(4) = head; c->r_hi[4] = (u32)((s32)head >> 31);
    R(6) = list; c->r_hi[6] = 0;
}

void f_001024c8(EE *restrict c);
void f_001398b0(EE *restrict c);
void f_00142040(EE *restrict c);
void f_00143c30(EE *restrict c);
void f_00143d30(EE *restrict c);
void f_001447b0(EE *restrict c);
void f_00146cf0(EE *restrict c);
void f_00149a80(EE *restrict c);
void f_00149c20(EE *restrict c);

static __attribute__((noinline, cold)) u8 *span_slow(EE *restrict c, u32 a, u32 n) {
    if (a >> 28 == 7) return (a & 0x3FFFu) + n <= 0x4000u ? c->spr + (a & 0x3FFFu) : NULL;
    u32 p = a >= 0x80000000u ? a & 0x1FFFFFFFu : a >= 0x20000000u && a < 0x40000000u ? a & 0x0FFFFFFFu : ~0u;
    return p < 0x2000000u && n <= 0x2000000u - p ? c->ram + p : NULL;
}
static inline u8 *ram_span(EE *restrict c, u32 a, u32 n) {
    if (__builtin_expect(a < 0x2000000u && n <= 0x2000000u - a, 1)) return c->ram + a;
    return span_slow(c, a, n);
}
static inline u8 *pkt_span(EE *restrict c, u32 a, u32 n) {
    if (__builtin_expect((a >> 28) == 7 && (a & 0x3FFFu) + n <= 0x4000u, 1))
        return c->spr + (a & 0x3FFFu);
    return ram_span(c, a, n);
}
static __attribute__((noinline, cold)) u8 rd8_slow(EE *restrict c, u32 a) { return *(const u8 *)ee_ptr(c, a); }
static __attribute__((noinline, cold)) u32 rd32_slow(EE *restrict c, u32 a) { u32 v; memcpy(&v, ee_ptr(c, a), 4); return v; }
static __attribute__((noinline, cold)) u64 rd64_slow(EE *restrict c, u32 a) { u64 v; memcpy(&v, ee_ptr(c, a), 8); return v; }
static __attribute__((noinline, cold)) void wr32_slow(EE *restrict c, u32 a, u32 v) { memcpy(ee_ptr(c, a), &v, 4); }
static __attribute__((noinline, cold)) void wr64_slow(EE *restrict c, u32 a, u64 v) { memcpy(ee_ptr(c, a), &v, 8); }
static inline u8 rd8(EE *restrict c, u32 a) {
    return __builtin_expect(a < 0x2000000u, 1) ? c->ram[a] : rd8_slow(c, a);
}
static inline u32 rd32(EE *restrict c, u32 a) {
    if (__builtin_expect(a < 0x2000000u - 3u, 1)) { u32 v; memcpy(&v, c->ram + a, 4); return v; }
    return rd32_slow(c, a);
}
static inline u64 rd64(EE *restrict c, u32 a) {
    if (__builtin_expect(a < 0x2000000u - 7u, 1)) { u64 v; memcpy(&v, c->ram + a, 8); return v; }
    return rd64_slow(c, a);
}
static inline void wr32(EE *restrict c, u32 a, u32 v) {
    if (__builtin_expect(a < 0x2000000u - 3u, 1)) { memcpy(c->ram + a, &v, 4); return; }
    wr32_slow(c, a, v);
}
static inline u32 rd32_p(const u8 *p, u32 off) { u32 v; memcpy(&v, p + off, 4); return v; }
static inline u64 rd64_p(const u8 *p, u32 off) { u64 v; memcpy(&v, p + off, 8); return v; }
static inline float rdf32_p(const u8 *p, u32 off) { float v; memcpy(&v, p + off, 4); return v; }
static inline void wr32_p(u8 *p, u32 off, u32 v) { memcpy(p + off, &v, 4); }
static inline void wr64_p(u8 *p, u32 off, u64 v) { memcpy(p + off, &v, 8); }
static inline void wr_tag4(u8 *p, u32 w0, u32 w1, u32 w2, u32 w3) {
    memcpy(p, &w0, 4); memcpy(p + 4, &w1, 4); memcpy(p + 8, &w2, 4); memcpy(p + 12, &w3, 4);
}
static inline void set_qhi(EE *restrict c, int rt, uint32x4_t v) {
    vst1_u64(&c->r_qhi[rt], vreinterpret_u64_u32(vget_high_u32(v)));
}
static inline void set_qreg(EE *restrict c, int rt, uint32x4_t v) {
    vst1q_lane_u32(&c->r[rt], v, 0);
    vst1q_lane_u32(&c->r_hi[rt], v, 1);
    set_qhi(c, rt, v);
}
static __attribute__((noinline, cold)) void emit_tag4_slow(EE *restrict c, u32 a, u32 w0, u32 w1, u32 w2, u32 w3) {
    u32 w[4] = {w0, w1, w2, w3};
    for (int i = 0; i < 4; i++) memcpy(ee_ptr(c, a + 4u * i), w + i, 4);
}
static inline void emit_tag4(EE *restrict c, u32 a, u32 w0, u32 w1, u32 w2, u32 w3) {
    u8 *p = pkt_span(c, a, 16u);
    if (__builtin_expect(p != NULL, 1)) { wr_tag4(p, w0, w1, w2, w3); return; }
    emit_tag4_slow(c, a, w0, w1, w2, w3);
}
static __attribute__((noinline, cold)) u32 emit_4920_slow(EE *restrict c, u32 a, u32 n, u32 src, u32 a3, u32 t0, u32 t1, u32 t2) {
    ee_w32sx(c, 4, a); ee_w32sx(c, 5, n); ee_w32sx(c, 6, src); ee_w32sx(c, 7, a3);
    ee_w32sx(c, 8, t0); ee_w32sx(c, 9, t1); ee_w32sx(c, 10, t2);
    native_00144920(c);
    return R(2);
}

/* Inline equivalent of 0x144920 for fixed sizes (64, 80, 144 B); fall back to native_00144920 if unaligned. */
static inline u32 emit_4920_fixed(EE *restrict c, u32 a, u32 n, u32 src, const u8 *ps, u32 a3, u32 t0, u32 t1, u32 t2) {
    u32 q = n >> 4;
    u8 *pd = pkt_span(c, a, n + 32u);
    if (!ps) ps = ram_span(c, src, n);
    if (__builtin_expect(pd && ps && !((a | src) & 15u), 1)) {
        wr_tag4(pd, 0x10000000u | (q + 1u), 0u, a3, t0);
        uint32x4_t v = vdupq_n_u32(0);
        if (q >= 9u) {
            for (u32 i = 0; i < 8u; i++) {
                v = vld1q_u32((const u32 *)(ps + 16u * i));
                vst1q_u32((u32 *)(pd + 16u + 16u * i), v);
            }
            set_qreg(c, 7, v);
            for (u32 i = 8u; i < q; i++) {
                v = vld1q_u32((const u32 *)(ps + 16u * i));
                vst1q_u32((u32 *)(pd + 16u + 16u * i), v);
            }
            set_qreg(c, 4, v);
            R(8) = 1u; c->r_hi[8] = 0u;
            R(13) = 1u; c->r_hi[13] = 0u;
        } else {
            for (u32 i = 0; i < q; i++) {
                v = vld1q_u32((const u32 *)(ps + 16u * i));
                vst1q_u32((u32 *)(pd + 16u + 16u * i), v);
            }
            set_qreg(c, 4, v);
            R(7) = n + 15u; c->r_hi[7] = 0u;
            R(8) = t0; c->r_hi[8] = sx(t0);
        }
        wr_tag4(pd + 16u + n, t1, t2, 0u, 0u);
        u32 end = a + 16u + n;
        R(1) = 1u; c->r_hi[1] = 0u;
        R(5) = n; c->r_hi[5] = 0u;
        R(6) = src + n; c->r_hi[6] = sx(R(6));
        R(9) = t1; c->r_hi[9] = sx(t1);
        R(10) = t2; c->r_hi[10] = sx(t2);
        R(11) = n; c->r_hi[11] = 0u;
        R(12) = end; c->r_hi[12] = sx(end);
        R(3) = end; c->r_hi[3] = sx(end);
        R(2) = end + 16u; c->r_hi[2] = 0u;
        return end + 16u;
    }
    return emit_4920_slow(c, a, n, src, a3, t0, t1, t2);
}

static void run_00143ea0(EE *restrict c, u32 a0, const u8 *part_p, u64 r20, const u8 *model_p, u32 gp) {
    u8 *const ram = c->ram;
    R(29) -= 128u;
    u32 r19 = rd32_p(ram, gp - 32560u) + (ram[0x004FDFB6u] ? 432u : 0u);
    u8 *r19_p = ram_span(c, r19, 144u);
    if (__builtin_expect(!r19_p, 0)) ee_trap(c, 0x143EA0u);

    u32 r5 = ram[0x004FDFB0u] ? ram[0x004FDFB1u] : part_p[68];
    u32 mode = part_p[64];
    u64 r22 = (mode == 3u) ? (24ull << 32) : rd64_p(ram, 0x004FDFA0u);
    u32 off60 = rd32_p(part_p, 60);
    u64 r17 = rd64(c, a0 + off60 + 8u);
    u32 r16 = rd32_p(part_p, 52);
    u32 r21 = ram[0x004FDFBDu] ? 0x14000028u : (r5 ? 0x1400001Cu : 0x1400001Au);

    u32 idx4 = r16 << 2;
    u32 r18 = rd32(c, rd32_p(model_p, 16) + idx4);
    u32 r6 = rd32(c, rd32_p(model_p, 20) + idx4);
    if (__builtin_expect(!r18, 0)) r18 = rd32(c, rd32_p(ram, gp - 23376u) + idx4);
    if (__builtin_expect(!r6, 0)) r6 = rd32(c, rd32_p(ram, gp - 23376u) + idx4);

    if (rd32_p(ram, gp - 23392u) != r16) {
        ee_w64(c, 4, r20);
        ee_w32sx(c, 5, r18);
        ee_w32sx(c, 6, r6);
        f_00146cf0(c);
        wr32_p(ram, gp - 23392u, r16);
        r20 = ee_r64(c, 2);
    }

    wr64_p(r19_p, 32u, r22 | rd64_p(ram, 0x0050AD80u)); /* 0x146CE0 */
    if ((u32)r17 & 28u) {
        u32 p_gp = rd32_p(ram, gp - 23412u);
        wr64_p(r19_p, 48u, r17 | rd64(c, p_gp + 312u));
        ee_w32sx(c, 4, r18);
        f_00149c20(c);
        wr64_p(r19_p, 64u, ee_r64(c, 2));
        ee_w32sx(c, 4, r18);
        f_00149a80(c);
        wr64_p(r19_p, 80u, ee_r64(c, 2));
    } else {
        wr64_p(r19_p, 48u, r17);
    }

    u32 top = rd32_p(ram, 0x00500EC0u);
    emit_4920_fixed(c, (u32)r20, 144u, r19, r19_p, 0u, top | 0x6C090000u, top | 0x04000000u, r21);
    u64 top64 = rd64_p(ram, 0x00500EC0u) ^ 512ull;
    wr64_p(ram, 0x00500EC0u, top64);
    R(3) = 0x00500000u; c->r_hi[3] = 0u;
    ee_w64(c, 4, top64);
    R(29) += 128u;
}

/* 0x143EA0(a0 part, a1 pkt, a2 model): prepare material/texture state and emit the 144 B block through
 * 0x144920. */
void native_00143ea0(EE *restrict c) {
    u32 a0 = R(4), a2 = R(6), gp = R(28);
    const u8 *part_p = ram_span(c, a0, 128u);
    const u8 *model_p = ram_span(c, a2, 24u);
    if (__builtin_expect(!part_p || !model_p, 0)) ee_trap(c, 0x143EA0u);
    run_00143ea0(c, a0, part_p, ee_r64(c, 5), model_p, gp);
}

static __attribute__((noinline, cold)) void flush_spr_dma8(EE *restrict c, u32 used, u32 gp) {
    u8 *const ram = c->ram;
    ee_w32sx(c, 4, used + 16u);
    f_001398b0(c);
    u64 buf64 = ee_r64(c, 2);
    u32 buf = (u32)buf64;
    u32 s70 = 0x70000000u;
    memcpy(ee_ptr(c, 0x1000D080u), &s70, 4);
    u32 qwc = (s32)used >= 0 ? (u32)((s32)used >> 4) : (u32)((s32)(used + 15u) >> 4);
    ee_w32sx(c, 4, 0x1000D000u);
    ee_w64(c, 5, buf64);
    ee_w32sx(c, 6, qwc);
    f_00142040(c);
    u32 end_tag = (buf + used) | 0x20000000u;
    u32 next_ptr = end_tag + 4u;
    uint32x4_t q7 = vld1q_u32((const u32 *)(ram + 0x00376750u));
    u8 *pe = ram_span(c, end_tag, 16u);
    if (__builtin_expect(pe && !(end_tag & 15u), 1)) vst1q_u32((u32 *)pe, q7);
    else vst1q_u32((u32 *)ee_ptr(c, end_tag & ~15u), q7);
    set_qreg(c, 7, q7);
    u32 tail_slot = rd32_p(ram, gp - 23416u);
    wr32(c, tail_slot, buf);
    wr32_p(ram, gp - 23416u, next_ptr);
    ee_w32sx(c, 4, 0x1000D000u);
    ee_w32sx(c, 5, 0u);
    ee_w32sx(c, 6, 0u);
    ee_w32sx(c, 8, end_tag);
    ee_w32sx(c, 3, next_ptr);
    u32 ra = R(31), rah = c->r_hi[31];
    f_001024c8(c);
    R(31) = ra; c->r_hi[31] = rah;
    ee_w32sx(c, 2, 0x70000000u);
}

static __attribute__((noinline, cold)) void loop20_slow(EE *restrict c, u32 r19, u32 src18, u32 n, u32 base21, u32 *lr6, u32 *lr8) {
    for (u32 i = 0; i < n; i++, src18 += 6u) {
        u16 a, b, d;
        memcpy(&a, ee_ptr(c, src18), 2); memcpy(&b, ee_ptr(c, src18 + 2u), 2); memcpy(&d, ee_ptr(c, src18 + 4u), 2);
        u32 w1 = base21 + ((u32)a << 4);
        u32 w3 = (((u32)b + 0x8000u) | ((u32)d << 16)) | 0x7C000000u;
        emit_tag4(c, r19 + 16u * i, 0x30000000u | d, w1, 0x01000104u, w3);
        *lr6 = w1; *lr8 = w3;
    }
}
static __attribute__((noinline, cold)) void loop_mat_slow(EE *restrict c, u32 r19, u32 src16, u32 n, u32 base22, u32 v23, u32 gp, int add_gp, u32 *lr6, u32 *lr8, u32 *lr9) {
    for (u32 i = 0; i < n; i++, src16 += 2u) {
        u16 idx; memcpy(&idx, ee_ptr(c, src16), 2);
        u32 off = add_gp ? rd32_p(c->ram, gp - 23380u) : 0u;
        u32 w1 = base22 + ((off + idx) << 6);
        u32 w3 = (v23 + 4u * i) | 0x6C040000u;
        emit_tag4(c, r19 + 16u * i, 0x30000004u, w1, 0x01000101u, w3);
        *lr6 = w1; *lr8 = w3; *lr9 = idx;
    }
}

/* 0x1435B0 (Pes6Model_BuildPartPacket): build a part's VU1 packet in scratchpad and flush through DMA8 if >=
 * 6144 B. */
void native_001435b0(EE *restrict c) {
    u8 *const ram = c->ram;
    u64 part64 = ee_r64(c, 5), model64 = ee_r64(c, 7);
    u32 part = (u32)part64, pkt = R(6), model = (u32)model64, gp = R(28);
    R(29) -= 160u;

    const u8 *part_p = ram_span(c, part, 128u);
    const u8 *model_p = ram_span(c, model, 36u);
    if (__builtin_expect(!part_p || !model_p, 0)) ee_trap(c, 0x1435B0u);

    /* 1) 48 B header from 0x376760 + off, alternate off ^= 48 */
    u32 hdr_off = rd32_p(ram, gp - 23396u);
    const u8 *ps_hdr = ram + ((0x00376760u + hdr_off) & ~15u);
    uint32x4_t h0 = vld1q_u32((const u32 *)ps_hdr);
    uint32x4_t h1 = vld1q_u32((const u32 *)(ps_hdr + 16u));
    uint32x4_t h2 = vld1q_u32((const u32 *)(ps_hdr + 32u));
    u32 off8 = rd32_p(part_p, 8), qwc12 = rd32_p(part_p, 12);
    u8 *pd_hdr = pkt_span(c, pkt, 64u);
    if (__builtin_expect(pd_hdr && !(pkt & 15u), 1)) {
        vst1q_u32((u32 *)pd_hdr, h0);
        vst1q_u32((u32 *)(pd_hdr + 16u), h1);
        vst1q_u32((u32 *)(pd_hdr + 32u), h2);
        wr_tag4(pd_hdr + 48u, 0x30000000u | qwc12, part + off8, 0u, 0u);
    } else {
        vst1q_u32((u32 *)ee_ptr(c, pkt & ~15u), h0);
        vst1q_u32((u32 *)ee_ptr(c, (pkt + 16u) & ~15u), h1);
        vst1q_u32((u32 *)ee_ptr(c, (pkt + 32u) & ~15u), h2);
        emit_tag4_slow(c, pkt + 48u, 0x30000000u | qwc12, part + off8, 0u, 0u);
    }
    set_qhi(c, 9, h0); set_qhi(c, 3, h1); set_qhi(c, 2, h2);
    wr32_p(ram, gp - 23396u, hdr_off ^ 48u);

    u32 r19 = pkt + 64u;
    u32 last_r6 = part + off8, last_r7 = 0u, last_r8 = 0u, last_r9 = vgetq_lane_u32(h0, 0);
    int r9_is_quad = 1;

    /* 3) Vertex/morph blocks (cnt20 != 0) */
    u32 cnt20 = rd32_p(part_p, 20);
    if (cnt20 != 0u) {
        u32 off24 = rd32_p(part_p, 24);
        u32 base21 = rd32_p(ram, 0x004FDF04u);
        u32 src18 = part + off24;
        emit_tag4(c, r19, 0x10000000u, 0u, 0x20000000u, 0xC0C0C0C0u);
        r19 += 16u;
        if ((s32)cnt20 > 0) {
            u32 n = cnt20;
            u8 *pd = n < 1024u ? pkt_span(c, r19, n * 16u) : NULL;
            const u8 *ps = n < 1024u ? ram_span(c, src18, n * 6u) : NULL;
            if (__builtin_expect(pd && ps, 1)) {
                u32 w1 = last_r6, w3 = last_r8;
                for (u32 i = 0; i < n; i++, ps += 6, pd += 16) {
                    u16 a, b, d;
                    memcpy(&a, ps, 2); memcpy(&b, ps + 2, 2); memcpy(&d, ps + 4, 2);
                    w1 = base21 + ((u32)a << 4);
                    w3 = (((u32)b + 0x8000u) | ((u32)d << 16)) | 0x7C000000u;
                    wr_tag4(pd, 0x30000000u | d, w1, 0x01000104u, w3);
                }
                last_r6 = w1; last_r8 = w3;
            } else {
                loop20_slow(c, r19, src18, n, base21, &last_r6, &last_r8);
            }
            last_r7 = 0x01000104u;
            r19 += n * 16u;
        } else {
            last_r6 = 0xC0C0C0C0u;
        }
    }

    /* 4) First-group bone matrices (cnt28 > 0) */
    u32 p_gp = rd32_p(ram, gp - 23412u);
    s32 cnt28 = (s32)rd32_p(part_p, 28);
    if (cnt28 > 0) {
        u32 off32 = rd32_p(part_p, 32);
        u32 v23 = rd32_p(part_p, 44) + 0x8000u;
        u32 base22 = rd32(c, p_gp);
        u32 off_gp = rd32_p(ram, gp - 23380u);
        u32 src16 = part + off32;
        u32 n = (u32)cnt28;
        u8 *pd = n < 1024u ? pkt_span(c, r19, n * 16u) : NULL;
        const u8 *ps = n < 1024u ? ram_span(c, src16, n * 2u) : NULL;
        if (__builtin_expect(pd && ps && (r19 >> 28 == 7), 1)) {
            u32 base_off = base22 + (off_gp << 6);
            u32 w1 = last_r6, w3 = last_r8, idx = last_r9;
            for (u32 i = 0; i < n; i++, pd += 16) {
                u16 h; memcpy(&h, ps + 2u * i, 2);
                idx = h;
                w1 = base_off + (idx << 6);
                w3 = (v23 + 4u * i) | 0x6C040000u;
                wr_tag4(pd, 0x30000004u, w1, 0x01000101u, w3);
            }
            last_r6 = w1; last_r8 = w3; last_r9 = idx;
        } else {
            loop_mat_slow(c, r19, src16, n, base22, v23, gp, 1, &last_r6, &last_r8, &last_r9);
        }
        last_r7 = 0x01000101u; r9_is_quad = 0;
        r19 += n * 16u;
        p_gp = rd32_p(ram, gp - 23412u);
    }

    /* 5) Second-group matrices (cnt36 > 0) */
    s32 cnt36 = (s32)rd32_p(part_p, 36);
    if (cnt36 > 0) {
        u32 off40 = rd32_p(part_p, 40);
        u32 v23 = rd32_p(part_p, 48) + 0x8000u;
        u32 base22 = rd32(c, p_gp + 4u);
        u32 src16 = part + off40;
        u32 n = (u32)cnt36;
        u8 *pd = n < 1024u ? pkt_span(c, r19, n * 16u) : NULL;
        const u8 *ps = n < 1024u ? ram_span(c, src16, n * 2u) : NULL;
        if (__builtin_expect(pd && ps, 1)) {
            u32 w1 = last_r6, w3 = last_r8, idx = last_r9;
            for (u32 i = 0; i < n; i++, pd += 16) {
                u16 h; memcpy(&h, ps + 2u * i, 2);
                idx = h;
                w1 = base22 + (idx << 6);
                w3 = (v23 + 4u * i) | 0x6C040000u;
                wr_tag4(pd, 0x30000004u, w1, 0x01000101u, w3);
            }
            last_r6 = w1; last_r8 = w3; last_r9 = idx;
        } else {
            loop_mat_slow(c, r19, src16, n, base22, v23, gp, 0, &last_r6, &last_r8, &last_r9);
        }
        last_r7 = 0x01000101u; r9_is_quad = 0;
        r19 += n * 16u;
    }

    /* 6) Fixed 48 B header in r19 */
    u32 top32 = rd32_p(ram, 0x00500EC0u);
    last_r6 = top32;
    u8 mode = part_p[64];
    u32 mscal = rd32_p(ram, gp - 23428u) ? 0x1400002Au : 0x14000002u; /* 0x141C50 */
    u8 *pd6 = pkt_span(c, r19, 48u);
    if (__builtin_expect(pd6 && !(r19 & 15u), 1)) {
        wr_tag4(pd6, 0x10000002u, 0u, top32 | 0x04000000u, top32 | 0x6C010000u);
        if (mode == 1u) {
            const u8 *p96 = !(part & 15u) ? part_p + 96u : ee_ptr(c, (part + 96u) & ~15u);
            uint32x4_t q = vld1q_u32((const u32 *)p96);
            vst1q_u32((u32 *)(pd6 + 16u), q);
            set_qhi(c, 2, q);
        } else {
            vst1q_u32((u32 *)(pd6 + 16u), vdupq_n_u32(0));
        }
        wr_tag4(pd6 + 32u, mscal, 0u, 0u, 0u);
    } else {
        emit_tag4_slow(c, r19, 0x10000002u, 0u, top32 | 0x04000000u, top32 | 0x6C010000u);
        if (mode == 1u) {
            uint32x4_t q = vld1q_u32((const u32 *)ee_ptr(c, (part + 96u) & ~15u));
            vst1q_u32((u32 *)ee_ptr(c, (r19 + 16u) & ~15u), q);
            set_qhi(c, 2, q);
        } else {
            vst1q_u32((u32 *)ee_ptr(c, (r19 + 16u) & ~15u), vdupq_n_u32(0));
        }
        emit_tag4_slow(c, r19 + 32u, mscal, 0u, 0u, 0u);
    }

    u32 r16 = r19 + 48u;
    u64 top64 = rd64_p(ram, 0x00500EC0u) ^ 512ull;
    wr64_p(ram, 0x00500EC0u, top64);

    if (__builtin_expect(ram[0x004FDFBCu] != 0u, 0)) {
        u32 src_80d4 = rd32_p(ram, gp - 32556u);
        u32 t_lo = (u32)top64;
        emit_4920_fixed(c, r16, 80u, src_80d4, NULL, 0u, t_lo | 0x6C050000u, t_lo | 0x04000000u, 0x14000026u);
        u64 t2 = rd64_p(ram, 0x00500EC0u) ^ 512ull;
        wr64_p(ram, 0x00500EC0u, t2);
        ee_w64(c, 4, t2);
        goto flush_check;
    }

    /* 7) Modes 2, 3 or 4: 96 B block (13Q + 4Q + 2 quadwords + 4 floats + closing) */
    if (mode >= 2u && mode <= 4u) {
        u32 r17 = (mode == 3u) ? 14u : 12u;
        u32 t_now = rd32_p(ram, 0x00500EC0u);
        u32 src_a498 = rd32_p(ram, gp - 23400u) + 1024u;
        u32 t_plus13 = (u32)(rd64_p(ram, 0x00500EC0u) + 13ull);
        const u8 *p96 = !(part & 15u) ? part_p + 96u : ee_ptr(c, (part + 96u) & ~15u);
        const u8 *p112 = !(part & 15u) ? part_p + 112u : ee_ptr(c, (part + 112u) & ~15u);
        uint32x4_t q96 = vld1q_u32((const u32 *)p96);
        uint32x4_t q112 = vld1q_u32((const u32 *)p112);
        set_qhi(c, 3, q112);
        u32 f0 = rd32_p(ram, 0x003FBB60u); /* 0x132990 */
        u32 f1 = rd32_p(ram, 0x004FDFC0u);
        u32 f2 = rd32_p(part_p, 72);
        u32 f3 = rd32_p(part_p, 76);
        memcpy(&c->f[0], &f3, 4);
        u8 *pd7 = pkt_span(c, r16, 96u);
        if (__builtin_expect(pd7 && !(r16 & 15u), 1)) {
            wr_tag4(pd7, 0x3000000Du, src_a498, 0x01000101u, t_now | 0x6C0D0000u);
            wr_tag4(pd7 + 16u, 0x10000004u, 0u, 0x01000101u, t_plus13 | 0x6C030000u);
            vst1q_u32((u32 *)(pd7 + 32u), q96);
            vst1q_u32((u32 *)(pd7 + 48u), q112);
            wr_tag4(pd7 + 64u, f0, f1, f2, f3);
            wr_tag4(pd7 + 80u, t_now | 0x04000000u, r17 | 0x14000000u, 0u, 0u);
        } else {
            emit_tag4_slow(c, r16, 0x3000000Du, src_a498, 0x01000101u, t_now | 0x6C0D0000u);
            emit_tag4_slow(c, r16 + 16u, 0x10000004u, 0u, 0x01000101u, t_plus13 | 0x6C030000u);
            vst1q_u32((u32 *)ee_ptr(c, (r16 + 32u) & ~15u), q96);
            vst1q_u32((u32 *)ee_ptr(c, (r16 + 48u) & ~15u), q112);
            emit_tag4_slow(c, r16 + 64u, f0, f1, f2, f3);
            emit_tag4_slow(c, r16 + 80u, t_now | 0x04000000u, r17 | 0x14000000u, 0u, 0u);
        }
        wr64_p(ram, 0x00500EC0u, rd64_p(ram, 0x00500EC0u) ^ 512ull); /* 0x144090 */
        last_r6 = t_plus13; last_r7 = 0x01000101u; last_r8 = t_now | 0x6C0D0000u;
        r16 += 96u;
    }

    /* 8) 0x143290 + optional 0x143280 and 0x144920(64 B) */
    u32 mat_idx = rd32_p(part_p, 52);
    u32 p12 = rd32_p(model_p, 12);
    u32 has_extra = p12 ? rd8(c, p12 + mat_idx) : 0u;
    int did_extra = 0;
    if (__builtin_expect(has_extra != 0u, 0)) {
        u32 t_lo = (u32)rd64_p(ram, 0x00500EC0u);
        u32 src_extra = rd32_p(model_p, 32) + (mat_idx << 6);
        r16 = emit_4920_fixed(c, r16, 64u, src_extra, NULL, 0x01000101u, t_lo | 0x6C040000u, t_lo | 0x04000000u, 0x14000012u);
        wr64_p(ram, 0x00500EC0u, rd64_p(ram, 0x00500EC0u) ^ 512ull);
        did_extra = 1;
    }

    /* 9) Branch part[65] == 0 (common: calls 0x143EA0) or != 0 */
    if (__builtin_expect(part_p[65] == 0u, 1)) {
        run_00143ea0(c, part, part_p, (u64)(s64)(s32)r16, model_p, gp);
        if (__builtin_expect(rd32_p(ram, 0x004FDF10u) != 0u, 0)) {
            float f1 = rdf32_p(part_p, 88);
            c->f[1] = f1; c->f[0] = 0.0f;
            c->fcc = (f1 <= 0.0f);
            if (!c->fcc) {
                ee_w64(c, 4, part64);
                ee_w64(c, 5, ee_r64(c, 2));
                f_00143d30(c);
            }
        }
        u8 mode2 = part_p[64];
        if (__builtin_expect(mode2 == 4u, 0)) {
            ee_w64(c, 4, part64);
            ee_w64(c, 5, ee_r64(c, 2));
            f_001447b0(c);
            ee_w64(c, 4, part64);
            ee_w32sx(c, 5, R(2));
            f_00143c30(c);
        } else {
            R(4) = mode2; c->r_hi[4] = 0u;
        }
    } else {
        u8 mode2 = part_p[64];
        if (mode2 == 4u) {
            ee_w64(c, 4, part64);
            ee_w32sx(c, 5, r16);
            f_001447b0(c);
            r16 = R(2);
        } else if (!did_extra) {
            ee_w32sx(c, 6, last_r6);
            ee_w32sx(c, 7, last_r7);
            ee_w32sx(c, 8, last_r8);
            if (r9_is_quad) { R(9) = last_r9; c->r_hi[9] = vgetq_lane_u32(h0, 1); }
            else ee_w32sx(c, 9, last_r9);
        }
        ee_w64(c, 4, part64);
        ee_w32sx(c, 5, r16);
        ee_w32sx(c, 2, r16);
    }

flush_check:
    /* 10) If the scratchpad packet reaches 6144 B, allocate a DMA buffer and flush through DMA8 */
    {
        u32 used = R(2) + 0x90000000u;
        u32 lt = ((s32)used < 6144);
        R(3) = 0x90000000u; c->r_hi[3] = 0xFFFFFFFFu;
        R(1) = lt; c->r_hi[1] = 0u;
        if (__builtin_expect(!lt, 0)) flush_spr_dma8(c, used, gp);
    }
    R(29) += 160u;
}
/* 0x140F40(a0 output, a1 point, a2): project a1 with matrix 0x3FB060, divide by w and add offsets 0x3FB0B8 (x)
 * and 0x3FB0BC (z); clamp z to [vf0.x, 255] and store 12.4 integers in a0 (with a2 != 0, z and w have no
 * fraction); f0 = vf0.x + q. Same operations, order and unit (NEON or scalar) as ee.h VU0 macros. */
void native_00140f40(EE *restrict c) {
    u8 *const ram = c->ram;
    u32 r8 = (u32)LD(s32, 0x3FB0B8u), r9 = (u32)LD(s32, 0x3FB0BCu);
    float32x4_t p = ld(c, R(5)), m4 = ld(c, 0x3FB060u), m5 = ld(c, 0x3FB070u), m6 = ld(c, 0x3FB080u), m7 = ld(c, 0x3FB090u);
    float32x4_t f0 = vld1q_f32(c->vf[0]);
    float w0 = vgetq_lane_f32(f0, 3), x0 = vgetq_lane_f32(f0, 0), vi = ee_float(0x437F0000u);
    float32x4_t acc = vmulq_f32(m4, vdupq_n_f32(vgetq_lane_f32(p, 0)));
    acc = vmlaq_f32(acc, m5, vdupq_n_f32(vgetq_lane_f32(p, 1)));
    acc = vmlaq_f32(acc, m6, vdupq_n_f32(vgetq_lane_f32(p, 2)));
    float32x4_t v8 = vmlaq_f32(acc, m7, vdupq_n_f32(w0));
    float q = ee_div(w0, vgetq_lane_f32(v8, 3));
    v8 = vsetq_lane_f32(ee_add(ee_sub(w0, w0), ee_float(r9)), v8, 3);       /* SUB.w and ADDx.w with vf5 = qmtc2 from t1 */
    const u32 w4[4] = {r8, (u32)((s32)r8 >> 31), (u32)c->r_qhi[8], (u32)(c->r_qhi[8] >> 32)};
    const u32 w5[4] = {r9, (u32)((s32)r9 >> 31), (u32)c->r_qhi[9], (u32)(c->r_qhi[9] >> 32)};
    memcpy(c->vf[4], w4, 16); memcpy(c->vf[5], w5, 16);
    acc = vmulq_f32(f0, vdupq_n_f32(ee_float(r8)));
    v8 = vmlaq_f32(acc, v8, vdupq_n_f32(q));
    v8 = vsetq_lane_f32(ee_min(ee_max(vgetq_lane_f32(v8, 3), x0), vi), v8, 3);
    int32x4_t v9 = vcvtq_n_s32_f32(v8, 4);
    if (R(6)) v9 = vcombine_s32(vget_low_s32(v9), vget_high_s32(vcvtq_s32_f32(v8)));
    vst1q_s32((s32 *)c->vf[9], v9);
    st(c, R(4), vreinterpretq_f32_s32(v9));
    v8 = vsetq_lane_f32(ee_add(x0, q), v8, 0);
    vst1q_f32(c->vf[6], m6); vst1q_f32(c->vf[7], m7); vst1q_f32(c->vf[8], v8); vst1q_f32(c->vacc, acc);
    c->q = q; c->vi = vi;
    u32 w8[4];
    memcpy(w8, c->vf[8], 16);
    R(8) = r8; R(9) = r9; R(10) = 0x437F0000u;
    R(2) = w8[0]; c->r_hi[2] = w8[1]; c->r_qhi[2] = (u64)w8[2] | (u64)w8[3] << 32;
    c->f[0] = ee_float(w8[0]);
}

/* 0x208210(a0): index of a0 (64 bits) in a table of 205 signed words, or 205; v1 and a1 match the original
 * loop. */
void native_00208210(EE *restrict c) {
    u8 *const ram = c->ram;
    u32 p = (u32)LD(s32, (u32)LD_RAM(s32, R(28) - 32420u) + 18468u), i = 0, v = 0;
    u64 key = ee_r64(c, 4);
    const u8 *t = span(c, p, 205 * 4);
    for (;; p += 4) {
        if (t) memcpy(&v, t + 4 * i, 4); else v = (u32)LD(s32, p);
        if (key == (u64)(s64)(s32)v) break;
        if (++i == 205) { v = 0; p += 4; break; }                /* v1 = slt(205, 205) */
    }
    R(2) = i; R(3) = v; R(5) = p;
}
/* Player eligibility: queries on the same roster record repeat at each fast-forward match step. Preserve EE
 * temporaries too; replace only chains of offsets with the record index. */
extern void f_17_00b29e20(EE *restrict c);
extern void f_17_00b29c50(EE *restrict c);
static inline void player_flag(EE *restrict c, u32 player, u32 field, int one) {
    u8 *const ram = c->ram;
    u32 team = LD(u8, player + 18), slot = LD(u8, player + 17);
    R(5) = team * 105u;
    R(4) = 5832704u + field;
    R(3) = R(4) + (R(5) << 8);
    /* team and slot are bytes: the record always stays within 32 MB. */
    R(2) = ram[R(3) + slot * 840u];
    R(2) = R(2) == (u32)one;
    c->r_hi[4] = sx(R(4));
}
static inline __attribute__((always_inline)) void player_eligible(EE *restrict c, int selectable) {
    u8 *const ram = c->ram;
    u32 player = R(4), saved[6] = {R(16), c->r_hi[16], R(17), c->r_hi[17], R(18), c->r_hi[18]};
    R(29) -= selectable ? 64 : 48;
    if (selectable) { R(18) = player; R(17) = 0; }
    else R(17) = player;
    R(16) = 0;
    R(2) = LD(u8, (u32)LD(s32, player + 4) + 44) == 1;
    if (R(2)) player_flag(c, player, 10836, 1);
    if (R(2)) player_flag(c, player, 10872, 0);
    if (R(2)) {
        R(2) = LD(u8, 5832704u + 7177); R(3) = 5;
        if (R(2) == R(3)) {
            f_17_00b29e20(c);
            if (!R(2)) {
                f_17_00b29c50(c);
                if (!R(2)) { R(2) = 1; goto eligible; }
            }
        }
        player_flag(c, player, 10644, 0);
        eligible: if (R(2)) R(16) = 1;
    }
    if (selectable) {
        if (R(16)) { R(3) = LD(u8, player + 22); R(2) = 255; if (R(3) != R(2)) R(17) = 1; }
        R(2) = R(17);
    } else R(2) = R(16);
    R(16) = saved[0]; c->r_hi[16] = saved[1];
    R(17) = saved[2]; c->r_hi[17] = saved[3];
    if (selectable) { R(18) = saved[4]; c->r_hi[18] = saved[5]; }
    R(29) += selectable ? 64 : 48;
    c->r_hi[2] = sx(R(2)); c->r_hi[3] = sx(R(3)); c->r_hi[5] = sx(R(5)); c->r_hi[31] = sx(R(31));
}
/* No-call path: s0-s2 and sp finish unchanged. Resolving both pointers once avoids publishing/reloading EE
 * temporaries on each access; the special branch below retains its calls and state. */
static inline __attribute__((always_inline)) int player_fast(EE *restrict c, int selectable) {
    u8 *p = span(c, R(4), 23);
    if (!p) return 0;
    u32 ficha; memcpy(&ficha, p + 4, 4);
    u8 *active = span(c, ficha + 44, 1);
    if (!active || c->ram[5832704u + 7177] == 5) return 0;
    u32 eligible = *active == 1;
    if (eligible) {
        u32 team = p[18] * 105u, slot = p[17] * 840u;
        u32 field = 10836;
        eligible = c->ram[5832704u + field + (team << 8) + slot] == 1;
        if (eligible) {
            field = 10872;
            eligible = c->ram[5832704u + field + (team << 8) + slot] == 0;
            if (eligible) {
                field = 10644;
                eligible = c->ram[5832704u + field + (team << 8) + slot] == 0;
            }
        }
        R(4) = 5832704u + field; c->r_hi[4] = sx(R(4));
        R(3) = R(4) + (team << 8); R(5) = team;
    }
    if (selectable && eligible) { R(3) = p[22]; eligible = R(3) != 255; }
    R(2) = eligible;
    c->r_hi[2] = sx(R(2)); c->r_hi[3] = sx(R(3)); c->r_hi[5] = sx(R(5)); c->r_hi[31] = sx(R(31));
    return 1;
}
void native_00bdb730(EE *restrict c) { if (!player_fast(c, 0)) player_eligible(c, 0); }
void native_00bdb8b0(EE *restrict c) { if (!player_fast(c, 1)) player_eligible(c, 1); }

/* Game memset. For aligned RAM/scratchpad blocks, replace the sq loop with host fill, preserving even
 * PCPYH/PCPYLD temporary vector registers. Other paths preserve EE access order. */
void native_001c48e8(EE *restrict c) {
    u8 *const ram = c->ram;
    const u64 dst = ee_r64(c, 4), length = ee_r64(c, 6);
    ee_w64(c, 3, dst);
    if (length >= 8) {
        ee_w64(c, 7, dst);
        if (!(R(4) & 15u)) {
            R(9) = R(5) & 255u; R(10) = length < 32;
            ee_w64(c, 3, (u64)R(9) << 8);
            ee_w64(c, 8, ee_r64(c, 3) | R(9));
            ee_mmi(c, 3, 0, 8, 41, 27, 0, 1);
            if (!R(10)) {
                ee_mmi(c, 8, 3, 3, 9, 14, 1, 1);
                u32 n = R(6);
                u8 *p = length == n ? ram_span(c, R(4), n) : NULL;
                if (p) {
                    memset(p, R(5) & 255u, n);
                    R(7) = R(4) + (n & ~7u); c->r_hi[7] = sx(R(7));
                    ee_w64(c, 3, (u64)(s64)(s32)(R(4) + n));
                    R(6) = ~0u;
                    goto done;
                }
                do {
                    ee_sq(c, ram, 8, R(7), 1);
                    R(6) -= 32; R(7) += 16;
                    ee_sq(c, ram, 8, R(7), 1); R(7) += 16;
                } while (R(6) >= 32);
                c->r_hi[7] = sx(R(7));
                R(2) = R(6) < 8;
            } else R(2) = length < 8;
            while (!R(2)) {
                ST(u64, R(7), ee_r64(c, 3));
                R(6) -= 8; R(7) += 8;
                R(2) = R(6) < 8; c->r_hi[7] = sx(R(7));
            }
            ee_w64(c, 3, ee_r64(c, 7));
        } else c->r_hi[8] = sx(R(8));
    } else { c->r_hi[7] = sx(R(7)); c->r_hi[8] = sx(R(8)); }
    for (R(6)--; R(6) != ~0u; R(6)--) {
        *ee_ptr(c, R(3)) = (u8)R(5);
        R(3)++; c->r_hi[3] = sx(R(3));
    }
done:
    ee_w64(c, 2, dst);
    c->r_hi[6] = sx(R(6)); c->r_hi[9] = sx(R(9)); c->r_hi[10] = sx(R(10));
}

/* 2D objects: change all four corner alpha values only if different and mark color dirty (+286, bit 1).
 * Preserve work registers and their upper halves as in the original, even for null a0. */
void native_001eeda0(EE *restrict c) {
    if (ee_r64(c, 4)) {
        u32 a = R(4), alpha = R(5) & 255u;
        u8 *p = ram_span(c, a, 287);
        R(6) = p ? p[163] : rd8(c, a + 163);
        R(3) = alpha;
        if (R(6) != alpha) {
            if (p) {
                p[163] = p[167] = p[171] = p[175] = (u8)alpha;
                R(3) = p[286] | 2u; p[286] = (u8)R(3);
            } else {
                for (u32 k = 163; k <= 175; k += 4) *ee_ptr(c, a + k) = (u8)alpha;
                R(3) = rd8(c, a + 286) | 2u; *ee_ptr(c, a + 286) = (u8)R(3);
            }
        }
    }
    c->r_hi[3] = sx(R(3)); c->r_hi[6] = sx(R(6));
}

/* Four-corner RGBA. Reread the source before each group of four writes: it may overlap the object. Only the
 * RAM path compares four bytes at once; elsewhere preserve EE access order. */
void native_001eee60(EE *restrict c) {
    if (!ee_r64(c, 4) || !ee_r64(c, 5)) R(3) = 0;
    else {
        u32 a = R(4), b = R(5);
        u8 *p = ram_span(c, a, 287), *q = ram_span(c, b, 4);
        int changed = 0;
        if (p && q) {
            u32 before, color;
            memcpy(&before, p + 160, 4); memcpy(&color, q, 4);
            changed = before != color;
            R(6) = p[163]; R(3) = q[3];
            if (changed) {
                for (u32 k = 160; k <= 172; k += 4) {
                    u8 v[4]; memcpy(v, q, 4);
                    R(8) = v[0]; R(7) = v[1]; R(6) = v[2]; R(3) = v[3];
                    memcpy(p + k, v, 4);
                }
                R(3) = p[286] | 2u; p[286] = (u8)R(3);
            }
        } else {
            for (u32 k = 0; k < 4; k++) {
                R(6) = rd8(c, a + 160 + k); R(3) = rd8(c, b + k);
                if (R(6) != R(3)) { changed = 1; break; }
            }
            if (changed) {
                for (u32 k = 160; k <= 172; k += 4) {
                    R(8) = rd8(c, b); R(7) = rd8(c, b + 1); R(6) = rd8(c, b + 2); R(3) = rd8(c, b + 3);
                    *ee_ptr(c, a + k) = (u8)R(8); *ee_ptr(c, a + k + 1) = (u8)R(7);
                    *ee_ptr(c, a + k + 2) = (u8)R(6); *ee_ptr(c, a + k + 3) = (u8)R(3);
                }
                R(3) = rd8(c, a + 286) | 2u; *ee_ptr(c, a + 286) = (u8)R(3);
            }
        }
    }
    c->r_hi[3] = sx(R(3)); c->r_hi[6] = sx(R(6)); c->r_hi[7] = sx(R(7)); c->r_hi[8] = sx(R(8));
}

/* 0x187800(quad): the ball's segment against one quad of the goal collision lists (twin of PES5 0x186990, pes5-vita-ps2
 * runtime/native_step.c). The fast-forward of the match transitions (the black fade before a corner, 0xBEA590's steps) runs
 * hundreds of game steps in a few frames, and this test is about a third of each step. A quad is s16 x,y,z of v0 v1 v2, v0'
 * for its second triangle and the normal in 1/4096 at +24; the segment is start 0x520060, direction 0x520070 and unit
 * direction 0x520038, all set by 0x187570. Back-facing quads miss; each triangle is a Moller-Trumbore test (0x12B220 with
 * the vector helpers 0x103DC0 sub, 0x103C00 cross, 0x103C20 dot and 0x11D210 fabsf). On a hit within the segment it writes
 * the point (0x520044) and the bounced direction (0x520050) and returns 1, else 0. Same operations, order and grouping as
 * the translated code, so with the fast FPU the floats are the same; the stack temporaries are not written (nothing reads
 * them after the return), nor the caller-saved registers other than r2.
 *
 * LIVE_NATIVE_CHECK=1 on the Mac (a LIVE_FAST_FPU=1 build): first a battery of 200,000 random quads, then every call also runs
 * the translated code and stops on any difference in r2 or the written globals; the first 4096 calls and every 1024th
 * after also compare the whole RAM but the stack. */
#ifndef __vita__
#include <stdio.h>
#include <stdlib.h>
#endif
#include <math.h>
#include <string.h>
void f_00187800(EE *restrict c);

#define BALL 0x51E9A0u                         /* PES5's 0x4E0000 shifted: PES6 0x52002C = PES5 0x4E168C */
static inline float ldf(const u8 *ram, u32 a) { float f; memcpy(&f, ram + a, 4); return f; }
static inline void stf(u8 *ram, u32 a, float f) { memcpy(ram + a, &f, 4); }
static inline float s16f(const u8 *ram, u32 a) { s16 v; memcpy(&v, ram + a, 2); return (float)v; }

typedef struct { float x, y, z; } V3;
static inline V3 sub3(V3 a, V3 b) { return (V3){a.x - b.x, a.y - b.y, a.z - b.z}; }
/* VOPMULA/VOPMSUB: a.yzx * b.zxy - b.yzx * a.zxy */
static inline V3 cross3(V3 a, V3 b) { return (V3){a.y * b.z - b.y * a.z, a.z * b.x - b.z * a.x, a.x * b.y - b.x * a.y}; }
/* 0x103C20: VMUL then x += y, x += z */
static inline float dot3(V3 a, V3 b) { float x = a.x * b.x, y = a.y * b.y, z = a.z * b.z; return (x + y) + z; }

/* 0x12B220 for the ball's segment: 1 and u, v, t when it crosses the triangle with t >= 0 */
static int triangle(V3 orig, V3 dir, V3 v0, V3 v1, V3 v2, float *u, float *v, float *t) {
    V3 e1 = sub3(v1, v0), e2 = sub3(v2, v0), p = cross3(dir, e2);
    float det = dot3(e1, p), mag = ee_float(ee_bits(det) & 0x7FFFFFFFu);
    if (mag < ee_float(0x3727C5ACu)) return 0;
    float inv = ee_div(1.0f, det);
    V3 s = sub3(orig, v0);
    *u = inv * dot3(s, p);
    if (*u < 0.0f || !(*u <= 1.0f)) return 0;
    V3 q = cross3(s, e1);
    *v = inv * dot3(dir, q);
    if (*v < 0.0f || !(*u + *v <= 1.0f)) return 0;
    *t = inv * dot3(e2, q);
    return !(*t < 0.0f);
}

typedef struct { int hit; float out[6]; } QuadHit;

static QuadHit quad(const u8 *ram, u32 q) {
    QuadHit r = {0};
    V3 n = {s16f(ram, q + 24) / 4096.0f, s16f(ram, q + 26) / 4096.0f, s16f(ram, q + 28) / 4096.0f};
    V3 d = {ldf(ram, BALL + 5772), ldf(ram, BALL + 5776), ldf(ram, BALL + 5780)};
    float acc = d.y * n.y;
    acc = acc + d.x * n.x;
    if (!(acc + d.z * n.z <= 0.0f)) return r;
    V3 orig = {ldf(ram, BALL + 5824), ldf(ram, BALL + 5828), ldf(ram, BALL + 5832)};
    V3 dir = {ldf(ram, BALL + 5840), ldf(ram, BALL + 5844), ldf(ram, BALL + 5848)};
    V3 v0 = {s16f(ram, q), s16f(ram, q + 2), s16f(ram, q + 4)};
    V3 v1 = {s16f(ram, q + 6), s16f(ram, q + 8), s16f(ram, q + 10)};
    V3 v2 = {s16f(ram, q + 12), s16f(ram, q + 14), s16f(ram, q + 16)};
    float u = 0, v = 0, t = 0;
    int hit = triangle(orig, dir, v0, v1, v2, &u, &v, &t) && t <= 1.0f;
    if (!hit) {
        v0 = (V3){s16f(ram, q + 18), s16f(ram, q + 20), s16f(ram, q + 22)};
        hit = triangle(orig, dir, v0, v1, v2, &u, &v, &t) && t <= 1.0f;
    }
    if (!hit) return r;
    r.hit = 1;
    float x = 0.0f + v0.x; x = x + u * (v1.x - v0.x); r.out[0] = x + v * (v2.x - v0.x);
    float y = 0.0f + v0.y; y = y + u * (v1.y - v0.y); r.out[1] = y + v * (v2.y - v0.y);
    float z = 0.0f + v0.z; z = z + u * (v1.z - v0.z); r.out[2] = z + v * (v2.z - v0.z);
    float bx = -1.0f * ldf(ram, BALL + 5784), by = -1.0f * ldf(ram, BALL + 5788), bz = -1.0f * ldf(ram, BALL + 5792);
    float k = by * n.y;
    k = k + bx * n.x;
    k = (k + bz * n.z) * 2.0f;
    r.out[3] = n.x * k - bx;
    r.out[4] = n.y * k - by;
    r.out[5] = n.z * k - bz;
    return r;
}

static void quad_apply(EE *restrict c, QuadHit r) {
    if (r.hit) for (int i = 0; i < 6; i++) stf(c->ram, BALL + 5796 + 4 * i, r.out[i]);
    ee_w32sx(c, 2, (u32)r.hit);
}

#ifndef __vita__
static void quad_translated(EE *restrict c) { ee_native_translated = 1; f_00187800(c); ee_native_translated = 0; }

static int quad_differs(EE *restrict c, QuadHit r) {
    int bad = R(2) != (u32)r.hit;
    for (int i = 0; r.hit && i < 6; i++) bad |= memcmp(c->ram + BALL + 5796 + 4 * i, &r.out[i], 4) != 0;
    return bad;
}

/* Random segments against random quads in the quad's own slot (the game rarely hits), native and translated from the same
 * RAM; the globals and the quad are restored afterwards. */
static void quad_battery(EE *restrict c) {
    u8 *ram = c->ram, saved_g[112], saved_q[30];
    u32 q = R(4), sp = R(29), hits = 0;
    memcpy(saved_g, ram + BALL + 5760, sizeof saved_g);
    memcpy(saved_q, ram + q, sizeof saved_q);
    unsigned seed = 12345;
    for (int n = 0; n < 200000; n++) {
        float f[9];
        for (int i = 0; i < 9; i++) seed = seed * 1103515245u + 12345u, f[i] = (float)((int)(seed >> 8) % 2001 - 1000);
        V3 o = {f[0], f[1], f[2]}, d = {f[3] - f[0], f[4] - f[1], f[5] - f[2]};
        float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        float in[] = {o.x, o.y, o.z, d.x, d.y, d.z, d.x / len, d.y / len, d.z / len};
        for (int i = 0; i < 3; i++) stf(ram, BALL + 5760 + 4 * i, in[i]), stf(ram, BALL + 5772 + 4 * i, in[3 + i]),
            stf(ram, BALL + 5784 + 4 * i, in[6 + i]), stf(ram, BALL + 5824 + 4 * i, in[i]), stf(ram, BALL + 5840 + 4 * i, in[3 + i]);
        stf(ram, BALL + 5836, 1.0f), stf(ram, BALL + 5852, 1.0f);
        s16 v[15];   /* a quad near the segment's middle, sometimes degenerate */
        for (int i = 0; i < 12; i++) seed = seed * 1103515245u + 12345u,
            v[i] = (s16)((int)(o.x * (i % 3 == 0) + o.y * (i % 3 == 1) + o.z * (i % 3 == 2)) + (int)((&d.x)[i % 3] / 2) + (int)(seed >> 8) % 801 - 400);
        if (n % 97 == 0) memcpy(v + 9, v, 6);
        for (int i = 12; i < 15; i++) seed = seed * 1103515245u + 12345u, v[i] = (s16)((int)(seed >> 8) % 8193 - 4096);
        memcpy(ram + q, v, 30);
        QuadHit r = quad(ram, q);
        quad_translated(c);
        if (quad_differs(c, r)) { fprintf(stderr, "native 0x187800 differs in the battery, case %d (hit %d)\n", n, r.hit); exit(1); }
        hits += (u32)r.hit;
        R(4) = q, R(29) = sp;
    }
    memcpy(ram + BALL + 5760, saved_g, sizeof saved_g);
    memcpy(ram + q, saved_q, sizeof saved_q);
    printf("native 0x187800: battery of 200000 random quads equal, %u hits\n", hits);
}

/* The whole RAM after the native and after the translated code, from the same state, but the stack below sp */
static void quad_ram_check(EE *restrict c, unsigned long call) {
    enum { RAM = 32u << 20 };
    static u8 *before, *native;
    if (!before) before = malloc(RAM), native = malloc(RAM);
    EE regs = *c;
    memcpy(before, c->ram, RAM);
    quad_apply(c, quad(c->ram, R(4)));
    u32 r2 = R(2);
    memcpy(native, c->ram, RAM);
    memcpy(c->ram, before, RAM);
    *c = regs;
    quad_translated(c);
    u32 sp = regs.r[29], low = sp > 0x10000u ? sp - 0x10000u : 0;
    for (u32 a = 0; a < RAM; a++) {
        if (a == low) a = sp;
        if (c->ram[a] != native[a]) { fprintf(stderr, "native 0x187800 differs at %08x (call %lu)\n", a, call); exit(1); }
    }
    if (R(2) != r2) { fprintf(stderr, "native 0x187800: r2 differs (call %lu)\n", call); exit(1); }
}
#endif

void native_00187800(EE *restrict c) {
#ifndef __vita__
    static int check = -1;
    static unsigned long calls, hits, whole;
    if (check < 0) check = getenv("LIVE_NATIVE_CHECK") || getenv("BOOT_NATIVE_CHECK");
    if (check == 1) check = 2, quad_battery(c);
    if (check) {
        calls++;
        if (calls <= 4096 || calls % 1024 == 0) quad_ram_check(c, calls), whole++, hits += R(2);
        else {
            u32 q = R(4);
            QuadHit r = quad(c->ram, q);
            quad_translated(c);
            if (quad_differs(c, r)) { fprintf(stderr, "native 0x187800 differs: quad %08x, r2 %u native %d (call %lu)\n", q, R(2), r.hit, calls); exit(1); }
            hits += (unsigned long)r.hit;
        }
        if (!(calls & (calls - 1))) printf("native 0x187800: %lu calls equal (%lu with the whole RAM), %lu hits\n", calls, whole, hits);
        return;
    }
#endif
    quad_apply(c, quad(c->ram, R(4)));
}
#endif
