/* Native game texture cache: 0x146CF0 (TexCache_Bind) and helpers 0x149530 (texture), 0x145D70 (palette),
 * 0x1454C0 (hash table), 0x146E90 (GIF upload packet). See native.h and docs/TWO_CORES.md («Prerequisite»).
 * Leave RAM, scratchpad and EE registers as translated code does, including r_hi left unextended for 32-bit
 * registers: translated callers rely on that exact state. Cold paths (upload, eviction, semaphore) follow
 * translated code step by step; hot paths use local variables. */
#include "native.h"
#if defined(EE_FAST_FPU) && !defined(EE_NO_NATIVE)

void f_0012ad50(EE *restrict c);
void f_0012ade0(EE *restrict c);
void f_0014a380(EE *restrict c);
void f_0014a410(EE *restrict c);

#define TEX_K 0x0000000664020000ull     /* Default TEX1/register left by 0x146CF0 and 0x149530 in 0x50AD80 and *a2 */
#define LRU_HEAD 0x50AE30u              /* VRAM texture list: +8 previous, +12 next; 40 B per block */
#define CLUT_HEAD 0x507A90u             /* Palette list: +0 previous, +4 next; 24 B per block */

static inline u32 sx(u32 v) { return (u32)((s32)v >> 31); }
/* RAM and scratchpad without ee_ptr_slow: upload packets are written in scratchpad. */
static inline u8 *at(EE *restrict c, u32 a) {
    if (__builtin_expect(a < 0x2000000u, 1)) return c->ram + a;
    if ((a >> 28) == 7) return c->spr + (a & 0x3FFFu);
    if ((a >> 29) == 1 && (a & 0x0FFFFFFFu) < 0x2000000u) return c->ram + (a & 0x0FFFFFFFu);
    return ee_ptr_slow(c, a);
}
static inline u32 ld32(EE *restrict c, u32 a) { u32 v; memcpy(&v, at(c, a), 4); return v; }
static inline u64 ld64(EE *restrict c, u32 a) { u64 v; memcpy(&v, at(c, a), 8); return v; }
static inline u32 ld16(EE *restrict c, u32 a) { u16 v; memcpy(&v, at(c, a), 2); return v; }
static inline u32 ld16s(EE *restrict c, u32 a) { s16 v; memcpy(&v, at(c, a), 2); return (u32)(s32)v; }
static inline u32 ld8(EE *restrict c, u32 a) { return *at(c, a); }
static inline void st32(EE *restrict c, u32 a, u32 v) { memcpy(at(c, a), &v, 4); }
static inline void st64(EE *restrict c, u32 a, u64 v) { memcpy(at(c, a), &v, 8); }
static inline void st16(EE *restrict c, u32 a, u32 v) { u16 h = (u16)v; memcpy(at(c, a), &h, 2); }
/* Stack: always in RAM, like translator LD_RAM/ST_RAM. */
static inline u32 sld32(EE *restrict c, u32 a) { u32 v; memcpy(&v, c->ram + a, 4); return v; }
static inline u64 sld64(EE *restrict c, u32 a) { u64 v; memcpy(&v, c->ram + a, 8); return v; }
static inline void sst32(EE *restrict c, u32 a, u32 v) { memcpy(c->ram + a, &v, 4); }
static inline void sst64(EE *restrict c, u32 a, u64 v) { memcpy(c->ram + a, &v, 8); }
static inline u64 sext(u32 v) { return (u64)(s64)(s32)v; }
#define HSX(n) (c->r_hi[n] = sx(c->r[n]))

/* 0x146E90(a0 packet, a1-a3, t0 address, t1 quadwords, t2, t3, stack +0, +8): 12-doubleword GIF header
 * (template at 0x376800 with BITBLTBUF, TRXPOS and TRXREG), then IMAGE blocks up to 0x4000 quadwords with
 * their reference tag. */
