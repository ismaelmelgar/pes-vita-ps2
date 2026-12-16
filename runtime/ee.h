/* Emotion Engine state and semantics of instructions emitted by tools/recomp.py. */
#ifndef EE_H
#define EE_H
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

typedef struct EE {
    u32 r[32];          /* Bits 0..31; first 128 B of EE (reachable in Thumb-16) */
    u8 *ram;            /* 32 MB */
    u8 *spr;            /* scratchpad */
    float f[32], acc;
    int fcc;
    float q, vi;
    u32 clip;
    int acc_of;         /* COP1 ACC overflow; VU0 does not preserve it */
    float vf[32][4], vacc[4], vdummy[4]; /* All < 1020 B: a single vldr/vstr */
    u32 r_hi[32];       /* Bits 32..63 (64/128 bits only) */
    u64 r_qhi[32];      /* Bits 64..127 (128 bits only) */
    u64 hi, lo;
    u64 hi1, lo1;
    u32 cop0[32], pc;
    void (*trace)(struct EE *, u32);
    int host_io;
    u8 *io;
    u32 dma_spin;
    u8 *(*mmio)(struct EE *, u32); /* Live harness hardware registers; NULL in tests */
    void (*syscall)(struct EE *);  /* Live harness kernel calls; NULL in tests */
    u16 vu_int[16];
    u32 vu_status, vu_mac, vu_r, vu_p;
} EE;

void ee_trap(EE *restrict c, u32 pc) __attribute__((noreturn)); /* Defined by each program */

typedef void (*EEFn)(EE *restrict);
typedef struct { u32 addr; EEFn fn; } EEEntry;
typedef struct { const EEEntry *entries; u32 mask; u32 base; u32 end; } EEModTable;
#define EE_MAX_MODS 40

#ifdef __ELF__
#define EE_HOT __attribute__((section(".text.hot"), hot))
#else
#define EE_HOT
#endif

void ee_dispatch(EE *restrict c, u32 a) EE_HOT;
void ee_dispatch_ovl(EE *restrict c, u32 a) EE_HOT;
#ifdef EE_TRACE
#define EE_STEP(c, a) do { (c)->pc = (a); if ((c)->trace) (c)->trace(c, a); } while (0)
#else
#define EE_STEP(c, a) ((void)0)
#endif
/* Only the EE_HOST harness simulates DMA interrupts. Instrument wait instructions, never normal loads/stores. */
void ee_dma_fire(EE *restrict c) __attribute__((noinline, cold));
static inline void ee_dma_tick(EE *restrict c, u32 pc) {
#ifdef EE_HOST
    if (!c->host_io) return;
    if (pc == 0x144A90u || pc == 0x1391A0u) c->dma_spin = 0;
    if (__builtin_expect(++c->dma_spin > 400 && (pc == 0x1391C8u || (pc >= 0x144A90u && pc < 0x144B50u)), 0))
        ee_dma_fire(c);
#else
    (void)c; (void)pc;
#endif
}
static inline void ee_syscall(EE *restrict c, u32 pc) { if (c->syscall) c->syscall(c); else if (!c->host_io) ee_trap(c, pc); }

#define R(n) (c->r[n])
static inline u64 ee_r64(const EE *restrict c, int n) {
    return n ? ((u64)c->r[n] | ((u64)c->r_hi[n] << 32)) : 0ull;
}
static inline void ee_w64(EE *restrict c, int n, u64 v) {
    if (n) { c->r[n] = (u32)v; c->r_hi[n] = (u32)(v >> 32); }
}
static inline void ee_w32sx(EE *restrict c, int n, u32 v) {
    if (n) { c->r[n] = v; c->r_hi[n] = (u32)((s32)v >> 31); }
}

/* Fast path always inline (3 instructions); the cold hardware/alias path has one copy in ee_ptr_slow to avoid
 * bloating .text or evicting I-cache entries. */
