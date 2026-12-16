/* Integer match-logic natives (NATIVE_INT table in tools/live.py). No floating point: same result with the
 * Mac's exact FPU and Vita's fast FPU, so used on both (EE_NO_NATIVE disables them). Leave EE RAM/registers as
 * translated code does, including temporaries from the last call. 0xC12FD0 traverses match events (4-byte
 * entries from 0xCBFAA0: 16-bit index, type and player), calling a predicate for each entry. Statistics
 * (0x2C4C20 and neighbors, from 0x2BD8C0) call it again per event found, so cost grows quadratically with
 * event count: these are second-half logic spikes. For the three spike predicates, scan without touching the
 * EE, then repeat calls that leave registers with their full state; for others or mismatches, use ee_dispatch
 * entry by entry as in the original. */
#include "native.h"
#ifndef EE_NO_NATIVE

static inline u32 sx(u32 v) { return (u32)((s32)v >> 31); }
#define SAVE(n) u32 s##n = R(n), h##n = c->r_hi[n]
#define RESTORE(n) (R(n) = s##n, c->r_hi[n] = h##n)

/* game module helpers: entry a0 type (0xC132C0), player (0xC132B0) and roster record (0xC13280). */
static inline void type_of(EE *restrict c, u8 *ram) { ee_w32sx(c, 2, LD(u8, R(4) + 2)); }
static inline void player_of(EE *restrict c, u8 *ram) { ee_w32sx(c, 2, LD(u8, R(4) + 3)); }
static inline void record_of(EE *restrict c, u8 *ram) {
    R(2) = 0xFFFFFFFFu;
    if (ee_r64(c, 4) == ~0ull) R(2) = 0;
    else R(3) = LD(u16, R(4)), R(2) = 0xCBFAA0u + R(3) + 20000u;
    c->r_hi[2] = sx(R(2)); c->r_hi[3] = sx(R(3));
}

/* 0x2BE980: selected-player event (type 29, or 7 and 8 with roster bit 4). sp decreases/increases without
 * touching the stack. */
static void event_2be980(EE *restrict c, u8 *ram) {
    SAVE(16); SAVE(17); SAVE(18);
    ee_w64(c, 17, ee_r64(c, 4)); ee_w32sx(c, 31, 0x2BE9A0u); ee_w32sx(c, 16, 0); type_of(c, ram);
    R(3) = R(2) & 255; R(2) = 29;
    if (R(3) == R(2)) {
        ee_w64(c, 4, ee_r64(c, 17)); c->r_hi[2] = sx(R(2)); c->r_hi[3] = sx(R(3));
        ee_w32sx(c, 31, 0x2BE9FCu); player_of(c, ram);
        R(3) = R(2) & 255; R(2) = LD_RAM(u8, R(28) - 22048); R(16) = R(2) ^ R(3);
        ee_w32sx(c, 16, R(16) < 1); c->r_hi[3] = sx(R(3));
    } else {
        R(2) = R(3) - 7; R(1) = R(2) < 2;
        if (!R(1)) c->r_hi[3] = sx(R(3));
        else {
            R(18) = LD_RAM(u8, R(28) - 22048);
            ee_w32sx(c, 31, 0x2BE9CCu); ee_w64(c, 4, ee_r64(c, 17));
            c->r_hi[2] = sx(R(2)); c->r_hi[3] = sx(R(3)); c->r_hi[18] = sx(R(18));
            player_of(c, ram);
            R(2) &= 255;
            if (ee_r64(c, 18) == (u64)(s64)(s32)R(2)) {
                ee_w32sx(c, 31, 0x2BE9E0u); ee_w64(c, 4, ee_r64(c, 17)); c->r_hi[2] = sx(R(2));
                record_of(c, ram);
                R(2) = LD(u8, R(2) + 5) & 4;
                ee_w32sx(c, 16, 0 < R(2));
            }
        }
    }
    ee_w64(c, 2, ee_r64(c, 16));
    RESTORE(18); RESTORE(17); RESTORE(16);
    c->r_hi[31] = sx(R(31));
}