static void gif_upload(EE *restrict c) {
    const u32 a0 = R(4), sp = R(29);
    const u64 bitblt = (u64)R(6) << 56 | (u64)R(7) << 48 | (u64)R(5) << 32, trxpos = (u64)R(10) << 32 | (u64)R(11) << 48;
    u64 t[12], s0, s1;
    memcpy(t, at(c, 0x376800u), sizeof t);
    for (int i = 0; i < 12; i++) st64(c, a0 + 8u * i, t[i]);
    s1 = sld64(c, sp + 8); s0 = sld64(c, sp);
    st64(c, a0 + 32, bitblt); st64(c, a0 + 48, trxpos); st64(c, a0 + 64, s0 | (u64)(u32)s1 << 32);
    u64 n = sext(R(9)), r8 = ee_r64(c, 8), r10;
    u32 p = a0 + 96, q;
    int small;
    for (;;) {
        small = (s64)n < 0x8000;
        q = small ? (u32)n : 0x4000u;
        n -= sext(q);
        r10 = sext(q | 0x30000000u) | (u64)(u32)r8 << 32;
        st64(c, p, sext(q) | 0x0800000000000000ull);
        st64(c, p + 8, 0);
        st64(c, p + 16, r10);
        st64(c, p + 24, (u64)(q | 0x50000000u) << 32);
        if ((s64)n <= 0) break;
        st64(c, p + 32, 0x10000001u);
        st64(c, p + 40, 0x5000000100000000ull);
        r8 += sext(q << 4);
        p += 48;
    }
    R(2) = p + 32; c->r_hi[2] = (u32)(s0 >> 32) | (u32)s1;
    R(3) = p; c->r_hi[3] = (u32)(t[5] >> 32);
    R(4) = 0; c->r_hi[4] = q | 0x50000000u;
    R(5) = 0; c->r_hi[5] = 0x50000001u;
    R(6) = 0x10000001u; c->r_hi[6] = (u32)(t[9] >> 32);
    R(7) = 0x50000000u; c->r_hi[7] = (u32)(t[8] >> 32);
    ee_w64(c, 8, r8); ee_w64(c, 9, n); ee_w64(c, 10, r10);
    R(11) = c->r_hi[11] = q | 0x30000000u;
    R(12) = 0x30000000u; c->r_hi[12] = (u32)(trxpos >> 32);
    R(13) = 0; c->r_hi[13] = 0x08000000u;
    R(14) = small ? q : 0x4000u; c->r_hi[14] = small ? q : 0u;
    R(15) = 0x8000u;
}
void native_00146e90(EE *restrict c) { gif_upload(c); }

/* 0x1454C0(a0 64-bit key): value of the matching node in the 128-bucket hash table (0x507884), moving it to
 * its bucket's front; 0 if absent. With the gp-32552 flag, between semaphores 0x12AD50 and 0x12ADE0 as in the
 * original. */
static void tex_find(EE *restrict c) {
    const u32 gp = R(28), s16 = R(16), sh16 = c->r_hi[16];
    u64 key = ee_r64(c, 4), res = 0;
    R(29) -= 32;
    const unsigned work = lru_outside_work;
    int called = 0;
    if (ld32(c, gp - 32552u)) {
        called = 1;
        ee_w64(c, 16, key);
        R(2) = 0x500000u; c->r_hi[2] = 0;
        ee_w32sx(c, 4, ld32(c, 0x507A88u));
        f_0012ad50(c);
        key = ee_r64(c, 16);
    }
    const u32 bucket = 0x507884u + (((u32)key & 127u) << 2);
    u32 prev = 0, node = ld32(c, bucket);
    for (; node; prev = node, node = ld32(c, node)) {
        if (sext(ld32(c, node + 4)) != key) continue;
        if (prev) { st32(c, prev, ld32(c, node)); st32(c, node, ld32(c, bucket)); st32(c, bucket, node); }
        res = sext(ld32(c, node + 8));
        break;
    }
    R(3) = bucket; R(4) = prev; R(5) = node; c->r_hi[5] = sx(node);
    if (ld32(c, gp - 32552u)) {
        called = 1;
        ee_w64(c, 16, res);
        R(2) = 0x500000u; c->r_hi[2] = 0;
        ee_w32sx(c, 4, ld32(c, 0x507A88u));
        f_0012ade0(c);
        res = ee_r64(c, 16);
    }
    /* The calls above are WaitSema/SignalSema: a cached miss survives them only if they ran no game code */
    if (lru_miss.armed && called && (!lru_outside_tracked || work != lru_outside_work)) lru_miss.armed = 1;
    ee_w64(c, 2, res);
    R(16) = s16; c->r_hi[16] = sh16;
    R(29) += 32;
    HSX(3); HSX(4); HSX(31);
}
void native_001454c0(EE *restrict c) { tex_find(c); }