u8 *ee_ptr_slow(EE *restrict c, u32 a) __attribute__((noinline)) EE_HOT;
static inline __attribute__((always_inline)) u8 *ee_ptr_r(EE *restrict c, u8 *ram, u32 a) {
#ifdef EE_HOST
    if (__builtin_expect(a < 0x2000000u, 1)) return ram + a;
    return ee_ptr_slow(c, a);
#else
    return (a >> 28) == 7 ? c->spr + (a & 0x3FFF) : ram + (a & 0x1FFFFFF);
#endif
}
static inline __attribute__((always_inline)) u8 *ee_ptr(EE *restrict c, u32 a) {
    return ee_ptr_r(c, c->ram, a);
}
#define LD(T, a) ({ T v_; memcpy(&v_, ee_ptr_r(c, ram, a), sizeof v_); v_; })
#define ST(T, a, x) do { T v_ = (T)(x); memcpy(ee_ptr_r(c, ram, a), &v_, sizeof v_); } while (0)
#define LD_RAM(T, a) ({ T v_; memcpy(&v_, ram + (u32)(a), sizeof v_); v_; })
#define ST_RAM(T, a, x) do { T v_ = (T)(x); memcpy(ram + (u32)(a), &v_, sizeof v_); } while (0)

/* Out-of-line helpers (one copy in dispatch.c) to reduce .text. */
void ee_unaligned32(EE *restrict c, int rt, u32 a, int left, int store, int need_hi);
void ee_unaligned64(EE *restrict c, int rt, u32 a, int left, int store, int src_wide);

/* One 128-bit transfer without requiring host-state alignment. ARMv7 emits vld1/vst1 instead of four loads and
 * four stores. */
static inline void ee_copy128(void *dst, const void *src) {
    typedef u8 Quad __attribute__((vector_size(16), aligned(1)));
    *(Quad *)dst = *(const Quad *)src;
}

static inline void ee_lq(EE *restrict c, u8 *ram, int rt, u32 a) {
    const u8 *p = ee_ptr_r(c, ram, a & ~15u);
    u32 lo, hi; u64 qhi;
    memcpy(&lo, p, 4); memcpy(&hi, p + 4, 4); memcpy(&qhi, p + 8, 8);
    if (rt) { c->r[rt] = lo; c->r_hi[rt] = hi; c->r_qhi[rt] = qhi; }
}
static inline void ee_sq(EE *restrict c, u8 *ram, int rt, u32 a, int wide64) {
    u8 *p = ee_ptr_r(c, ram, a & ~15u);
    u32 lo = rt ? c->r[rt] : 0u;
    u32 hi = rt ? (wide64 ? c->r_hi[rt] : (u32)((s32)lo >> 31)) : 0u;
    u64 qhi = rt ? c->r_qhi[rt] : 0ull;
    memcpy(p, &lo, 4); memcpy(p + 4, &hi, 4); memcpy(p + 8, &qhi, 8);
}
/* VU0 register transfers inline: out of line they cost a call and force callers to reload EE state (~570 sites). */
static inline void ee_qmfc2(EE *restrict c, int rt, int fs) {
    if (!rt) return;
    u32 w[4]; memcpy(w, c->vf[fs], 16);
    c->r[rt] = w[0]; c->r_hi[rt] = w[1];
    c->r_qhi[rt] = (u64)w[2] | ((u64)w[3] << 32);
}

static inline void ee_qmtc2(EE *restrict c, int fs, int rt, int wide64) {
    if (!fs) return;
    u32 lo = rt ? c->r[rt] : 0u;
    u32 hi = rt ? (wide64 ? c->r_hi[rt] : (u32)((s32)lo >> 31)) : 0u;
    u64 qhi = rt ? c->r_qhi[rt] : 0ull;
    u32 w[4] = { lo, hi, (u32)qhi, (u32)(qhi >> 32) };
    memcpy(c->vf[fs], w, 16);
}

static inline u32 ee_bits(float f) { u32 v; memcpy(&v, &f, 4); return v; }
static inline float ee_float(u32 v) { float f; memcpy(&f, &v, 4); return f; }

