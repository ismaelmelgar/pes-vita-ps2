#include <arm_neon.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "lists.h"
#include "../aspect.h"

#define POOL_VERTS 60000
#define TEMP_VERTS 16384
#define POOL_INDICES 200000
#define TEMP_INDICES 65536
#define DRAWS 1024
#define BONES 4096
#define LIGHTS 512
#define MAX_BONES 22                      /* Per batch: size of u_bones in cur->h */
#define FLAT_DEPTH 1000.0f                /* Distance used for the scoreboard, which has no perspective */
#define BLOCKS 16384                      /* 256-byte video memory blocks */
enum { CT32 = 0, CT16 = 2, CT16S = 10, T8 = 0x13, T4 = 0x14 };
enum { PRIM, RGBAQ, ST, UV, TEX0 = 6, CLAMP = 8, TEX1 = 0x14, XYOFFSET = 0x18, MIPTBP1 = 0x34, FOGCOL = 0x3D, SCISSOR = 0x40, ALPHA = 0x42,
       TEST = 0x47, FRAME = 0x4C, ZBUF = 0x4E, BITBLTBUF = 0x50, TRXPOS, TRXREG, TRXDIR };

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned u32;
typedef unsigned long long u64;
typedef u32 v4 __attribute__((vector_size(16), aligned(4), may_alias));

Warning lists_warnings[WARNINGS];
unsigned gfx_flags = GFX_DEFAULT;
/* Per-frame state alternates between two sets: the lists_end scene remains intact while the next is filled
 * (lists.c on another thread, vita/live/lhilos.c). Fixed vertex[] and indexes[] buffers only grow between
 * mesh_clear calls. */
static Scene scenes[2], *cur = scenes;
static Draw draw_buf[2][DRAWS], *draw;
static u64 scissor_buf[2][DRAWS], *scissor;
static float bone_buf[2][BONES][16], light_buf[2][LIGHTS][64], (*bone)[16], (*light)[64];
static Vertex vertex[POOL_VERTS], temp_vertex_buf[2][TEMP_VERTS], *temp_vertex;
static u32 temp_z[TEMP_VERTS];            /* bit 31: flat 2D vertex carrying GS Z in bits 0..30 */
static u16 indexes[POOL_INDICES], temp_indexes_buf[2][TEMP_INDICES], *temp_indexes;
static unsigned *old_pixels[2][TEXTURES];         /* Textures for each scene set: freed when it is reused */
void (*lists_before_clear)(void);

static void warn(const char *text, u64 value) {
    for (Warning *w = lists_warnings; w < lists_warnings + WARNINGS; w++) {
        if (!w->text) *w = (Warning){text, value, 0};
        if (w->text == text && w->value == value) { w->times++; return; }
    }
}

typedef u32 __attribute__((may_alias)) u32a;

/* Short NEON vector comparison (compile-time size, multiple of 4). */
static inline int same_u32(const void *a, const void *b, size_t n) {
    const u32a *p = a, *q = b;
    if (n >= 16) {
        uint32x4_t d = veorq_u32(vld1q_u32(p), vld1q_u32(q));
        p += 4, q += 4, n -= 16;
        for (; n >= 16; n -= 16, p += 4, q += 4) d = vorrq_u32(d, veorq_u32(vld1q_u32(p), vld1q_u32(q)));
        for (; n; n -= 4, p++, q++) d = vorrq_u32(d, veorq_u32(vld1q_dup_u32(p), vld1q_dup_u32(q)));
        uint32x2_t e = vorr_u32(vget_low_u32(d), vget_high_u32(d));
        return !vget_lane_u32(vpmax_u32(e, e), 0);
    }
    for (size_t i = 0; i < n / 4; i++)
        if (p[i] != q[i]) return 0;
    return 1;
}

static inline int same_64(const void *a, const void *b) {
    const u32a *p = a, *q = b;
    uint32x4x4_t x = vld1q_u32_x4(p), y = vld1q_u32_x4(q);
    uint32x4_t d = vorrq_u32(veorq_u32(x.val[0], y.val[0]), veorq_u32(x.val[1], y.val[1]));
    d = vorrq_u32(d, vorrq_u32(veorq_u32(x.val[2], y.val[2]), veorq_u32(x.val[3], y.val[3])));
    uint32x2_t e = vorr_u32(vget_low_u32(d), vget_high_u32(d));
    return !vget_lane_u32(vpmax_u32(e, e), 0);
}

/* memcmp(a, b, n) == 0 with n a multiple of 4. Vita memcmp compares 4 bytes at a time; they are almost always
 * equal. */