/* 0x147D70 (list 0, textures) and 0x147D40 (list 1, palettes): find the key in 0x1493F0 LRU lists; v0 =
 * node+80. */
static u64 lru_get(EE *restrict c, u32 list, u64 key) {
    R(29) -= 16;
    ee_w64(c, 5, key); ee_w32sx(c, 4, list);
    native_001493f0(c);
    u64 v = R(2) ? ld64(c, R(2) + 80) : 0;
    ee_w64(c, 2, v);
    R(29) += 16;
    HSX(9); HSX(31);
    return v;
}

/* 0x149530(a0 packet, a1 texture header, a2 TEX0 output): TEX0 in *a2 if texture remains in VRAM; otherwise
 * find space (free list 0x50D180 or evicting from LRU end), upload image and mip levels with 0x146E90 and
 * return packet end. Follow translated code step by step. */
static void tex_load(EE *restrict c) {
    u32 saved[18];
    for (int i = 0; i < 8; i++) saved[i] = R(16 + i), saved[8 + i] = c->r_hi[16 + i];
    saved[16] = R(30); saved[17] = c->r_hi[30];
    const u32 sp = R(29) - 240u;
    R(29) = sp;
    const u64 hdr64 = ee_r64(c, 5);
    const u32 hdr = (u32)hdr64;
    sst32(c, sp + 236, R(4)); sst32(c, sp + 232, R(6));
    st64(c, R(6), TEX_K);
    ee_w64(c, 3, 6ull << 32); ee_w64(c, 2, TEX_K);
    HSX(6);
    if (!hdr64) { ee_w64(c, 2, ee_r64(c, 4)); HSX(9); HSX(10); HSX(13); goto out; }
    {
        u64 v = lru_get(c, 0, sext(ld32(c, hdr + 12)));
        if (v) {
            u32 o = sld32(c, sp + 232);
            R(3) = o; st64(c, o, v);
            ee_w32sx(c, 2, sld32(c, sp + 236));
            HSX(3); HSX(9); HSX(10); HSX(13);
            goto out;
        }
        lru_miss.armed = 0;                     /* the upload below changes the lists */
    }
    /* Is the block remembered at hdr+60 still valid? */
    R(4) = ld16(c, hdr + 60);
    if (R(4)) {
        u32 i40 = R(4) * 40u;
        R(2) = R(4) << 2; R(3) = ld32(c, hdr + 12); R(4) = i40;
        R(2) = ld32(c, 0x50AE40u + i40);
        if (R(3) == R(2)) {
            u32 r7 = LRU_HEAD + i40;
            R(6) = LRU_HEAD; R(7) = r7; R(5) = ld32(c, r7 + 8);
            if (R(5) != LRU_HEAD) {
                R(4) = ld32(c, r7 + 12);
                R(2) = 0x510000u;
                st32(c, R(5) + 12, R(4)); st32(c, R(4) + 8, R(5));
                R(3) = ld32(c, 0x50AE3Cu); st32(c, r7 + 12, R(3));
                R(3) = ld32(c, r7 + 12); st32(c, R(3) + 8, r7);
                st32(c, r7 + 8, LRU_HEAD); st32(c, 0x50AE3Cu, r7);
            }
            c->r_hi[6] = 0;
            ee_w64(c, 4, ld64(c, r7 + 24));
            R(3) = sld32(c, sp + 232); R(2) = sld32(c, sp + 236);
            st64(c, R(3), ee_r64(c, 4));
            HSX(2); HSX(3); HSX(7); HSX(9); HSX(10); HSX(13);
            goto out;
        }
    }
    st16(c, hdr + 60, 0);
    R(7) = 0;
    R(2) = ld32(c, hdr + 32);
    HSX(7); HSX(9); HSX(10); HSX(13);
    if (!R(2)) {        /* No image: TEX0 from address 24 (R7 = 0), as in the original */
        ee_w64(c, 4, ld64(c, R(7) + 24));
        R(3) = sld32(c, sp + 232); R(2) = sld32(c, sp + 236);
        st64(c, R(3), ee_r64(c, 4));
        HSX(2); HSX(3);
        goto out;
    }
    R(2) = 0x510000u;
    R(3) = ld16(c, hdr + 46);
    R(20) = ld32(c, 0x50D180u);
    ee_w32sx(c, 16, R(3) & 4095u);
    /* First sufficiently large free block in list 0x50D180 (+4) */
    for (; R(20); R(20) = ld32(c, R(20) + 4)) {
        R(2) = ld32(c, R(20) + 16);
        if (R(2)) continue;
        R(2) = ld16s(c, R(20) + 22);
        R(2) = (s64)sext(R(2)) < (s64)ee_r64(c, 16);
        if (R(2)) continue;
        R(6) = ld32(c, R(20) + 8);
        if (!R(6)) {
            R(2) = 0x510000u;
            R(4) = ld32(c, 0x50AE3Cu); R(3) = LRU_HEAD;
            st32(c, R(20) + 8, LRU_HEAD); st32(c, R(20) + 12, R(4)); st32(c, R(4) + 8, R(20)); st32(c, 0x50AE3Cu, R(20));
        } else {
            R(5) = LRU_HEAD;
            if (R(6) != LRU_HEAD) {
                R(4) = ld32(c, R(20) + 12);
                R(2) = 0x510000u;
                st32(c, R(6) + 12, R(4)); st32(c, R(4) + 8, R(6));
                R(3) = ld32(c, 0x50AE3Cu); st32(c, R(20) + 12, R(3));
                R(3) = ld32(c, R(20) + 12); st32(c, R(3) + 8, R(20));
                st32(c, R(20) + 8, LRU_HEAD); st32(c, 0x50AE3Cu, R(20));
            }
        }
        HSX(20);
        break;
    }
    if (!R(20)) c->r_hi[20] = 0;
    while (!R(20)) {
        /* Evict the first unlocked (+32) block from the LRU end */
        R(2) = 0x510000u;
        R(20) = ld32(c, 0x50AE38u);
        for (R(2) = ld16(c, R(20) + 32); R(2); R(2) = ld16(c, R(20) + 32)) R(20) = ld32(c, R(20) + 8);
        R(6) = LRU_HEAD;
        if (R(20) == LRU_HEAD) { R(20) = 0; break; }
        R(2) = ld16s(c, R(20) + 22);
        if (sext(R(2)) == ee_r64(c, 16)) {
            R(5) = ld32(c, R(20) + 8);
            if (R(5) != LRU_HEAD) {
                R(4) = ld32(c, R(20) + 12);
                R(3) = R(2) = 0x510000u;
                st32(c, R(5) + 12, R(4)); st32(c, R(4) + 8, R(5));
                R(3) = ld32(c, 0x50AE3Cu); st32(c, R(20) + 12, R(3));
                R(3) = ld32(c, R(20) + 12); st32(c, R(3) + 8, R(20));
                st32(c, R(20) + 8, LRU_HEAD); st32(c, 0x50AE3Cu, R(20));
            }
            break;
        }
        R(4) = R(20);
        f_0014a410(c);
        R(2) = ld16s(c, R(20) + 22);
        R(2) = (s64)sext(R(2)) < (s64)ee_r64(c, 16);
        HSX(8);
        if (R(2)) { R(20) = 0; continue; }
        R(2) = 0x510000u;
        R(4) = ld32(c, 0x50AE3Cu); R(3) = LRU_HEAD;
        st32(c, R(20) + 8, LRU_HEAD); st32(c, R(20) + 12, R(4)); st32(c, R(4) + 8, R(20)); st32(c, 0x50AE3Cu, R(20));
        break;
    }
    if (!R(20)) {
        ee_w32sx(c, 2, sld32(c, sp + 236));
        HSX(3); HSX(6);
        goto out;
    }
    HSX(20);
    /* Allocate the block and record its index (R20 - LRU_HEAD) / 40 in hdr+60 */
    ee_w64(c, 5, ee_r64(c, 16));
    R(4) = R(20);
    f_0014a380(c);
    R(4) = ld32(c, hdr + 12);
    R(3) = R(20) - LRU_HEAD;
    R(2) = 0x66666667u;
    st32(c, R(20) + 16, R(4));
    ee_mult(c, 0, R(2), R(3), 0, 0);
    R(3) >>= 31;
    R(2) = (u32)((s32)(u32)c->hi >> 4) + R(3);
    st16(c, hdr + 60, R(2));
    R(2) = ld16(c, hdr + 16);
    if (!R(2)) R(8) = ld8(c, hdr + 24);
    else {
        /* Image and mip levels: one 0x146E90 per level, with width, height and quadwords halved or quartered */
        R(3) = ld16s(c, R(20) + 20);
        R(22) = hdr + R(2);
        R(4) = ld8(c, hdr + 45);
        R(2) = ld16(c, hdr + 46);
        R(19) = ld32(c, hdr + 32);
        R(18) = ld16(c, hdr + 40);
        R(17) = ld16(c, hdr + 42);
        R(16) = ld8(c, hdr + 44);
        R(3) <<= 11;
        R(2) = (u32)((s32)R(2) >> 12);
        ee_sq(c, c->ram, 2, sp + 192, 0);
        R(2) = R(4); c->r_hi[2] = R(4);
        sst64(c, sp + 208, sext(R(2)));
        R(2) = (u32)((s32)R(3) >> 6);
        if ((s32)R(3) < 0) R(2) = (u32)((s32)(R(3) + 63) >> 6);
        ee_sq(c, c->ram, 2, sp + 176, 0);
        for (u32 level = 0;; level++) {
            if (level) {
                R(3) = R(19) << 4;
                R(2) = R(19) + 3;
                R(22) += R(3);
                if ((s32)R(2) < 0) R(2) += 3;
                R(19) = (u32)((s32)R(2) >> 2);
                R(2) = R(16) + 1; if ((s32)R(2) < 0) R(2) += 1; R(16) = (u32)((s32)R(2) >> 1);
                R(2) = R(18) + 1; if ((s32)R(2) < 0) R(2) += 1; R(18) = (u32)((s32)R(2) >> 1);
                R(2) = R(17) + 1; if ((s32)R(2) < 0) R(2) += 1; R(17) = (u32)((s32)R(2) >> 1);
            }
            sst64(c, sp, sext(R(18)));
            R(4) = sld32(c, sp + 236);
            R(6) = (u32)sld64(c, sp + 208);
            sst64(c, sp + 8, sext(R(17)));
            R(7) = R(16); c->r_hi[7] = R(16);
            if (level) R(3) = ld16(c, R(30) + 48);
            ee_lq(c, c->ram, 2, sp + 176);
            R(8) = R(22);
            R(9) = R(19); c->r_hi[9] = R(19);
            R(10) = 0; R(11) = 0;
            if (level) R(2) += R(3);
            R(5) = R(2); c->r_hi[5] = R(2);
            HSX(8);
            gif_upload(c);
            sst32(c, sp + 236, R(2));
            if (!level) {
                ee_lq(c, c->ram, 2, sp + 192);
                R(1) = (s64)0 < (s64)ee_r64(c, 2);
                R(23) = 0;
                if (!R(1)) { HSX(16); R(8) = ld8(c, hdr + 24); break; }
                R(30) = hdr;
            } else {
                R(23)++;
                ee_lq(c, c->ram, 2, sp + 192);
                R(2) = (s64)sext(R(23)) < (s64)ee_r64(c, 2);
                R(30) += 2;
                if (!R(2)) { ee_w32sx(c, 8, ld8(c, hdr + 24)); HSX(16); break; }
            }
        }
    }
    /* TEX0: TBP0 = block · 32, TBW, PSM, TW, TH and TCC from the header */
    R(3) = 4;
    R(7) = ld16s(c, R(20) + 20);
    R(6) = ld8(c, hdr + 25);
    R(5) = ld8(c, hdr + 26);
    R(4) = ld8(c, hdr + 27);
    R(2) = sld32(c, sp + 236);
    ee_w64(c, 8, sext(R(8)) << 14);
    R(7) <<= 5;
    ee_w64(c, 7, ee_r64(c, 8) | sext(R(7)));
    ee_w64(c, 6, sext(R(6)) << 20 | ee_r64(c, 7));
    ee_w64(c, 5, sext(R(5)) << 26 | ee_r64(c, 6));
    ee_w64(c, 4, sext(R(4)) << 30 | ee_r64(c, 5) | 4ull << 32);
    ee_w64(c, 3, 4ull << 32);
    R(3) = sld32(c, sp + 232);
    st64(c, R(20) + 24, ee_r64(c, 4));
    st64(c, R(3), ee_r64(c, 4));
    HSX(2); HSX(3);
out:
    for (int i = 0; i < 8; i++) R(16 + i) = saved[i], c->r_hi[16 + i] = saved[8 + i];
    R(30) = saved[16]; c->r_hi[30] = saved[17];
    R(29) = sp + 240u;
}

