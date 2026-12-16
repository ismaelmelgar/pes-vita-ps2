/* Read tools/export_lists.py output and pass its frames through lists.c as submitted by the game. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lists.h"

#define FRAMES 64

static const unsigned *frame_start[FRAMES];
static unsigned frame_count;

/* Return NULL, or the error. */
static const char *replay_read(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return "Cannot open list file";
    fseek(f, 0, SEEK_END);
    size_t size = ftell(f);
    rewind(f);
    unsigned *file = calloc(1, size + 16);              /* lists_vif may read slightly past the end */
    int ok = file && fread(file, 1, size, f) == size && size > 8 + (4 << 20) && !memcmp(file, "PESL", 4) && file[1] <= FRAMES;
    fclose(f);
    if (!ok) return "Incomplete or invalid list file";
    const unsigned *p = file + 2 + (1 << 20), *end = file + size / 4;
    for (frame_count = 0; frame_count < file[1]; frame_count++) {
        frame_start[frame_count] = p;
        while (p + 2 <= end && p[0] != 2) p += 2 + p[1] / 4;
        if (p + 2 > end) return "Incomplete or invalid list file";
        p += 2;
    }
    lists_init(file + 2);
    return NULL;
}

static const Scene *replay(unsigned n) {
    lists_start();
    for (const unsigned *p = frame_start[n % frame_count]; p[0] != 2; p += 2 + p[1] / 4)
        (p[0] ? lists_gif : lists_vif)(p + 2, p[1]);
    return lists_end();
}

/* Write lists.c warnings, one per line. */
static void replay_warnings(FILE *f) {
    for (const Warning *w = lists_warnings; w < lists_warnings + WARNINGS && w->text; w++)
        fprintf(f, "Warning: %s: %llx (%u times)\n", w->text, w->value, w->times);
}
