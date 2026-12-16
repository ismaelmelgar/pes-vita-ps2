/* zlib stream decoder (RFC 1950 header and Adler-32, RFC 1951 deflate) for natives that replace a game's zlib uncompress.
 * Written from the RFCs; no game or zlib code, nothing game-specific (PES6 and PES5 natives use it).
 * It only accepts what zlib 1.1.4 decodes the same way; anything else (bad header, preset dictionary, bad or incomplete
 * codes, a distance before the start of the output, output too small, bad Adler-32, input too short) returns
 * EE_INFLATE_OTHER so the caller runs the game's own code, which reproduces zlib's exact result and side effects. */
#include <string.h>
#include "ee_inflate.h"

#define FAST 9                                 /* bits resolved by one table lookup; longer codes walk the canonical code */

typedef struct {
    unsigned short fast[1 << FAST];            /* symbol | length << 9; 0: longer code or no code */
    unsigned short count[16], symbol[288];
} Huff;

typedef struct {
    const unsigned char *in, *in_end;
    unsigned long long bits;
    unsigned have;                             /* bits in `bits` */
    unsigned char *out;
    unsigned pos, cap;
} Stream;

static void refill(Stream *s) {
    while (s->have <= 56 && s->in < s->in_end) s->bits |= (unsigned long long)*s->in++ << s->have, s->have += 8;
}
static int need(Stream *s, unsigned n) { if (s->have < n) refill(s); return s->have >= n; }
static unsigned take(Stream *s, unsigned n) {
    unsigned v = (unsigned)(s->bits & ((1ull << n) - 1));
    s->bits >>= n, s->have -= n;
    return v;
}

/* Canonical code from code lengths. Returns 0, or -1 for an over-subscribed code, or an incomplete one longer than one bit
 * (zlib 1.1.4 huft_build only accepts incomplete codes whose longest code is one bit) unless `incomplete` (the fixed distance
 * code: 30 of the 32 five-bit codes). */
static int build(Huff *h, const unsigned char *length, unsigned n, int incomplete) {
    unsigned short offset[16];
    memset(h->count, 0, sizeof h->count);
    memset(h->fast, 0, sizeof h->fast);
    for (unsigned i = 0; i < n; i++) h->count[length[i]]++;
    h->count[0] = 0;
    int left = 1, longest = 0;
    for (int len = 1; len < 16; len++) {
        left = (left << 1) - h->count[len];
        if (left < 0) return -1;
        if (h->count[len]) longest = len;
    }
    if (left > 0 && longest > 1 && !incomplete) return -1;
    offset[1] = 0;
    for (int len = 1; len < 15; len++) offset[len + 1] = offset[len] + h->count[len];
    for (unsigned i = 0; i < n; i++) if (length[i]) h->symbol[offset[length[i]]++] = (unsigned short)i;
    /* the fast table: codes of up to FAST bits, bit-reversed (deflate sends codes from their top bit) */
    unsigned code = 0, k = 0;
    for (int len = 1; len <= FAST; len++, code <<= 1)
        for (unsigned j = 0; j < h->count[len]; j++, code++, k++) {
            unsigned rev = 0;
            for (int b = 0; b < len; b++) rev |= (code >> b & 1) << (len - 1 - b);
            for (unsigned fill = rev; fill < 1u << FAST; fill += 1u << len) h->fast[fill] = (unsigned short)(h->symbol[k] | len << 9);
        }
    return 0;
}

/* A symbol, or -1 when the bits match no code or the input ends inside one. */
static int decode(Stream *s, const Huff *h) {
    refill(s);
    unsigned e = h->fast[s->bits & ((1u << FAST) - 1)];
    if (e && (e >> 9) <= s->have) { take(s, e >> 9); return e & 0x1FF; }
    int code = 0, first = 0, index = 0;
    for (unsigned len = 1; len < 16 && len <= s->have; len++) {
        code |= (int)(s->bits >> (len - 1) & 1);
        int count = h->count[len];
        if (code - first < count) { take(s, len); return h->symbol[index + code - first]; }
        index += count, first += count, first <<= 1, code <<= 1;
    }
    return -1;
}

static const unsigned short LEN_BASE[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131,
                                            163, 195, 227, 258};
