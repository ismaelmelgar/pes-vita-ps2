/* PES5-only natives of the match step (profile natives_step, pes5live and pes5boot, with EE_FAST_FPU; tools/live.py and
 * tools/boot.py hook them). The fast-forward of the match transitions (the black fade before a corner, 0xA22A00) runs
 * hundreds of game steps in a few frames; about a third of each step is the ball's collision test against the goal quads.
 *
 * 0x186990(quad): one quad of the goal collision lists (s16 x,y,z of v0 v1 v2, v0' for its second triangle, normal in 1/4096
 * at +24) against the ball's segment (start 0x4E16C0, direction 0x4E16D0, unit direction 0x4E1698, all set by 0x186700).
 * Back-facing quads miss; each triangle is a Moller-Trumbore test (0x12ABD0 with the vector helpers 0x103E10 sub,
 * 0x103C50 cross, 0x103C70 dot). On a hit within the segment it writes the point (0x4E1684) and the bounced direction
 * (0x4E1690) and returns 1, else 0. The operations are the translated code's, in its order and grouping, so with the fast
 * FPU the floats are the same; the stack temporaries are not written (nothing reads them after the return).
 *
 * BOOT_NATIVE_CHECK=1 or LIVE_NATIVE_CHECK=1 on the Mac: every call also runs the translated code and stops on any
 * difference in r2 or in the written globals. */
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "ee.h"
#ifndef __vita__
#include <stdio.h>
#endif

int native_step_translated;   /* the hook runs the translated body while set (the check) */
int ee_native_translated;     /* pes6-vita native.h's EE_NATIVE flag; its definition lives in native_load.c, which PES5 does not link */
void f_00186990(EE *restrict c);

#define G 0x4E0000u
static inline float ldf(const u8 *ram, u32 a) { float f; memcpy(&f, ram + a, 4); return f; }
static inline void stf(u8 *ram, u32 a, float f) { memcpy(ram + a, &f, 4); }
static inline float s16f(const u8 *ram, u32 a) { s16 v; memcpy(&v, ram + a, 2); return (float)v; }

typedef struct { float x, y, z; } V3;
static inline V3 sub3(V3 a, V3 b) { return (V3){a.x - b.x, a.y - b.y, a.z - b.z}; }
/* VOPMULA/VOPMSUB: a.yzx * b.zxy - b.yzx * a.zxy */
static inline V3 cross3(V3 a, V3 b) { return (V3){a.y * b.z - b.y * a.z, a.z * b.x - b.z * a.x, a.x * b.y - b.x * a.y}; }
/* 0x103C70: VMUL then x += y, x += z */
static inline float dot3(V3 a, V3 b) { float x = a.x * b.x, y = a.y * b.y, z = a.z * b.z; return (x + y) + z; }