/* 0x145D70(a0 packet, a1 palette header, a2 output): like 0x149530 for the palette, using CLUT_HEAD with 24 B
 * blocks; v0 = packet end. Follow translated code step by step. */
static void tex_clut(EE *restrict c) {
    u32 saved[10];
    for (int i = 0; i < 5; i++) saved[i] = R(16 + i), saved[5 + i] = c->r_hi[16 + i];
    const u32 sp = R(29) - 112u;
    R(29) = sp;
    const u64 a0 = ee_r64(c, 4), hdr64 = ee_r64(c, 5);
    const u32 hdr = (u32)hdr64, o = R(6);
    st64(c, o, 0);
    if (!hdr64 || !ld32(c, hdr + 36)) { ee_w64(c, 2, a0); HSX(9); HSX(10); HSX(13); goto out; }
    u32 count = ld32(c, hdr + 36);
    {
        u64 v = lru_get(c, 1, sext(ld32(c, hdr + 12)));
        if (v) { st64(c, o, v); ee_w64(c, 2, a0); HSX(9); HSX(10); HSX(13); goto out; }
        lru_miss.armed = 0;                     /* the upload below changes the lists */
    }
    R(4) = ld16(c, hdr + 62);
    if (!R(4)) HSX(4);
    else {
        u32 i24 = R(4) * 24u;
        R(2) = R(4) << 1; R(3) = ld32(c, hdr + 12); R(4) = i24;
        R(2) = ld32(c, 0x507A98u + i24);
        HSX(3); HSX(4);
        if (R(3) == R(2)) {
            u32 r7 = CLUT_HEAD + i24;
            R(6) = CLUT_HEAD; R(7) = r7; R(5) = ld32(c, r7);
            if (R(5) != CLUT_HEAD) {
                R(4) = ld32(c, r7 + 4);
                R(2) = 0x500000u;
                st32(c, R(5) + 4, R(4)); st32(c, R(4), R(5));
                R(3) = ld32(c, 0x507A94u); st32(c, r7 + 4, R(3));
                R(3) = ld32(c, r7 + 4); st32(c, R(3), r7);
                st32(c, r7, CLUT_HEAD); st32(c, 0x507A94u, r7);
            }
            HSX(3); HSX(4); HSX(5); HSX(6);
            ee_w64(c, 3, ld64(c, r7 + 16));
            ee_w64(c, 2, a0);
            st64(c, o, ee_r64(c, 3));
            HSX(7); HSX(9); HSX(10); HSX(13);
            goto out;
        }
    }
    st16(c, hdr + 62, 0);
    R(7) = 0;
    /* Evict the first unlocked (+14) block from the list front and move it to the end */
    R(2) = 0x500000u;
    R(18) = ld32(c, CLUT_HEAD);
    for (R(2) = ld16(c, R(18) + 14); R(2); R(2) = ld16(c, R(18) + 14)) R(18) = ld32(c, R(18));
    R(6) = CLUT_HEAD;
    if (R(18) == CLUT_HEAD) R(18) = 0;
    else {
        R(5) = ld32(c, R(18));
        if (R(5) == CLUT_HEAD) HSX(5);
        else {
            R(4) = ld32(c, R(18) + 4);
            R(2) = 0x500000u;
            st32(c, R(5) + 4, R(4)); st32(c, R(4), R(5));
            R(3) = ld32(c, 0x507A94u); st32(c, R(18) + 4, R(3));
            R(3) = ld32(c, R(18) + 4); st32(c, R(3), R(18));
            st32(c, R(18), CLUT_HEAD); st32(c, 0x507A94u, R(18));
            HSX(3); HSX(4); HSX(5);
        }
    }
    if (!R(18)) { ee_w32sx(c, 2, 0); HSX(6); HSX(7); HSX(9); HSX(10); HSX(13); goto out; }
    R(4) = ld32(c, hdr + 12);
    R(3) = R(18) - CLUT_HEAD;
    R(2) = 0x2AAAAAABu;
    st32(c, R(18) + 8, R(4));
    ee_mult(c, 0, R(2), R(3), 0, 0);
    R(3) >>= 31;
    R(2) = (u32)((s32)(u32)c->hi >> 2) + R(3);
    st16(c, hdr + 62, R(2));
    R(2) = ld16(c, hdr + 18);
    if (!R(2)) { st64(c, o, 0); ee_w64(c, 2, a0); HSX(3); HSX(4); HSX(6); HSX(7); HSX(9); HSX(10); HSX(13); goto out; }
    /* Palette upload (0x146E90) and TEX0 with CBP = block, CPSM and CSM from the header */
    ee_w64(c, 8, (u64)hdr + sext(R(2)));
    c->r_hi[2] = R(2);
    R(4) = (u32)a0;
    R(9) = count; c->r_hi[9] = count;
    R(17) = ld16(c, R(18) + 12);
    R(16) = ld8(c, hdr + 29);
    R(10) = 0; R(11) = 0;
    R(5) = R(17);
    R(2) = ld8(c, hdr + 30); sst64(c, sp, sext(R(2)));
    R(2) = ld8(c, hdr + 31); sst64(c, sp + 8, sext(R(2)));
    R(7) = ld8(c, hdr + 28);
    R(6) = R(16);
    ee_w64(c, 3, (u64)hdr);
    gif_upload(c);
    ee_w64(c, 4, (u64)R(17) << 37 | (u64)R(16) << 51);
    ee_w64(c, 3, ee_r64(c, 4) | 0x2000000000000000ull);
    st64(c, R(18) + 16, ee_r64(c, 3));
    st64(c, o, ee_r64(c, 3));
    HSX(2); HSX(6); HSX(7);
out:
    for (int i = 0; i < 5; i++) R(16 + i) = saved[i], c->r_hi[16 + i] = saved[5 + i];
    R(29) = sp + 112u;
    HSX(11); HSX(12); HSX(14); HSX(15); HSX(31);
}

