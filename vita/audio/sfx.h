// Match sound effects: play 16-byte commands sent by the EE to RPC server 0x770 (audio.irx)
// Using a custom 48 kHz stereo mixer. Command and bank formats in docs/AUDIO.md. No dependencies.
#pragma once
#include <stdint.h>

#define SFX_RATE 48000
#define SFX_VOICES 48

void sfx_init(void);
// Banks as left by audio.irx. Data must remain alive: not copied, except BD (to sound RAM).
int sfx_sdt(int i, const uint8_t *d, uint32_t n);          // Sound list (SdDt) number i
int sfx_hd(int i, const uint8_t *d, uint32_t n);           // Programs and samples (Sony HD) number i
int sfx_bd(uint32_t addr, const uint8_t *d, uint32_t n);   // PS-ADPCM samples (BD) in 2 MB sound RAM
void sfx_slot(int slot, int sdt, int hd, uint32_t base);   // Command bits 18-20: which SdDt, which HD and where its BD is located
// Enqueue a command {cmd, a, b, c}; may be called on a different thread from sfx_mix (single producer).
void sfx_command(const uint32_t w[4]);
// Optional: game frame number for SFX_TRACE logging (no effect unless enabled).
void sfx_set_frame(uint32_t frame);
// Mix `frames` interleaved stereo samples at 48 kHz.
void sfx_mix(int16_t *out, int frames);
// For tests: voice i state (0 if free): cmd, SPU pitch, L and R volume, sample start, ADSR1, ADSR2.
int sfx_voice(int i, uint32_t info[7]);
