/* Each instance has one reader at a time; never close another thread's descriptor in a callback. */
#ifndef PES6_VITA_RESUME_IO_H
#define PES6_VITA_RESUME_IO_H
#include <string.h>
#include <psp2/io/fcntl.h>
#include "resume.h"

typedef struct { SceUID fd; unsigned generation; char path[1024]; } VitaReadFile;
static inline void vita_file_close(VitaReadFile *f) {
    if (f->fd >= 0) sceIoClose(f->fd);
    f->fd = -1;
}
static inline int vita_file_open(VitaReadFile *f, const char *path) {
    vita_file_close(f);
    if (strlen(path) >= sizeof f->path) { f->path[0] = 0; return 0; }
    strcpy(f->path, path);
    f->generation = vita_resume_generation();
    f->fd = sceIoOpen(f->path, SCE_O_RDONLY, 0);
    return f->fd >= 0;
}
static inline int vita_file_read(VitaReadFile *f, SceOff offset, void *data, unsigned bytes) {
    if (!f->path[0]) return 0;
    /* Restart the complete request after partial reads. A failing device still returns failure after one second. */
    for (unsigned attempt = 0; attempt < 11; attempt++) {
        unsigned generation = vita_resume_generation();
        if (f->generation != generation) vita_file_close(f);
        f->generation = generation;
        if (f->fd < 0) f->fd = sceIoOpen(f->path, SCE_O_RDONLY, 0);
        if (f->fd >= 0 && sceIoLseek(f->fd, offset, SCE_SEEK_SET) == offset) {
            unsigned left = bytes;
            unsigned char *p = data;
            while (left) {
                int n = sceIoRead(f->fd, p, left);
                if (n <= 0) break;
                p += n; left -= n;
            }
            if (!left && generation == vita_resume_generation()) return 1;
        }
        vita_file_close(f);
        if (attempt < 10) sceKernelDelayThread(100000);
    }
    return 0;
}
#endif
