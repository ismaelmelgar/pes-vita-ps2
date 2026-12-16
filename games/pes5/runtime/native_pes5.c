/* PES5-only natives (profile natives_pes5 with EE_FAST_FPU and natives_pes5_int always but with EE_NO_NATIVE; tools/boot.py
 * live_hooks).
 * 0x11CE30: libm pow(double x, double y) in software doubles (it calls 0x116C38). The scene 5 load converts colours with
 * pow(x, 2.2) about 4,300 times in one frame: 25 ms on the Mac, over a second on the Vita.
 * BOOT_NATIVE_CHECK=1 on the Mac: also runs the translated 0x116C38 and stops on the first result that differs as float. */
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "ee.h"
#include "ee_inflate.h"
#include "kernel.h"
#ifndef __vita__
#include <stdio.h>
#endif

void f_00116c38(EE *restrict c);

static double as_double(u64 v) { double d; memcpy(&d, &v, 8); return d; }

/* Only for the gamma exponent of 0x2441E0, 2.2f widened to double, whose result is rounded to float at once (0x11F918):
 * host pow can differ from the PS2's in the last bit of the double. Other exponents (Master League 0xAD84E0 keeps the
 * double) run the translated 0x116C38, as the wrapper does. The return address cannot tell the callers apart: the
 * translated code does not always set R(31) before a call. */
static int gamma_call(const EE *restrict c) { return ee_r64(c, 5) == 0x40019999A0000000ull; }
static float to_float(u64 v) { return (float)as_double(v); }

void native_0011ce30(EE *restrict c) {
    if (!gamma_call(c)) {
        c->r_hi[7] = (u32)((s32)R(7) >> 31); c->r_hi[8] = (u32)((s32)R(8) >> 31); c->r_hi[10] = (u32)((s32)R(10) >> 31);
        c->r_hi[11] = (u32)((s32)R(11) >> 31); c->r_hi[12] = (u32)((s32)R(12) >> 31);
        f_00116c38(c);
        return;
    }
    double r = pow(as_double(ee_r64(c, 4)), as_double(ee_r64(c, 5)));
    u64 bits;
    memcpy(&bits, &r, 8);
#ifndef __vita__
    static int check = -1;
    if (check < 0) check = getenv("BOOT_NATIVE_CHECK") != NULL;
    if (check) {
        static unsigned calls, ulp;
        u64 x = ee_r64(c, 4), y = ee_r64(c, 5);
        f_00116c38(c);
        calls++, ulp += ee_r64(c, 2) != bits;
        if (to_float(ee_r64(c, 2)) != to_float(bits)) {
            fprintf(stderr, "native pow differs as float: pow(%016llx, %016llx) = %016llx, translated %016llx (call %u)\n",
                    (unsigned long long)x, (unsigned long long)y, (unsigned long long)bits, (unsigned long long)ee_r64(c, 2), calls);
            exit(1);
        }
        if (calls % 1000 == 0) printf("native pow: %u calls equal as float, %u differ in the double's last bits\n", calls, ulp);
    }
#endif
    ee_w64(c, 2, bits);
}

/* 0x14A5E0: the game's zlib 1.1.4 uncompress(source, dest, sourceLen, destLen *), with 64-bit uLong: inflateInit2_ (0x125EF0),
 * inflate(Z_FINISH) (0x125940), inflateEnd (0x126150), allocating through the game's malloc (zalloc 0x14A6F0). The scene
 * loads inflate several MB in one frame. pes6-vita's runtime/ee_inflate.c decodes the stream; anything it does not take (an error,
 * output too small) runs the translated code, which gives zlib's exact result. Then the native makes zlib 1.1.4's own
 * allocations and frees through the game's zalloc/zfree, in the same order and sizes (read from the translated code), so
 * the game's heap ends the same; only the contents of those freed blocks differ (zlib's tables and window).
 * BOOT_NATIVE_CHECK=1 compares the scratchpad and the whole RAM but the stack and those blocks.
 * native_pes5_translated makes the hook in f_0014a5e0 run the translated body (tools/boot.py live_hooks). */