static int same(const void *a, const void *b, size_t n) {
    const u32a *p = a, *q = b;
    if (n && *p != *q) return 0;
    uint32x4_t d = vdupq_n_u32(0), e0 = d;
#ifdef __arm__
    /* Long blocks: four 64 B batches per branch; the rest retains the short loop. */
#define SAME_64 \
                "vld1.32 {d16-d19}, [%[p]]!\n\tvld1.32 {d20-d23}, [%[p]]!\n\t" \
                "vld1.32 {d24-d27}, [%[q]]!\n\tvld1.32 {d28-d31}, [%[q]]!\n\t" \
                "veor q8, q8, q12\n\tveor q9, q9, q13\n\tveor q10, q10, q14\n\tveor q11, q11, q15\n\t" \
                "vorr %q[d], %q[d], q8\n\tvorr %q[e], %q[e], q9\n\tvorr %q[d], %q[d], q10\n\tvorr %q[e], %q[e], q11\n\t"

    if (n >= 256) {
        size_t k = n / 256;
        __asm__("1:\n\t"
                SAME_64 SAME_64 SAME_64 SAME_64
                "subs %[k], %[k], #1\n\tbne 1b"
                : [p] "+r"(p), [q] "+r"(q), [k] "+r"(k), [d] "+w"(d), [e] "+w"(e0)
                :
                : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31", "cc", "memory");
        n &= 255;
    }
    if (n >= 64) {
        size_t k = n / 64;
        __asm__("1:\n\t"
                SAME_64
                "subs %[k], %[k], #1\n\tbne 1b"
                : [p] "+r"(p), [q] "+r"(q), [k] "+r"(k), [d] "+w"(d), [e] "+w"(e0)
                :
                : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31", "cc", "memory");
    }
#undef SAME_64
#else
    for (const u32a *stop = p + n / 64 * 16; p < stop; p += 16, q += 16) {
        uint32x4x4_t x = vld1q_u32_x4(p), y = vld1q_u32_x4(q);
        d = vorrq_u32(d, veorq_u32(x.val[0], y.val[0])), e0 = vorrq_u32(e0, veorq_u32(x.val[1], y.val[1]));
        d = vorrq_u32(d, veorq_u32(x.val[2], y.val[2])), e0 = vorrq_u32(e0, veorq_u32(x.val[3], y.val[3]));
    }
#endif
    d = vorrq_u32(d, e0), n &= 63;
    for (; n >= 16; n -= 16, p += 4, q += 4) d = vorrq_u32(d, veorq_u32(vld1q_u32(p), vld1q_u32(q)));
    for (; n; n -= 4, p++, q++) d = vorrq_u32(d, veorq_u32(vld1q_dup_u32(p), vld1q_dup_u32(q)));
    uint32x2_t e = vorr_u32(vget_low_u32(d), vget_high_u32(d));
    return !vget_lane_u32(vpmax_u32(e, e), 0);
}

/* --- Video memory and textures --- */

static u8 vram[4 << 20] __attribute__((aligned(16)));
typedef struct { const u8 *ptr; u32 stamp; u64 hash, upload; u16 store_slot, store_k; u32 pad; } Block;
static Block blocks[BLOCKS];                           /* Per block: swizzled (or lazy) data, stamp, hash and last upload */
static struct { u64 key; u32 frame; u8 alpha, preview; unsigned *pixels; } cache[TEXTURES];
#define TEX_HT 512                                     /* Open-addressed key -> slot index in cache[] */
static short tex_ht[TEX_HT];
static u32 frame_number, conv_budget_used;
#define CONV_BUDGET 131072u                            /* Full-resolution pixels per frame (>1) before using a 1/4 preview */
static u16 cells[2][512];                              /* Pixel position within a block: T8 (bytes) and T4 (nibbles) */
static u8 cells32[64];
static u8 swizzle[2][4][2][64];                        /* Full block with NEON: source of each byte in each 4-row group */
static u8 unswizzle[2][4][128];                        /* And in reverse: source of each pixel */
static u16 preview_off8[16], preview_off4[32];         /* 1/4x1/4 positions within a T8/T4 block for fast preview */
#define UPLOADS 512                                    /* Last image for each destination while its pages are unchanged */
static struct { u64 regs[3], id; u32 when, pages[2]; } uploads[UPLOADS];
static u32 stores = 1, page_stamp[BLOCKS / 32];        /* Images with any changes, and the latest for each page */
#define MEMOS 512                                      /* Texture for each GS state while its pages are unchanged */
static struct { u64 regs[4], key; u32 when, pages[2][2]; int slot; } memos[MEMOS];
static struct { u64 regs, key; u32 when, pages[2][2]; } pixel_memos[MEMOS];   /* Pixels only: palettes move around */

/* Content-based image cache: the game uploads the same ~220 images to different addresses every frame. For
 * T8/T4, store the linear buffer and swizzle only when an out-of-format access needs it. */
#define STORE_CACHE 512
#define STORE_BUCKETS 1024
#define STORE_MEM_CAP (8u << 20)
typedef struct {
    u64 data_hash, pix_key[2];
    u32 size, psm, w, h, nblocks, last_used, ref_lo, ref_hi;
    u8 *raw, *swizzled;
    u64 *hashes;
    u16 next, bucket;
    u8 has_pix_key[2];
} StoreEntry;
static StoreEntry store_cache[STORE_CACHE];
static u16 store_head[STORE_BUCKETS];
static u32 store_used, store_mem;
#define BP_HASH 1024
static struct { u32 bp, bw, psm, w, h, when, lo, hi; StoreEntry *e; } bp_store[BP_HASH];
static inline u32 bp_idx(u32 bp) { return ((bp >> 5) ^ ((bp & 31) << 5)) & (BP_HASH - 1); }

/* Small cache of already unswizzled T8 indices: avoid repeating unswizzle_block when a texture uses several
 * palettes. */
#define UNSWIZ_CACHE 8
static struct { u64 pix_key; u32 w, h, used; u8 *idx; } unswiz_cache[UNSWIZ_CACHE];
static u32 unswiz_clock;

static u64 mix(u64 h, u64 v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15;
    return h ^ h >> 32;
}

/* Size is a multiple of 16. Accumulators a..d avoid copies between NEON registers. */
static u64 hash(const void *data, size_t size) {
    const u32 *p = data;
    const u32 K1 = 0x9E3779B1u;
    uint32x4_t k1 = vdupq_n_u32(K1);
#ifndef __arm__
    uint32x4_t k2 = vdupq_n_u32(K1 * K1);
#endif
    uint32x4_t a = {1, 2, 3, 4}, b = {5, 6, 7, 8}, c = {9, 10, 11, 12}, d = {13, 14, 15, 16};
    /* Horner over 64-byte steps (a = a*K + v), two at a time: (a*K + v)*K + w = a*K^2 + v*K + w. Wider groups run out of NEON
     * registers; this way the result lands in the accumulator itself, with no copies. */
#ifdef __arm__
    if (size >= 128) {
        size_t n = size / 128;
        uint32x2_t k = {K1, K1 * K1};
        /* pld two steps ahead, one per 32-byte line: a crowded frame checks ~2.6 MB of cached meshes here, copied long before
         * by the copy thread and no longer in the caches (untimed on the Vita). */
        __asm__("1:\n\t"
                "pld [%[p], #256]\n\tpld [%[p], #288]\n\tpld [%[p], #320]\n\tpld [%[p], #352]\n\t"
                "vld1.32 {d16-d19}, [%[p]]!\n\tvld1.32 {d20-d23}, [%[p]]!\n\t"
                "vld1.32 {d24-d27}, [%[p]]!\n\tvld1.32 {d28-d31}, [%[p]]!\n\t"
                "vmul.i32 %q[a], %q[a], %P[k][1]\n\tvmul.i32 %q[b], %q[b], %P[k][1]\n\t"
                "vmul.i32 %q[c], %q[c], %P[k][1]\n\tvmul.i32 %q[d], %q[d], %P[k][1]\n\t"
                "vmla.i32 %q[a], q8, %P[k][0]\n\tvmla.i32 %q[b], q9, %P[k][0]\n\t"
                "vmla.i32 %q[c], q10, %P[k][0]\n\tvmla.i32 %q[d], q11, %P[k][0]\n\t"
                "vadd.i32 %q[a], %q[a], q12\n\tvadd.i32 %q[b], %q[b], q13\n\t"
                "vadd.i32 %q[c], %q[c], q14\n\tvadd.i32 %q[d], %q[d], q15\n\t"
                "subs %[n], %[n], #1\n\tbne 1b"
                : [p] "+r"(p), [n] "+r"(n), [a] "+w"(a), [b] "+w"(b), [c] "+w"(c), [d] "+w"(d)
                : [k] "x"(k)
                : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31", "cc", "memory");
    }
#else
    for (size_t n = size / 128; n--; p += 32) {
        uint32x4x4_t v = vld1q_u32_x4(p), w = vld1q_u32_x4(p + 16);
        a = vaddq_u32(vmlaq_u32(vmulq_u32(a, k2), v.val[0], k1), w.val[0]);
        b = vaddq_u32(vmlaq_u32(vmulq_u32(b, k2), v.val[1], k1), w.val[1]);
        c = vaddq_u32(vmlaq_u32(vmulq_u32(c, k2), v.val[2], k1), w.val[2]);
        d = vaddq_u32(vmlaq_u32(vmulq_u32(d, k2), v.val[3], k1), w.val[3]);
    }
#endif
    if (size & 64) {
        uint32x4x4_t v = vld1q_u32_x4(p);
        a = vaddq_u32(vmulq_u32(a, k1), v.val[0]), b = vaddq_u32(vmulq_u32(b, k1), v.val[1]);
        c = vaddq_u32(vmulq_u32(c, k1), v.val[2]), d = vaddq_u32(vmulq_u32(d, k1), v.val[3]);
        p += 16;
    }
    for (size_t n = size % 64 / 16; n--; p += 4) a = vaddq_u32(vmulq_u32(a, k1), vld1q_u32(p));
    a = vaddq_u32(vmulq_u32(a, k1), veorq_u32(b, vshrq_n_u32(b, 15)));
    c = vaddq_u32(vmulq_u32(c, k1), veorq_u32(d, vshrq_n_u32(d, 15)));
    a = vaddq_u32(vmulq_u32(a, k1), veorq_u32(c, vshrq_n_u32(c, 15)));
    u32 t[4];
    vst1q_u32(t, a);
    return mix(mix(size, (u64)t[0] << 32 | t[1]), (u64)t[2] << 32 | t[3]);
}

unsigned long long lists_hash(const void *data, size_t size) { return hash(data, size); }
int (*lists_known)(const void *p, unsigned *bytes, unsigned long long *hash);

static void block_size(u32 psm, u32 *w, u32 *h) { *w = psm == CT32 ? 8 : psm == T4 ? 32 : 16; *h = psm == CT32 || psm == CT16 ? 8 : 16; }
static void swizzle_block(u8 *to, const u8 *from, u32 stride, int t4);

/* Materialize a lazy entry's swizzled blocks when individual blocks are read or the format changes. */
static void store_materialize(u32 slot) {
    StoreEntry *e = store_cache + slot;
    if (e->swizzled || !e->raw) return;
    u32 bx, by;
    block_size(e->psm, &bx, &by);
    u32 nx = e->w / bx, ny = e->h / by, bytes = e->nblocks * 256;
    u8 *sw = malloc(bytes);
    u64 *hs = malloc((size_t)e->nblocks * sizeof(u64));
    if (!sw || !hs) { free(sw); free(hs); return; }
    u32 stride = e->psm == T8 ? e->w : e->w / 2, k = 0;
    for (u32 y = 0; y < ny; y++)
        for (u32 x = 0; x < nx; x++, k++) {
            u8 *to = sw + (size_t)k * 256;
            const u8 *from = e->psm == T4 ? e->raw + (y * by * e->w + x * bx) / 2 : e->raw + (y * by * e->w + x * bx);
            swizzle_block(to, from, stride, e->psm == T4);
            hs[k] = hash(to, 256);
        }
    e->swizzled = sw, e->hashes = hs;
    store_mem += bytes;
    for (u32 b = e->ref_lo; b <= e->ref_hi; b++)
        if (!blocks[b].ptr && blocks[b].store_slot == slot) {
            u32 bk = blocks[b].store_k;
            blocks[b].ptr = sw + (size_t)bk * 256;
            blocks[b].hash = hs[bk];
        }
}

static inline const u8 *block_ptr(u32 block) {
    if (__builtin_expect(!blocks[block].ptr, 0)) store_materialize(blocks[block].store_slot);
    return blocks[block].ptr;
}

static inline u64 hash_of(u32 block) {
    if (!blocks[block].hash) blocks[block].hash = hash(block_ptr(block), 256);
    return blocks[block].hash;
}

/* Image block x, y: the GS orders blocks by page. */
static inline u32 block_at(u32 psm, u32 bp, u32 bw, u32 x, u32 y) {
    int tall = psm == T4 || psm == CT16;
    u32 pbw = psm == T4 || psm == T8 ? bw >> 1 : bw;
    u32 page = tall ? (y >> 3) * pbw + (x >> 2) : (y >> 2) * pbw + (x >> 3);
    if (tall) { u32 t = x; x = y; y = t; }
    return (bp + page * 32 + (x & 1) + (y & 1) * 2 + (x & 2) * 2 + (y & 2) * 4 + (x & 4) * 4) & (BLOCKS - 1);
}

static inline u32 row_base(u32 psm, u32 bp, u32 bw, u32 y) {
    u32 pbw = psm == T4 || psm == T8 ? bw >> 1 : bw;
    if (psm == T4 || psm == CT16) return bp + (y >> 3) * pbw * 32 + (y & 1) + (y & 2) * 2 + (y & 4) * 4;
    return bp + (y >> 2) * pbw * 32 + (y & 1) * 2 + (y & 2) * 4;
}

static inline u32 col_offset(u32 psm, u32 x) {
    static const u8 off8[8] = {0, 1, 4, 5, 16, 17, 20, 21};
    static const u8 off4[4] = {0, 2, 8, 10};
    return psm == T4 || psm == CT16 ? (x >> 2) * 32 + off4[x & 3] : (x >> 3) * 32 + off8[x & 7];
}

static void store_evict_slot(u32 slot) {
    StoreEntry *e = store_cache + slot;
    if (!e->swizzled && !e->raw) return;
    for (u32 i = 0; i < BP_HASH; i++)
        if (bp_store[i].e == e) bp_store[i].e = NULL;
    if (e->ref_lo <= e->ref_hi) {
        if (e->swizzled) {
            const u8 *lo = e->swizzled, *hi = lo + (size_t)e->nblocks * 256;
            for (u32 b = e->ref_lo; b <= e->ref_hi; b++)
                if (blocks[b].ptr >= lo && blocks[b].ptr < hi) {
                    memcpy(vram + b * 256, blocks[b].ptr, 256);
                    blocks[b].ptr = vram + b * 256, blocks[b].store_slot = 0xFFFF;
                }
        } else if (e->raw) {
            u32 bx, by;
            block_size(e->psm, &bx, &by);
            u32 nx = e->w / bx, stride = e->psm == T8 ? e->w : e->w / 2;
            for (u32 b = e->ref_lo; b <= e->ref_hi; b++)
                if (!blocks[b].ptr && blocks[b].store_slot == slot) {
                    u32 k = blocks[b].store_k, x = k % nx, y = k / nx;
                    const u8 *from = e->psm == T4 ? e->raw + (y * by * e->w + x * bx) / 2 : e->raw + (y * by * e->w + x * bx);
                    swizzle_block(vram + b * 256, from, stride, e->psm == T4);
                    blocks[b].ptr = vram + b * 256, blocks[b].store_slot = 0xFFFF;
                }
        }
    }
    u16 *pp = store_head + e->bucket;
    while (*pp != 0xFFFF && *pp != slot) pp = &store_cache[*pp].next;
    if (*pp == slot) *pp = e->next;
    if (e->swizzled) store_mem -= e->nblocks * 256;
    if (e->raw) store_mem -= e->size;
    free(e->raw), free(e->swizzled), free(e->hashes);
    e->raw = NULL, e->swizzled = NULL, e->hashes = NULL;
}

static StoreEntry *store_find(u64 data_hash, u32 size, u32 psm, u32 w, u32 h, u32 *out_bucket) {
    u32 b = (u32)mix(mix(data_hash, psm), (u64)w << 32 | h) & (STORE_BUCKETS - 1);
    *out_bucket = b;
    for (u16 i = store_head[b]; i != 0xFFFF; i = store_cache[i].next) {
        StoreEntry *e = store_cache + i;
        if (e->data_hash == data_hash && e->size == size && e->psm == psm && e->w == w && e->h == h) return e;
    }
    return NULL;
}

static StoreEntry *store_alloc(u32 nblocks, u32 size, int lazy, u32 bucket) {
    u32 bytes = lazy ? size : nblocks * 256;
    if (bytes > STORE_MEM_CAP) return NULL;
    while (store_mem + bytes > STORE_MEM_CAP && store_used) {
        u32 victim = 0, best = ~0u;
        for (u32 i = 0; i < store_used; i++)
            if ((store_cache[i].swizzled || store_cache[i].raw) && store_cache[i].last_used < best)
                best = store_cache[i].last_used, victim = i;
        if (best == ~0u) break;
        store_evict_slot(victim);
    }
    u32 slot = store_used;
    for (u32 i = 0; i < store_used; i++) if (!store_cache[i].swizzled && !store_cache[i].raw) { slot = i; break; }
    if (slot == STORE_CACHE) {
        u32 victim = 0;
        for (u32 i = 1; i < STORE_CACHE; i++)
            if (store_cache[i].last_used < store_cache[victim].last_used) victim = i;
        store_evict_slot(victim);
        slot = victim;
    } else if (slot == store_used) store_used++;
    StoreEntry *e = store_cache + slot;
    if (lazy) {
        u8 *raw = malloc(size);
        if (!raw) return NULL;
        e->raw = raw, e->swizzled = NULL, e->hashes = NULL;
    } else {
        u8 *sw = malloc(bytes);
        u64 *hs = malloc((size_t)nblocks * sizeof(u64));
        if (!sw || !hs) { free(sw); free(hs); return NULL; }
        e->raw = NULL, e->swizzled = sw, e->hashes = hs;
    }
    e->nblocks = nblocks, e->size = size, e->bucket = bucket, e->ref_lo = BLOCKS, e->ref_hi = 0;
    e->has_pix_key[0] = e->has_pix_key[1] = 0;
    e->next = store_head[bucket];
    store_head[bucket] = slot;
    store_mem += bytes;
    return e;
}

static void tex_ht_remove(u64 key) {
    if (!key) return;
    u32 h = (u32)mix(key, 0) & (TEX_HT - 1);
    while (tex_ht[h] >= 0 && cache[tex_ht[h]].key != key) h = (h + 1) & (TEX_HT - 1);
    if (tex_ht[h] < 0) return;
    u32 hole = h;
    for (u32 cur = (h + 1) & (TEX_HT - 1); tex_ht[cur] >= 0; cur = (cur + 1) & (TEX_HT - 1)) {
        u32 ideal = (u32)mix(cache[tex_ht[cur]].key, 0) & (TEX_HT - 1);
        if (((cur - ideal) & (TEX_HT - 1)) >= ((cur - hole) & (TEX_HT - 1))) {
            tex_ht[hole] = tex_ht[cur];
            hole = cur;
        }
    }
    tex_ht[hole] = -1;
}

static void tex_ht_insert(int slot) {
    u32 h = (u32)mix(cache[slot].key, 0) & (TEX_HT - 1);
    while (tex_ht[h] >= 0) h = (h + 1) & (TEX_HT - 1);
    tex_ht[h] = (short)slot;
}

/* 64 bytes per 4-row group, in table order. */
static uint8x8_t gather(const uint8x8x4_t half[2], const u8 *table) {
    uint8x8_t at = vld1_u8(table);
    return vtbx4_u8(vtbl4_u8(half[0], at), half[1], vsub_u8(at, vdup_n_u8(32)));
}

/* CT32 8x8 block (256 bytes): each row pair occupies 64 bytes, interleaving pixel pairs. */
static inline void swizzle_ct32_block(u8 *to, const u8 *from, u32 stride_bytes) {
    for (u32 r = 0; r < 4; r++, to += 64, from += stride_bytes * 2) {
        uint32x4_t r0a = vld1q_u32((const u32 *)from);
        uint32x4_t r0b = vld1q_u32((const u32 *)(from + 16));
        uint32x4_t r1a = vld1q_u32((const u32 *)(from + stride_bytes));
        uint32x4_t r1b = vld1q_u32((const u32 *)(from + stride_bytes + 16));
        vst1q_u32((u32 *)(to + 0),  vcombine_u32(vget_low_u32(r0a),  vget_low_u32(r1a)));
        vst1q_u32((u32 *)(to + 16), vcombine_u32(vget_high_u32(r0a), vget_high_u32(r1a)));
        vst1q_u32((u32 *)(to + 32), vcombine_u32(vget_low_u32(r0b),  vget_low_u32(r1b)));
        vst1q_u32((u32 *)(to + 48), vcombine_u32(vget_high_u32(r0b), vget_high_u32(r1b)));
    }
}

/* CT16 16x8 block (256 bytes): each row pair occupies 64 bytes; x=0..7 in low halves and x=8..15 in high
 * halves. */
static inline void swizzle_ct16_block(u8 *to, const u8 *from, u32 stride_bytes) {
    for (u32 r = 0; r < 4; r++, to += 64, from += stride_bytes * 2) {
        uint16x8x2_t z0 = vzipq_u16(vld1q_u16((const u16 *)from), vld1q_u16((const u16 *)(from + 16)));
        uint16x8x2_t z1 = vzipq_u16(vld1q_u16((const u16 *)(from + stride_bytes)), vld1q_u16((const u16 *)(from + stride_bytes + 16)));
        uint32x4_t r0a = vreinterpretq_u32_u16(z0.val[0]), r0b = vreinterpretq_u32_u16(z0.val[1]);
        uint32x4_t r1a = vreinterpretq_u32_u16(z1.val[0]), r1b = vreinterpretq_u32_u16(z1.val[1]);
        vst1q_u32((u32 *)(to + 0),  vcombine_u32(vget_low_u32(r0a),  vget_low_u32(r1a)));
        vst1q_u32((u32 *)(to + 16), vcombine_u32(vget_high_u32(r0a), vget_high_u32(r1a)));
        vst1q_u32((u32 *)(to + 32), vcombine_u32(vget_low_u32(r0b),  vget_low_u32(r1b)));
        vst1q_u32((u32 *)(to + 48), vcombine_u32(vget_high_u32(r0b), vget_high_u32(r1b)));
    }
}

/* Full T8 (16x16 pixels) or T4 (32x16) block, with STRIDE bytes per row. Each 4-row group goes to its 64 block
 * bytes; for T4, rows 0 and 1 supply low nibbles and rows 2 and 3 supply high nibbles. */
static void swizzle_block(u8 *to, const u8 *from, u32 stride, int t4) {
    for (u32 g = 0; g < 4; g++, to += 64) {
        uint8x8x4_t rows[2][2];
        for (u32 k = 0; k < 4; k++) {
            uint8x16_t row = vld1q_u8(from + (g * 4 + k) * stride);
            if (t4) {                                   /* 32 4-bit pixels: two rows of 16 */
                uint8x16x2_t two = vzipq_u8(vandq_u8(row, vdupq_n_u8(15)), vshrq_n_u8(row, 4));
                rows[k >> 1][k & 1] = (uint8x8x4_t){{vget_low_u8(two.val[0]), vget_high_u8(two.val[0]), vget_low_u8(two.val[1]), vget_high_u8(two.val[1])}};
            } else {
                rows[0][k >> 1].val[(k & 1) * 2] = vget_low_u8(row);
                rows[0][k >> 1].val[(k & 1) * 2 + 1] = vget_high_u8(row);
            }
        }
        for (u32 i = 0; i < 64; i += 8) {
            uint8x8_t b = gather(rows[0], swizzle[t4][g][0] + i);
            if (t4) b = vorr_u8(b, vshl_n_u8(gather(rows[1], swizzle[t4][g][1] + i), 4));
            vst1_u8(to + i, b);
        }
    }
}

/* Complete image received through GIF. If identical to the data already in those blocks, nothing to do. */
static void store(const u8 *data, size_t size, const u64 *r) {
    u32 bp = r[BITBLTBUF] >> 32 & 0x3FFF, bw = r[BITBLTBUF] >> 48 & 63, psm = r[BITBLTBUF] >> 56 & 63, bx, by;
    u32 left = r[TRXPOS] >> 32 & 0x7FF, top = r[TRXPOS] >> 48 & 0x7FF, w = r[TRXREG] & 0xFFF, h = r[TRXREG] >> 32 & 0xFFF;
    /* A DMA REF can contain exactly this image. Its copy job already hashed
     * the immutable destination before publishing it to the drawing thread. */
    unsigned known_bytes = 0;
    u64 data_hash;
    if (!(lists_known && lists_known(data, &known_bytes, &data_hash) && known_bytes == size)) data_hash = hash(data, size);
    u64 id = mix(mix(mix(data_hash, r[BITBLTBUF]), r[TRXPOS]), r[TRXREG]), now[] = {r[BITBLTBUF], r[TRXPOS], r[TRXREG]};
    __typeof__(uploads[0]) *u = uploads + (mix(mix(now[0], now[1]), now[2]) & (UPLOADS - 1));
    if (u->when && u->id == id && same_u32(u->regs, now, sizeof now)) {
        if (u->when == stores) return;              /* No stamp exceeds stores: nothing has changed since then */
        u32 p = u->pages[0];
        while (p <= u->pages[1] && page_stamp[p] <= u->when) p++;
        if (p > u->pages[1]) return;
    }
    block_size(psm, &bx, &by);
    if ((gfx_flags & GFX_TEX_CACHE) && !left && !top && w && h && !(w % bx) && !(h % by) && !(w & 1)) {
        u32 nx = w / bx, ny = h / by, nblocks = nx * ny;
        u32 low = BLOCKS, high = 0;
        if (blocks[bp & (BLOCKS - 1)].upload == id) {
            u32 unchanged = 1;
            for (u32 y = 0; y < ny; y++) {
                u32 yb = row_base(psm, bp, bw, y);
                for (u32 x = 0; x < nx; x++) {
                    u32 block = (yb + col_offset(psm, x)) & (BLOCKS - 1);
                    unchanged &= blocks[block].upload == id;
                    if (block < low) low = block;
                    if (block > high) high = block;
                }
            }
            if (unchanged) {
                *u = (__typeof__(*u)){{now[0], now[1], now[2]}, id, stores, {low >> 5, high >> 5}};
                return;
            }
        }
        u32 bucket;
        StoreEntry *e = store_find(data_hash, (u32)size, psm, w, h, &bucket);
        if (!e) {
            int lazy = psm == T8 || psm == T4;
            if ((e = store_alloc(nblocks, (u32)size, lazy, bucket))) {
                e->data_hash = data_hash, e->psm = psm, e->w = w, e->h = h;
                if (lazy) {
                    memcpy(e->raw, data, size);
                    u64 base_key = mix((u64)w << 32 | h, data_hash);
                    e->pix_key[0] = mix(psm << 8 | 0, base_key);
                    e->pix_key[1] = mix(psm << 8 | 5, base_key);
                    e->has_pix_key[0] = e->has_pix_key[1] = 1;
                } else {
                    u32 k = 0, stride_bytes = psm == CT32 ? w * 4 : w * 2;
                    for (u32 y = 0; y < ny; y++)
                        for (u32 x = 0; x < nx; x++, k++) {
                            u8 *to = e->swizzled + (size_t)k * 256;
                            if (psm == CT32) swizzle_ct32_block(to, data + ((y * by * w + x * bx) << 2), stride_bytes);
                            else swizzle_ct16_block(to, data + ((y * by * w + x * bx) << 1), stride_bytes);
                            e->hashes[k] = hash(to, 256);
                        }
                }
            }
        }
        if (e) {
            u32 st = ++stores;
            e->last_used = st;
            u16 eslot = (u16)(e - store_cache);
            const u8 *sw = e->swizzled;
            const u64 *hs = e->hashes;
            u32 pbw = psm == T4 || psm == T8 ? bw >> 1 : bw;
            u32 stride_raw = pbw * 32;
            u32 last_raw = row_base(psm, bp, bw, ny - 1) + col_offset(psm, nx - 1);
            int no_wrap = stride_raw > 0 && last_raw < BLOCKS;
            low = no_wrap ? bp : 0;
            high = no_wrap ? last_raw : BLOCKS - 1;
            if (low < e->ref_lo) e->ref_lo = low;
            if (high > e->ref_hi) e->ref_hi = high;
            if (psm == T4 || psm == CT16) {
                static const u8 off4[4] = {0, 2, 8, 10};
                u32 stride = pbw * 32, k = 0;
                for (u32 y = 0; y < ny; y++) {
                    u32 yb = bp + (y >> 3) * stride + (y & 1) + (y & 2) * 2 + (y & 4) * 4;
                    for (u32 x = 0; x < nx; x++, k++) {
                        u32 block = (yb + (x >> 2) * 32 + off4[x & 3]) & (BLOCKS - 1);
                        Block *blk = blocks + block;
                        if (sw) blk->ptr = sw + (size_t)k * 256, blk->hash = hs[k];
                        else blk->ptr = NULL, blk->hash = 0;
                        blk->store_slot = eslot, blk->store_k = (u16)k, blk->stamp = st, blk->upload = id;
                        page_stamp[block >> 5] = st;
                    }
                }
            } else {
                static const u8 off8[8] = {0, 1, 4, 5, 16, 17, 20, 21};
                u32 stride = pbw * 32, k = 0;
                for (u32 y = 0; y < ny; y++) {
                    u32 yb = bp + (y >> 2) * stride + (y & 1) * 2 + (y & 2) * 4;
                    for (u32 x = 0; x < nx; x++, k++) {
                        u32 block = (yb + (x >> 3) * 32 + off8[x & 7]) & (BLOCKS - 1);
                        Block *blk = blocks + block;
                        if (sw) blk->ptr = sw + (size_t)k * 256, blk->hash = hs[k];
                        else blk->ptr = NULL, blk->hash = 0;
                        blk->store_slot = eslot, blk->store_k = (u16)k, blk->stamp = st, blk->upload = id;
                        page_stamp[block >> 5] = st;
                    }
                }
            }
            *u = (__typeof__(*u)){{now[0], now[1], now[2]}, id, st, {low >> 5, high >> 5}};
            bp_store[bp_idx(bp)] = (__typeof__(bp_store[0])){bp, bw, psm, w, h, st, low >> 5, high >> 5, e};
            return;
        }
    }
    u32 unchanged = 1, low = BLOCKS, high = 0;
    for (u32 y = top / by; y * by < top + h; y++) {
        u32 yb = row_base(psm, bp, bw, y);
        for (u32 x = left / bx; x * bx < left + w; x++) {
            u32 block = (yb + col_offset(psm, x)) & (BLOCKS - 1);
            unchanged &= blocks[block].upload == id;
            low = block < low ? block : low, high = block > high ? block : high;
        }
    }
    *u = (__typeof__(*u)){{now[0], now[1], now[2]}, id, stores + !unchanged, {low >> 5, high >> 5}};
    if (unchanged) return;
    stores++;
    for (u32 y = top / by; y * by < top + h; y++)
        for (u32 x = left / bx; x * bx < left + w; x++) {
            u32 block = block_at(psm, bp, bw, x, y), sx = x * bx - left, sy = y * by - top;
            u8 *to = vram + block * 256;
            blocks[block].upload = id;
            blocks[block].hash = 0;
            page_stamp[block >> 5] = blocks[block].stamp = stores;
            if (x * bx >= left && y * by >= top && sx + bx <= w && sy + by <= h && !(w & 1)) {     /* bloque completo */
                blocks[block].ptr = to, blocks[block].store_slot = 0xFFFF;
                const u8 *from = data + (sy * w + sx) * (psm == CT32 ? 32 : psm == CT16 ? 16 : psm == T8 ? 8 : 4) / 8;
                if (psm == CT32) swizzle_ct32_block(to, from, w * 4);
                else if (psm == CT16) swizzle_ct16_block(to, from, w * 2);
                else swizzle_block(to, from, psm == T8 ? w : w / 2, psm == T4);
                continue;
            }
            if (blocks[block].ptr != to) memcpy(to, block_ptr(block), 256), blocks[block].ptr = to, blocks[block].store_slot = 0xFFFF;
            for (u32 j = 0; j < by; j++)
                for (u32 i = 0; i < bx; i++) {
                    u32 px = x * bx + i - left, py = y * by + j - top, at = py * w + px;      /* Outside the image, these values are huge */
                    if (px >= w || py >= h) continue;
                    if (psm == CT32) memcpy(to + cells32[j * 8 + i] * 4, data + at * 4, 4);
                    else if (psm == CT16) memcpy(to + (cells32[j * 8 + (i & 7)] * 2 + (i >> 3)) * 2, data + at * 2, 2);
                    else if (psm == T8) to[cells[0][j * 16 + i]] = data[at];
                    else {
                        u32 cell = cells[1][j * 32 + i], shift = (cell & 1) * 4;
                        to[cell >> 1] = (to[cell >> 1] & 0xF0 >> shift) | (data[at >> 1] >> (at & 1) * 4 & 15) << shift;
                    }
                }
        }
}

/* Color indices of a T8 (16x16) or T4 (32x16) block, by row. */
static void unswizzle_block(u8 *line, const u8 *block, int t4) {
    for (u32 g = 0; g < 4; g++, block += 64) {
        uint8x8x4_t bytes[2] = {vld1_u8_x4(block), vld1_u8_x4(block + 32)}, low[2], high[2];
        if (!t4) {
            for (u32 i = 0; i < 64; i += 8) vst1_u8(line + g * 64 + i, gather(bytes, unswizzle[0][g] + i));
            continue;
        }
        for (u32 k = 0; k < 8; k++) {                   /* Low nibbles for group rows 0 and 1, high nibbles for rows 2 and 3 */
            low[k >> 2].val[k & 3] = vand_u8(bytes[k >> 2].val[k & 3], vdup_n_u8(15));
            high[k >> 2].val[k & 3] = vshr_n_u8(bytes[k >> 2].val[k & 3], 4);
        }
        for (u32 i = 0; i < 128; i += 8) vst1_u8(line + g * 128 + i, gather(i < 64 ? low : high, unswizzle[1][g] + i));
    }
}

static inline void load_clut_chunk(u32 *dst, const u8 *chunk, uint32x4_t *amin, uint32x4_t *amax) {
    uint32x4_t q0 = vld1q_u32((const u32 *)(chunk + 0));
    uint32x4_t q1 = vld1q_u32((const u32 *)(chunk + 16));
    uint32x4_t q2 = vld1q_u32((const u32 *)(chunk + 32));
    uint32x4_t q3 = vld1q_u32((const u32 *)(chunk + 48));
    vst1q_u32(dst + 0,  vcombine_u32(vget_low_u32(q0),  vget_low_u32(q1)));
    vst1q_u32(dst + 4,  vcombine_u32(vget_low_u32(q2),  vget_low_u32(q3)));
    vst1q_u32(dst + 8,  vcombine_u32(vget_high_u32(q0), vget_high_u32(q1)));
    vst1q_u32(dst + 12, vcombine_u32(vget_high_u32(q2), vget_high_u32(q3)));
    uint32x4_t a0 = vshrq_n_u32(q0, 24), a1 = vshrq_n_u32(q1, 24), a2 = vshrq_n_u32(q2, 24), a3 = vshrq_n_u32(q3, 24);
    *amin = vminq_u32(*amin, vminq_u32(vminq_u32(a0, a1), vminq_u32(a2, a3)));
    *amax = vmaxq_u32(*amax, vmaxq_u32(vmaxq_u32(a0, a1), vmaxq_u32(a2, a3)));
}

static void load_clut(u32 psm, u32 clut, u32 colors[256], u32 *out_min, u32 *out_max) {
    uint32x4_t amin = vdupq_n_u32(255), amax = vdupq_n_u32(0);
    if (psm == T4) {
        load_clut_chunk(colors, block_ptr(clut & (BLOCKS - 1)), &amin, &amax);
    } else {
        const u8 *cb[4] = {
            block_ptr(clut & (BLOCKS - 1)), block_ptr((clut + 1) & (BLOCKS - 1)),
            block_ptr((clut + 2) & (BLOCKS - 1)), block_ptr((clut + 3) & (BLOCKS - 1))
        };
        /* The 256-color palette stores bits 3 and 4 swapped: each group of 16 entries is a 64 B range in cb[blk]. */
        for (u32 g = 0; g < 16; g++)
            load_clut_chunk(colors + g * 16, cb[(g & 1) | ((g >> 2) & 2)] + ((g >> 1) & 3) * 64, &amin, &amax);
    }
    uint32x2_t lo = vmin_u32(vget_low_u32(amin), vget_high_u32(amin));
    uint32x2_t hi = vmax_u32(vget_low_u32(amax), vget_high_u32(amax));
    *out_min = vget_lane_u32(vpmin_u32(lo, lo), 0);
    *out_max = vget_lane_u32(vpmax_u32(hi, hi), 0);
}

static u8 scan_alpha_class(const unsigned *pixels, u32 n, u32 clut_min, u32 clut_max) {
    if (clut_min == clut_max || clut_min >= 128) return (u8)clut_min;
    if (clut_min > 0 && clut_max < 128) return (u8)clut_min;
    /* Only distinguish 0 (CUT), 1..127 (blending) and >=128 (opaque): stop once the lowest possible value appears. */
    u32 i = 0;
    if (clut_min == 0) {
        u32 min = 255;
        uint32x4_t z = vdupq_n_u32(0), thr = vdupq_n_u32(128);
        int has_semi = 0;
        for (; i + 16 <= n; i += 16) {
            uint32x4_t a0 = vshrq_n_u32(vld1q_u32(pixels + i), 24);
            uint32x4_t a1 = vshrq_n_u32(vld1q_u32(pixels + i + 4), 24);
            uint32x4_t a2 = vshrq_n_u32(vld1q_u32(pixels + i + 8), 24);
            uint32x4_t a3 = vshrq_n_u32(vld1q_u32(pixels + i + 12), 24);
            uint32x4_t lo = vminq_u32(vminq_u32(a0, a1), vminq_u32(a2, a3));
            uint32x4_t eq0 = vceqq_u32(lo, z);
            uint32x2_t e0 = vorr_u32(vget_low_u32(eq0), vget_high_u32(eq0));
            if (vget_lane_u32(vpmax_u32(e0, e0), 0)) return 0;
            if (!has_semi) {
                uint32x4_t lt = vcltq_u32(lo, thr);
                uint32x2_t e1 = vorr_u32(vget_low_u32(lt), vget_high_u32(lt));
                if (vget_lane_u32(vpmax_u32(e1, e1), 0)) has_semi = 1;
            }
        }
        for (; i < n; i++) {
            u32 a = pixels[i] >> 24;
            if (!a) return 0;
            if (a < min) min = a;
        }
        return has_semi || min < 128 ? 1 : 128;
    }
    uint32x4_t thr = vdupq_n_u32(128);
    for (; i + 16 <= n; i += 16) {
        uint32x4_t a0 = vshrq_n_u32(vld1q_u32(pixels + i), 24);
        uint32x4_t a1 = vshrq_n_u32(vld1q_u32(pixels + i + 4), 24);
        uint32x4_t a2 = vshrq_n_u32(vld1q_u32(pixels + i + 8), 24);
        uint32x4_t a3 = vshrq_n_u32(vld1q_u32(pixels + i + 12), 24);
        uint32x4_t lo = vminq_u32(vminq_u32(a0, a1), vminq_u32(a2, a3));
        uint32x4_t lt = vcltq_u32(lo, thr);
        uint32x2_t e1 = vorr_u32(vget_low_u32(lt), vget_high_u32(lt));
        if (vget_lane_u32(vpmax_u32(e1, e1), 0)) return 1;
    }
    for (; i < n; i++)
        if ((pixels[i] >> 24) < 128) return 1;
    return 128;
}

static void t4_build_lut(const u32 colors[256], uint8x8x2_t pal[4]) {
    u8 ch[4][16];
    for (u32 i = 0; i < 16; i++) {
        u32 c = colors[i];
        ch[0][i] = c, ch[1][i] = c >> 8, ch[2][i] = c >> 16, ch[3][i] = c >> 24;
    }
    for (u32 k = 0; k < 4; k++) pal[k] = (uint8x8x2_t){{vld1_u8(ch[k]), vld1_u8(ch[k] + 8)}};
}

static inline uint8x8_t t4_emit8(unsigned *to, uint8x8_t idx, const uint8x8x2_t pal[4], uint8x8_t min_a) {
    uint8x8x4_t rgba = {{vtbl2_u8(pal[0], idx), vtbl2_u8(pal[1], idx), vtbl2_u8(pal[2], idx), vtbl2_u8(pal[3], idx)}};
    vst4_u8((u8 *)to, rgba);
    return vmin_u8(min_a, rgba.val[3]);
}

static const u8 *unswiz_t8_get(u64 pix_key, u32 bp, u32 bw, u32 w, u32 h) {
    for (u32 i = 0; i < UNSWIZ_CACHE; i++)
        if (unswiz_cache[i].idx && unswiz_cache[i].pix_key == pix_key && unswiz_cache[i].w == w && unswiz_cache[i].h == h)
            return unswiz_cache[i].used = ++unswiz_clock, unswiz_cache[i].idx;
    u32 slot = 0;
    for (u32 i = 0; i < UNSWIZ_CACHE; i++) {
        if (!unswiz_cache[i].idx) { slot = i; break; }
        if (unswiz_cache[i].used < unswiz_cache[slot].used) slot = i;
    }
    u8 *idx = realloc(unswiz_cache[slot].idx, (size_t)w * h);
    if (!idx) return NULL;
    unswiz_cache[slot] = (__typeof__(unswiz_cache[0])){pix_key, w, h, ++unswiz_clock, idx};
    u8 line[256];
    static const u8 off8[8] = {0, 1, 4, 5, 16, 17, 20, 21};
    u32 stride = (bw >> 1) * 32;
    for (u32 y = 0; y < h; y += 16) {
        u32 by = y >> 4;
        u32 yb = bp + (by >> 2) * stride + (by & 1) * 2 + (by & 2) * 4;
        for (u32 x = 0; x < w; x += 16) {
            u32 bx = x >> 4;
            u32 block = (yb + (bx >> 3) * 32 + off8[bx & 7]) & (BLOCKS - 1);
            unswizzle_block(line, block_ptr(block), 0);
            u32 n = 16 < w - x ? 16 : w - x;
            for (u32 j = 0; j < 16 && y + j < h; j++)
                memcpy(idx + (y + j) * w + x, line + j * 16, n);
        }
    }
    return idx;
}

static unsigned *convert(u32 psm, u32 bp, u32 bw, u32 w, u32 h, u32 clut, const u8 *raw, u64 pix_key, u8 *alpha) {
    u32 colors[256], bx, by, clut_min, clut_max;
    unsigned *pixels = malloc((size_t)w * h * 4);
    if (!pixels) return NULL;
    load_clut(psm, clut, colors, &clut_min, &clut_max);
    u32 total = w * h;
    if (psm == T4) {
        uint8x8x2_t pal[4];
        t4_build_lut(colors, pal);
        uint8x8_t min_a = vdup_n_u8(255);
        if (raw) {
            const u8 *src = raw;
            unsigned *dst = pixels;
            u32 i = 0;
            uint8x8_t mask15 = vdup_n_u8(15);
            for (; i + 16 <= total; i += 16, src += 8, dst += 16) {
                uint8x8_t b = vld1_u8(src);
                uint8x8x2_t two = vzip_u8(vand_u8(b, mask15), vshr_n_u8(b, 4));
                min_a = t4_emit8(dst, two.val[0], pal, min_a);
                min_a = t4_emit8(dst + 8, two.val[1], pal, min_a);
            }
            for (; i < total; i += 2, src++) {
                u8 v = *src;
                *dst++ = colors[v & 15];
                if (i + 1 < total) *dst++ = colors[v >> 4];
            }
        } else {
            u8 line[512];
            static const u8 off4[4] = {0, 2, 8, 10};
            u32 stride = (bw >> 1) * 32;
            for (u32 y = 0; y < h; y += 16) {
                u32 by_i = y >> 4;
                u32 yb = bp + (by_i >> 3) * stride + (by_i & 1) + (by_i & 2) * 2 + (by_i & 4) * 4;
                for (u32 x = 0; x < w; x += 32) {
                    u32 bx_i = x >> 5;
                    u32 block = (yb + (bx_i >> 2) * 32 + off4[bx_i & 3]) & (BLOCKS - 1);
                    unswizzle_block(line, block_ptr(block), 1);
                    u32 n = 32 < w - x ? 32 : w - x;
                    for (u32 j = 0; j < 16 && y + j < h; j++) {
                        const u8 *from = line + j * 32;
                        unsigned *to = pixels + (y + j) * w + x;
                        u32 i = 0;
                        for (; i + 8 <= n; i += 8) min_a = t4_emit8(to + i, vld1_u8(from + i), pal, min_a);
                        for (; i < n; i++) to[i] = colors[from[i]];
                    }
                }
            }
        }
        if (clut_min == clut_max || clut_min >= 128) *alpha = (u8)clut_min;
        else {
            uint8x8_t m = vpmin_u8(min_a, min_a);
            m = vpmin_u8(m, m);
            m = vpmin_u8(m, m);
            u8 lo = vget_lane_u8(m, 0);
            if (total < 16 && raw) lo = scan_alpha_class(pixels, total, clut_min, clut_max);
            *alpha = lo;
        }
        return pixels;
    }
    const u8 *lin = raw;
    if (!lin && (gfx_flags & GFX_TEX_CACHE) && total <= 131072u && w >= 16 && h >= 16)
        lin = unswiz_t8_get(pix_key, bp, bw, w, h);
    if (lin) {
        u32 i = 0;
        for (; i + 8 <= total; i += 8) {
            pixels[i]     = colors[lin[i]];
            pixels[i + 1] = colors[lin[i + 1]];
            pixels[i + 2] = colors[lin[i + 2]];
            pixels[i + 3] = colors[lin[i + 3]];
            pixels[i + 4] = colors[lin[i + 4]];
            pixels[i + 5] = colors[lin[i + 5]];
            pixels[i + 6] = colors[lin[i + 6]];
            pixels[i + 7] = colors[lin[i + 7]];
        }
        for (; i < total; i++) pixels[i] = colors[lin[i]];
    } else {
        u8 line[256];
        block_size(psm, &bx, &by);
        static const u8 off8[8] = {0, 1, 4, 5, 16, 17, 20, 21};
        u32 stride = (bw >> 1) * 32;
        for (u32 y = 0; y < h; y += by) {
            u32 by_i = y >> 4;
            u32 yb = bp + (by_i >> 2) * stride + (by_i & 1) * 2 + (by_i & 2) * 4;
            for (u32 x = 0; x < w; x += bx) {
                u32 bx_i = x >> 4;
                u32 block = (yb + (bx_i >> 3) * 32 + off8[bx_i & 7]) & (BLOCKS - 1);
                unswizzle_block(line, block_ptr(block), 0);
                for (u32 j = 0, n = bx < w - x ? bx : w - x; j < by && y + j < h; j++) {
                    const u8 *from = line + j * bx;
                    unsigned *to = pixels + (y + j) * w + x;
                    u32 i = 0;
                    for (; i + 4 <= n; i += 4) {
                        to[i]     = colors[from[i]];
                        to[i + 1] = colors[from[i + 1]];
                        to[i + 2] = colors[from[i + 2]];
                        to[i + 3] = colors[from[i + 3]];
                    }
                    for (; i < n; i++) to[i] = colors[from[i]];
                }
            }
        }
    }
    *alpha = scan_alpha_class(pixels, total, clut_min, clut_max);
    return pixels;
}

/* With GFX_TEX8, each texture is its 256-color palette followed by indices, one byte per pixel (also T4):
 * cur->h decodes and filters them in the shader. Minimum alpha of used colors; stop at the palette minimum,
 * usually found early in match textures (measured: marking every index costs 3 times as much). */
static u32 used_alpha_min(const u32 *colors, const u8 *idx, u32 n, u32 clut_min) {
    u8 a[256];
    for (u32 k = 0; k < 256; k++) a[k] = colors[k] >> 24;
    u32 m = 255;
    for (u32 i = 0; i < n; i++) {
        u32 v = a[idx[i]];
        if (v < m && (m = v) == clut_min) break;
    }
    return m;
}

/* As with scan_alpha_class, on colors already populated. */
static u8 index_alpha_class(const u32 *colors, const u8 *idx, u32 n, u32 clut_min, u32 clut_max) {
    if (clut_min == clut_max || clut_min >= 128 || (clut_min > 0 && clut_max < 128)) return (u8)clut_min;
    u32 m = used_alpha_min(colors, idx, n, clut_min);
    return !m ? 0 : m < 128 ? 1 : 128;
}

/* Palette (256 colors; T4 uses 16, the rest zero) and unswizzled indices. Return the block or NULL. */
static unsigned *palette_block(u32 psm, u32 clut, u32 n, u32 *clut_min, u32 *clut_max) {
    unsigned *block = malloc(1024 + n);
    if (!block) return NULL;
    if (psm == T4) memset(block + 16, 0, 960);
    load_clut(psm, clut, block, clut_min, clut_max);
    return block;
}

static unsigned *convert8(u32 psm, u32 bp, u32 bw, u32 w, u32 h, u32 clut, const u8 *raw, u8 *alpha) {
    u32 total = w * h, clut_min, clut_max;
    unsigned *block = palette_block(psm, clut, total, &clut_min, &clut_max);
    if (!block) return NULL;
    u8 *idx = (u8 *)(block + 256);
    if (psm == T4 && raw) {
        u32 i = 0;
        for (; i + 16 <= total; i += 16) {
            uint8x8_t b = vld1_u8(raw + i / 2);
            uint8x8x2_t two = vzip_u8(vand_u8(b, vdup_n_u8(15)), vshr_n_u8(b, 4));
            vst1q_u8(idx + i, vcombine_u8(two.val[0], two.val[1]));
        }
        for (; i < total; i++) idx[i] = raw[i / 2] >> (i & 1) * 4 & 15;
    } else if (raw) memcpy(idx, raw, total);
    else {
        int t4 = psm == T4;
        u8 line[512];
        static const u8 off4[4] = {0, 2, 8, 10}, off8[8] = {0, 1, 4, 5, 16, 17, 20, 21};
        u32 stride = (bw >> 1) * 32, bx = t4 ? 32 : 16;
        for (u32 y = 0; y < h; y += 16) {
            u32 by_i = y >> 4;
            u32 yb = t4 ? bp + (by_i >> 3) * stride + (by_i & 1) + (by_i & 2) * 2 + (by_i & 4) * 4
                        : bp + (by_i >> 2) * stride + (by_i & 1) * 2 + (by_i & 2) * 4;
            for (u32 x = 0; x < w; x += bx) {
                u32 bx_i = x / bx;
                u32 b = t4 ? yb + (bx_i >> 2) * 32 + off4[bx_i & 3] : yb + (bx_i >> 3) * 32 + off8[bx_i & 7];
                unswizzle_block(line, block_ptr(b & (BLOCKS - 1)), t4);
                u32 n = bx < w - x ? bx : w - x;
                for (u32 j = 0; j < 16 && y + j < h; j++) memcpy(idx + (y + j) * w + x, line + j * bx, n);
            }
        }
    }
    if (psm == T8) *alpha = index_alpha_class(block, idx, total, clut_min, clut_max);
    else if (clut_min == clut_max || clut_min >= 128) *alpha = (u8)clut_min;      /* T4: the minimum, as in convert */
    else {
        u32 m = used_alpha_min(block, idx, total, clut_min);
        *alpha = total < 16 && raw ? (!m ? 0 : m < 128 ? 1 : 128) : (u8)m;
    }
    return block;
}

/* Preview indices: one pixel per 4x4 group. */
static void preview_indices(u32 psm, u32 bp, u32 bw, u32 w, u32 h, const u8 *raw, u8 *dst) {
    u32 pw = w >> 2, ph = h >> 2;
    if (raw) {
        if (psm == T8) {
            for (u32 y = 0; y < ph; y++) {
                const u8 *src = raw + (size_t)(y * 4) * w;
                for (u32 x = 0; x < pw; x++) dst[y * pw + x] = src[x * 4];
            }
        } else {
            u32 row_bytes = w >> 1;
            for (u32 y = 0; y < ph; y++) {
                const u8 *src = raw + (size_t)(y * 4) * row_bytes;
                for (u32 x = 0; x < pw; x++) dst[y * pw + x] = src[x * 2] & 15;
            }
        }
    } else if (psm == T8) {
        static const u8 off8[8] = {0, 1, 4, 5, 16, 17, 20, 21};
        u32 stride = (bw >> 1) * 32;
        for (u32 y = 0; y < h; y += 16) {
            u32 by_i = y >> 4;
            u32 yb = bp + (by_i >> 2) * stride + (by_i & 1) * 2 + (by_i & 2) * 4;
            for (u32 x = 0; x < w; x += 16) {
                u32 bx_i = x >> 4;
                const u8 *b = block_ptr((yb + (bx_i >> 3) * 32 + off8[bx_i & 7]) & (BLOCKS - 1));
                for (u32 j = 0; j < 4; j++) {
                    u8 *to = dst + (size_t)((y >> 2) + j) * pw + (x >> 2);
                    const u16 *po = preview_off8 + j * 4;
                    to[0] = b[po[0]], to[1] = b[po[1]], to[2] = b[po[2]], to[3] = b[po[3]];
                }
            }
        }
    } else {
        static const u8 off4[4] = {0, 2, 8, 10};
        u32 stride = (bw >> 1) * 32;
        for (u32 y = 0; y < h; y += 16) {
            u32 by_i = y >> 4;
            u32 yb = bp + (by_i >> 3) * stride + (by_i & 1) + (by_i & 2) * 2 + (by_i & 4) * 4;
            for (u32 x = 0; x < w; x += 32) {
                u32 bx_i = x >> 5;
                const u8 *b = block_ptr((yb + (bx_i >> 2) * 32 + off4[bx_i & 3]) & (BLOCKS - 1));
                for (u32 j = 0; j < 4; j++) {
                    u8 *to = dst + (size_t)((y >> 2) + j) * pw + (x >> 2);
                    const u16 *po = preview_off4 + j * 8;
                    for (u32 i = 0; i < 8; i++) to[i] = b[po[i] >> 1] >> ((po[i] & 1) * 4) & 15;
                }
            }
        }
    }
}

/* 1/4x1/4 preview (16 times fewer pixels) to avoid spikes when many new textures arrive in one frame. Replace
 * with the full texture on subsequent frames as budget allows. */
static unsigned *convert_preview(u32 psm, u32 bp, u32 bw, u32 w, u32 h, u32 clut, const u8 *raw, u8 *alpha) {
    u32 n = (w >> 2) * (h >> 2), clut_min, clut_max;
    unsigned *block = palette_block(psm, clut, n, &clut_min, &clut_max);
    if (!block) return NULL;
    u8 *idx = (u8 *)(block + 256);
    preview_indices(psm, bp, bw, w, h, raw, idx);
    if (gfx_flags & GFX_TEX8) return *alpha = index_alpha_class(block, idx, n, clut_min, clut_max), block;
    unsigned *pixels = malloc((size_t)n * 4);
    if (pixels) {
        for (u32 i = 0; i < n; i++) pixels[i] = block[idx[i]];
        *alpha = scan_alpha_class(pixels, n, clut_min, clut_max);
    }
    free(block);
    return pixels;
}

/* Scene entry for the block from convert, convert8 or convert_preview. */
static Texture texture_of(u32 w, u32 h, u32 clamp, unsigned *pixels) {
    return gfx_flags & GFX_TEX8 ? (Texture){w, h, clamp, pixels + 256, pixels} : (Texture){w, h, clamp, pixels, NULL};
}

static inline StoreEntry *find_bs(u32 bp, u32 bw, u32 psm, u32 w, u32 h) {
    if (!(gfx_flags & GFX_TEX_CACHE)) return NULL;
    __typeof__(bp_store[0]) *bs = bp_store + bp_idx(bp);
    if (!bs->e || bs->bp != bp || bs->bw != bw || bs->psm != psm || bs->w != w || bs->h != h) return NULL;
    for (u32 p = bs->lo; p <= bs->hi; p++)
        if (page_stamp[p] > bs->when) return NULL;
    return bs->e;
}

/* Texture pages and palette blocks: if unchanged, the texture is unchanged too. */
static int changed(const u32 pages[2][2], u32 since) {
    if (since == stores) return 0;
    for (u32 p = pages[0][0]; p <= pages[0][1]; p++)
        if (page_stamp[p] > since) return 1;
    for (u32 b = pages[1][0]; b <= pages[1][1]; b++)
        if (blocks[b].stamp > since) return 1;
    return 0;
}

/* Texture for the current state, or -1. Identified by content: the game relocates it every frame. The game
 * fixes the detail level (LCM=1): that level suffices. */
static __typeof__(memos[0]) *last_tex_memo;

static int texture(const u64 *r) {
    u64 tex1 = r[TEX1];
    u32 max = tex1 >> 2 & 7, level = 0;
    if (max) {
        /* K is signed 12-bit with four fractional bits; L scales log2(1/Q). Match mip-nearest filters choose a
         * single level per batch. */
        float lod = (int)(tex1 >> 32 & 0xFFF);
        if (lod >= 2048) lod -= 4096;
        lod /= 16;
        if (!(tex1 & 1)) {
            u32 bits = r[RGBAQ] >> 32;
            float q;
            memcpy(&q, &bits, 4);
            if (isfinite(q) && q != 0) lod -= log2f(fabsf(q)) * (1 << (tex1 >> 19 & 3));
        }
        if (lod > 0) level = lod >= max ? max : (u32)(lod + 0.5f);
        if (level > 3) return warn("unsupported detail level (TEX1)", tex1), -1;
    }
    u64 now[] = {r[TEX0], r[TEX1], r[MIPTBP1], r[CLAMP]};
    now[1] |= (u64)level << 48;    /* The automatic level is also part of the key */
    __typeof__(memos[0]) *m = memos + (mix(mix(now[0], now[1]), now[2] ^ now[3]) & (MEMOS - 1));
    if (m->when && same_u32(m->regs, now, sizeof now) && cache[m->slot].key == m->key && !changed(m->pages, m->when)) {
        if (!cache[m->slot].preview || cache[m->slot].frame == frame_number || conv_budget_used >= CONV_BUDGET)
            return last_tex_memo = m, cache[m->slot].frame = frame_number, m->slot;
    }
    u64 tex = r[TEX0];
    u32 bp = tex & 0x3FFF, bw = tex >> 14 & 63, psm = tex >> 20 & 63, w = 1 << (tex >> 26 & 15), h = 1 << (tex >> 30 & 15);
    u32 clut = tex >> 37 & 0x3FFF, mode = tex >> 34 & 7, clamp = r[CLAMP], bx, by, low = BLOCKS, high = 0;
    if (!(tex & ~(3ULL << 35))) return -1;       /* Unassigned texture (celebration silhouettes: TBP=TBW=0, TFX only) */
    if ((psm != T8 && psm != T4) || (mode != 1 && mode != 7) || tex >> 51 & 0x3FF || w > 1024 || h > 1024) return warn("unsupported texture (TEX0)", tex), -1;
    if (r[CLAMP] != 0 && r[CLAMP] != 5) return warn("unsupported texture wrapping (CLAMP)", r[CLAMP]), -1;
    if (level) {
        u64 mip = r[MIPTBP1] >> 20 * (level - 1);
        bp = mip & 0x3FFF, bw = mip >> 14 & 63, w >>= level, h >>= level;
    }
    block_size(psm, &bx, &by);
    u64 pixels_at = (u64)bp | (u64)bw << 14 | (u64)psm << 20 | (u64)w << 32 | (u64)h << 48 | (u64)clamp << 62, pix_key;
    StoreEntry *bse = NULL;
    int bse_checked = 0;
    __typeof__(pixel_memos[0]) *pm = pixel_memos + (mix(pixels_at, 0) & (MEMOS - 1));
    if (pm->when && pm->regs == pixels_at && !changed(pm->pages, pm->when)) pix_key = pm->key, low = pm->pages[0][0] << 5, high = pm->pages[0][1] << 5;
    else {
        bse = find_bs(bp, bw, psm, w, h), bse_checked = 1;
        u32 ci = clamp != 0;
        if (bse && bse->has_pix_key[ci]) {
            __typeof__(bp_store[0]) *bs = bp_store + bp_idx(bp);
            pix_key = bse->pix_key[ci], low = bs->lo << 5, high = bs->hi << 5;
        } else {
            pix_key = mix(psm << 8 | clamp, (u64)w << 32 | h);
            if (psm == T4) {
                static const u8 off4[4] = {0, 2, 8, 10};
                u32 stride = (bw >> 1) * 32;
                for (u32 y = 0; y * by < h; y++) {
                    u32 yb = bp + (y >> 3) * stride + (y & 1) + (y & 2) * 2 + (y & 4) * 4;
                    for (u32 x = 0; x * bx < w; x++) {
                        u32 block = (yb + (x >> 2) * 32 + off4[x & 3]) & (BLOCKS - 1);
                        pix_key = mix(pix_key, hash_of(block));
                        if (block < low) low = block;
                        if (block > high) high = block;
                    }
                }
            } else {
                static const u8 off8[8] = {0, 1, 4, 5, 16, 17, 20, 21};
                u32 stride = (bw >> 1) * 32;
                for (u32 y = 0; y * by < h; y++) {
                    u32 yb = bp + (y >> 2) * stride + (y & 1) * 2 + (y & 2) * 4;
                    for (u32 x = 0; x * bx < w; x++) {
                        u32 block = (yb + (x >> 3) * 32 + off8[x & 7]) & (BLOCKS - 1);
                        pix_key = mix(pix_key, hash_of(block));
                        if (block < low) low = block;
                        if (block > high) high = block;
                    }
                }
            }
            if (bse) bse->pix_key[ci] = pix_key, bse->has_pix_key[ci] = 1;
        }
        *pm = (__typeof__(*pm)){pixels_at, pix_key, stores, {{low >> 5, high >> 5}, {1, 0}}};
    }
    u64 key = pix_key;
    if (psm == T4) key = mix(key, hash(block_ptr(clut & (BLOCKS - 1)), 64));
    else for (u32 i = 0; i < 4; i++) key = mix(key, hash_of((clut + i) & (BLOCKS - 1)));

    int slot = -1;
    for (u32 hi = (u32)mix(key, 0) & (TEX_HT - 1); tex_ht[hi] >= 0; hi = (hi + 1) & (TEX_HT - 1))
        if (cache[tex_ht[hi]].key == key) { slot = tex_ht[hi]; break; }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < TEXTURES; i++)
            if (cache[i].frame < cache[slot].frame) slot = i;
        if (cache[slot].frame == frame_number) return warn("too many textures in one frame", TEXTURES), -1;
        if (!bse_checked) bse = find_bs(bp, bw, psm, w, h);
        const u8 *raw = bse ? bse->raw : NULL;
        u32 px = w * h;
        int use_preview = (gfx_flags & GFX_TEX_CACHE) && frame_number > 1 && w >= 32 && h >= 32 &&
                          conv_budget_used > 0 && conv_budget_used + px > CONV_BUDGET;
        u8 alpha;
        unsigned *pixels = use_preview ? convert_preview(psm, bp, bw, w, h, clut, raw, &alpha)
                           : gfx_flags & GFX_TEX8 ? convert8(psm, bp, bw, w, h, clut, raw, &alpha)
                                                  : convert(psm, bp, bw, w, h, clut, raw, pix_key, &alpha);
        if (!pixels) return warn("out of memory for texture", px * 4), -1;
        tex_ht_remove(cache[slot].key);
        cache[slot].key = key, cache[slot].alpha = alpha, cache[slot].preview = (u8)use_preview, cache[slot].pixels = pixels;
        cur->texture[slot] = texture_of(use_preview ? w >> 2 : w, use_preview ? h >> 2 : h, clamp, pixels);
        tex_ht_insert(slot);
        if (!use_preview) conv_budget_used += px;
    } else if (cache[slot].preview && cache[slot].frame != frame_number &&
               (!(gfx_flags & GFX_TEX_CACHE) || conv_budget_used == 0 || conv_budget_used + w * h <= CONV_BUDGET)) {
        if (!bse_checked) bse = find_bs(bp, bw, psm, w, h);
        u8 alpha;
        const u8 *raw = bse ? bse->raw : NULL;
        unsigned *pixels = gfx_flags & GFX_TEX8 ? convert8(psm, bp, bw, w, h, clut, raw, &alpha) : convert(psm, bp, bw, w, h, clut, raw, pix_key, &alpha);
        if (pixels) {
            free(cache[slot].pixels);
            cache[slot].alpha = alpha, cache[slot].preview = 0, cache[slot].pixels = pixels;
            cur->texture[slot] = texture_of(w, h, clamp, pixels);
            conv_budget_used += w * h;
        }
    }
    cache[slot].frame = frame_number;
    memcpy(m->regs, now, sizeof now);
    m->key = key, m->slot = slot, m->when = stores;
    m->pages[0][0] = low >> 5, m->pages[0][1] = high >> 5, m->pages[1][0] = clut, m->pages[1][1] = psm == T8 ? clut + 3 : clut;
    if (m->pages[1][1] >= BLOCKS) m->pages[1][1] = BLOCKS - 1;      /* Shortcut: a palette wrapping at memory end is not monitored in full */
    last_tex_memo = m;
    return slot;
}

/* Flat color through the same shader: 128 for color and alpha, the neutral GS value (without texture the
 * vertex color passes through unchanged: 0xC0 is not white). */
static int white_texture(void) {
    for (u32 hi = (u32)mix(~(u64)0, 0) & (TEX_HT - 1); tex_ht[hi] >= 0; hi = (hi + 1) & (TEX_HT - 1))
        if (cache[tex_ht[hi]].key == ~(u64)0) return cache[tex_ht[hi]].frame = frame_number, tex_ht[hi];
    int slot = 0;
    for (int i = 1; i < TEXTURES; i++)
        if (cache[i].frame < cache[slot].frame) slot = i;
    if (cache[slot].frame == frame_number) return warn("too many textures in one frame", TEXTURES), -1;
    unsigned *pixels = calloc(1, 1028);           /* RGBA, or palette and index 0 (texture_of) */
    if (!pixels) return -1;
    *pixels = 0x80808080;
    tex_ht_remove(cache[slot].key);
    cache[slot].pixels = pixels, cache[slot].key = ~(u64)0, cache[slot].alpha = 128, cache[slot].preview = 0, cache[slot].frame = frame_number;
    cur->texture[slot] = texture_of(1, 1, 0, pixels);
    tex_ht_insert(slot);
    return slot;
}

/* --- Lotes --- */

static u64 reg[256];
static union { u32 u[1024][4]; int i[1024][4]; float f[1024][4]; } vu;
static u32 base, itop, mesh, cycle = 1, adding, mask;
static int row[4];
static int program = -1;                  /* -1: batch uses something unsupported and is not drawn */
static float lights[64], uv[4], camera[10];
static int has_camera, new_lights;      /* new_lights: changed since the last batch */
/* Mesh with a different projection in the same frame (screen center or scale/FOV): x' = cam_scale[0] * x +
 * cam_shift[0] * z, y' = cam_scale[1] * y + cam_shift[1] * z in camera space. Encoded in matrices; for
 * shadows, in flattening; with lights, undone in normals (scene.h, u_light[7], unused by the game). */
static float cam_shift[2], cam_scale[2] = {1, 1}, mesh_fog[2];
static int cam_xform, shifted_lights;     /* shifted_lights: the last added light set has a transform */

/* Converted mesh cache: recognizes the static VIF block between STROW and bone matrices. Vertices and indices
 * remain fixed in vertex[] and indexes[] between frames; dynamic data goes in temp_vertex[]/temp_indexes[]. */
#define MESHES 1536
#define MESH_BUCKETS 4096
#define MESH_NONE 0xFFFF
#define MESH_ARENA_WORDS (1u << 20)
#define TEMP_BIT DRAW_TEMP_BIT
typedef struct {
    u32 *raw;                             /* Original VIF block in mesh_arena */
    u64 hash;                             /* hash() of its whole 16-byte words: checking does not reread the copy */
    u64 known_hash;                       /* lists_known range it started (known_bytes, 0 if none) when saved: same bytes */
    u32 known_bytes;
    u32 words, v_at, vcount, first_rel, i_at, icount;
    u32 cycle, mask, limit[4];
    u16 mat_rel[MAX_BONES], next, bucket, next_seq;
    u8 groups, alpha, is_scene;
} Mesh;
static Mesh meshes[MESHES];
static u16 mesh_head[MESH_BUCKETS], mesh_prev = MESH_NONE;
static u32 *mesh_arena, mesh_arena_used;
static u32 mesh_used, pool_gen = 1, pool_verts, pool_indices, temp_verts, temp_indices;
static Mesh *active_mesh;
static u32 active_base;
/* Cached player mesh morphing (UNPACK V4_32 with mask C0C0C0C0 and cycle 4 over pos.xyz): stored here instead
 * of replaying the entire mesh in VU memory; morph_mark[k] == morph_gen marks vertex k as changed. As with
 * other cached meshes, assume nobody reads that VU area except its own drawing. */
static int morph_xyz[256][4];
static u32 morph_mark[256], morph_gen, morphing;
static int mesh_replay;
static const u32 *rec_start, *rec_end;
static u32 rec_state, rec_base, rec_cycle, rec_mask;
static float cam_fog[2];

static u32 mesh_bucket(const u32 *p) {
    u32 h = 2166136261u;
    h = (h ^ p[3]) * 0x9E3779B1u;  h = (h ^ p[4]) * 0x9E3779B1u;
    h = (h ^ p[5]) * 0x9E3779B1u;  h = (h ^ p[6]) * 0x9E3779B1u;
    h = (h ^ p[16]) * 0x9E3779B1u; h = (h ^ p[17]) * 0x9E3779B1u;
    h = (h ^ p[18]) * 0x9E3779B1u; h = (h ^ p[19]) * 0x9E3779B1u;
    h = (h ^ p[24]) * 0x9E3779B1u; h = (h ^ p[25]) * 0x9E3779B1u;
    h = (h ^ p[28]) * 0x9E3779B1u; h = (h ^ p[29]) * 0x9E3779B1u;
    h = (h ^ p[30]) * 0x9E3779B1u; h = (h ^ p[31]) * 0x9E3779B1u;
    return (h ^ h >> 16) & (MESH_BUCKETS - 1);
}

/* The incoming block is M's: same as same(p, m->raw, ...) but reading only the input (a 64-bit hash, as in store). */
static inline int mesh_is(const Mesh *m, const u32 *p, size_t avail) {
    u32 w = m->words, q = w & ~3u;
    return w <= avail && p[w >> 1] == m->raw[w >> 1] && p[w - 2] == m->raw[w - 2] && p[w >> 2] == m->raw[w >> 2] &&
           p[(w * 3) >> 2] == m->raw[(w * 3) >> 2] && same_u32(p + q, m->raw + q, (w & 3) * 4) && hash(p, q * 4) == m->hash;
}

static u32 find_bytes, rec_bytes;          /* lists_known range at the last mesh_find and at rec_start (0: none) */
static u64 find_hash, rec_hash;

/* A known range equal to the one M was saved from holds M's words (it contains them): same answer as mesh_is, unread. */
#define MESH_IS(m) ((find_bytes && (m)->known_bytes == find_bytes && (m)->known_hash == find_hash) || mesh_is(m, p, avail))

static Mesh *mesh_find(const u32 *p, size_t avail) {
    unsigned bytes = 0;
    unsigned long long h = 0;
    find_bytes = lists_known && lists_known(p, &bytes, &h) && bytes / 4 <= avail ? bytes : 0, find_hash = h;
    if ((gfx_flags & GFX_MESH_CACHE) && mesh_prev != MESH_NONE) {
        u16 pred = meshes[mesh_prev].next_seq;
        if (pred != MESH_NONE) {
            Mesh *m = meshes + pred;
            if (MESH_IS(m)) {
                mesh_prev = pred;
                return m;
            }
        }
    }
    for (u16 i = mesh_head[mesh_bucket(p)]; i != MESH_NONE; i = meshes[i].next) {
        Mesh *m = meshes + i;
        if (MESH_IS(m)) {
            if (mesh_prev != MESH_NONE) meshes[mesh_prev].next_seq = i;
            mesh_prev = i;
            return m;
        }
    }
    return NULL;
}

static void mesh_clear(void) {
    memset(mesh_head, 0xFF, sizeof mesh_head);
    mesh_used = mesh_arena_used = pool_verts = pool_indices = 0, active_mesh = NULL, morphing = 0, rec_state = 0;
    mesh_prev = MESH_NONE;
    pool_gen++;
}

static int mesh_save(const u32 *raw, u32 words, u32 v_at, u32 vcount, u32 first_rel, u32 i_at, u32 icount,
                     const u32 *matrices, u32 groups, u32 alpha, int is_scene) {
    if (mesh_used == MESHES || mesh_arena_used + words > MESH_ARENA_WORDS) return 0;
    if (!mesh_arena && !(mesh_arena = malloc((size_t)MESH_ARENA_WORDS * 4))) return 0;
    u32 *copy = mesh_arena + mesh_arena_used;
    mesh_arena_used += words;
    memcpy(copy, raw, words * 4);
    u32 slot = mesh_used++;
    Mesh *m = meshes + slot;
    m->known_bytes = raw == rec_start && words * 4 <= rec_bytes ? rec_bytes : 0, m->known_hash = rec_hash;
    m->raw = copy, m->hash = hash(copy, (words & ~3u) * 4), m->words = words, m->v_at = v_at, m->vcount = vcount, m->first_rel = first_rel, m->i_at = i_at, m->icount = icount;
    m->cycle = rec_cycle, m->mask = rec_mask;
    memcpy(m->limit, vu.u[0x1FD], 16);
    for (u32 k = 0; k < groups; k++) m->mat_rel[k] = (matrices[k] - mesh) & 1023;
    m->groups = groups, m->alpha = alpha, m->is_scene = is_scene;
    m->bucket = mesh_bucket(m->raw);
    m->next = mesh_head[m->bucket];
    m->next_seq = MESH_NONE;
    mesh_head[m->bucket] = slot;
    if (mesh_prev != MESH_NONE) meshes[mesh_prev].next_seq = (u16)slot;
    mesh_prev = (u16)slot;
    return 1;
}

static void mesh_replay_raw(Mesh *m, u32 at_base) {
    u32 old_base = base, old_cycle = cycle, old_adding = adding, old_mask = mask;
    int old_row[4];
    memcpy(old_row, row, sizeof row);
    base = at_base, cycle = 1, adding = 0, mask = 0;
    row[0] = row[1] = row[2] = row[3] = at_base;
    mesh_replay = 1;
    lists_vif(m->raw, m->words * 4);
    mesh_replay = 0;
    base = old_base, cycle = old_cycle, adding = old_adding, mask = old_mask;
    memcpy(row, old_row, sizeof row);
}

/* Leave VU memory as if the mesh and morphing had actually been unpacked. */
static __attribute__((noinline)) void mesh_replay_morph(Mesh *m, u32 at_base) {
    mesh_replay_raw(m, at_base);
    if (!morphing) return;
    morphing = 0;
    for (u32 k = 0; k < m->vcount; k++)
        if (morph_mark[k] == morph_gen) memcpy(vu.i[(at_base + m->first_rel + 4 * k) & 1023], morph_xyz[k], 12);
}

static int fade_front;                    /* Fade also covers objects nearer than the scoreboard (close-up players) */
static u32 masked;                        /* Last frame with focus regions in alpha */

/* GIF state + VU1 batch cache: validate exact GIF packet with same() and external state (TEST/FRAME/ZBUF and
 * texture). On a repeat, skip gif(), texture() and GS-state validation; defer reg[] writes while packets keep
 * the same register set, applying them before an external change or lists_end(). */
#define VU1_STATES 512
#define VU1_GIF_MAX 12
typedef struct {
    u32 pkt[VU1_GIF_MAX * 4];
    u64 test, frame, zbuf, scissor, tex_key;
    u32 pages[2][2], when, stores, frame_seen, tag, ext_gen, reg_mask;
    u16 size, slot, blend_fixed;
    u8 depth, fog, cut_cond, has_tex;
} Vu1State;
static Vu1State vu1_states[VU1_STATES];
static Vu1State *vu1_last, *deferred_vu1, *active_state;
static const u32 *vu1_record_pkt;
static u32 vu1_record_size, vu1_record_rmask, gs_ext_gen = 1;

static inline u32 vu1_state_tag(u32 size, int kind) {
    return size | ((u32)kind << 8) | (gfx_flags << 12);
}

static inline u32 vu1_state_idx(const u32 *pkt, u32 size, int kind) {
    u32 h = pkt[0] ^ pkt[4] ^ pkt[5] ^ ((u32)size << 16) ^ ((u32)kind << 24);
    if (size >= 5) h ^= pkt[8] ^ pkt[12] ^ pkt[16];
    return (u32)((h * 0x9E3779B1u) >> 23) & (VU1_STATES - 1);
}

static inline int vu1_pkt_eq(const u32 *a, const u32 *b, u32 size) {
    if (a[4] != b[4] || a[5] != b[5] || a[0] != b[0]) return 0;
    if (size == 8) return same_64(a, b) && same_64(a + 16, b + 16);
    if (size == 4) return same_64(a, b);
    return same(a, b, (size_t)size * 16);
}

static u32 vu1_gif_reg_mask(const u32 *pkt, u32 size) {
    u64 tag[2];
    memcpy(tag, pkt, 16);
    u32 loops = tag[0] & 0x7FFF, regs = tag[0] >> 60 ? tag[0] >> 60 : 16, mode = tag[0] >> 58 & 3;
    if (mode || regs != 1 || loops != size - 1 || (tag[1] & 0xF) != 0xE) return 0;
    u32 rmask = (tag[0] >> 46 & 1) ? 1u : 0u;
    for (u32 k = 1; k < size; k++) {
        switch (((const u8 *)(pkt + k * 4))[8]) {
        case PRIM:    rmask |= 1u << 0; break;
        case RGBAQ:   rmask |= 1u << 1; break;
        case TEX0:    rmask |= 1u << 2; break;
        case CLAMP:   rmask |= 1u << 3; break;
        case TEX1:    rmask |= 1u << 4; break;
        case MIPTBP1: rmask |= 1u << 5; break;
        case 0x36:    rmask |= 1u << 6; break;
        case FOGCOL:  rmask |= 1u << 7; break;
        case ALPHA:   rmask |= 1u << 8; break;
        default:      return 0;
        }
    }
    return rmask;
}

static void flush_deferred_vu1(void);

/* The game's NTSC (60 Hz) mode draws 512x448 centred on (2048, 2048), like PAL's 512x512: only the Y offset and the height change. */
#define NTSC_XYOFFSET 0x720000007000ull
static inline u32 screen_h(void) { return reg[XYOFFSET] == NTSC_XYOFFSET ? 448 : 512; }

/* GS SCISSOR_1 clipping: 0 if it covers the entire 512x512 screen (does not clip 16:9). */
static inline u64 active_scissor(void) {
    u64 s = reg[SCISSOR];
    if (!s) return 0;
    u32 x0 = s & 0x7FF, x1 = s >> 16 & 0x7FF, y0 = s >> 32 & 0x7FF, y1 = s >> 48 & 0x7FF;
    return !x0 && x1 >= 511 && !y0 && y1 >= screen_h() - 1 ? 0 : s;
}

/* Add a batch with indices [first, first + count), or merge into the previous batch if state matches. Return 1
 * if emitted. */
static int emit(int kind, const float (*matrices)[16], u32 bones, u32 first, u32 count, u32 alpha) {
    int slot = 0, fog;
    u32 blend, depth_out;
    if (active_state) {
        Vu1State *st = active_state;
        if (cur->draws == DRAWS || cur->bones + bones > BONES || cur->lights == LIGHTS) {
            warn("too many batches", cur->draws);
            if (first & TEMP_BIT) { if ((first & ~TEMP_BIT) + count == temp_indices) temp_indices = first & ~TEMP_BIT; }
            else if (first + count == pool_indices) pool_indices = first;
            return 0;
        }
        slot = st->slot;
        if (st->has_tex) {
            if (st->frame_seen != frame_number) cache[slot].frame = frame_number, st->frame_seen = frame_number;
            if (cache[slot].alpha < alpha) alpha = cache[slot].alpha;
            kind += st->cut_cond && !alpha;
        }
        fog = st->fog;
        blend = st->blend_fixed == 0xFFFF ? (u32)(alpha < 128) : st->blend_fixed;
        depth_out = st->depth;
    } else {
        int in_kind = kind;
        u64 p = reg[PRIM], test = reg[TEST];
        u32 depth = test >> 17 & 3, alpha_test = test & 0xFFFF;
        int use_focus = (gfx_flags & GFX_FOCUS) != 0, use_flat = (gfx_flags & GFX_FLAT) != 0;
        int raw_mask = reg[FRAME] >> 32 == 0xFFFFFF;
        if (!use_focus && (raw_mask || test == 0x3C003)) {
            if (first & TEMP_BIT) { if ((first & ~TEMP_BIT) + count == temp_indices) temp_indices = first & ~TEMP_BIT; }
            else if (first + count == pool_indices) pool_indices = first;
            return 0;
        }
        int mask = use_focus && raw_mask;                     /* Write alpha only */
        /* Close-up blur: the game stores each pixel's focus region in alpha according to depth, then pastes a
         * blurred copy over unfocused pixels using destination alpha test (DATE). FOCUS (cur->h) does that
         * here. */
        if (mask) masked = frame_number;
        else if (use_focus && test == 0x3C003 && masked == frame_number) kind = FOCUS;
        const char *bad = NULL;
        u64 value = 0;
        if ((p & 0x600) || (!(p & 0x10) != (kind == SHADOW) && kind != SCENE)) bad = "unsupported drawing (PRIM)", value = p;
        /* 0x44 normal, 0x2A opaque, 0x48 additive (Cs*As + Cd), 0x64 normal with fixed alpha FIX/128 (bits 32-39) */
        else if (reg[ALPHA] != 0x44 && reg[ALPHA] != 0x2A && reg[ALPHA] != 0x48 && (reg[ALPHA] & ~0xFF00000000ULL) != 0x64) bad = "unsupported blend (ALPHA)", value = reg[ALPHA];
        /* ATST=NEVER, AFAIL=RGB_ONLY: draw fade color; destination alpha is unused. */
        else if ((depth != 1 && depth != 2) || (kind != FOCUS && (!use_flat || alpha_test != 2) && alpha_test != 0x3001 && alpha_test != 0xD && alpha_test != 3 && alpha_test & ~0x1001)) bad = "unsupported test (TEST)", value = test;
        else if (!mask && reg[FRAME] & 0xFFFFFFFF3F000000) bad = "unsupported destination (FRAME)", value = reg[FRAME];
        else if (reg[ZBUF] >> 32 && !mask && kind != FOCUS) bad = "unsupported depth (ZBUF)", value = reg[ZBUF];
        else if (cur->draws == DRAWS || cur->bones + bones > BONES || cur->lights == LIGHTS) bad = "too many batches", value = cur->draws;
        if (bad) warn(bad, value);
        if (bad || (kind != SHADOW && (slot = kind == FOCUS ? TEXTURES : p & 0x10 ? texture(reg) : white_texture()) < 0)) {
            if (first & TEMP_BIT) { if ((first & ~TEMP_BIT) + count == temp_indices) temp_indices = first & ~TEMP_BIT; }
            else if (first + count == pool_indices) pool_indices = first;
            return 0;
        }
        u32 fix = reg[ALPHA] >> 32 & 0xFF;
        u16 blend_fixed = !(p & 0x40) || reg[ALPHA] == 0x2A ? 0 : reg[ALPHA] == 0x48 ? 2
                          : (reg[ALPHA] & 0xFF) == 0x64 ? (fix < 128 ? (u16)(0x100 | fix) : 0)
                          : kind == SHADOW ? 1 : 0xFFFF;
        u32 no_z = alpha_test == 0x1001 || alpha_test == 0x3001;
        depth_out = mask ? 2 : depth != 2 || fade_front ? 0 : no_z ? 3 : 1;
        fog = (p & 0x20) != 0;
        if (vu1_record_pkt && !raw_mask && test != 0x3C003 && kind != FOCUS && !fade_front) {
            u32 rmask = vu1_record_rmask;
            int need_tex = in_kind != SHADOW && (p & 0x10);
            int auto_lod = need_tex && (reg[TEX1] >> 2 & 7) && !(reg[TEX1] & 1);
            if ((rmask & 0x101) == 0x101 && (!need_tex || (rmask & 0x3C) == 0x3C) && !auto_lod) {
                Vu1State *e = vu1_states + vu1_state_idx(vu1_record_pkt, vu1_record_size, in_kind);
                memcpy(e->pkt, vu1_record_pkt, (size_t)vu1_record_size * 16);
                e->test = test, e->frame = reg[FRAME], e->zbuf = reg[ZBUF], e->scissor = reg[SCISSOR];
                e->tag = vu1_state_tag(vu1_record_size, in_kind), e->ext_gen = gs_ext_gen;
                e->reg_mask = rmask, e->size = (u16)vu1_record_size, e->slot = (u16)slot;
                e->depth = (u8)depth_out, e->fog = (u8)fog;
                e->cut_cond = (u8)((alpha_test & 0xF) == 0xD && depth == 2);
                e->blend_fixed = blend_fixed;
                e->frame_seen = frame_number;
                if (in_kind == SHADOW) e->has_tex = 0;
                else if (p & 0x10) {
                    e->has_tex = 1, e->tex_key = last_tex_memo->key;
                    memcpy(e->pages, last_tex_memo->pages, sizeof e->pages);
                    e->when = last_tex_memo->when, e->stores = stores;
                } else {
                    e->has_tex = 1, e->tex_key = ~(u64)0;
                    e->pages[0][0] = 1, e->pages[0][1] = 0, e->pages[1][0] = 1, e->pages[1][1] = 0;
                    e->when = e->stores = stores;
                }
                vu1_last = e;
            }
        }
        if (kind != SHADOW && kind != FOCUS) {
            if (cache[slot].alpha < alpha) alpha = cache[slot].alpha;
            kind += (alpha_test & 0xF) == 0xD && depth == 2 && !alpha;    /* Without depth testing, which pixels write depth does not matter */
        }
        blend = blend_fixed == 0xFFFF ? (u32)(alpha < 128) : blend_fixed;
    }
    float moved[MAX_BONES][16], lv[64];
    const float *lsrc = lights;
    if (__builtin_expect(cam_xform, 0)) {
        if (kind != FOCUS && bones <= MAX_BONES) {
            if (kind == SHADOW) {           /* Flattening follows the matrices: transform its result */
                memcpy(lv, lights, sizeof lv), lsrc = lv;
                for (int k = 0; k < 4; k++) {
                    lv[k * 4]     = cam_scale[0] * lv[k * 4]     + cam_shift[0] * lv[k * 4 + 2];
                    lv[k * 4 + 1] = cam_scale[1] * lv[k * 4 + 1] + cam_shift[1] * lv[k * 4 + 2];
                }
            } else {
                for (u32 b = 0; b < bones; b++) {
                    memcpy(moved[b], matrices[b], 64);
                    for (int k = 0; k < 4; k++) {
                        moved[b][k * 4]     = cam_scale[0] * moved[b][k * 4]     + cam_shift[0] * moved[b][k * 4 + 2];
                        moved[b][k * 4 + 1] = cam_scale[1] * moved[b][k * 4 + 1] + cam_shift[1] * moved[b][k * 4 + 2];
                    }
                }
                matrices = (const float (*)[16])moved;
            }
        }
        if (kind == PLAYER || kind == PLAYER_CUT) {
            memcpy(lv, lights, sizeof lv), lsrc = lv;
            lv[28] = cam_shift[0], lv[29] = cam_shift[1];
            lv[30] = 1.0f / cam_scale[0] - 1.0f, lv[31] = 1.0f / cam_scale[1] - 1.0f;
        }
    }
    Draw *last = cur->draws ? draw + cur->draws - 1 : NULL;
    u32 at = cur->bones, lit = 0;
    if (last && last->bones == bones && ((const u32a *)bone[last->bone])[12] == ((const u32a *)matrices)[12] &&
        (bones == 1 ? same_64(bone[last->bone], matrices) : same(bone[last->bone], matrices, bones * 64))) at = last->bone;
    else {
        if (matrices != (const float (*)[16])(bone + cur->bones)) memcpy(bone[cur->bones], matrices, bones * 64);
        cur->bones += bones;
    }
    if (kind != SCENE && kind != SCENE_CUT) {
        size_t lbytes = kind == SHADOW ? 96 : sizeof lights;
        if ((!new_lights && lsrc == lights && !shifted_lights) || (last && (last->program == SHADOW) == (kind == SHADOW) && last->program != SCENE && last->program != SCENE_CUT &&
                            same(light[last->light], lsrc, lbytes)))
            lit = last ? last->light : 0;
        else lit = cur->lights++, memcpy(light[lit], lsrc, lbytes);
        shifted_lights = lsrc != lights;
        new_lights = 0;
    }
    Draw *d = draw + cur->draws;
    u64 sc = active_scissor();
    scissor[cur->draws] = sc;
    /* blend (cur->h): 0 off, 1 normal, 2 additive, 0x100 + FIX normal with fixed alpha. depth (cur->h): 0 no
     * test or write (ALWAYS), 1 test and write, 2 focus regions (alpha only, no Z), 3 test without write
     * (AFAIL=FB_ONLY/RGB_ONLY with ZTST=GEQUAL, e.g. goal net). */
    *d = (Draw){kind, slot, blend, depth_out, at, bones, lit, {fog ? mesh_fog[0] : 1, fog ? mesh_fog[1] : 0},
                {uv[0], uv[1], uv[2], uv[3]}, first, count};
    if (last && last->first + last->count == first && scissor[cur->draws - 1] == sc && same_u32(last, d, offsetof(Draw, first))) last->count += count;
    else cur->draws++;
    return 1;
}

/* Convert a nonempty VU1 index strip to triangles. Return its end, or NULL if an index is outside the mesh. */
static __attribute__((noinline)) u16 *strip(u16 *out, const u32 *i, const u32 *stop, u32 first, u32 count, u32 at) {
    u32 a, b = ((*i & 0x7FFF) - first) >> 2, c = b;
    while (++i < stop) {
        a = b, b = c, c = ((*i & 0x7FFF) - first) >> 2;
        if (*i & 0x8000 || a == b || b == c || a == c) continue;                  /* The game submits empty triangles */
        if (a >= count || b >= count || c >= count) { warn("index outside mesh", *i); return NULL; }
        out[0] = at + a, out[1] = at + b, out[2] = at + c, out += 3;
    }
    return out;
}

static float flat_w_from_z(u32 z_gs, const float cam[10], float fallback);

/* Mesh prepared by VU1: vertex groups sharing bones and an index strip list. */
static void draw_mesh(void) {
    float palette[MAX_BONES][16];
    if (has_camera) {
        if (same_u32(vu.f[0x1FE], camera, 32) && vu.u[0x3FE][2] == ((const u32a *)camera)[8] && vu.u[0x3FF][2] == ((const u32a *)camera)[9]) {
            cam_xform = 0, cam_scale[0] = cam_scale[1] = 1, cam_shift[0] = cam_shift[1] = 0;
            mesh_fog[0] = cam_fog[0], mesh_fog[1] = cam_fog[1];
        } else {
            if (vu.u[0x3FE][2] != ((const u32a *)camera)[8] || vu.u[0x3FF][2] != ((const u32a *)camera)[9] ||
                !camera[0] || !camera[1] || !vu.f[0x1FE][0] || !vu.f[0x1FE][1]) {
                warn("multiple cameras in one frame", vu.u[0x1FE][0]);
                return;
            }
            cam_scale[0] = vu.f[0x1FE][0] / camera[0], cam_scale[1] = vu.f[0x1FE][1] / camera[1];
            cam_shift[0] = (vu.f[0x1FF][0] - camera[4]) / camera[0], cam_shift[1] = (vu.f[0x1FF][1] - camera[5]) / camera[1];
            cam_xform = cam_scale[0] != 1.0f || cam_scale[1] != 1.0f || cam_shift[0] != 0.0f || cam_shift[1] != 0.0f;
            mesh_fog[0] = vu.f[0x1FF][3] / 256, mesh_fog[1] = vu.f[0x1FE][3] / 256;
        }
    } else {
        float old_cam[10];
        memcpy(old_cam, camera, sizeof old_cam);
        memcpy(camera, vu.f[0x1FE], 32), camera[8] = vu.f[0x3FE][2], camera[9] = vu.f[0x3FF][2];
        /* scene.h always projects around (2048, 2048): compensate with cam_shift if the first mesh is off-center. */
        camera[4] = 2048.0f, camera[5] = 2048.0f;
        if (temp_verts && old_cam[0] && old_cam[1] && camera[0] && camera[1]) {
            float rx = old_cam[0] / camera[0], ry = old_cam[1] / camera[1];
            for (u32 i = 0; i < temp_verts; i++) {
                float w_old = temp_vertex[i].pos[2];
                float w_new = (temp_z[i] & 0x80000000u) ? flat_w_from_z(temp_z[i] & 0x7FFFFFFFu, camera, w_old) : w_old;
                float rw = w_old ? w_new / w_old : 1.0f;
                temp_vertex[i].pos[0] *= rx * rw;
                temp_vertex[i].pos[1] *= ry * rw;
                temp_vertex[i].pos[2] = w_new;
            }
        }
        cam_fog[0] = mesh_fog[0] = camera[7] / 256, cam_fog[1] = mesh_fog[1] = camera[3] / 256, has_camera = 1;
        cam_scale[0] = cam_scale[1] = 1;
        if (camera[0] && camera[1] && (vu.f[0x1FF][0] != camera[4] || vu.f[0x1FF][1] != camera[5])) {
            cam_shift[0] = (vu.f[0x1FF][0] - camera[4]) / camera[0], cam_shift[1] = (vu.f[0x1FF][1] - camera[5]) / camera[1];
            cam_xform = 1;
        } else cam_shift[0] = cam_shift[1] = 0, cam_xform = 0;
    }
    if (active_mesh && mesh == active_base) {
        Mesh *m = active_mesh;
        int ok = m->is_scene == (program == SCENE) && (!m->is_scene || same_u32(vu.u[0x1FD], m->limit, 16));
        const float (*src_mat)[16] = NULL;
        if (ok) {
            u32 groups = m->groups;
            if (groups == 1 && (gfx_flags & GFX_MESH_CACHE)) {
                u32 at = (m->mat_rel[0] + mesh) & 1023;
                if (at > 1020) ok = 0;
                else src_mat = (const float (*)[16])vu.f[at];
            } else {
                float (*dst)[16] = cur->bones + groups <= BONES ? bone + cur->bones : palette;
                for (u32 k = 0; k < groups; k++) {
                    u32 at = (m->mat_rel[k] + mesh) & 1023;
                    if (at > 1020) { ok = 0; break; }
                    vst1q_u32_x4((u32 *)dst[k], vld1q_u32_x4(vu.u[at]));
                }
                src_mat = (const float (*)[16])dst;
            }
        }
        if (ok && morphing && (temp_verts + m->vcount > TEMP_VERTS || temp_indices + m->icount > TEMP_INDICES)) ok = 0;
        if (ok && morphing) {
            /* Copy cached vertices to the frame buffer with new positions and shifted indices. */
            Vertex *to = temp_vertex + temp_verts;
            memcpy(to, vertex + m->v_at, m->vcount * sizeof(Vertex));
            for (u32 k = 0; k < m->vcount; k++)
                if (morph_mark[k] == morph_gen) {
                    float32x4_t pos = vcvtq_n_f32_s32(vld1q_s32(morph_xyz[k]), 4);
                    vst1_f32(to[k].pos, vget_low_f32(pos)), to[k].pos[2] = vgetq_lane_f32(pos, 2);
                }
            const u16 *from = indexes + m->i_at;
            u16 *ito = temp_indexes + temp_indices;
            uint16x8_t delta = vdupq_n_u16((u16)(temp_verts - m->v_at));
            u32 i = 0, n = m->icount;
            for (; i + 8 <= n; i += 8) vst1q_u16(ito + i, vaddq_u16(vld1q_u16(from + i), delta));
            for (; i < n; i++) ito[i] = from[i] + (u16)(temp_verts - m->v_at);
            u32 at = temp_indices;
            temp_verts += m->vcount, temp_indices += n, active_mesh = NULL, morphing = 0;
            emit(program, src_mat, m->groups, at | TEMP_BIT, n, m->alpha);
            return;
        }
        if (ok) {
            active_mesh = NULL;
            if (m->icount) emit(program, src_mat, m->groups, m->i_at, m->icount, m->alpha);
            return;
        }
        active_mesh = NULL;
        mesh_replay_morph(m, mesh);
    }
    const u32 *head = vu.u[mesh], *list = vu.u[mesh + 1];
    u32 first = head[2], start = list[2], end = list[3], count = 0, groups = 0, alpha = 128, matrices[MAX_BONES];
    if (mesh > 1021 || first > 1024 || end > 1024 || start > end) { warn("unsupported mesh", (u64)first << 32 | end); return; }
    int can_cache = rec_state == 3 && rec_base == mesh && mesh_used < MESHES && mesh_arena_used + (u32)(rec_end - rec_start) <= MESH_ARENA_WORDS;
    rec_state = 0;
    /* When caching, write directly into the fixed buffer; otherwise use the temporary frame buffer. */
    Vertex *vbuf = can_cache ? vertex : temp_vertex;
    u32 v_at = can_cache ? pool_verts : temp_verts;
    u32 v_max = can_cache ? POOL_VERTS : TEMP_VERTS;
    if (can_cache && (v_at + 256 > POOL_VERTS || pool_indices + (end - start) * 12 > POOL_INDICES))
        can_cache = 0, vbuf = temp_vertex, v_at = temp_verts, v_max = TEMP_VERTS;
    for (u32 g = mesh + 2; g < first; g += 2) {
        u32 kind = vu.u[g][1], begin = vu.u[g][2], stop = vu.u[g][3], used[4] = {0}, weights = kind % 8 / 2 + 1;
        if ((kind != 8) != (program != SCENE) || kind & 1 || kind > 8 || begin > stop || stop > 1024 || (stop - begin) & 3 || begin != first + count * 4) {
            warn("unsupported mesh", (u64)kind << 32 | begin << 16 | stop);
            return;
        }
        if (v_at + count + (stop - begin) / 4 > v_max) { warn("too many vertices", pool_verts + temp_verts); return; }
        for (u32 i = 0; i < weights; i++) {
            u32 at = vu.u[g + 1][i], k = 0;
            while (k < groups && matrices[k] != at) k++;
            if (k == MAX_BONES || at > 1020) { warn("too many bones", at); return; }
            if (k == groups) memcpy(palette[k], vu.f[at], 64), matrices[groups++] = at;
            used[i] = k;
        }
        u32 bones = used[0] | used[1] << 8 | used[2] << 16 | used[3] << 24;
        const float32x4_t one = {1, 0, 0, 0};
        /* Integer min(color, limit) equals min(color, integer limit) */
        const uint32x4_t limit = vminq_u32(vcvtq_u32_f32(vmaxq_f32(vld1q_f32(vu.f[0x1FD]), vdupq_n_f32(0))), vdupq_n_u32(255));
        const int32x4_t mask = {-1, -(weights > 1), -(weights > 2), -(weights > 3)};
        Vertex *to = vbuf + v_at + count;
        for (u32 v = begin; v < stop; v += 4, to++) {           /* Each write overwrites the end of the previous one */
            vst1q_f32(to->pos, vcvtq_n_f32_s32(vld1q_s32(vu.i[v]), 4));
            vst1_f32(to->uv, vcvt_n_f32_s32(vshl_n_s32(vld1_s32(vu.i[v + 3]), 16), 28));
            u32 color = 0x80808080;
            if (kind == 8) {                                    /* color ya calculado, limitado */
                uint16x4_t c = vmovn_u32(vminq_u32(vld1q_u32(vu.u[(vu.u[v][3] + mesh) & 1023]), limit));
                color = vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(c, c))), 0);
                if (color >> 24 < alpha) alpha = color >> 24;
            }
            memcpy(to->color, &color, 4);
            vst1q_f32(to->normal, vcvtq_n_f32_s32(vld1q_s32(vu.i[v + 1]), 12));
            memcpy(to->bone, &bones, 4);
            vst1q_f32(to->weight, weights == 1 ? one : vcvtq_n_f32_s32(vandq_s32(vld1q_s32(vu.i[v + 2]), mask), 12));
        }
        count += (stop - begin) / 4;
    }
    u16 *ibuf = can_cache ? indexes : temp_indexes;
    u32 i_at = can_cache ? pool_indices : temp_indices;
    u32 i_max = can_cache ? POOL_INDICES : TEMP_INDICES;
    if (i_at + (end - start) * 12 > i_max) { warn("too many indices", pool_indices + temp_indices); return; }
    u16 *out = start < end ? strip(ibuf + i_at, vu.u[start], vu.u[end], first, count, v_at) : ibuf + i_at;
    if (!out) return;
    u32 icount = out - (ibuf + i_at);
    if (!icount) {
        if (can_cache) mesh_save(rec_start, rec_end - rec_start, v_at, 0, 0, 0, 0, matrices, groups, alpha, program == SCENE);
        return;
    }
    if (can_cache) {
        pool_indices += icount;
        if (emit(program, (const float (*)[16])palette, groups, i_at, icount, alpha)) {
            pool_verts += count;
            mesh_save(rec_start, rec_end - rec_start, v_at, count, (first - mesh) & 1023, i_at, icount, matrices, groups, alpha, program == SCENE);
        }
    } else {
        u32 from = temp_indices;
        temp_indices += icount;
        temp_verts += count;
        emit(program, (const float (*)[16])palette, groups, from | TEMP_BIT, icount, alpha);
    }
}

