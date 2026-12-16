// AFS index and ADX decoder (CRI, encoding 3, 18-byte blocks, 4 bits). No dependencies.
#pragma once
#include <stdint.h>
#include <stdio.h>

// AFS: (offset, size) table per entry. afs_open reads only the header.
typedef struct { FILE *f; uint32_t n; uint32_t (*e)[2]; } afs_t;
int afs_open(afs_t *a, const char *path);          // 0 on success
uint8_t *afs_read(afs_t *a, uint32_t i, uint32_t *size);  // malloc; NULL if absent (release with free)
void afs_close(afs_t *a);

typedef struct {
    const uint8_t *d; uint32_t n;      // Complete clip data
    int ch, rate; uint32_t samples;    // Channels, rate, samples per channel
    int loop; uint32_t loop_beg, loop_end, loop_pos;  // Loop (version 3): samples and starting byte position
    uint32_t pos, done, k;             // Next block (bytes), samples delivered, sample within the block
    int h[2][2]; int16_t blk[2][32];   // Per-channel history and decoded block
    int k1, k2;
} adx_t;
int adx_open(adx_t *x, const uint8_t *d, uint32_t n);   // 0 for standard ADX
// Write up to `frames` interleaved samples; return the count (fewer at the end). With x->loop, repeat the loop.
uint32_t adx_decode(adx_t *x, int16_t *out, uint32_t frames);
// Sample of channel c (stereo PCM) at pos (48.16 fixed point), with a 16-tap filter.
int16_t pcm_at(const int16_t *pcm, uint32_t frames, uint64_t pos, int c);