int native_pes5_translated;
void f_0014a5e0(EE *restrict c);
void f_0014a6f0(EE *restrict c);
void f_0014a6e0(EE *restrict c);

/* The zlib allocations of the last native call (BOOT_NATIVE_CHECK leaves their contents out) */
static struct { u32 at, bytes; } zblock[64];
static unsigned zblocks;

static u32 zalloc(EE *restrict c, u32 items, u32 size) {
    ee_w64(c, 4, 0), ee_w32sx(c, 5, items), ee_w32sx(c, 6, size);
    f_0014a6f0(c);
    u32 at = R(2);
    if (!at) kernel_stop("native uncompress: the game's zalloc failed", items * size);
    unsigned k = 0;
    while (k < zblocks && zblock[k].at != at) k++;
    if (k == zblocks && zblocks < 64) zblock[zblocks].at = at, zblock[zblocks++].bytes = 0;
    if (k < zblocks && zblock[k].bytes < items * size) zblock[k].bytes = items * size;
    return at;
}
static void zfree(EE *restrict c, u32 at) { ee_w64(c, 4, 0), ee_w32sx(c, 5, at); f_0014a6e0(c); }

/* zlib 1.1.4's allocations for these blocks: inflateInit2_ (state 40, inflate_blocks_new 72, hufts 8 x 1440, window 32 KB),
 * per fixed block the codes (28), per dynamic block blens (HLIT + HDIST uInt), inflate_trees_bits (19 uInt),
 * inflate_trees_dynamic (288 uInt), the codes, blens freed after the codes are made; inflateEnd frees window, hufts, blocks
 * and state. Each free comes right after its last use, as zlib's. */
static void zlib_allocations(EE *restrict c, const EeInflateBlock *block, unsigned n) {
    zblocks = 0;
    u32 sp = R(29);
    R(29) = sp - 128;                                                     /* uncompress's frame, as the translated code */
    u32 state = zalloc(c, 1, 40), blocks = zalloc(c, 1, 72), hufts = zalloc(c, 8, 1440), window = zalloc(c, 1, 32768);
    for (unsigned i = 0; i < n; i++) {
        if (block[i].type == 1) zfree(c, zalloc(c, 1, 28));
        if (block[i].type == 2) {
            u32 blens = zalloc(c, block[i].lengths, 4);
            zfree(c, zalloc(c, 19, 4));
            zfree(c, zalloc(c, 288, 4));
            u32 codes = zalloc(c, 1, 28);
            zfree(c, blens);
            zfree(c, codes);
        }
    }
    zfree(c, window), zfree(c, hufts), zfree(c, blocks), zfree(c, state);
    R(29) = sp;
}

/* Host bytes of EE [a, a + n): main RAM or the scratchpad (0x70000000), whole; NULL otherwise (the translated code then) */
static u8 *host(EE *restrict c, u64 a, u64 n) {
    if (a <= 0x2000000u && n <= 0x2000000u - a) return c->ram + a;
    if (a >> 28 == 7 && (a & 0xFFFC000u) == 0 && (a & 0x3FFF) + n <= 0x4000) return c->spr + (a & 0x3FFF);
    return NULL;
}