/* --- GS --- */

static struct { float x, y, w, u, v; u32 color, z_gs; u8 flat, use_z; } corner[3];
static __typeof__(corner[0]) fan_anchor;
static u32 corners;
static float flat_depth;                  /* Distance for nonperspective elements */
static void flat_triangle(u64 p);

/* Map a GS integer Z value (larger = closer) to camera-space W matching cam[]'s NDC Z = cam[8] + cam[9]/W.
 * Clamps W so NDC Z stays strictly inside [-0.9999, +0.9999] to avoid OpenGL near/far clipping. */
static float flat_w_from_z(u32 z_gs, const float cam[10], float fallback) {
    if (cam[2] <= 0.0f || cam[9] >= 0.0f) return fallback;
    float denom = (float)z_gs - cam[6];
    float w = denom > 0.0f ? cam[2] / denom : 1e7f;
    float w_near = -cam[9] / (cam[8] + 0.9999f);
    if (w_near > 0.0f && w < w_near) w = w_near;
    if (cam[8] > 0.9999f) {
        float w_far = -cam[9] / (cam[8] - 0.9999f);
        if (w_far > w_near && w > w_far) w = w_far;
    } else if (w > 1e7f) w = 1e7f;
    return w;
}

static const float inv_pow2[16] = {
    1.0f, 0.5f, 0.25f, 0.125f, 0.0625f, 0.03125f, 0.015625f, 0.0078125f,
    0.00390625f, 0.001953125f, 0.0009765625f, 0.00048828125f,
    0.000244140625f, 0.0001220703125f, 0.00006103515625f, 0.000030517578125f
};

