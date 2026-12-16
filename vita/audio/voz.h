// ADX streaming (commentary in S_SOUND.AFS and music/chants in 0_SOUND.AFS) from the ISO, without external dependencies.
// On Vita, read a separate ISO descriptor on a dedicated I/O thread (core 3 or 2) and mix without blocking on the audio thread.
// On the Mac, reads are synchronous and deterministic for frame-by-frame WAV dumping.
#pragma once
#include <stdint.h>

#define VOZ_RATE 48000
#define VOZ_CHANNELS 4

typedef struct {
    uint32_t clips;          // Clips started (including those resumed from the save)
    uint32_t reads;          // ISO reads performed by voz
    uint64_t read_bytes;     // Bytes read from the ISO
    uint64_t read_us;        // Total read time in µs (only with a supplied clock or on Vita)
    uint64_t read_worst_us;  // Worst read in µs
    uint32_t underruns;      // Times the mixer waited for ring data
    int io_core;             // Vita I/O thread core (0 on host)
} VozStats;

extern VozStats voz_stats;

// Open the ISO read-only and locate 0_SOUND.AFS, S_SOUND.AFS and 0_TEXT.AFS. Return 1 on success.
int voz_init(const char *iso_path);
// Close the I/O thread (on Vita) and ISO descriptor.
void voz_shutdown(void);

// Start a clip from an ISO AFS (e.g. "\\S_SOUND.AFS", sector within the AFS, sector count).
// skip_samples > 0 resumes midway through a clip (in-match saves). Return 1 if the request is valid.
int voz_start(int ch, const char *archive, uint32_t ofst_sct, uint32_t fsize_sct, uint32_t skip_samples);
// Starts an in-memory ADX clip (ADXT_StartMem / pmode 2, e.g. Edit menu music already loaded into EE RAM).
int voz_start_mem(int ch, const uint8_t *data, uint32_t max_bytes, uint32_t skip_samples);
// Stop channel ch (immediate silence).
void voz_stop(int ch);
// Set volume in tenths of dB (0 = maximum, -960 = silence) and pause (0/1).
void voz_params(int ch, int vol_db10, int paused);

// State visible to the game thread (without blocking):
//   0 = inactive/stopped, 1 = loading header, 2 = playing (*total_samples valid), 3 = finished (PLAYEND), -1 = error.
int voz_state(int ch, uint32_t *total_samples);

/* Source-rate samples actually mixed, independent of decoder lookahead and ISO prefetch.
 * Returns zero until the current request has loaded; pause and underruns freeze the clock. */
int voz_progress(int ch, uint32_t *samples, uint32_t *rate);

// Add active channels to `out` (48 kHz interleaved stereo PCM, already filled by sfx_mix or zeroed).
void voz_mix(int16_t *out, int frames);