static int uncompress_native(EE *restrict c) {
    static unsigned char *buffer;
    static u32 room;
    u32 src = R(4), dst = R(5), len_at = R(7);
    u64 src_len = ee_r64(c, 6), dst_len;
    u8 *len_p = host(c, len_at, 8);
    if (!len_p) return 0;
    memcpy(&dst_len, len_p, 8);
    u8 *in = host(c, src, src_len), *to = host(c, dst, dst_len);
    if (src_len != (u32)src_len || dst_len != (u32)dst_len || !in || !to) return 0;
    if (in < to + dst_len && to < in + src_len) return 0;                 /* overlapping: zlib may read what it wrote */
    if (dst_len > room) {
        unsigned char *grown = realloc(buffer, dst_len);
        if (!grown) return 0;
        buffer = grown, room = (u32)dst_len;
    }
    static EeInflateBlock block[4096];
    unsigned out = 0, n = 0;
    if (ee_inflate_zlib(in, (u32)src_len, buffer, (u32)dst_len, &out, block, 4096, &n) != EE_INFLATE_OK) return 0;
    zlib_allocations(c, block, n);
    memcpy(to, buffer, out);
    u64 total = out;
    memcpy(len_p, &total, 8);
    ee_w64(c, 2, 0);                                                      /* Z_OK, from inflateEnd */
    return 1;
}

static void translated_0014a5e0(EE *restrict c) { native_pes5_translated = 1; f_0014a5e0(c); native_pes5_translated = 0; }

#ifndef __vita__
/* Both from the same state; the run continues with the translated result, so the check does not change the trace.
 * The stack below sp is zlib's scratch and is left out, and so are the contents of the blocks zlib allocates and frees.
 * Interrupts wait until both runs are over; in a normal run they come as the virtual clock reaches them, as with every native. */
static void check_0014a5e0(EE *restrict c) {
    enum { RAM = 32u << 20 };
    static u8 *before, *native, spr_before[0x4000], spr_native[0x4000];
    static unsigned calls, taken;
    static unsigned long long bytes;
    if (!before) before = malloc(RAM), native = malloc(RAM);
    EE regs = *c;
    memcpy(before, c->ram, RAM);
    memcpy(spr_before, c->spr, 0x4000);
    /* No interrupt in either run (the translated one takes more virtual time, and a vblank on the way changes counters):
     * the clock comes back to where it was, as after the native; the function's own effect is what is compared. */
    u32 delta = ee_delta;
    ee_delta = 0x80000000u;
    int took = uncompress_native(c);
    u64 r2 = ee_r64(c, 2);
    memcpy(native, c->ram, RAM);
    memcpy(spr_native, c->spr, 0x4000);
    memcpy(c->ram, before, RAM);
    memcpy(c->spr, spr_before, 0x4000);
    *c = regs;
    ee_delta = 0x80000000u;
    translated_0014a5e0(c);
    ee_delta = delta;
    calls++;
    if (!took) { printf("native uncompress: call %u left to the translated code\n", calls); return; }
    taken++;
    u32 sp = regs.r[29], low = sp > 0x10000u ? sp - 0x10000u : 0;
    for (u32 a = 0; a < RAM; a++) {
        if (a == low) a = sp;
        if (c->ram[a] == native[a]) continue;
        int freed = 0;
        for (unsigned k = 0; k < zblocks; k++) freed |= a - zblock[k].at < zblock[k].bytes;
        if (freed) continue;
        fprintf(stderr, "native uncompress differs at %08x (call %u): native %02x, translated %02x\n", a, calls, native[a], c->ram[a]);
        exit(1);
    }
    if (memcmp(c->spr, spr_native, 0x4000)) { fprintf(stderr, "native uncompress: the scratchpad differs (call %u)\n", calls); exit(1); }
    if (ee_r64(c, 2) != r2) { fprintf(stderr, "native uncompress returns %llx, translated %llx\n", (unsigned long long)r2, (unsigned long long)ee_r64(c, 2)); exit(1); }
    u64 out;
    memcpy(&out, host(c, regs.r[7], 8), 8);
    bytes += out;
    printf("native uncompress: call %u equal (%u by the native, %llu bytes out; scratchpad and RAM but the stack and the freed zlib blocks)\n", calls, taken, bytes);
}
#endif