/* Vertex arriving already projected, bypassing VU1 (scoreboard): convert back to camera space. */
static void flat_vertex(u64 xyz, int kick, int has_fog) {
    u64 p = reg[PRIM];
    int use_focus = (gfx_flags & GFX_FOCUS) != 0, use_flat = (gfx_flags & GFX_FLAT) != 0;
    if (!use_focus && reg[FRAME] >> 32 == 0xFFFFFF) return;
    if ((p & 7) == 6 && ((reg[FRAME] >> 24 & 63) == CT16S || (use_focus && reg[FRAME] >> 32 ? p != 6 : p == 6 && !(reg[RGBAQ] & 0xFFFFFF)))) return;   /* Image copies and clearing */
    u32 primitive = p & 7;
    if (primitive < 3 || primitive > 6 || (reg[XYOFFSET] && reg[XYOFFSET] != 0x700000007000 && reg[XYOFFSET] != NTSC_XYOFFSET)) { if (kick) warn("unsupported primitive (PRIM)", p); return; }
    /* Pure 2D menus do not run VU1: their GIF coordinates are already in 512x512 screen space
     * (XYOFFSET=0x7000) and Z is a 16-bit integer (0..65535, larger = closer) mapped to NDC [+0.9995, -0.999].
     * Replaced and remapped if a 3D camera arrives later in the same frame. */
    if (!has_camera && (!camera[0] || !camera[1])) {
        const float screen[10] = {256, -256, 65536, 0, 2048, 2048, -1, 256, 0.9995f, -1.9985f};
        memcpy(camera, screen, sizeof camera);
        camera[1] = -(float)(screen_h() / 2);
        cam_fog[0] = 1, cam_fog[1] = 0;
    }
    float mid = use_flat && camera[8] != 0.0f ? -camera[9] / camera[8] : FLAT_DEPTH;
    float w = flat_depth = mid > FLAT_DEPTH ? mid : FLAT_DEPTH, u, v, q;    /* After near clipping */
    u8 is_flat = 1, use_z = 0;
    u32 z_gs = (u32)(xyz >> 32) & (has_fog ? 0xFFFFFFu : 0xFFFFFFFFu);
    if (!(p & 0x10)) u = v = 0;
    else if (p & 0x100) {
        u = (reg[UV] & 0x3FFF) * (0.0625f * inv_pow2[reg[TEX0] >> 26 & 15]);
        v = (reg[UV] >> 16 & 0x3FFF) * (0.0625f * inv_pow2[reg[TEX0] >> 30 & 15]);
    } else {
        u32 bits = reg[RGBAQ] >> 32;
        memcpy(&q, &bits, 4), memcpy(&u, &reg[ST], 4), memcpy(&v, (u8 *)&reg[ST] + 4, 4);
        if (use_flat && q == 1) w = flat_depth;                                  /* q = 1: menus, no perspective */
        else w = 1 / q, is_flat = 0;
        u /= q, v /= q;
    }
    if (use_focus && reg[FRAME] >> 32) {
        w = camera[2] / ((xyz >> 32) - camera[6]);                               /* Focus region: depth matters here */
        is_flat = 0;
    } else if (use_flat && is_flat && ((reg[TEST] >> 17) & 3) == 2) {
        /* Honor GS Z-buffer depth for depth-tested 2D primitives (ZTST=GEQUAL). */
        w = flat_w_from_z(z_gs, camera, flat_depth);
        use_z = 1;
    }
    corner[0] = corner[1], corner[1] = corner[2];
    /* The GS uses a pixel corner as its center: hence the half pixel */
    corner[2].x = ((xyz & 0xFFFF) / 16.0f + 0.5f - camera[4]) / camera[0] * w;
    corner[2].y = ((xyz >> 16 & 0xFFFF) / 16.0f + 0.5f - camera[5]) / camera[1] * w;
    corner[2].w = w, corner[2].u = u, corner[2].v = v, corner[2].color = use_focus && reg[FRAME] >> 32 ? reg[RGBAQ] >> 1 & 0x7F000000 : reg[RGBAQ];
    corner[2].z_gs = z_gs, corner[2].flat = is_flat, corner[2].use_z = use_z;
    corners++;
    if (primitive == 5 && corners == 1) fan_anchor = corner[2];
    if (primitive == 6) {
        if (corners < 2) return;
        __typeof__(corner[0]) a = corner[1], b = corner[2], c = b, d = b;
        if (a.w != b.w && a.w != 0.0f) {
            float rw = b.w / a.w;
            a.x *= rw, a.y *= rw, a.w = b.w, a.z_gs = b.z_gs, a.use_z = b.use_z;
        }
        c.y = a.y; c.v = a.v; d.x = a.x; d.u = a.u;
        corners = 0;
        if (!kick) return;
        corner[0] = a, corner[1] = c, corner[2] = b;
        flat_triangle(p);
        corner[0] = a, corner[1] = b, corner[2] = d;
        flat_triangle(p);
        return;
    }
    if (corners < 3) return;
    if (primitive == 3) corners = 0;
    if (primitive == 5) corner[0] = fan_anchor;
    if (kick) flat_triangle(p);
}

