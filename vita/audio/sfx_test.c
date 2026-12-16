// Mac test (built by tools/audio_sfx.py):
//   sfx_test DIR ORDENES SALIDA.wav SEGUNDOS   hexadecimal «frame cmd a b c» commands (50 Hz frames) -> 48 kHz stereo WAV
//   sfx_test DIR -v CMD A B C                  apply a command, mix one iteration and print playing voices
// DIR contains banks extracted by tools/audio_sfx.py: sdt0-3.bin, hd0-1.bin and bd0-1.bin.
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "sfx.h"

static uint8_t *load(const char *dir, const char *name, uint32_t *n) {
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "missing %s\n", p); exit(1); }
    fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f);
    uint8_t *d = malloc(*n);
    if (fread(d, 1, *n, f) != *n) exit(1);
    fclose(f);
    return d;
}

int main(int argc, char **argv) {
    if (argc < 5) return 1;
    uint32_t n;
    char name[16];
    sfx_init();
    for (int i = 0; i < 4; i++) { snprintf(name, sizeof name, "sdt%d.bin", i); uint8_t *d = load(argv[1], name, &n); if (sfx_sdt(i, d, n)) return 2; }
    for (int i = 0; i < 2; i++) { snprintf(name, sizeof name, "hd%d.bin", i); uint8_t *d = load(argv[1], name, &n); if (sfx_hd(i, d, n)) return 2; }
    uint8_t *bd0 = load(argv[1], "bd0.bin", &n); sfx_bd(0x5400, bd0, n);
    uint8_t *bd1 = load(argv[1], "bd1.bin", &n); sfx_bd(0x24600, bd1, n);
    // Bank table (0x141254 and 0x1412F4 in the IOP), identical in all 5 match saves: (SdDt, HD, BD start)
    static const int slots[8][3] = {{0, 0, 0x5400}, {1, 1, 0x24600}, {2, 1, 0x24600}, {3, -1, 0}, {-1, 1, 0x24600}, {-1, 1, 0x24600}, {-1, 1, 0x24600}, {3, 1, 0x24600}};
    for (int i = 0; i < 8; i++) sfx_slot(i, slots[i][0], slots[i][1], slots[i][2]);

    static int16_t buf[SFX_RATE / 50 * 2];
    if (argv[2][0] == '-') {
        uint32_t w[4] = {strtoul(argv[3], 0, 16), strtoul(argv[4], 0, 16), argc > 5 ? strtoul(argv[5], 0, 16) : 0, 0}, info[7];
        sfx_command(w);
        sfx_mix(buf, 1);
        for (int i = 0; i < SFX_VOICES; i++)
            if (sfx_voice(i, info)) printf("%d %08x %x %x %x %x %x %x\n", i, info[0], info[1], info[2], info[3], info[4], info[5], info[6]);
        return 0;
    }
    FILE *in = fopen(argv[2], "r"), *out = fopen(argv[3], "wb");
    if (!in || !out) return 3;
    int frames = atoi(argv[4]) * 50, f = -1, peak = 0;
    uint32_t w[4] = {0};
    int have = fscanf(in, "%d %x %x %x %x", &f, &w[0], &w[1], &w[2], &w[3]) == 5;
    fwrite("RIFF\0\0\0\0WAVEfmt \x10\0\0\0\1\0\2\0\x80\xbb\0\0\0\xee\2\0\4\0\x10\0data\0\0\0\0", 1, 44, out);
    double busy = 0;
    for (int k = 0; k < frames; k++) {
        while (have && f <= k) { sfx_command(w); have = fscanf(in, "%d %x %x %x %x", &f, &w[0], &w[1], &w[2], &w[3]) == 5; }
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        sfx_mix(buf, SFX_RATE / 50);
        clock_gettime(CLOCK_MONOTONIC, &b);
        busy += (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) * 1e-9;
        for (int i = 0; i < SFX_RATE / 50 * 2; i++) peak = abs(buf[i]) > peak ? abs(buf[i]) : peak;
        fwrite(buf, 4, SFX_RATE / 50, out);
    }
    uint32_t bytes = frames * (SFX_RATE / 50) * 4, riff = bytes + 36;
    fseek(out, 4, SEEK_SET); fwrite(&riff, 4, 1, out);
    fseek(out, 40, SEEK_SET); fwrite(&bytes, 4, 1, out);
    fclose(out);
    printf("%d s, peak %d, mix %.2f ms per audio second\n", frames / 50, peak, busy * 1000 / (frames / 50.0));
    return 0;
}