/* 0x2BEA30: type 29 event for selected team/player (roster byte 1). */
static void event_2bea30(EE *restrict c, u8 *ram) {
    SAVE(16); SAVE(17);
    ee_w64(c, 17, ee_r64(c, 4)); ee_w32sx(c, 31, 0x2BEA4Cu); ee_w32sx(c, 16, 0); type_of(c, ram);
    R(3) = R(2) & 255; R(2) = 29;
    if (R(3) == R(2)) {
        ee_w64(c, 4, ee_r64(c, 17)); c->r_hi[2] = sx(R(2));
        ee_w32sx(c, 31, 0x2BEA6Cu); c->r_hi[3] = sx(R(3)); record_of(c, ram);
        R(5) = LD_RAM(u8, R(28) - 22048); R(4) = LD(u8, R(2) + 1);
        R(3) = (u32)((s32)R(5) >> 5) & 1; R(4) = (u32)((s32)R(4) >> 5) & 1;
        if (R(4) == R(3)) {
            R(3) = LD(u8, R(2) + 2) & 31; R(2) = R(5) & 31; R(16) = R(3) ^ R(2);
            ee_w32sx(c, 16, R(16) < 1);
        }
        c->r_hi[4] = sx(R(4)); c->r_hi[5] = sx(R(5));
    }
    ee_w64(c, 2, ee_r64(c, 16));
    RESTORE(17); RESTORE(16);
    c->r_hi[3] = sx(R(3)); c->r_hi[31] = sx(R(31));
}

/* 0x2C01F0: type 30 or 31 event for selected player (roster byte 1). Leaves r_hi[31] unchanged. */
static void event_2c01f0(EE *restrict c, u8 *ram) {
    SAVE(16); SAVE(17);
    R(17) = 0; ee_w32sx(c, 31, 0x2C020Cu); ee_w64(c, 16, ee_r64(c, 4)); c->r_hi[17] = sx(R(17)); type_of(c, ram);
    R(3) = R(2) & 255; R(2) = 30;
    for (int kind = 30;;) {
        if (R(3) == R(2)) {
            ee_w64(c, 4, ee_r64(c, 16)); ee_w32sx(c, 31, kind == 30 ? 0x2C0238u : 0x2C0274u);
            c->r_hi[2] = sx(R(2)); c->r_hi[3] = sx(R(3)); record_of(c, ram);
            R(3) = LD(u8, R(2) + 1); R(2) = LD_RAM(u8, R(28) - 22047); R(17) = R(2) ^ R(3);
            ee_w32sx(c, 17, R(17) < 1);
        }
        R(2) = 0ull < ee_r64(c, 17);
        if (R(2) || kind == 31) break;
        ee_w64(c, 4, ee_r64(c, 16)); ee_w32sx(c, 31, 0x2C0254u); ee_w32sx(c, 17, 0);
        c->r_hi[2] = sx(R(2)); c->r_hi[3] = sx(R(3)); type_of(c, ram);
        R(3) = R(2) & 255; R(2) = kind = 31;
    }
    RESTORE(17); RESTORE(16);
    c->r_hi[2] = sx(R(2)); c->r_hi[3] = sx(R(3));
}

/* Predicate result for entry p without touching the EE: bit 0 matches; bit 1 means the call writes registers
 * untouched by other branches (2BE980 outside type 29: at; 2BEA30 with type 29: a0 and a1). g48/g47:
 * selected-player bytes. */
static inline unsigned quick(u32 pred, const u8 *ram, u32 p, u32 g48, u32 g47) {
    const u8 *e = ram + p;
    u32 type = e[2], rec = 0xCBFAA0u + (e[0] | e[1] << 8) + 20000u;
    switch (pred) {
    case 0x2BE980u:
        if (type == 29) return e[3] == g48;
        return 2 | (type - 7 < 2 && e[3] == g48 && (ram[rec + 5] & 4));
    case 0x2BEA30u:
        if (type != 29) return 0;
        return 2 | (((g48 >> 5) & 1) == ((ram[rec + 1] >> 5) & 1) && (ram[rec + 2] & 31) == (g48 & 31));
    default:
        return (type == 30 || type == 31) && ram[rec + 1] == g47;
    }
}

/* 0xC12FD0(from, to, predicate, n): n-th 4-byte entry in [from, to) matching the predicate, or -1. mode 0:
 * all; 2: no fast path, predicates through ee_dispatch (translated code), for checking. */