static void flat_triangle(u64 p) {
    /* 16:9 sides: do not show what the game places outside its 512-pixel width, but do show full-width single
     * colors (fades, interface strips over 3D scenes), focus (alpha regions and blur) and fogged triangles: 3D
     * geometry the game projects itself and already clips to its widened edges (live.py SCREEN_EDGE). */
    int use_focus = (gfx_flags & GFX_FOCUS) != 0, use_flat = (gfx_flags & GFX_FLAT) != 0;
    if (!use_focus && reg[TEST] == 0x3C003) return;
    int focus = use_focus && (reg[TEST] == 0x3C003 || reg[FRAME] >> 32 == 0xFFFFFF), left = 0, right = 0;
    float wide = 1, half[2] = {0};
    if (use_flat) {
        for (int i = 0; i < 3; i++) {
            float x = corner[i].x * camera[0] / corner[i].w;
            left += x <= -255, right += x >= 255;
        }
        if (corner[0].flat && !(p & 0x20) && (left == 3 || right == 3)) return;
        int solid = left && right && corner[0].color == corner[1].color && corner[1].color == corner[2].color;
        int flat_uv = has_camera && corner[0].flat && corner[0].u == corner[1].u && corner[1].u == corner[2].u
                      && corner[0].v == corner[1].v && corner[1].v == corner[2].v;
        int fade = solid && (!(p & 0x10) || flat_uv);
        if (aspect_wide && (focus || fade)) wide = 1.5f;
        fade_front = fade;
    } else if (aspect_wide && focus) wide = 1.5f;
    if (temp_verts + 3 > TEMP_VERTS || temp_indices + 3 > TEMP_INDICES) { warn("too many vertices", pool_verts + temp_verts); fade_front = 0; return; }
    /* Enlarged scoreboard: half a pixel inward so filtering does not read adjacent texture artwork */
    u32 from = temp_indices, alpha = 255;
    float low[2] = {0}, high[2] = {0};
    int inset = p & 0x100;
    if (inset) {
        half[0] = 0.5f * inv_pow2[reg[TEX0] >> 26 & 15], half[1] = 0.5f * inv_pow2[reg[TEX0] >> 30 & 15];
        for (int k = 0; k < 2; k++) {
            float a = (&corner[0].u)[k], b = (&corner[1].u)[k], c = (&corner[2].u)[k];
            low[k] = a < b ? a : b, high[k] = a > b ? a : b;
            low[k] = c < low[k] ? c : low[k], high[k] = c > high[k] ? c : high[k];
        }
    }
    for (int i = 0; i < 3; i++) {
        Vertex *to = temp_vertex + temp_verts;
        to->pos[0] = corner[i].x * (fabsf(corner[i].x * camera[0] / corner[i].w) >= 255 ? wide : 1), to->pos[1] = corner[i].y, to->pos[2] = corner[i].w;
        float u0 = corner[i].u, v0 = corner[i].v;
        if (inset) {
            if (low[0] < high[0]) u0 += u0 == low[0] ? half[0] : u0 == high[0] ? -half[0] : 0;
            if (low[1] < high[1]) v0 += v0 == low[1] ? half[1] : v0 == high[1] ? -half[1] : 0;
        }
        to->uv[0] = u0, to->uv[1] = v0;
        memcpy(to->color, &corner[i].color, 4);
        memset(to->normal, 0, sizeof *to - offsetof(Vertex, normal));     /* Unused in SCENE, but clears remnants of other frames */
        if (to->color[3] < alpha) alpha = to->color[3];
        temp_z[temp_verts] = corner[i].use_z ? (0x80000000u | (corner[i].z_gs & 0x7FFFFFFFu)) : 0;
        temp_indexes[temp_indices++] = temp_verts++;
    }
    static const float identity[1][16] = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    uv[0] = uv[1] = 1, uv[2] = uv[3] = 0;
    cam_xform = 0, cam_scale[0] = cam_scale[1] = 1, cam_shift[0] = cam_shift[1] = 0;  /* Already on screen */
    mesh_fog[0] = cam_fog[0], mesh_fog[1] = cam_fog[1];
    emit(SCENE, identity, 1, from | TEMP_BIT, 3, alpha);
    fade_front = 0;
}