/* The EE FPU truncates and has no denormals: use the same host FPU mode. */
static inline void ee_fpu_mode(void) {
#if defined(__aarch64__)
    u64 v; __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    v |= (3u << 22) | (1u << 24); __asm__ volatile("msr fpcr, %0" : : "r"(v));
#elif defined(__arm__)
    u32 v; __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    v |= (3u << 22) | (1u << 24); __asm__ volatile("vmsr fpscr, %0" : : "r"(v));
#elif defined(__x86_64__)
    __builtin_ia32_ldmxcsr(__builtin_ia32_stmxcsr() | 0xE040u);
#else
#error "missing rounding mode for this architecture"
#endif
}

/* The EE multiplier can subtract 2^15 from the mantissa product. It affects the float only when discarded bits
 * are below 2^15. Then reconstruct bit 15 of its partial-product network; higher bits and the upper 32 bits of
 * each row do not contribute. */
static __attribute__((noinline)) u32 ee_mul_carry(u32 a, u32 b) {
    if (!(a & 0x7FFFu)) {
        unsigned digit = (b >> 13) & 7;
        u32 loss = (b & 0x2AAu) || (!!(b & 0x800u) != (digit >= 4 && digit <= 6));
        return ((a * b) ^ (loss << 15)) & 32768u;
    }
    u32 row[8];
#define EE_ROW(j) do { \
        unsigned digit = ((b << 1) >> (2 * (j))) & 7; \
        int factor = (int)((digit + 1) >> 1) - (digit >= 4 ? 4 : 0); \
        row[j] = (a * (u32)factor - (factor < 0)) << (2 * (j)); \
    } while (0)
    EE_ROW(0); EE_ROW(1); EE_ROW(2); EE_ROW(3);
    EE_ROW(4); EE_ROW(5); EE_ROW(6); EE_ROW(7);
#undef EE_ROW
    u32 sum[6], carry[6];
#define EE_GATE(j, x, y, z) do { \
        sum[j] = (x) ^ (y) ^ (z); \
        carry[j] = (((x) & (y)) | ((x) & (z)) | ((y) & (z))) << 1; \
    } while (0)
    EE_GATE(0, row[1], row[2], row[3]);
    EE_GATE(1, row[4] & ~2047u, row[5] & ~4095u, row[6]);
    unsigned n6 = (b >> 11) & 7;
    carry[1] |= (n6 >= 4 && n6 <= 6 ? 4096u : 0) | (row[5] & 2048u);
    EE_GATE(2, row[0], sum[0], carry[0]);
    unsigned n5 = (b >> 9) & 7;
    row[7] |= (row[5] & 1024u) + (n5 >= 4 && n5 <= 6 ? 1024u : 0);
    EE_GATE(3, row[7], sum[1], carry[1]);
    EE_GATE(4, carry[2], sum[3], carry[3]);
    EE_GATE(5, sum[2], sum[4], carry[4]);
#undef EE_GATE
    unsigned digit = (b >> 13) & 7;
    return (sum[5] ^ (carry[5] + (digit >= 4 && digit <= 6 ? 16384u : 0))) & 32768u;
}

static __attribute__((noinline)) u64 ee_mul_slow(float a, float b) {
    u32 x = ee_bits(a), y = ee_bits(b), sign = (x ^ y) & 0x80000000u;
    int ex = (x >> 23) & 255, ey = (y >> 23) & 255;
    if (!ex || !ey) return sign;
    u32 mx = (x & 0x7FFFFFu) | 0x800000u, my = (y & 0x7FFFFFu) | 0x800000u;
    u64 product = (u64)mx * my;
    if (__builtin_expect(((u32)product & 0x7FFFFFu) < 32768u, 0))
        product -= (ee_mul_carry(mx, my) ^ (u32)product) & 32768u;
    u32 m = product >> 23;
    int e = ex + ey - 127;
    if (m >= 0x1000000u) { m >>= 1; ++e; }
    if (e > 255) return 0x100000000ull | sign | 0x7FFFFFFFu;
    if (e < 1) return sign;
    return sign | ((u32)e << 23) | (m & 0x7FFFFFu);
}

/* VFP already computes all retained bits when the remainder is >= 2^15. A 32-bit MUL suffices to check that
 * remainder. */
