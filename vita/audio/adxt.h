// Shared ADXT request, progress and end-state synchronization for live and boot.
#pragma once
#include <stdint.h>

void adxt_reset(void);
// Resume tracks already in PLAYING from a save state. Requires voz_init.
void adxt_resume(uint8_t *ram);
// Run once per frame on the game thread.
void adxt_sync(uint8_t *ram);

/* Native replacements for the source-rate and virtual-clock ADXT time queries. */
int adxt_time(uint8_t *ram, uint32_t adxt, uint32_t count, uint32_t scale, int virtual_time);