static u8 *partial;                       /* Image arriving over several submissions */
static size_t partial_size;

static void image(const u8 *data, size_t size) {
    u32 psm = reg[BITBLTBUF] >> 56 & 63, bits = psm == CT32 ? 32 : psm == CT16 ? 16 : psm == T8 ? 8 : 4;
    size_t need = ((reg[TRXREG] & 0xFFF) * (reg[TRXREG] >> 32 & 0xFFF) * bits / 8 + 15) & ~15;
    if ((psm != CT32 && psm != CT16 && psm != T8 && psm != T4) || reg[TRXDIR] & 3) { warn("unsupported image (BITBLTBUF)", reg[BITBLTBUF]); return; }
    if (!partial_size && size >= need) { store(data, need, reg); return; }
    if (partial_size + size > 4 << 20 || (!partial && !(partial = malloc(4 << 20)))) { warn("image too large", need); return; }
    memcpy(partial + partial_size, data, size);
    partial_size += size;
    if (partial_size >= need) store(partial, need, reg), partial_size = 0;
}

static const u8 gs_special[256] = {[PRIM] = 1, [4] = 2, [5] = 3, [12] = 4, [13] = 5, [TRXDIR] = 6, [SCISSOR] = 7, [TEST] = 7, [FRAME] = 7, [ZBUF] = 7};