static inline __attribute__((always_inline)) u64 ee_mul_result(float a, float b) {
#ifdef EE_FAST_FPU
    return ee_bits(a * b);
#else
    u32 result = ee_bits(a * b);
    u32 magnitude = result & 0x7FFFFFFFu;
    if (__builtin_expect(magnitude - 0x800000u < 0x7E800000u, 1) &&
        __builtin_expect(((ee_bits(a) * ee_bits(b)) & 0x7FFFFFu) >= 32768u, 1))
        return result;
    return ee_mul_slow(a, b);
#endif
}
static inline __attribute__((always_inline)) float ee_mul(float a, float b) { return ee_float((u32)ee_mul_result(a, b)); }

/* High bits: overflow. The normal path uses VFP with the smaller operand's bits cut as on the EE; exponent 255
 * requires integers. */
static inline __attribute__((always_inline)) u64 ee_add_result(float a, float b) {
#ifdef EE_FAST_FPU
    return ee_bits(a + b);
#else
    u32 x = ee_bits(a), y = ee_bits(b);
    int ex = (x >> 23) & 255, ey = (y >> 23) & 255;
    if (!ex) x &= 0x80000000u;
    if (!ey) y &= 0x80000000u;
    if (!ex || !ey) {
        if (!ex && !ey) return x & y;
        return ex ? x : y;
    }
    int d = ex - ey;
    if (d >= 25) return x;
    if (d <= -25) return y;
    if (d > 0) y &= ~((1u << (d - 1)) - 1);
    if (d < 0) x &= ~((1u << (-d - 1)) - 1);
    if (__builtin_expect(ex < 254 && ey < 254, 1))
        return ee_bits(ee_float(x) + ee_float(y));
    if (d < 0) { u32 t = x; x = y; y = t; ex = ey; d = -d; }
    s32 mx = (s32)((x & 0x7FFFFFu) | 0x800000u) * (x >> 31 ? -64 : 64);
    s32 my = (s32)((y & 0x7FFFFFu) | 0x800000u) * (y >> 31 ? -64 : 64);
    s32 m = mx + (my >> d);
    if (!m) return 0;
    u32 sign = m < 0 ? 0x80000000u : 0, mag = m < 0 ? (u32)-m : (u32)m;
    int n = 32 - __builtin_clz(mag), e = ex + n - 30;
    if (e > 255) return 0x100000000ull | sign | 0x7FFFFFFFu;
    if (e < 1) return sign;
    mag = n > 24 ? mag >> (n - 24) : mag << (24 - n);
    return sign | ((u32)e << 23) | (mag & 0x7FFFFFu);
#endif
}
static inline __attribute__((always_inline)) float ee_add(float a, float b) { return ee_float((u32)ee_add_result(a, b)); }
static inline __attribute__((always_inline)) float ee_sub(float a, float b) { return ee_add(a, ee_float(ee_bits(b) ^ 0x80000000u)); }

static inline __attribute__((always_inline)) u64 ee_mac_result(float acc, int overflow, float a, float b, int sub) {
#ifdef EE_FAST_FPU
    (void)overflow; return ee_bits(sub ? acc - a * b : acc + a * b);
#else
    u64 p = ee_mul_result(a, b);
    if (p >> 32) return p ^ (sub ? 0x80000000u : 0);
    if (overflow) return 0x100000000ull | ee_bits(acc);
    return ee_add_result(acc, ee_float((u32)p ^ (sub ? 0x80000000u : 0)));
#endif
}
static inline __attribute__((always_inline)) float ee_mac(float acc, float a, float b, int sub) {
    return ee_float((u32)ee_mac_result(acc, 0, a, b, sub));
}
static inline float ee_acc_set(EE *c, u64 result) {
    c->acc_of = result >> 32;
    return c->acc = ee_float((u32)result);
}

/* EE radix-2 SRT recurrence. Share the approximate carry-save remainder selector for division and square root:
 * the final digit may differ from IEEE truncation even for normal inputs. */
