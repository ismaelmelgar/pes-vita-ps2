// Mac test: adx_test AFS N -> write entry N's interleaved s16 PCM to stdout.
#include "adx.h"
#include <stdlib.h>
int main(int c, char **v) {
    afs_t a; uint32_t n; adx_t x;
    if (c < 3 || afs_open(&a, v[1])) return 1;
    uint8_t *d = afs_read(&a, atoi(v[2]), &n);
    if (!d || adx_open(&x, d, n)) return 2;
    x.loop = 0;
    fprintf(stderr, "%d %d\n", x.ch, x.rate);
    int16_t buf[2048 * 2]; uint32_t g;
    while ((g = adx_decode(&x, buf, 2048))) fwrite(buf, 2 * x.ch, g, stdout);
    return 0;
}