static inline void gs_write(u32 r, u64 value) {
    reg[r] = value;
    u8 sp = gs_special[r];
    if (__builtin_expect(sp != 0, 0)) {
        if (sp == 1) corners = 0;
        else if (sp == 6) partial_size = 0;
        else if (sp == 7) gs_ext_gen++;
        else flat_vertex(value, sp <= 3, (sp & 1) == 0);
    }
}

typedef struct { size_t left; int mode; } Path;
static Path paths[3];                     /* VU1, VIF1 DIRECT and GIF channel */

/* A packet may span several DIRECT commands: retain the remainder. The game only sends A+D registers and
 * images. */
static void gif(Path *path, const u8 *p, size_t size) {
    static const u64 ad_mask[17] = {
        0, 0xFULL, 0xFFULL, 0xFFFULL, 0xFFFFULL, 0xFFFFFULL, 0xFFFFFFULL, 0xFFFFFFFULL, 0xFFFFFFFFULL,
        0xFFFFFFFFFULL, 0xFFFFFFFFFFULL, 0xFFFFFFFFFFFULL, 0xFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFULL,
        0xFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL
    };
    size_t left = path->left;
    int mode = path->mode;
    const u8 *end = p + size / 16 * 16;
    while (p < end) {
        if (!left) {
            u64 tag[2];
            memcpy(tag, p, 16), p += 16;
            u32 loops = tag[0] & 0x7FFF, regs = tag[0] >> 60 ? tag[0] >> 60 : 16;
            mode = tag[0] >> 58 & 3;
            left = mode > 1 ? loops * 16 : mode ? (loops * regs + 1) / 2 * 16 : loops * regs * 16;
            if (mode < 2 && tag[0] >> 46 & 1) {
                if (__builtin_expect(deferred_vu1 != NULL && path != paths, 0)) flush_deferred_vu1();
                gs_write(PRIM, tag[0] >> 47 & 0x7FF);
            }
            if (left && (mode == 1 || (!mode && ((tag[1] ^ 0xEEEEEEEEEEEEEEEEULL) & ad_mask[regs])))) warn("unsupported GIF packet", tag[1]), mode = 1;
            continue;
        }
        size_t n = left < (size_t)(end - p) ? left : (size_t)(end - p);
        if (mode > 1) image(p, n);
        else if (!mode) {
            if (__builtin_expect(deferred_vu1 != NULL && path != paths, 0)) {
                for (const u8 *q = p, *stop = p + n; q < stop; q += 16) {
                    u64 value;
                    memcpy(&value, q, 8);
                    u32 r = q[8];
                    if (deferred_vu1 && (r < 0x50 || r > 0x53) && r != 0x3F) flush_deferred_vu1();
                    gs_write(r, value);
                }
            } else {
                for (const u8 *q = p, *stop = p + n; q < stop; q += 16) {
                    u64 value;
                    memcpy(&value, q, 8);
                    gs_write(q[8], value);
                }
            }
        }
        p += n, left -= n;
    }
    path->left = left, path->mode = mode;
}

void lists_gif(const void *data, size_t size) { gif(paths + 2, data, size); }

static __attribute__((noinline)) void flush_deferred_vu1(void) {
    Vu1State *e = deferred_vu1;
    if (!e) return;
    deferred_vu1 = NULL;
    gif(paths, (const u8 *)e->pkt, (size_t)e->size * 16);
}

/* --- VU1 and VIF --- */

static inline int vu1_ext_ok(Vu1State *e) {
    if (__builtin_expect(e->ext_gen == gs_ext_gen, 1)) return 1;
    if (e->test != reg[TEST] || e->frame != reg[FRAME] || e->zbuf != reg[ZBUF] || e->scissor != reg[SCISSOR]) return 0;
    e->ext_gen = gs_ext_gen;
    return 1;
}

static __attribute__((noinline)) void vu1_draw_cached(const u32 *pkt, u32 size) {
    u32 tag = vu1_state_tag(size, program);
    Vu1State *e = vu1_last;
    if (!(e && e->tag == tag && vu1_ext_ok(e) && vu1_pkt_eq(pkt, e->pkt, size))) {
        e = vu1_states + vu1_state_idx(pkt, size, program);
        if (!(e->tag == tag && vu1_ext_ok(e) && vu1_pkt_eq(pkt, e->pkt, size)))
            e = NULL;
    }
    if (e && e->has_tex && __builtin_expect(e->stores != stores || e->frame_seen != frame_number, 0)) {
        int s = e->slot;
        if (cache[s].key != e->tex_key || (cache[s].preview && cache[s].frame != frame_number)) e = NULL;
        else if (e->stores != stores) {
            if (changed(e->pages, e->when)) e = NULL;
            else e->stores = stores, e->when = stores;
        }
    }
    if (e) {
        if (deferred_vu1 && deferred_vu1->reg_mask != e->reg_mask) flush_deferred_vu1();
        deferred_vu1 = e, vu1_last = e, active_state = e;
        draw_mesh();
        active_state = NULL;
        return;
    }
    u32 rmask = vu1_gif_reg_mask(pkt, size);
    if (deferred_vu1) {
        if ((rmask & deferred_vu1->reg_mask) == deferred_vu1->reg_mask) deferred_vu1 = NULL;
        else flush_deferred_vu1();
    }
    gif(paths, (const u8 *)pkt, (size_t)size * 16);
    vu1_record_pkt = rmask ? pkt : NULL, vu1_record_size = size, vu1_record_rmask = rmask;
    draw_mesh();
    vu1_record_pkt = NULL;
}

static void run_vu1(u32 entry) {
    corners = 0;
    if (entry == 0x02 || entry == 0x2A) {                    /* Transform the mesh */
        mesh = base, program = entry == 0x02 ? SCENE : SHADOW;
        if (program == SHADOW) memcpy(lights, vu.f[0x1EC], 64), memcpy(lights + 16, vu.f[0x3EE], 32), new_lights = 1;
        uv[0] = uv[1] = 1, uv[2] = uv[3] = 0;
    } else if (entry == 0x0C || entry == 0x0E) {
        if (program < 0) return;
        program = PLAYER;
        memcpy(lights, vu.f[itop], 256), new_lights = 1;
        lights[28] = lights[29] = lights[30] = lights[31] = 0;                 /* u_light[7]: identidad (emit) */
        if (lights[61] != 128) warn("unsupported transparent player", lights[61]), program = -1;
    } else if (entry == 0x12) {
        const float *m = vu.f[itop];
        if (m[1] || m[4]) warn("unsupported texture rotation", vu.u[itop][1]), program = -1;
        uv[0] = m[0], uv[1] = m[5], uv[2] = m[12], uv[3] = m[13];
    } else if (entry == 0x1A || entry == 0x1C || entry == 0x26 || entry == 0x28) {       /* GS state and drawing */
        u32 at = itop + 1, size = (vu.u[at][0] & 0x7FFF) + 1;
        if (at + size > 1024) warn("unsupported GIF packet", vu.u[at][0]);
        else if ((gfx_flags & GFX_MESH_CACHE) && program >= 0 && !paths[0].left && size >= 2 && size <= VU1_GIF_MAX)
            vu1_draw_cached(vu.u[at], size);
        else {
            flush_deferred_vu1();
            gif(paths, (const u8 *)vu.u[at], size * 16);
            if (program >= 0) draw_mesh();
            else if (active_mesh && mesh == active_base) active_mesh = NULL, morphing = 0;
        }
    } else warn("unsupported VU1 program", entry), program = -1;
}