static __attribute__((noinline)) u32 ee_srt(u32 a, u32 b, int root) {
    unsigned ea = (a >> 23) & 255, eb = (b >> 23) & 255;
    u32 sign = (a ^ b) & 0x80000000u;
    if (root) { if (!ea) return 0; }
    else {
        if (!eb) return sign | 0x7FFFFFFFu;
        if (!ea) return sign;
    }
    u32 residue = ((a & 0x7FFFFFu) | 0x800000u) << (root ? 1 : 2);
    if (root && !(a & 0x800000u)) residue <<= 1;
    u32 carry = 0, quotient = 0, divisor = ((b & 0x7FFFFFu) | 0x800000u) << 2;
    int digit = 1;
    for (unsigned i = 0; i != 25; ++i) {
        u32 trial = root ? quotient + (u32)digit * (1u << (24 - i)) : divisor;
        quotient = root ? quotient + (u32)digit * (1u << (25 - i))
                        : 2 * quotient + (u32)digit;
        u32 adjustment = digit > 0 ? ~trial : digit < 0 ? trial : 0;
        carry += digit > 0;
        u32 next_residue = residue ^ carry ^ adjustment;
        u32 next_carry = ((residue & carry) | (residue & adjustment) | (carry & adjustment)) << 1;
        u32 estimate_s = digit ? next_residue : residue;
        u32 estimate_c = digit ? next_carry : carry;
        s32 estimate = (s32)(((estimate_s & 0xFF000000u) + estimate_c) | (estimate_s & 0xFFFFFFu));
        digit = estimate >= 0x800000 ? 1 : estimate < -0x1000000 ? -1 : 0;
        residue = next_residue << 1;
        carry = next_carry << 1;
    }
    if (root) return (((ea + 127) >> 1) << 23) | ((quotient >> 2) & 0x7FFFFFu);
    int exponent = (int)ea - (int)eb + 126;
    if (quotient >= 0x1000000u) { ++exponent; quotient >>= 1; }
    if (exponent > 255) return sign | 0x7FFFFFFFu;
    if (exponent < 1) return sign;
    return sign | ((u32)exponent << 23) | (quotient & 0x7FFFFFu);
}
/* EE_FAST_FPU allows building units validated with tolerance (e.g. the isolated ball test). Do not use it for
 * full frames: it reintroduces differences and does not preserve ACC overflow. */
#ifdef EE_FAST_FPU
static inline float ee_div(float a, float b) {
    if ((ee_bits(b) & 0x7F800000u) == 0) return ee_float(((ee_bits(a) ^ ee_bits(b)) & 0x80000000u) | 0x7F7FFFFFu);
    return a / b;
}
static inline float ee_sqrt(float a) { return sqrtf(fabsf(a)); }
#else
static inline float ee_div(float a, float b) { return ee_float(ee_srt(ee_bits(a), ee_bits(b), 0)); }
static inline float ee_sqrt(float a) { return ee_float(ee_srt(ee_bits(a), 0, 1)); }
#endif
static inline float ee_max(float a, float b) { return a > b ? a : b; }
static inline float ee_min(float a, float b) { return a < b ? a : b; }
static inline s32 ee_ftoi(float a) {
    if ((ee_bits(a) & 0x7F800000u) >= 0x4F000000u) return ee_bits(a) >> 31 ? INT32_MIN : INT32_MAX;
    return (s32)a;
}

static inline void ee_mult(EE *restrict c, int rd, u32 a, u32 b, int uns, int need_hi) {
    u64 p = uns ? (u64)a * b : (u64)((s64)(s32)a * (s32)b);
    c->lo = (s64)(s32)p; c->hi = (s64)(s32)(p >> 32);
    if (rd) { c->r[rd] = (u32)p; if (need_hi) c->r_hi[rd] = (u32)((s32)p >> 31); }
}
static inline void ee_madd(EE *restrict c, int rd, u32 a, u32 b, int uns, int need_hi) {
    u64 p = uns ? (u64)a * b : (u64)((s64)(s32)a * (s32)b);
    p += (c->hi << 32) | (u32)c->lo;
    c->lo = (s64)(s32)p; c->hi = (s64)(s32)(p >> 32);
    if (rd) { c->r[rd] = (u32)p; if (need_hi) c->r_hi[rd] = (u32)((s32)p >> 31); }
}
void ee_div32(EE *restrict c, u32 x, u32 y, int uns);

