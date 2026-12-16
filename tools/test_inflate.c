/* runtime/ee_inflate.c against the host zlib: random, repetitive and tiny streams, every level and strategy (fixed, dynamic
 * and stored blocks). Output too small, a bad Adler-32 and a cut stream must be refused (the native then runs the game's code).
 *   cc -O2 -Iruntime tools/test_inflate.c runtime/ee_inflate.c -lz -o build/test_inflate && build/test_inflate */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "ee_inflate.h"

static unsigned char src[1 << 20], comp[(1 << 20) + 4096], out[1 << 20];

static int pack(unsigned n, int level, int strategy, uLongf *cl) {
    z_stream z = {0};
    if (deflateInit2(&z, level, Z_DEFLATED, 15, 8, strategy) != Z_OK) return 0;
    z.next_in = src, z.avail_in = n, z.next_out = comp, z.avail_out = sizeof comp;
    int r = deflate(&z, Z_FINISH);
    *cl = z.total_out;
    deflateEnd(&z);
    return r == Z_STREAM_END;
}

int main(void) {
    static EeInflateBlock blocks[4096];
    unsigned nb, got;
    int streams = 0;
    srand(1);
    for (int t = 0; t < 3000; t++) {
        unsigned n = t % 3 ? 1 + (unsigned)rand() % 2000 : (unsigned)rand() % (1 << 20);
        int kind = t % 5;
        for (unsigned i = 0; i < n; i++)
            src[i] = kind == 0 ? (unsigned char)rand() : kind == 1 ? (unsigned char)"header,name,value;"[rand() % 18]
                   : kind == 2 ? (unsigned char)(i / 37) : kind == 3 ? (unsigned char)(rand() % 4)
                   : (unsigned char)(rand() % 7 ? src[i ? i - 1 : 0] : rand());
        static const int strategy[] = {Z_DEFAULT_STRATEGY, Z_FIXED, Z_HUFFMAN_ONLY, Z_RLE, Z_FILTERED};
        uLongf cl;
        if (!pack(n, t % 10, strategy[t / 10 % 5], &cl)) { printf("deflate failed\n"); return 1; }
        if (ee_inflate_zlib(comp, (unsigned)cl, out, n, &got, blocks, 4096, &nb) || got != n || memcmp(out, src, n)) {
            printf("FAIL stream %d: %u bytes, level %d, strategy %d\n", t, n, t % 10, strategy[t / 10 % 5]);
            return 1;
        }
        if ((n && ee_inflate_zlib(comp, (unsigned)cl, out, n - 1, &got, blocks, 4096, &nb) != EE_INFLATE_OTHER)
            || ee_inflate_zlib(comp, (unsigned)cl - 1, out, n, &got, blocks, 4096, &nb) != EE_INFLATE_OTHER) {
            printf("FAIL stream %d: small output or cut stream taken\n", t);
            return 1;
        }
        comp[cl - 1] ^= 1;
        if (ee_inflate_zlib(comp, (unsigned)cl, out, n, &got, blocks, 4096, &nb) != EE_INFLATE_OTHER) {
            printf("FAIL stream %d: bad Adler-32 taken\n", t);
            return 1;
        }
        streams++;
    }
    printf("ee_inflate: %d streams equal to zlib %s; small output, cut streams and bad Adler-32 refused\n", streams, zlibVersion());
    return 0;
}