/* 0x12ABD0 for the ball's segment: 1 and u, v, t when it crosses the triangle with t >= 0 */
static int triangle(V3 orig, V3 dir, V3 v0, V3 v1, V3 v2, float *u, float *v, float *t) {
    V3 e1 = sub3(v1, v0), e2 = sub3(v2, v0), p = cross3(dir, e2);
    float det = dot3(e1, p), mag;
    u32 bits;
    memcpy(&bits, &det, 4);
    bits &= 0x7FFFFFFFu;
    memcpy(&mag, &bits, 4);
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

typedef struct { int hit; float out[6]; } QuadResult;

static QuadResult quad(const u8 *ram, u32 q) {
    QuadResult r = {0};
    V3 n = {s16f(ram, q + 24) / 4096.0f, s16f(ram, q + 26) / 4096.0f, s16f(ram, q + 28) / 4096.0f};
    V3 d = {ldf(ram, G + 5772), ldf(ram, G + 5776), ldf(ram, G + 5780)};
    float acc = d.y * n.y;
    acc = acc + d.x * n.x;
    if (!(acc + d.z * n.z <= 0.0f)) return r;
    V3 orig = {ldf(ram, G + 5824), ldf(ram, G + 5828), ldf(ram, G + 5832)};
    V3 dir = {ldf(ram, G + 5840), ldf(ram, G + 5844), ldf(ram, G + 5848)};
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
    float bx = -1.0f * ldf(ram, G + 5784), by = -1.0f * ldf(ram, G + 5788), bz = -1.0f * ldf(ram, G + 5792);
    float k = by * n.y;
    k = k + bx * n.x;
    k = (k + bz * n.z) * 2.0f;
    r.out[3] = n.x * k - bx;
    r.out[4] = n.y * k - by;
    r.out[5] = n.z * k - bz;
    return r;
}

static void apply(EE *restrict c, QuadResult r) {
    if (r.hit) for (int i = 0; i < 6; i++) stf(c->ram, G + 5796 + 4 * i, r.out[i]);
    ee_w32sx(c, 2, (u32)r.hit);
}

#ifndef __vita__
/* The check's synthetic battery: random segments against random quads in the quad's own slot (the games rarely hit), native
 * and translated from the same RAM; the globals and the quad are restored afterwards. */
static void battery(EE *restrict c) {
    u8 *ram = c->ram, saved_g[112], saved_q[30];
    u32 q = R(4), sp = R(29), hits = 0;
    memcpy(saved_g, ram + G + 5760, sizeof saved_g);
    memcpy(saved_q, ram + q, sizeof saved_q);
    unsigned seed = 12345;
    for (int n = 0; n < 200000; n++) {
        float f[9];
        for (int i = 0; i < 9; i++) seed = seed * 1103515245u + 12345u, f[i] = (float)((int)(seed >> 8) % 2001 - 1000);
        V3 o = {f[0], f[1], f[2]}, d = {f[3] - f[0], f[4] - f[1], f[5] - f[2]};
        float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        float in[] = {o.x, o.y, o.z, d.x, d.y, d.z, d.x / len, d.y / len, d.z / len};
        for (int i = 0; i < 3; i++) stf(ram, G + 5760 + 4 * i, in[i]), stf(ram, G + 5772 + 4 * i, in[3 + i]),
            stf(ram, G + 5784 + 4 * i, in[6 + i]), stf(ram, G + 5824 + 4 * i, in[i]), stf(ram, G + 5840 + 4 * i, in[3 + i]);
        stf(ram, G + 5836, 1.0f), stf(ram, G + 5852, 1.0f);
        s16 v[15];   /* a quad near the segment's middle, sometimes degenerate */
        for (int i = 0; i < 12; i++) seed = seed * 1103515245u + 12345u,
            v[i] = (s16)((int)(o.x * (i % 3 == 0) + o.y * (i % 3 == 1) + o.z * (i % 3 == 2)) + (int)((&d.x)[i % 3] / 2) + (int)(seed >> 8) % 801 - 400);
        if (n % 97 == 0) memcpy(v + 9, v, 6);
        for (int i = 12; i < 15; i++) seed = seed * 1103515245u + 12345u, v[i] = (s16)((int)(seed >> 8) % 8193 - 4096);
        memcpy(ram + q, v, 30);
        QuadResult r = quad(ram, q);
        native_step_translated = 1;
        f_00186990(c);
        native_step_translated = 0;
        int bad = R(2) != (u32)r.hit;
        for (int i = 0; r.hit && i < 6; i++) bad |= memcmp(ram + G + 5796 + 4 * i, &r.out[i], 4) != 0;
        if (bad) { fprintf(stderr, "native 0x186990 differs in the battery, case %d (hit %d)\n", n, r.hit); exit(1); }
        hits += (u32)r.hit;
        R(4) = q, R(29) = sp;
    }
    memcpy(ram + G + 5760, saved_g, sizeof saved_g);
    memcpy(ram + q, saved_q, sizeof saved_q);
    printf("native 0x186990: battery of 200000 random quads equal, %u hits\n", hits);
}
#endif

void native_00186990(EE *restrict c) {
#ifndef __vita__
    static int check = -1;
    if (check < 0) check = getenv("BOOT_NATIVE_CHECK") || getenv("LIVE_NATIVE_CHECK");
    if (check == 1) check = 2, battery(c);
#endif
    QuadResult r = quad(c->ram, R(4));
#ifndef __vita__
    if (check) {
        static unsigned long calls, hits;
        u32 q = R(4);
        native_step_translated = 1;
        f_00186990(c);
        native_step_translated = 0;
        int bad = R(2) != (u32)r.hit;
        for (int i = 0; r.hit && i < 6; i++) bad |= ldf(c->ram, G + 5796 + 4 * i) != r.out[i];
        if (bad) { fprintf(stderr, "native 0x186990 differs: quad %08x, r2 %u native %d (call %lu)\n", q, R(2), r.hit, calls); exit(1); }
        calls++, hits += (unsigned long)r.hit;
        if (!(calls & (calls - 1)) && calls >= 1024) printf("native 0x186990: %lu calls equal, %lu hits\n", calls, hits);
        return;
    }
#endif
    apply(c, r);
}

/* qsort's byte-swap loops (profile swap_loops, tools/boot.py swap_hooks): called before a loop that swaps N bytes between A and
 * B one at a time (always at least once). When N > 1 and both ranges are in RAM without overlapping, the first N - 1 bytes
 * are swapped at once and the registers left as after N - 1 iterations (pointers' low halves, count 1); the translated loop
 * then runs its last iteration, which writes every other register it touches. Otherwise nothing changes.
 * BOOT_NATIVE_CHECK=1 or LIVE_NATIVE_CHECK=1 on the Mac: a battery of random ranges against the byte loop first, then counts. */
static int swap_fits(u32 a, u32 b, u64 n) {
    return n > 1 && n <= 0x2000000u && a < 0x2000000u && b < 0x2000000u && n <= 0x2000000u - a && n <= 0x2000000u - b
        && (a + n <= b || b + n <= a);
}
static void swap_bulk(u8 *ram, u32 a, u32 b, u32 n) {
    u8 t[256];
    while (n) {
        u32 k = n < sizeof t ? n : (u32)sizeof t;
        memcpy(t, ram + a, k); memcpy(ram + a, ram + b, k); memcpy(ram + b, t, k);
        a += k, b += k, n -= k;
    }
}
#ifndef __vita__
static void swap_battery(void) {
    static u8 ref[4096], got[4096];
    unsigned seed = 777, done = 0;
    for (int i = 0; i < 100000; i++) {
        for (u32 j = 0; j < sizeof ref; j++) seed = seed * 1103515245u + 12345u, ref[j] = got[j] = (u8)(seed >> 16);
        seed = seed * 1103515245u + 12345u; u32 a = seed % 2048;
        seed = seed * 1103515245u + 12345u; u32 b = seed % 2048;
        seed = seed * 1103515245u + 12345u; u32 n = 1 + seed % 600;
        if (a + n > sizeof ref || b + n > sizeof ref) continue;
        for (u32 j = 0; j < n; j++) { u8 x = ref[a + j]; ref[a + j] = ref[b + j]; ref[b + j] = x; }   /* the translated loop */
        if (swap_fits(a, b, n)) swap_bulk(got, a, b, n - 1), done++;
        else n = 0;
        for (u32 j = n ? n - 1 : 0; j < n; j++) { u8 x = got[a + j]; got[a + j] = got[b + j]; got[b + j] = x; }
        if (!n) memcpy(got, ref, sizeof ref);
        if (memcmp(ref, got, sizeof ref)) { fprintf(stderr, "native_swap_head differs in the battery, case %d\n", i); exit(1); }
    }
    printf("native_swap_head: battery of random ranges equal, %u bulk swaps\n", done);
}
#endif

void native_swap_head(EE *restrict c, int ra, int rb, int rn) {
    u32 a = R(ra), b = R(rb);
    u64 n = ee_r64(c, rn);
#ifndef __vita__
    static int check = -1;
    static unsigned long calls, bulk;
    if (check < 0) check = getenv("BOOT_NATIVE_CHECK") || getenv("LIVE_NATIVE_CHECK");
    if (check == 1) check = 2, swap_battery();
    calls++;
#endif
    if ((s64)n <= 1 || !swap_fits(a, b, n)) return;
    swap_bulk(c->ram, a, b, (u32)n - 1);
    R(ra) = a + (u32)n - 1;
    R(rb) = b + (u32)n - 1;
    ee_w64(c, rn, 1);
#ifndef __vita__
    if (check && !(++bulk & (bulk - 1)) && bulk >= 1024) printf("native_swap_head: %lu bulk of %lu calls\n", bulk, calls);
#endif
}

/* natives_inline (tools/boot.py inline_natives, build/.../native_inline.c): a root and its listed translated callees as one
 * function. native_inline_translated runs the translated root instead (the check, and EE_NO_NATIVE builds drop the hook).
 * BOOT_NATIVE_CHECK=1 or LIVE_NATIVE_CHECK=1 on the Mac: every NATIVE_INLINE_EVERY-th call (default 16) runs both from the
 * same EE registers, RAM and scratchpad and stops on the first byte that differs; the translated result is kept. Only for roots
 * that touch no hardware registers (mmio would run twice). With split enabled the check is skipped: its whole-RAM snapshot would
 * race the other drawing thread; use split=0 for this check and compare final RAM/images for split=1. */
int native_inline_translated;
#ifndef __vita__
int split_enabled(void);
int native_inline_check(EE *c, u32 address, void (*fast)(EE *restrict), void (*slow)(EE *restrict)) {
    static int check = -1, busy;
    static unsigned every;
    static unsigned long calls, checked;
    static u8 *ram0, *ram1, spr0[0x4000], spr1[0x4000];
    static EE ee0, ee1;
    /* A whole-RAM comparison is meaningless while the split worker writes it, and the saved state itself would be shared
     * by both threads. Run these checks with split=0; the split=1 validation is the usual final RAM/image comparison. */
    if (split_enabled()) return 0;
    if (check < 0) {
        check = getenv("BOOT_NATIVE_CHECK") || getenv("LIVE_NATIVE_CHECK");
        every = getenv("NATIVE_INLINE_EVERY") ? (unsigned)atoi(getenv("NATIVE_INLINE_EVERY")) : 16;
        if (!every) every = 1;
        if (check && (!(ram0 = malloc(32u << 20)) || !(ram1 = malloc(32u << 20)))) { fputs("native_inline_check: no memory\n", stderr); exit(1); }
    }
    if (!check || busy || calls++ % every) return 0;
    busy = 1;
    ee0 = *c; memcpy(ram0, c->ram, 32u << 20); memcpy(spr0, c->spr, sizeof spr0);
    fast(c);
    ee1 = *c; memcpy(ram1, c->ram, 32u << 20); memcpy(spr1, c->spr, sizeof spr1);
    *c = ee0; memcpy(c->ram, ram0, 32u << 20); memcpy(c->spr, spr0, sizeof spr0);
    native_inline_translated = 1;
    slow(c);
    native_inline_translated = 0;
    const u8 *a = (const u8 *)&ee1, *b = (const u8 *)c;
    for (size_t i = 0; i < sizeof *c; i++)
        if (a[i] != b[i]) { fprintf(stderr, "native_inline 0x%x differs: EE byte %zu (call %lu)\n", address, i, calls); exit(1); }
    if (memcmp(ram1, c->ram, 32u << 20)) {
        size_t i = 0;
        while (ram1[i] == c->ram[i]) i++;
        fprintf(stderr, "native_inline 0x%x differs: RAM 0x%zx (call %lu)\n", address, i, calls); exit(1);
    }
    if (memcmp(spr1, c->spr, sizeof spr1)) {
        size_t i = 0;
        while (spr1[i] == c->spr[i]) i++;
        fprintf(stderr, "native_inline 0x%x differs: scratchpad 0x%zx (call %lu)\n", address, i, calls); exit(1);
    }
    if (!(++checked & (checked - 1)) && checked >= 64) printf("native_inline: %lu checked calls identical (0x%x)\n", checked, address);
    busy = 0;
    return 1;
}
#endif