/* Read complete operands before writing: rd may alias rs or rt. */
static inline void ee_mult1(EE *restrict c, int rd, u32 a, u32 b, int uns, int need_hi) {
    u64 hi = c->hi, lo = c->lo;
    ee_mult(c, rd, a, b, uns, need_hi);
    c->hi1 = c->hi; c->lo1 = c->lo;
    c->hi = hi; c->lo = lo;
}
static inline void ee_madd1(EE *restrict c, int rd, u32 a, u32 b, int uns, int need_hi) {
    u64 hi = c->hi, lo = c->lo;
    c->hi = c->hi1; c->lo = c->lo1;
    ee_madd(c, rd, a, b, uns, need_hi);
    c->hi1 = c->hi; c->lo1 = c->lo;
    c->hi = hi; c->lo = lo;
}
void ee_mmi(EE *restrict c, int rd, int rs, int rt, int fn, int sa, int rs_wide, int rt_wide);
static inline void ee_clip(EE *restrict c, int fs, int ft) {
    float w = fabsf(c->vf[ft][3]);
    u32 flags = 0;
    for (int k = 0; k < 3; k++) {
        if (c->vf[fs][k] > w) flags |= 1u << (2 * k);
        if (c->vf[fs][k] < -w) flags |= 2u << (2 * k);
    }
    c->clip = ((c->clip << 6) | flags) & 0xFFFFFFu;
}

#define OP_ADD(a, b, acc) ee_add(a, b)
#define OP_SUB(a, b, acc) ee_sub(a, b)
#define OP_MUL(a, b, acc) ee_mul(a, b)
#define OP_MADD(a, b, acc) ee_mac(acc, a, b, 0)
#define OP_MSUB(a, b, acc) ee_mac(acc, a, b, 1)
#define OP_MAX(a, b, acc) ee_max(a, b)
#define OP_MINI(a, b, acc) ee_min(a, b)
/* dest: x=8, y=4, z=2, w=1. Copy operands because the destination may be one of them. */
/* Constant masks: do not compute inactive lanes or leave loops to the optimizer (-O2 on ARMv7 does not unroll
 * them). Read all active lanes first, then write, even if d aliases an operand. */
#define V_EACH(d, dest, expr) do { float t_[4]; \
    { const int i = 0; if ((dest) & 8) t_[i] = (expr); } \
    { const int i = 1; if ((dest) & 4) t_[i] = (expr); } \
    { const int i = 2; if ((dest) & 2) t_[i] = (expr); } \
    { const int i = 3; if ((dest) & 1) t_[i] = (expr); } \
    if ((dest) & 8) (d)[0] = t_[0]; \
    if ((dest) & 4) (d)[1] = t_[1]; \
    if ((dest) & 2) (d)[2] = t_[2]; \
    if ((dest) & 1) (d)[3] = t_[3]; } while (0)
#define V_BC_S(op, d, dest, fs, b) do { float b_ = (b); V_EACH(d, dest, OP_##op(c->vf[fs][i], b_, c->vacc[i])); } while (0)
#define V_FULL_S(op, d, dest, fs, ft) V_EACH(d, dest, OP_##op(c->vf[fs][i], c->vf[ft][i], c->vacc[i]))
#define V_MOVE_S(d, dest, fs) V_EACH(d, dest, c->vf[fs][i])
#define V_MR32_S(d, dest, fs) V_EACH(d, dest, c->vf[fs][(i + 1) & 3])
#define V_ITOF_S(d, dest, fs, n) V_EACH(d, dest, (float)(s32)ee_bits(c->vf[fs][i]) / (float)(1 << (n)))
#define V_FTOI_S(d, dest, fs, n) V_EACH(d, dest, ee_float((u32)ee_ftoi(c->vf[fs][i] * (float)(1 << (n)))))
#if defined(EE_FAST_FPU) && defined(__ARM_NEON)
/* Fast FPU: NEON with two or more lanes; for one lane, scalar is already shortest. Same rounding (nearest,
 * unfused VMLA), except ARMv7 NEON flushes subnormals like the EE and NaN FTOI yields 0. Compute all four
 * lanes and write only dest lanes. */