/* One UNPACK element: PARTS components of BITS bits. Reads up to 4 extra bytes. */
static inline __attribute__((always_inline)) int32x4_t element(const u8 *p, u32 parts, u32 bits, int is_unsigned) {
    int32x4_t v;
    if (bits == 32) {
        v = parts == 1 ? vld1q_dup_s32((const int *)p) : parts == 2 ? vcombine_s32(vld1_s32((const int *)p), vld1_s32((const int *)p))
                                                                     : vld1q_s32((const int *)p);
        return parts == 3 ? vsetq_lane_s32(0, v, 3) : v;
    }
    int16x4_t h;
    if (bits == 16) h = parts == 1 ? vld1_dup_s16((const short *)p) : parts == 2 ? vreinterpret_s16_s32(vld1_dup_s32((const int *)p)) : vld1_s16((const short *)p);
    else {
        uint8x8_t b = parts == 1 ? vld1_dup_u8(p) : parts == 2 ? vreinterpret_u8_u16(vld1_dup_u16((const u16 *)p)) : vreinterpret_u8_u32(vld1_dup_u32((const u32 *)p));
        h = vget_low_s16(is_unsigned ? vreinterpretq_s16_u16(vmovl_u8(b)) : vmovl_s8(vreinterpret_s8_u8(b)));
    }
    v = is_unsigned ? vreinterpretq_s32_u32(vmovl_u16(vreinterpret_u16_s16(h))) : vmovl_s16(h);
    return parts == 3 ? vsetq_lane_s32(0, v, 3) : v;
}

/* Unpack data into VU1 memory: one loop per format. */
static __attribute__((noinline)) void unpack(u32 cmd, u32 num, u32 at, u32 cycle, int is_unsigned, const u8 *p, int plain, int32x4_t add, uint32x4_t keep) {
    int fast = plain && (at & 1023) + (num - 1) * cycle < 1024;        /* No mask or addition, without wrapping */
    switch ((cmd & 15) | is_unsigned << 4) {
#define FORMAT(f, u) case f | u << 4: \
        if (fast) \
            for (int *to = vu.i[at & 1023]; num--; p += ((f >> 2) + 1) * (32 >> (f & 3)) / 8, to += cycle * 4) \
                vst1q_s32(to, element(p, (f >> 2) + 1, 32 >> (f & 3), u)); \
        else for (; num--; p += ((f >> 2) + 1) * (32 >> (f & 3)) / 8, at += cycle) { \
            int *to = vu.i[at & 1023]; \
            int32x4_t v = element(p, (f >> 2) + 1, 32 >> (f & 3), u); \
            vst1q_s32(to, plain ? v : vbslq_s32(keep, vld1q_s32(to), vaddq_s32(v, add))); \
        } \
        break;
#define BOTH(f) FORMAT(f, 0) FORMAT(f, 1)
    BOTH(0) BOTH(1) BOTH(2) BOTH(4) BOTH(5) BOTH(6) BOTH(8) BOTH(9) BOTH(10) BOTH(12) BOTH(13) BOTH(14)
    }
}

/* Morphing over the active cached mesh: return 0 if it is not the supported deferred case. */
static __attribute__((noinline)) int morph(u32 code, u32 b, const u32 *p) {
    Mesh *m = active_mesh;
    u32 num = code >> 16 & 255 ? code >> 16 & 255 : 256, rel = ((code & 0x3FF) + (code & 0x8000 ? b : 0) - active_base - m->first_rel) & 1023;
    if (mask != 0xC0C0C0C0 || !m->icount || m->vcount > 256 || rel & 3 || rel / 4 + num > m->vcount) return 0;
    if (!morphing) morphing = 1, morph_gen++;
    for (u32 k = rel / 4; num--; k++, p += 4) memcpy(morph_xyz[k], p, 12), morph_mark[k] = morph_gen;
    return 1;
}

/* General UNPACK path: outside the command loop so V4-32 copies need not load its masks and temporaries. */
static __attribute__((noinline)) u32 unpack_code(u32 code, const u32 *p, u32 b, u32 cyc, u32 add, u32 rs) {
    u32 cmd = code >> 24 & 0x7F, num = code >> 16 & 255 ? code >> 16 & 255 : 256, imm = code & 0xFFFF;
    if (active_mesh && cmd != 0x6C) {
        if (cmd == 0x7C && !add && cyc == 4 && morph(code, b, p)) return rs;
        Mesh *m = active_mesh;
        active_mesh = NULL, base = b, cycle = cyc, adding = add;
        mesh_replay_morph(m, active_base);
    }
    if (rs == 1) {
        if (cmd == 0x6C) rs = 2;
        else if (!(imm & 0x8000)) rs = 0;
    }
    uint32x4_t keep = vdupq_n_u32(0);
    if (cmd & 16) {
        u32 k[4];
        for (int i = 0; i < 4; i++) k[i] = -((mask >> 2 * i & 3) != 0);
        if ((mask & 0x55) != (mask >> 1 & 0x55)) warn("unsupported VIF mask", mask);       /* 0 writes and 3 preserves */
        keep = vld1q_u32(k);
    }
    unpack(cmd, num, (imm & 0x3FF) + (imm >> 15 ? b : 0), cyc, imm >> 14 & 1, (const u8 *)p, !(cmd & 16) && !add, add ? vld1q_s32(row) : vdupq_n_s32(0), keep);
    return rs;
}

void lists_vif(const void *data, size_t size) {
    const u32 *p = data, *end = p + size / 4;
    u32 cyc = cycle, add = adding, b = base, rs = rec_state, six = !add && cyc == 1 ? 0x6C000000 : 1;   /* six: bits 24-30 of a fast V4_32, or an impossible value */
    while (p < end) {
        u32 code = *p++;
        if (!code) { while (p < end && !*p) p++; continue; }
        if (code == 0x01000101) {
            cyc = 1; six = add ? 1 : 0x6C000000;
            if (p == end) break;
            code = *p++;                       /* Consume the next command without returning to STCYCL dispatch */
            if (!code) continue;
        }
        if ((code & 0x7F000000) == six) {           /* V4_32 without mask or addition: matrices, lights and GIF packets */
            u32 num = code >> 16 & 255;
            if (!num) num = 256;
            u32 words = num * 4;
            if (words > (size_t)(end - p)) { warn("truncated VIF list", code); break; }
            if (rs == 1) rs = 2;
            u32 at = ((code & 0x3FF) + (code & 0x8000 ? b : 0)) & 1023;
            if (at + num <= 1024) {
                u32 *to = vu.u[at];
                const u32 *src = p;
                p += words;
                if (num == 4) { vst1q_u32_x4(to, vld1q_u32_x4(src)); continue; }
                if (num == 3) { vst1q_u32_x3(to, vld1q_u32_x3(src)); continue; }
                for (; num >= 4; num -= 4, src += 16, to += 16) vst1q_u32_x4(to, vld1q_u32_x4(src));
                for (; num--; src += 4, to += 4) vst1q_u32(to, vld1q_u32(src));
                continue;
            }
        }
        u32 cmd = code >> 24 & 0x7F;
        if (cmd >= 0x60) {
            u32 num = code >> 16 & 255 ? code >> 16 & 255 : 256;
            u32 words = (((cmd >> 2 & 3) + 1) * (32 >> (cmd & 3)) * num + 31) / 32;
            if (words > (size_t)(end - p)) { warn("truncated VIF list", code); break; }
            if ((cmd & 3) == 3) { warn("unsupported VIF format", code); p += words; continue; }
            rs = unpack_code(code, p, b, cyc, add, rs);
            p += words;
            continue;
        }
        u32 imm = code & 0xFFFF;
        switch (cmd) {
        case 0x00: break;
        case 0x04:
            itop = imm & 1023;
            if (rs == 1) rs = 2;
            break;
        case 0x14: case 0x15:
            if (rs == 2 && (imm == 0x02 || imm == 0x2A) && rec_end && rec_end - rec_start >= 32 && b == rec_base) rs = 3;
            else if (rs != 3) rs = 0;
            base = b, cycle = cyc, adding = add, rec_state = rs;
            run_vu1(imm);
            rs = rec_state;
            break;
        case 0x03:
            b = imm & 1023;
            if (active_mesh && b == active_base) active_mesh = NULL, morphing = 0;
            rs = 0;
            if (!mesh_replay && p + 6 <= end && (p[0] & 0x7FFFFFFF) == 0x02000000 && (p[1] & 0x7F000000) == 0x30000000 &&
                p[2] == b && p[3] == b && p[4] == b && p[5] == b) {
                row[0] = row[1] = row[2] = row[3] = b;
                p += 6;
                while (p < end && !*p) p++;
                if (p + 32 <= end && *p == 0x01000101) {
                    Mesh *m = mesh_find(p, (size_t)(end - p));
                    if (m) {
                        p += m->words;
                        cyc = m->cycle, add = 0, mask = m->mask, six = cyc == 1 ? 0x6C000000 : 1;
                        active_mesh = m, active_base = b, morphing = 0;
                    } else rec_start = p, rec_end = NULL, rec_base = b, rs = 1, rec_bytes = find_bytes, rec_hash = find_hash;
                }
            }
            break;
        case 0x01:
            cyc = imm & 255;
            six = !add && cyc == 1 ? 0x6C000000 : 1;
            if (imm >> 8 != 1) warn("unsupported VIF cycle", code), rs = 0;
            break;
        case 0x02:
            if (imm) warn("unsupported VIF code", code);
            if (rs == 1) rs = 0;
            break;
        case 0x05:
            add = imm == 1;
            six = !add && cyc == 1 ? 0x6C000000 : 1;
            if (imm > 1) warn("unsupported VIF mode", code), rs = 0;
            else if (!imm && rs == 1) rec_end = p, rec_cycle = cyc, rec_mask = mask;
            break;
        case 0x06: case 0x07: case 0x10: case 0x11: case 0x13:
            if (rs == 1) rs = 0;
            break;
        case 0x17: warn("unsupported VU1 program", code), program = -1, rs = 0; break;
        case 0x20:
            if (p == end) { warn("truncated VIF list", code); goto done; }
            mask = *p++;
            break;
        case 0x30:
            if ((size_t)(end - p) < 4) { warn("truncated VIF list", code); goto done; }
            memcpy(row, p, 16), p += 4;
            if (rs == 1) rs = 0;
            break;
        case 0x4A: {                                              /* Microcode: already implemented in run_vu1 */
            u32 words = (code >> 16 & 255 ? code >> 16 & 255 : 256) * 2;
            if (words > (size_t)(end - p)) { warn("truncated VIF list", code); goto done; }
            p += words;
            if (rs == 1) rs = 0;
            break;
        }
        case 0x50: case 0x51: {
            u32 words = (imm ? imm : 65536) * 4;
            if (words > (size_t)(end - p)) { warn("truncated VIF list", code); goto done; }
            if (rs == 1) rs = 0;
            gif(paths + 1, (const u8 *)p, words * 4);
            p += words;
            break;
        }
        default: warn("unsupported VIF code", code); rs = 0; goto done;
        }
    }
done:
    base = b, cycle = cyc, adding = add, rec_state = mesh_replay ? rs : 0;
}

/* --- Frame --- */

void lists_init(const void *data) {
    memcpy(vram, data, sizeof vram);
    for (u32 i = 0; i < store_used; i++) free(store_cache[i].raw), free(store_cache[i].swizzled), free(store_cache[i].hashes);
    memset(store_cache, 0, sizeof store_cache);
    memset(store_head, 0xFF, sizeof store_head);
    memset(bp_store, 0, sizeof bp_store);
    store_used = store_mem = 0;
    for (u32 i = 0; i < UNSWIZ_CACHE; i++) free(unswiz_cache[i].idx);
    memset(unswiz_cache, 0, sizeof unswiz_cache);
    unswiz_clock = 0;
    for (int i = 0; i < TEXTURES; i++) free(cache[i].pixels), free(old_pixels[0][i]), free(old_pixels[1][i]);
    memset(cache, 0, sizeof cache);
    memset(old_pixels, 0, sizeof old_pixels);
    frame_number = conv_budget_used = 0;
    memset(blocks, 0, sizeof blocks);
    for (u32 b = 0; b < BLOCKS; b++) blocks[b].ptr = vram + b * 256, blocks[b].store_slot = 0xFFFF;
    memset(uploads, 0, sizeof uploads);
    memset(memos, 0, sizeof memos);
    memset(pixel_memos, 0, sizeof pixel_memos);
    memset(tex_ht, -1, sizeof tex_ht);
    memset(vu1_states, 0, sizeof vu1_states);
    vu1_last = deferred_vu1 = active_state = NULL, vu1_record_pkt = NULL, last_tex_memo = NULL, gs_ext_gen = 1;
    for (u32 i = 0; i < 512; i++) {
        u32 x = i & 15, y = i >> 4, t4 = 0;
        for (int k = 0; k < 2; k++, x = i & 31, y = i >> 5, t4 = 1) {
            u32 px = (x + ((y + 2) & 4)) & 7, py = (y & 12) >> 1 | (y & 1);
            u32 word = (px & 1) | (py & 1) << 1 | (px & 6) << 1 | (py & 6) << 3, sub = (y >> 1 & 1) | (x >> 3 & (t4 ? 3 : 1)) << 1;
            cells[k][i] = word * (t4 ? 8 : 4) + sub;
        }
    }
    for (u32 j = 0; j < 4; j++) {
        for (u32 i = 0; i < 4; i++) preview_off8[j * 4 + i] = cells[0][(j * 4) * 16 + i * 4];
        for (u32 i = 0; i < 8; i++) preview_off4[j * 8 + i] = cells[1][(j * 4) * 32 + i * 4];
    }
    for (u32 i = 0; i < 64; i++) cells32[i] = (i & 1) | (i >> 3 & 1) << 1 | (i & 6) << 1 | (i >> 3 & 6) << 3;
    for (u32 i = 0; i < 256; i++) swizzle[0][cells[0][i] >> 6][0][cells[0][i] & 63] = i & 63;
    for (u32 i = 0; i < 512; i++) swizzle[1][cells[1][i] >> 7][cells[1][i] & 1][cells[1][i] >> 1 & 63] = i & 63;
    for (u32 i = 0; i < 256; i++) unswizzle[0][i >> 6][i & 63] = cells[0][i] & 63;
    for (u32 i = 0; i < 512; i++) unswizzle[1][i >> 7][i & 127] = cells[1][i] >> 1 & 63;
    mesh_clear();
    cycle = 1, adding = 0, mask = 0;
    for (int k = 0; k < 2; k++)
        scenes[k] = (Scene){.textures = TEXTURES, .draw = draw_buf[k], .bone = bone_buf[k][0], .light = light_buf[k][0],
                            .vertex = vertex, .index = indexes, .pool_vertex_cap = POOL_VERTS, .pool_index_cap = POOL_INDICES,
                            .temp_vertex = temp_vertex_buf[k], .temp_index = temp_indexes_buf[k], .scissor = scissor_buf[k]};
    cur = scenes, draw = draw_buf[0], scissor = scissor_buf[0], bone = bone_buf[0], light = light_buf[0], temp_vertex = temp_vertex_buf[0], temp_indexes = temp_indexes_buf[0];
}

void lists_start(void) {
    u32 k = (frame_number + 1) & 1;                 /* This frame's set; the other holds the previous scene */
    cur = scenes + k, draw = draw_buf[k], scissor = scissor_buf[k], bone = bone_buf[k], light = light_buf[k], temp_vertex = temp_vertex_buf[k], temp_indexes = temp_indexes_buf[k];
    for (int i = 0; i < TEXTURES; i++) {
        free(old_pixels[k][i]);
        old_pixels[k ^ 1][i] = cache[i].pixels;
        cache[i].pixels = NULL, cur->texture[i].pixels = NULL;
    }
    conv_budget_used = 0;
    u32 full = gfx_flags & GFX_POOL ? pool_verts > 56000 || pool_indices > 180000 : pool_verts > 12288 || pool_indices > 49152;
    if (full || mesh_used >= MESHES || mesh_arena_used > (MESH_ARENA_WORDS * 7) / 8) {
        if (lists_before_clear) lists_before_clear();     /* The previous scene may still be reading the fixed buffer */
        mesh_clear();
    }
    frame_number++;
    flush_deferred_vu1();
    camera[0] = 0;
    has_camera = 0, new_lights = 1, active_mesh = NULL, morphing = 0, rec_state = 0, mesh_prev = MESH_NONE;
    memset(paths, 0, sizeof paths);
    memset(light[0], 0, sizeof light[0]);
    cur->draws = cur->bones = temp_verts = temp_indices = 0;
    cur->vertices = pool_verts, cur->indices = pool_indices;
    cur->lights = 1;
}

const Scene *lists_end(void) {
    flush_deferred_vu1();
    if (gfx_flags & GFX_POOL) {
        cur->pool_gen = pool_gen;
        cur->pool_vertices = pool_verts, cur->pool_indices = pool_indices;
        cur->temp_vertices = temp_verts, cur->temp_indices = temp_indices;
    } else {
        if (temp_indices) {
            memcpy(vertex + pool_verts, temp_vertex, temp_verts * sizeof(Vertex));
            u16 *src = temp_indexes, *dst = indexes + pool_indices;
            uint16x8_t add = vdupq_n_u16(pool_verts);
            u32 i = 0;
            for (; i + 8 <= temp_indices; i += 8) vst1q_u16(dst + i, vaddq_u16(vld1q_u16(src + i), add));
            for (; i < temp_indices; i++) dst[i] = src[i] + pool_verts;
            for (u32 d = 0; d < cur->draws; d++)
                if (draw[d].first & TEMP_BIT) draw[d].first = (draw[d].first & ~TEMP_BIT) + pool_indices;
        }
        cur->pool_gen = 0;
        cur->pool_vertices = cur->pool_indices = 0;
        cur->temp_vertices = cur->temp_indices = 0;
    }
    cur->vertices = pool_verts + temp_verts;
    cur->indices = pool_indices + temp_indices;
    cur->screen_h = screen_h();
    cur->view[0] = camera[0] / 256, cur->view[1] = camera[1] / (cur->screen_h / 2), cur->view[2] = camera[8], cur->view[3] = camera[9];
    for (int i = 0; i < 3; i++) cur->fog_color[i] = (reg[FOGCOL] >> i * 8 & 255) / 255.0f;
    return cur;
}