void native_0014a5e0(EE *restrict c) {
#ifndef __vita__
    static int check = -1;
    if (check < 0) check = getenv("BOOT_NATIVE_CHECK") != NULL;
    if (check) { check_0014a5e0(c); return; }
#endif
    if (!uncompress_native(c)) translated_0014a5e0(c);
}

/* 0x12B9D0: newlib's calloc on one heap (_calloc_r: malloc 0x12C250, then the chunk cleared word by word with a Duff's
 * device). The game's calloc (0x12D380) runs it for every zlib allocation: the scene loads clear about 45 KB per uncompress,
 * over a thousand times in a frame. Same malloc call, then memset of exactly the words the translated code clears; no other
 * difference, so it is an integer native. BOOT_NATIVE_CHECK=1 compares the whole RAM of the first 300 calls and then
 * every 100th. */
void f_0012b9d0(EE *restrict c);
void f_0012c250(EE *restrict c);

/* Words the translated code clears for a chunk header `size` (newlib MALLOC_ZERO): below 10 words only 3, 5, 7 or 9 of
 * them; an mmapped chunk (bit 1) has 8 bytes of header and its own entry into the Duff's device (entry 0 clears 8 words). */
static u32 calloc_words(u32 size) {
    if (!(size & 2)) {
        u32 words = ((size & ~3u) - 4) >> 2;
        if (words >= 10) return words;
        return words < 5 ? 3 : words < 7 ? 5 : words < 9 ? 7 : 9;
    }
    u32 words = ((size & ~3u) - 8) >> 2;
    if (words < 8) return words ? words : 8;
    return ((words & 7) ? (words & 7) : 8) + 8 * ((words - 1) >> 3);
}

static void calloc_native(EE *restrict c) {
    ee_mult(c, 5, R(5), R(6), 0, 1);
    f_0012c250(c);
    u32 p = R(2);
    if (p) {
        u32 size;
        memcpy(&size, ee_ptr(c, p - 4), 4);
        u32 bytes = calloc_words(size) * 4;
        u8 *to = host(c, p, bytes);
        if (to) memset(to, 0, bytes);
        else for (u32 k = 0; k < bytes; k += 4) memset(ee_ptr(c, p + k), 0, 4);
    }
    c->r_hi[2] = (u32)((s32)R(2) >> 31);
}

void native_0012b9d0(EE *restrict c) {
#ifndef __vita__
    static int check = -1;
    static unsigned calls;
    if (check < 0) check = getenv("BOOT_NATIVE_CHECK") != NULL;
    if (check && (++calls <= 300 || calls % 100 == 0)) {
        enum { RAM = 32u << 20 };
        static u8 *before, *native;
        if (!before) before = malloc(RAM), native = malloc(RAM);
        EE regs = *c;
        u32 delta = ee_delta;
        memcpy(before, c->ram, RAM);
        ee_delta = 0x80000000u;
        calloc_native(c);
        EE after = *c;
        memcpy(native, c->ram, RAM);
        memcpy(c->ram, before, RAM);
        *c = regs;
        ee_delta = 0x80000000u;
        native_pes5_translated = 1;
        f_0012b9d0(c);
        native_pes5_translated = 0;
        ee_delta = delta;
        u32 sp = regs.r[29], low = sp > 0x10000u ? sp - 0x10000u : 0;
        for (u32 a = 0; a < RAM; a++) {
            if (a == low) a = sp;
            if (c->ram[a] != native[a]) {
                fprintf(stderr, "native calloc differs at %08x (call %u): native %02x, translated %02x\n", a, calls, native[a], c->ram[a]);
                exit(1);
            }
        }
        if (ee_r64(c, 2) != ee_r64(&after, 2) || c->lo != after.lo || c->hi != after.hi) {
            fprintf(stderr, "native calloc: registers differ (call %u)\n", calls);
            exit(1);
        }
        if (calls % 1000 == 0 || calls == 300) printf("native calloc: call %u equal (whole RAM but the stack)\n", calls);
        return;
    }
#endif
    calloc_native(c);
}