static void scan(EE *restrict c, int mode) {
    u8 *const ram = c->ram;
    SAVE(16); SAVE(17); SAVE(18); SAVE(19); SAVE(20);
    R(29) -= 96;
    ee_w64(c, 20, ee_r64(c, 5)); ee_w64(c, 19, ee_r64(c, 6)); ee_w64(c, 18, ee_r64(c, 7));
    int none = ee_r64(c, 19) == 0;
    ee_w32sx(c, 16, 0);
    if (!none) {
        R(2) = 0xFFFFFFFFu;
        none = ee_r64(c, 4) == ~0ull || ee_r64(c, 20) == ~0ull;
    }
    if (!none) {
        R(1) = ee_r64(c, 4) < ee_r64(c, 20);
        ee_w64(c, 17, ee_r64(c, 4));
        none = !R(1);
    }
    if (!none) {
        u32 pred = R(19);
        void (*inline_pred)(EE *restrict, u8 *) = pred == 0x2BE980u ? event_2be980 : pred == 0x2BEA30u ? event_2bea30 :
                                                  pred == 0x2C01F0u ? event_2c01f0 : NULL;
        /* Helpers dispatch through 0xC13xxx: a module in region 9 (0xB8F800) would receive them. */
        u32 magic; memcpy(&magic, ram + 0xB8F800u, 4);
        if (magic == 0x336F574Du || mode == 2) inline_pred = NULL;
        u32 start = R(17), end = R(20);
        if (inline_pred && !mode && !c->r_hi[17] && !c->r_hi[20] && end <= 0x1FFFFF0u) {
            /* Fast path: scan without touching the EE, then repeat with all registers the last call writing
             * otherwise untouched registers and the final call: other calls leave only registers overwritten
             * by these two. */
            u32 g48 = LD_RAM(u8, R(28) - 22048), g47 = LD_RAM(u8, R(28) - 22047), p = start, last = p, extra = 0;
            int have_extra = 0, found = 0;
            u64 count = 0, n = ee_r64(c, 18);
            for (;; p += 4) {
                unsigned q = quick(pred, ram, p, g48, g47);
                last = p;
                if (q & 2) extra = p, have_extra = 1;
                if ((q & 1) && !(++count < n)) { found = 1; break; }
                if (!(p + 4 < end)) break;
            }
            if (have_extra && extra != last) {
                ee_w32sx(c, 31, 0xC13028u); ee_w64(c, 4, extra); c->r_hi[2] = sx(R(2)); inline_pred(c, ram);
            }
            ee_w32sx(c, 31, 0xC13028u); ee_w64(c, 4, last); c->r_hi[2] = sx(R(2)); inline_pred(c, ram);
            if (found) ee_w64(c, 2, last);
            else none = 1;
        } else for (;;) {
            ee_w32sx(c, 31, 0xC13028u); ee_w64(c, 4, ee_r64(c, 17)); c->r_hi[2] = sx(R(2));
            if (inline_pred) inline_pred(c, ram);
            else ee_dispatch(c, R(19));
            if (ee_r64(c, 2)) {
                ee_w32sx(c, 16, R(16) + 1);
                R(2) = ee_r64(c, 16) < ee_r64(c, 18);
                if (!R(2)) { ee_w64(c, 2, ee_r64(c, 17)); break; }
            }
            R(17) += 4; R(2) = (u64)(s64)(s32)R(17) < ee_r64(c, 20); c->r_hi[17] = sx(R(17));
            if (!R(2)) { none = 1; break; }
        }
    }
    if (none) ee_w32sx(c, 2, 0xFFFFFFFFu);
    RESTORE(20); RESTORE(19); RESTORE(18); RESTORE(17); RESTORE(16);
    R(29) += 96;
    c->r_hi[31] = sx(R(31));
}
#ifdef NATIVE_LOGIC_CHECK
/* Check: whole EE after fast path versus translated predicates, call by call (predicates do not write memory).
 * Build with -DNATIVE_LOGIC_CHECK; abort at the first difference. */
#include <stdio.h>
#include <stdlib.h>
void native_00c12fd0(EE *restrict c) {
    static EE before, slow; static unsigned long calls;
    before = *c; scan(c, 2); slow = *c; *c = before; scan(c, 0);
    if (memcmp(&slow, c, sizeof *c)) { fprintf(stderr, "0xC12FD0: state differs at call %lu\n", calls); abort(); }
    if (calls++, !(calls & (calls - 1))) fprintf(stderr, "0xC12FD0: %lu identical calls\n", calls);
}
#else
void native_00c12fd0(EE *restrict c) { scan(c, 0); }
#endif

