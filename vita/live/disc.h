/* Single storage boundary: user's ISO 9660, opened read-only. */
#pragma once
#include "ee.h"
int live_disc_open(const char *path);
int live_disc_resource(const char *archive, u32 member, u64 *offset, u32 *size);
int live_disc_read(u64 offset, void *data, u32 bytes);