/* 0x146CF0 (TexCache_Bind)(a0 packet, a1 texture, a2 palette): if both remain in VRAM (0x1493F0 LRU), TEX0 in
 * 0x50AD80 and v0 = a0; otherwise find them in the hash table, upload with 0x149530/0x145D70 and append tag
 * 0x376890. Leave s0-s5 untouched: the original saves/restores them and no intervening code reads them. */
void native_00146cf0(EE *restrict c) {
    const u64 dst = ee_r64(c, 4), a1 = ee_r64(c, 5), a2 = ee_r64(c, 6);
    const u32 sp = R(29) - 128u;
    R(29) = sp;
    R(2) = 0x510000u;
    ee_w64(c, 3, TEX_K);
    sst64(c, sp + 120, 0);
    st64(c, 0x50AD80u, TEX_K);
    if (!a1 && !a2) { ee_w64(c, 2, dst); goto out9; }
    {
        /* 0x147DA0: both keys in the LRU; v0 = node1+80 | node2+80, or 0 if either is missing */
        ee_w64(c, 4, a1); ee_w64(c, 5, a2);
        R(29) -= 48;
        /* A miss here is looked up again by tex_load/tex_clut below, through native code that leaves the lists
         * alone until an upload (which disarms it): reuse its result instead of walking both lists again. */
        lru_miss.armed = 1;
        u64 v = lru_get(c, 0, a1);
        if (v) { u64 w = lru_get(c, 1, a2); v = w ? v | w : 0; }
        ee_w64(c, 2, v);
        R(29) += 48;
        HSX(9); HSX(31);
        R(3) = 0x510000u;
        st64(c, 0x50AD80u, v);
        if (v) { ee_w64(c, 2, dst); c->r_hi[3] = 0; goto out9; }
    }
    u64 h1 = 0, h2, r16 = dst;
    if (!a1) ee_w32sx(c, 2, 0);
    else { ee_w64(c, 4, a1); tex_find(c); h1 = ee_r64(c, 2); }
    h2 = h1;
    if (a1 != a2) {
        if (!a2) { ee_w32sx(c, 2, 0); h2 = 0; }
        else { ee_w64(c, 4, a2); tex_find(c); h2 = ee_r64(c, 2); }
    }
    HSX(9); HSX(10); HSX(13);
    if (!h1 && !h2) { ee_w64(c, 2, dst); HSX(3); goto out; }
    if (h1) {
        ee_w64(c, 5, h1); ee_w64(c, 4, dst); ee_w32sx(c, 6, sp + 120);
        tex_load(c);
        r16 = ee_r64(c, 2);
    } else {
        HSX(3);
        sst64(c, sp + 120, lru_get(c, 0, a1));
    }
    if (h2) {
        ee_w64(c, 4, r16); ee_w64(c, 5, h2); ee_w32sx(c, 6, sp + 112);
        tex_clut(c);
        r16 = ee_r64(c, 2);
    } else sst64(c, sp + 112, lru_get(c, 1, a2));
    {
        u64 tex = sld64(c, sp + 120) | sld64(c, sp + 112), ret = dst;
        sst64(c, sp + 120, tex);
        if (dst != r16) {
            /* 16 B tag from 0x376890 into the packet, also in f0-f3 */
            u32 w[4];
            memcpy(w, at(c, 0x376890u), 16);
            memcpy(&c->f[3], &w[0], 4); memcpy(&c->f[2], &w[1], 4); memcpy(&c->f[1], &w[2], 4); memcpy(&c->f[0], &w[3], 4);
            for (int i = 0; i < 4; i++) st32(c, (u32)r16 + 4u * i, w[i]);
            R(2) = 0x370000u;
            ret = sext((u32)r16 + 16);
        }
        R(3) = 0x510000u; c->r_hi[3] = 0;
        st64(c, 0x50AD80u, tex);
        ee_w64(c, 4, tex);
        ee_w64(c, 2, ret);
        goto out;
    }
out9:
    HSX(9); HSX(10); HSX(13);
out:
    lru_miss.armed = 0;
    R(29) = sp + 128u;
    HSX(11); HSX(12); HSX(14); HSX(15); HSX(31);
}

void native_00149530(EE *restrict c) { tex_load(c); }
void native_00145d70(EE *restrict c) { tex_clut(c); }
#endif
