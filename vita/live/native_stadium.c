/* Native stadium/stands path (0x181AF0 and 0x182930, ~30 % of 0x120E80 in heavy scenes). See native.h. Leave
 * RAM, scratchpad and EE registers as translated code does, including unextended upper halves (r_hi), and
 * perform the same hardware accesses in the same order (non-RAM addresses use ee_ptr_slow). */
#include "native.h"
#include "../aspect.h"
#if defined(EE_FAST_FPU) && !defined(EE_NO_NATIVE)

/* RAM and scratchpad without ee_ptr_slow calls; other accesses (aliases, hardware) match translator LD/ST. */
static inline u8 *at(EE *restrict c, u32 a) {
    if (__builtin_expect(a < 0x2000000u, 1)) return c->ram + a;
    if ((a >> 28) == 7) return c->spr + (a & 0x3FFFu);
    if ((a >> 29) == 1 && (a & 0x0FFFFFFFu) < 0x2000000u) return c->ram + (a & 0x0FFFFFFFu);
    return ee_ptr_slow(c, a);
}
static inline u32 ld32(EE *restrict c, u32 a) { u32 v; memcpy(&v, at(c, a), 4); return v; }
static inline void st32(EE *restrict c, u32 a, u32 v) { memcpy(at(c, a), &v, 4); }
static inline float ldf(EE *restrict c, u32 a) { float v; memcpy(&v, at(c, a), 4); return v; }
static inline void stf(EE *restrict c, u32 a, float v) { memcpy(at(c, a), &v, 4); }
static inline u32 sx(u32 v) { return (u32)((s32)v >> 31); }

/* 0x1038E8(a0 cursor, a1, a2): write a2, upper half of a2, a1 and 0 at *a0 (16 B tag) and advance *a0. Stands
 * call it six times per part (0x1D1CB0), with the cursor in scratchpad. */
void native_001038e8(EE *restrict c) {
    u32 p = ld32(c, R(4)), a2 = R(6), a2hi = c->r_hi[6];
    st32(c, p, a2);
    st32(c, p + 4, a2hi);
    st32(c, R(4), p + 16);
    st32(c, p + 8, R(5));
    st32(c, p + 12, 0);
    R(2) = p + 4;                          /* Without extending r_hi[2], as translated code does */
    R(3) = p + 16; c->r_hi[3] = a2;
    R(6) = a2hi;
}

/* 0x1D4C20(a0 n, a1 n 16 B points in 12.4 screen coordinates, a2 n depths): 1 if the stands triangle is
 * visible. Count vertices outside each edge of 0x52AB50-5C (x edges widened for 16:9, live.py SCREEN_EDGE); 0 if all lie outside one edge, any is outside
 * 0-0x10000 or has negative z; otherwise 1 if some, but not all, depths are negative. Same final registers as
 * translated code. */
void native_001d4c20(EE *restrict c) {
    const s64 n = (s64)ee_r64(c, 4);
    u32 r1 = 0 < n, r2 = R(2), r3 = R(3), r5 = R(5), r6 = R(6), r7 = R(7), r8 = R(8), r9 = R(9), r10 = R(10);
    u32 r11 = 0, r12 = 0, r13 = 0, r14 = 0, r15 = 0, r24 = 0, hi5 = c->r_hi[5], hi6 = c->r_hi[6];
    float f0 = c->f[0], f1 = c->f[1];
    int fcc = c->fcc;
    if (!r1) goto edges;
    r10 = aspect_edge(ld32(c, 0x52AB50u)); f0 = ee_float(0); r9 = aspect_edge(ld32(c, 0x52AB54u)); r8 = ld32(c, 0x52AB58u); r7 = ld32(c, 0x52AB5Cu);
    for (;;) {
        r3 = ld32(c, r5);
        r1 = r10 < r3; r24 += r1;
        r1 = r3 < r9; r15 += r1;
        r2 = ld32(c, r5 + 4);
        r1 = r8 < r2; r14 += r1;
        r1 = r2 < r7; r13 += r1;
        r1 = (s32)r3 < 0x10001;
        if (!r1 || (s32)r3 < 0) goto hidden;
        r1 = (s32)r2 < 0x10001;
        if (!r1 || (s32)r2 < 0) goto hidden;
        r2 = ld32(c, r5 + 8);
        if ((s32)r2 < 0) goto hidden;
        f1 = ldf(c, r6);
        fcc = f1 < f0; r12 += fcc;
        r11++;
        r2 = (s64)(s32)r11 < n;
        r5 += 16; r6 += 4; hi6 = sx(r6);
        hi5 = sx(r5);
        if (!r2) break;
    }
edges:
    r1 = (s64)(s32)r24 < n; if (!r1) goto hidden;
    r1 = (s64)(s32)r15 < n; if (!r1) goto hidden;
    r1 = (s64)(s32)r14 < n; if (!r1) goto hidden;
    r1 = (s64)(s32)r13 < n; if (!r1) goto hidden;
    r2 = !r12 || (s64)(s32)r12 == n;
    goto done;
hidden:
    r2 = 0;
done:
    R(1) = r1; R(2) = r2; R(3) = r3; R(5) = r5; R(6) = r6; R(7) = r7; R(8) = r8; R(9) = r9; R(10) = r10;
    R(11) = r11; R(12) = r12; R(13) = r13; R(14) = r14; R(15) = r15; R(24) = r24;
    c->r_hi[5] = hi5; c->r_hi[6] = hi6; c->r_hi[7] = sx(r7);
    c->f[0] = f0; c->f[1] = f1; c->fcc = fcc;
}

/* 0x1D2F90(a0 n, a1 n vertex pointers, a2 n 16 B outputs, a3 n depths): project each vertex with native
 * 0x140F40 through the stack, then use 0x1D4C20 to determine triangle visibility. Stands call it per triangle
 * (0x1D1CB0). */
void native_001d2f90(EE *restrict c) {
    const u32 sp = R(29) - 176;
    const u64 a4 = ee_r64(c, 4), a6 = ee_r64(c, 6), a7 = ee_r64(c, 7);
    const u32 pts = R(5);
    R(2) = 0x3F800000u;
    memcpy(c->ram + sp + 172, &R(2), 4);
    R(1) = 0 < (s64)a4;
    if (R(1)) {
        u32 out = (u32)a6, depth = (u32)a7;
        for (u32 i = 1;; i++, out += 16, depth += 4) {
            const u32 p = ld32(c, pts + 4 * (i - 1));
            R(2) = p; R(4) = out; R(5) = sp + 160; R(6) = 1;
            float v = ldf(c, p); memcpy(c->ram + sp + 160, &v, 4);
            stf(c, sp + 164, ldf(c, p + 4));
            stf(c, sp + 168, c->f[0] = ldf(c, p + 8));
            native_00140f40(c);
            stf(c, depth, c->f[0]);
            R(2) = (s64)(s32)i < (s64)a4;
            if (!R(2)) break;
        }
    }
    ee_w64(c, 4, a4); ee_w64(c, 5, a6); ee_w64(c, 6, a7);
    native_001d4c20(c);
    static const int ext[] = {2, 3, 8, 9, 10, 11, 12, 13, 14, 15, 24, 31};
    for (unsigned k = 0; k < sizeof ext / sizeof *ext; k++) c->r_hi[ext[k]] = sx(c->r[ext[k]]);
}

#endif
