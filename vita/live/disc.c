#include <stdio.h>
#include <ctype.h>
#include "disc.h"
#ifdef __vita__
#include "../resume_io.h"
static VitaReadFile iso = {.fd = -1};
#else
static FILE *iso;
#endif

static u32 afs[5], lengths[5];
static const char *names[] = {"0_SOUND.AFS", "S_SOUND.AFS", "0_TEXT.AFS", "S_TEXT.AFS", "OVER.AFS"};
static u32 word(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }

int live_disc_read(u64 offset, void *data, u32 bytes) {
#ifdef __vita__
    return vita_file_read(&iso, (SceOff)offset, data, bytes);
#else
    return iso && !fseeko(iso, (off_t)offset, SEEK_SET) && fread(data, 1, bytes, iso) == bytes;
#endif
}

static void close_iso(void) {
#ifdef __vita__
    vita_file_close(&iso);
#else
    if (iso) fclose(iso);
    iso = NULL;
#endif
}

int live_disc_open(const char *path) {
    u8 sector[2048];
    close_iso();
#ifdef __vita__
    if (!vita_file_open(&iso, path)) return 0;
#else
    iso = fopen(path, "rb");
#endif
    memset(afs, 0, sizeof afs);
    if (!live_disc_read(16 * 2048, sector, sizeof sector) || memcmp(sector + 1, "CD001", 5)) goto fail;
    u32 root = word(sector + 158), size = word(sector + 166);
    for (u32 at = 0; at < size; at += 2048) {
        if (!live_disc_read((u64)root * 2048 + at, sector, sizeof sector)) goto fail;
        for (u32 i = 0; i < 2048 && sector[i]; i += sector[i]) {
            u32 n = sector[i];
            if (n < 34 || i + n > 2048) goto fail;
            u32 len = sector[i + 32];
            if (len > n - 33) goto fail;
            char name[256];
            for (u32 j = 0; j < len; j++) name[j] = toupper(sector[i + 33 + j]);
            name[len] = 0;
            char *version = strchr(name, ';');
            if (version) *version = 0;
            for (int j = 0; j < 5; j++) if (!strcmp(name, names[j]))
                afs[j] = word(sector + i + 2), lengths[j] = word(sector + i + 10);
        }
    }
    for (int j = 0; j < 5; j++) if (!afs[j]) goto fail;
    return 1;
fail:
    close_iso();
    return 0;
}

int live_disc_resource(const char *archive, u32 member, u64 *offset, u32 *size) {
    while (*archive == '\\') archive++;
    u32 file = 0;
    while (file < 5 && strcmp(archive, names[file])) file++;
    u8 header[8], entry[8];
    if (file >= 5 || !live_disc_read((u64)afs[file] * 2048, header, 8) || memcmp(header, "AFS\0", 4) || member >= word(header + 4)) return 0;
    if (!live_disc_read((u64)afs[file] * 2048 + 8 + member * 8, entry, 8)) return 0;
    u32 at = word(entry), n = word(entry + 4);
    if (at > lengths[file] || n > lengths[file] - at || n > 32u << 20) return 0;
    *offset = (u64)afs[file] * 2048 + at;
    *size = (n + 2047) & ~2047u;
    return 1;
}