#include <arm_neon.h>
#define V_MULTI(dest) ((dest) & ((dest) - 1))
static inline __attribute__((always_inline)) void v_store(float *d, int dest, float32x4_t v) {
    if (dest == 15) { vst1q_f32(d, v); return; }
    if ((dest & 12) == 12) vst1_f32(d, vget_low_f32(v));
    else { if (dest & 8) vst1q_lane_f32(d, v, 0); if (dest & 4) vst1q_lane_f32(d + 1, v, 1); }
    if ((dest & 3) == 3) vst1_f32(d + 2, vget_high_f32(v));
    else { if (dest & 2) vst1q_lane_f32(d + 2, v, 2); if (dest & 1) vst1q_lane_f32(d + 3, v, 3); }
}
#define N_ADD(a, b, acc) vaddq_f32(a, b)
#define N_SUB(a, b, acc) vsubq_f32(a, b)
#define N_MUL(a, b, acc) vmulq_f32(a, b)
#define N_MADD(a, b, acc) vmlaq_f32(acc, a, b)
#define N_MSUB(a, b, acc) vmlsq_f32(acc, a, b)
#define N_MAX(a, b, acc) vbslq_f32(vcgtq_f32(a, b), a, b)   /* As with ee_max, including ±0 */
#define N_MINI(a, b, acc) vbslq_f32(vcltq_f32(a, b), a, b)
#define V_NEON(dest, d, vec, scalar) do { if (V_MULTI(dest)) v_store(d, dest, vec); else scalar; } while (0)
#define V_BC(op, d, dest, fs, b) V_NEON(dest, d, N_##op(vld1q_f32(c->vf[fs]), vdupq_n_f32(b), vld1q_f32(c->vacc)), V_BC_S(op, d, dest, fs, b))
#define V_FULL(op, d, dest, fs, ft) V_NEON(dest, d, N_##op(vld1q_f32(c->vf[fs]), vld1q_f32(c->vf[ft]), vld1q_f32(c->vacc)), V_FULL_S(op, d, dest, fs, ft))
#define V_MOVE(d, dest, fs) V_NEON(dest, d, vld1q_f32(c->vf[fs]), V_MOVE_S(d, dest, fs))
#define V_MR32(d, dest, fs) V_NEON(dest, d, ({ float32x4_t v_ = vld1q_f32(c->vf[fs]); vextq_f32(v_, v_, 1); }), V_MR32_S(d, dest, fs))
#define V_ITOF(d, dest, fs, n) V_NEON(dest, d, ({ int32x4_t v_ = vreinterpretq_s32_f32(vld1q_f32(c->vf[fs])); \
    (n) ? vcvtq_n_f32_s32(v_, (n) ? (n) : 1) : vcvtq_f32_s32(v_); }), V_ITOF_S(d, dest, fs, n))
#define V_FTOI(d, dest, fs, n) V_NEON(dest, d, ({ float32x4_t v_ = vld1q_f32(c->vf[fs]); \
    vreinterpretq_f32_s32((n) ? vcvtq_n_s32_f32(v_, (n) ? (n) : 1) : vcvtq_s32_f32(v_)); }), V_FTOI_S(d, dest, fs, n))
#else
#define V_BC V_BC_S
#define V_FULL V_FULL_S
#define V_MOVE V_MOVE_S
#define V_MR32 V_MR32_S
#define V_ITOF V_ITOF_S
#define V_FTOI V_FTOI_S
#endif
#define V_OPMULA(fs, ft) V_EACH(c->vacc, 14, i < 3 ? ee_mul(c->vf[fs][(i + 1) % 3], c->vf[ft][(i + 2) % 3]) : 0)
#define V_OPMSUB(d, fs, ft) V_EACH(d, 14, i < 3 ? ee_mac(c->vacc[i], c->vf[fs][(i + 1) % 3], c->vf[ft][(i + 2) % 3], 1) : 0)
#endif