/* 0x1424E0: end of a model part's VU1 packet. Under 256 B, the game copies scratchpad 0x70002000 to the uncached alias of its
 * buffer one quadword at a time (lq/sq, each through ee_ptr_slow), then records buffer, size and end at *(gp-23412).
 * Natively, one memcpy of whole quadwords with the registers translated code leaves: r8 = bytes copied, r4's upper 64 bits
 * from the last lq, r1 = 1. Other cases (no buffer, DMA8 path from 256 B, buffer overlapping the size word) run translated. */
void f_001424e0(EE *restrict c);
void f_001024c8(EE *restrict c);
static int part_fast(EE *restrict c) {
    u8 *const ram = c->ram;
    u32 buf = LD(u32, 0x4FDD40u), bytes = (LD(u32, 0x4FDD4Cu) + 15) & ~15u;
    s32 n = LD(s32, 0x4FDD4Cu);
    return buf && n > 0 && n < 256 && !(buf & 15) && buf < 0x2000000u - 256 && !(buf < 0x4FDD50u && buf + bytes > 0x4FDD40u);
}
static void part_end(EE *restrict c) {
    u8 *const ram = c->ram;
    u32 buf = LD(u32, 0x4FDD40u), bytes = (LD(u32, 0x4FDD4Cu) + 15) & ~15u;
    if (!part_fast(c)) { ee_native_translated = 1; f_001424e0(c); ee_native_translated = 0; return; }
    memcpy(ram + buf, c->spr + 0x2000, bytes);
    memcpy(&c->r_qhi[4], c->spr + 0x2000 + bytes - 8, 8);
    R(1) = 1; R(8) = bytes; c->r_hi[8] = 0;
    R(3) = 0x500000u;
    R(7) = LD(s32, R(3) - 8892);
    R(5) = 0x500000u;
    R(6) = LD_RAM(s32, R(28) - 23412);
    R(4) = 0x500000u;
    ST(u32, R(6), R(7));
    R(6) = LD(s32, R(5) - 8888);
    R(5) = LD_RAM(s32, R(28) - 23412);
    ST(u32, R(5) + 4, R(6));
    R(5) = LD(s32, R(4) - 8888);
    R(4) = LD_RAM(s32, R(28) - 23412);
    ST(u32, R(4) + 8, R(5));
    R(3) = (s32)LD(s32, R(3) - 8884) < 256;
    if (R(3)) { c->r_hi[4] = sx(R(4)); c->r_hi[5] = sx(R(5)); c->r_hi[6] = sx(R(6)); c->r_hi[7] = sx(R(7)); }
    else {                                     /* *(gp-23412) aliased the size: the DMA8 wait of the original */
        R(2) = 0x10000000u; R(5) = 0; R(4) = 0x1000D000u;
        ee_w32sx(c, 6, 0); c->r_hi[4] = sx(R(4)); c->r_hi[5] = 0; c->r_hi[7] = sx(R(7)); f_001024c8(c);
    }
    c->r_hi[3] = sx(R(3)); c->r_hi[31] = sx(R(31));
}
#ifdef NATIVE_LOGIC_CHECK
/* Check: whole EE and the written bytes (buffer and the three words at *(gp-23412)) versus the translated body, call by call. */
void native_001424e0(EE *restrict c) {
    static EE before, slow; static unsigned long calls; static u8 mem[2][256 + 12];
    u8 *ram = c->ram;
    u32 buf = LD(u32, 0x4FDD40u) & 0x1FFFFF0u, out = LD_RAM(u32, R(28) - 23412) & 0x1FFFFFCu;
    if (!part_fast(c) || out > 0x2000000u - 12) { part_end(c); return; }
    before = *c; memcpy(mem[0], ram + buf, 256); memcpy(mem[0] + 256, ram + out, 12);
    ee_native_translated = 1; f_001424e0(c); ee_native_translated = 0;
    slow = *c; memcpy(mem[1], ram + buf, 256); memcpy(mem[1] + 256, ram + out, 12);
    *c = before; memcpy(ram + out, mem[0] + 256, 12); memcpy(ram + buf, mem[0], 256);
    part_end(c);
    if (memcmp(&slow, c, sizeof *c) || memcmp(mem[1], ram + buf, 256) || memcmp(mem[1] + 256, ram + out, 12)) {
        fprintf(stderr, "0x1424E0: state differs at call %lu\n", calls); abort();
    }
    if (calls++, !(calls & (calls - 1))) fprintf(stderr, "0x1424E0: %lu identical calls\n", calls);
}
#else
void native_001424e0(EE *restrict c) { part_end(c); }
#endif
#endif
