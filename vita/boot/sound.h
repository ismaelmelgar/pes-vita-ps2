/* ISO boot audio (sound.c). */
#pragma once
#include "../../runtime/ee.h"

typedef struct { unsigned commands, blocks, underruns; unsigned long long mix_us, mix_worst_us, bank_bytes; int core, port_error; } SoundStats;
extern SoundStats sound_stats;
extern int sound_sfx, sound_voz;                          /* sfx and voz options (debug.txt on Vita) */

int sound_init(const char *iso_path, int sfx, int voz);   /* 0: no sound (on the Mac, without BOOT_WAV) */
void sound_command(const u32 w[4]);                       /* 16-byte command to server 0x770 (audio.irx) */
void sound_frame(u8 *ram);                                /* Once per iteration, on the game thread */
void sound_finish(void);                                  /* On the Mac, close the WAV */