static const unsigned char LEN_EXTRA[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const unsigned short DIST_BASE[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
                                             2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const unsigned char DIST_EXTRA[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int codes(Stream *s, const Huff *lit, const Huff *dist) {
    for (;;) {
        int sym = decode(s, lit);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (s->pos >= s->cap) return -1;
            s->out[s->pos++] = (unsigned char)sym;
            continue;
        }
        if (sym == 256) return 0;
        if ((sym -= 257) >= 29) return -1;
        if (!need(s, LEN_EXTRA[sym])) return -1;
        unsigned len = LEN_BASE[sym] + take(s, LEN_EXTRA[sym]);
        int d = decode(s, dist);
        if (d < 0 || d >= 30 || !need(s, DIST_EXTRA[d])) return -1;
        unsigned back = DIST_BASE[d] + take(s, DIST_EXTRA[d]);
        /* before the output's start zlib 1.1.4 reads its window's old contents: left to the game's code */
        if (back > s->pos || len > s->cap - s->pos) return -1;
        unsigned char *to = s->out + s->pos, *from = to - back;
        if (back >= len) memcpy(to, from, len);
        else for (unsigned i = 0; i < len; i++) to[i] = from[i];
        s->pos += len;
    }
}

static int dynamic(Stream *s, Huff *lit, Huff *dist, unsigned short *lengths) {
    static const unsigned char ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    unsigned char length[320];
    if (!need(s, 14)) return -1;
    unsigned nlen = take(s, 5) + 257, ndist = take(s, 5) + 1, ncode = take(s, 4) + 4;
    if (nlen > 286 || ndist > 30) return -1;
    *lengths = (unsigned short)(nlen + ndist);
    memset(length, 0, 19);
    for (unsigned i = 0; i < ncode; i++) {
        if (!need(s, 3)) return -1;
        length[ORDER[i]] = (unsigned char)take(s, 3);
    }
    if (build(lit, length, 19, 0)) return -1;
    for (unsigned i = 0; i < nlen + ndist;) {
        int sym = decode(s, lit);
        if (sym < 0) return -1;
        if (sym < 16) { length[i++] = (unsigned char)sym; continue; }
        unsigned repeat, value = 0;
        if (sym == 16) {
            if (!i || !need(s, 2)) return -1;
            value = length[i - 1], repeat = 3 + take(s, 2);
        } else if (sym == 17) {
            if (!need(s, 3)) return -1;
            repeat = 3 + take(s, 3);
        } else {
            if (!need(s, 7)) return -1;
            repeat = 11 + take(s, 7);
        }
        if (i + repeat > nlen + ndist) return -1;
        while (repeat--) length[i++] = (unsigned char)value;
    }
    if (!length[256]) return -1;
    /* an empty distance code (all lengths 0) is left to the game's code: zlib 1.1.4 has its own rules for it */
    unsigned used = 0;
    for (unsigned i = 0; i < ndist; i++) used += length[nlen + i] != 0;
    if (!used || build(lit, length, nlen, 0) || build(dist, length + nlen, ndist, 0)) return -1;
    return codes(s, lit, dist);
}

static int fixed(Stream *s, Huff *lit, Huff *dist) {
    unsigned char length[288];
    memset(length, 8, 144), memset(length + 144, 9, 112), memset(length + 256, 7, 24), memset(length + 280, 8, 8);
    build(lit, length, 288, 0);
    memset(length, 5, 30);
    build(dist, length, 30, 1);
    return codes(s, lit, dist);
}

static int stored(Stream *s) {
    take(s, s->have & 7);
    if (!need(s, 32)) return -1;
    unsigned len = take(s, 16), inverse = take(s, 16);
    if (len != (~inverse & 0xFFFF) || len > s->cap - s->pos) return -1;
    for (; len && s->have; len--) s->out[s->pos++] = (unsigned char)take(s, 8);
    if ((unsigned)(s->in_end - s->in) < len) return -1;
    memcpy(s->out + s->pos, s->in, len);
    s->in += len, s->pos += len;
    return 0;
}

static unsigned adler32(const unsigned char *p, unsigned n) {
    unsigned a = 1, b = 0;
    while (n) {
        unsigned k = n < 5552 ? n : 5552;     /* the largest run whose sums cannot overflow 32 bits */
        n -= k;
        while (k--) a += *p++, b += a;
        a %= 65521, b %= 65521;
    }
    return b << 16 | a;
}

int ee_inflate_zlib(const unsigned char *in, unsigned in_len, unsigned char *out, unsigned cap, unsigned *out_len,
                    EeInflateBlock *blocks, unsigned max_blocks, unsigned *n_blocks) {
    static Huff lit, dist;                     /* 1.2 KB each; one caller at a time (the EE's thread) */
    Stream s = {in, in + in_len, 0, 0, out, 0, cap};
    if (!need(&s, 16)) return EE_INFLATE_OTHER;
    unsigned cmf = take(&s, 8), flg = take(&s, 8);
    if ((cmf & 15) != 8 || (cmf >> 4) > 7 || (cmf << 8 | flg) % 31 || (flg & 0x20)) return EE_INFLATE_OTHER;
    unsigned n = 0;
    for (int last = 0; !last;) {
        if (!need(&s, 3) || n == max_blocks) return EE_INFLATE_OTHER;
        last = (int)take(&s, 1);
        unsigned type = take(&s, 2);
        blocks[n].type = (unsigned short)type, blocks[n].lengths = 0;
        int r = type == 0 ? stored(&s) : type == 1 ? fixed(&s, &lit, &dist) : type == 2 ? dynamic(&s, &lit, &dist, &blocks[n].lengths) : -1;
        n++;
        if (r) return EE_INFLATE_OTHER;
    }
    take(&s, s.have & 7);
    if (!need(&s, 32)) return EE_INFLATE_OTHER;
    unsigned check = 0;
    for (int i = 0; i < 4; i++) check = check << 8 | take(&s, 8);
    if (check != adler32(out, s.pos)) return EE_INFLATE_OTHER;
    *out_len = s.pos, *n_blocks = n;
    return EE_INFLATE_OK;
}
