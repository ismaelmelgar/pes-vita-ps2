/* PS2 memory card kept as a host folder per port, as a formatted PS2 card would answer libmc (docs/MEMORY_CARD.md).
 * Requests are the game's libmc (sceMcInit 0x1153C0 ... sceMcGetEntSpace 0x116BB0): 48-byte descriptors at 0x3F3900
 * {fd, port, slot, size, offset, origin, buffer, param, data[16]} and 0x414-byte name requests
 * {port, slot, flags, maxent, table, name[1024]}. The result goes to recv; sceMcSync reads it after the end callback. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "card.h"
#include "kernel.h"
#ifdef __vita__
#include "../vita/resume.h"
#endif

const char *card_root;

enum { NO_ENTRY = -4, DENIED = -5, NOT_EMPTY = -6, HANDLES = -7, NO_CARD = -10 };
/* Scale the original 8 MB allocation estimate; use -DCARD_MB=8 for legacy capacity. */
#ifndef CARD_MB
#define CARD_MB 64
#endif
#if CARD_MB != 8 && CARD_MB != 16 && CARD_MB != 32 && CARD_MB != 64
#error CARD_MB must be 8, 16, 32 or 64
#endif
#define CLUSTERS (CARD_MB * 1000u)
unsigned card_capacity_kb(void) { return CARD_MB * 1024u; }
#define MAX_FILES 16

static u8 *ram;
static FILE *files[MAX_FILES];
#ifdef __vita__
static char file_paths[MAX_FILES][1100];
static long file_positions[MAX_FILES];
static unsigned file_generations[MAX_FILES];
/* Only the emulated IOP touches card streams. Unbuffered writes cannot remain in newlib across standby. */
static FILE *card_stream(unsigned fd, int retry) {
    if (fd >= MAX_FILES || !file_paths[fd][0]) return NULL;
    unsigned generation = vita_resume_generation();
    if (retry || !files[fd] || file_generations[fd] != generation) {
        if (files[fd]) fclose(files[fd]);
        files[fd] = fopen(file_paths[fd], "r+b");       /* never truncate an existing save on resume */
        if (files[fd]) {
            setvbuf(files[fd], NULL, _IONBF, 0);
            if (fseek(files[fd], file_positions[fd], SEEK_SET)) {
                fclose(files[fd]);
                files[fd] = NULL;
            }
        }
        file_generations[fd] = generation;
    }
    return files[fd];
}
#endif
static int seen[2];                    /* GetInfo already answered for this port: later calls report the same card */
static struct { char dir[1100], pattern[64]; int next; } listing;   /* sceMcGetDir with flags != 0 continues here */

static u8 *mem(u32 a) { return ram + (a & 0x1FFFFFF); }
static u32 rd(u32 a) { u32 v; memcpy(&v, mem(a), 4); return v; }
static void wr(u32 a, u32 v) { memcpy(mem(a), &v, 4); }
static int in_ram(u32 a, u32 n) { return (a & 0x1FFFFFF) + (u64)n <= 32u << 20; }

static int present(u32 port, char *dir) {
    struct stat st;
    if (!card_root || port > 1) return 0;
    snprintf(dir, 1100, "%s/mc%u", card_root, port);
    if (port == 0) mkdir(dir, 0777);                    /* slot 1 always has a card; slot 2 only if its folder exists */
    return !stat(dir, &st) && S_ISDIR(st.st_mode);
}

/* Join a directory and a card name without ever using a truncated host path. */
static int join_path(char *out, size_t size, const char *dir, const char *name, int slash) {
    size_t dir_len = strlen(dir), name_len = strlen(name);
    if (!size || dir_len > size - 1) return 0;
    size_t left = size - 1 - dir_len;
    if ((size_t)slash > left) return 0;
    left -= slash;
    if (name_len > left) return 0;
    memcpy(out, dir, dir_len);
    if (slash) out[dir_len++] = '/';
    memcpy(out + dir_len, name, name_len + 1);
    return 1;
}

/* Host path of a card name; 0 if there is no card or the name tries to leave the folder. */
static int path(u32 port, const char *name, char *out) {
    char dir[1100];
    if (!present(port, dir) || strstr(name, "..")) return 0;
    return join_path(out, 1100, dir, name, *name != '/');
}

/* Used clusters of a folder: 1 KB per started KB of each file, and two 512-byte entries per cluster in each directory
 * (with "." and ".."; the root's are already excluded from CLUSTERS). */
static u64 used(const char *dir, int root) {
    DIR *d = opendir(dir);
    struct dirent *e;
    u64 n = 0, entries = 2;
    if (!d) return 0;
    while ((e = readdir(d))) {
        char p[1100];
        struct stat st;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (stat(p, &st)) continue;
        entries++;
        n += S_ISDIR(st.st_mode) ? used(p, 0) : ((u64)st.st_size + 1023) / 1024;
    }
    closedir(d);
    return n + (entries + 1) / 2 - root;
}

static int match(const char *p, const char *s) {           /* '*' and '?' as mcman */
    if (*p == '*') return match(p + 1, s) || (*s && match(p, s + 1));
    if (!*p) return !*s;
    return *s && (*p == '?' || *p == *s) && match(p + 1, s + 1);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* sceMcStDateTime: unused byte, seconds, minutes, hours, day, month, year (16 bits), in Japan time as the console. */
static void date(u8 *to, time_t t) {
    t += 9 * 3600;
    struct tm *m = gmtime(&t);
    u16 year = m ? m->tm_year + 1900 : 2000;
    to[0] = 0;
    to[1] = m ? m->tm_sec : 0; to[2] = m ? m->tm_min : 0; to[3] = m ? m->tm_hour : 0;
    to[4] = m ? m->tm_mday : 1; to[5] = m ? m->tm_mon + 1 : 1;
    memcpy(to + 6, &year, 2);
}

/* One 64-byte sceMcTblGetDir entry. */
static int entry(u32 at, const char *dir, const char *name) {
    char p[1100];
    struct stat st;
    u8 *t = mem(at);
    memset(t, 0, 64);
    if (!join_path(p, sizeof p, dir, name, 1)) return NO_ENTRY;
    if (stat(p, &st)) return 0;
    date(t, st.st_mtime); date(t + 8, st.st_mtime);
    u32 size = (u32)st.st_size;
    u16 attr = 0x8497;                                     /* exists, closed file, readable, writable, executable */
    if (S_ISDIR(st.st_mode)) {                             /* a directory's size is its number of entries */
        DIR *d = opendir(p);
        struct dirent *e;
        attr = 0x8427, size = 2;
        while (d && (e = readdir(d))) size += e->d_name[0] != '.';
        if (d) closedir(d);
    }
    memcpy(t + 16, &size, 4); memcpy(t + 20, &attr, 2);
    strncpy((char *)t + 32, name, 31);
    return 0;
}

/* Lists up to maxent entries from listing.next on; "." and ".." in subdirectories, sorted by name to be repeatable. */
static int get_dir(u32 table, int maxent) {
    DIR *d = opendir(listing.dir);
    struct dirent *e;
    char *names[512];
    int n = 0, out = 0, sub = strchr(listing.dir + strlen(card_root) + 1, '/') != NULL;
    if (!d) return NO_ENTRY;
    if (sub) names[n++] = strdup("."), names[n++] = strdup("..");
    while ((e = readdir(d)) && n < 512)
        if (e->d_name[0] != '.' && strlen(e->d_name) < 32) names[n++] = strdup(e->d_name);
    closedir(d);
    qsort(names + 2 * sub, n - 2 * sub, sizeof *names, by_name);
    int error = 0, next = listing.next;
    for (int i = 0; i < n; i++) {
        if (!error && i >= listing.next && out < maxent && match(listing.pattern, names[i]) && in_ram(table + 64 * out, 64)) {
            error = entry(table + 64 * out, listing.dir, names[i]);
            if (!error) out++, listing.next = i + 1;
        }
        free(names[i]);
    }
    if (error) return listing.next = next, error;
    if (out < maxent) listing.next = n;
    return out;
}

static int open_file(u32 port, const char *name, u32 flags) {
    char p[1100];
    struct stat st;
    if (!path(port, name, p)) return NO_CARD;
    if (flags == 0x40) return mkdir(p, 0777) ? NO_ENTRY : 0;       /* sceMcMkdir: -4 if it exists or has no parent */
    if (!stat(p, &st) && S_ISDIR(st.st_mode)) return DENIED;
    int fd = 0;
    while (fd < MAX_FILES && (files[fd]
#ifdef __vita__
           || file_paths[fd][0]
#endif
           )) fd++;
    if (fd == MAX_FILES) return HANDLES;
    FILE *f = fopen(p, (flags & 0x400) ? "w+b" : "r+b");          /* SCE_TRUNC */
    if (!f && (flags & 0x200)) f = fopen(p, "w+b");                /* SCE_CREAT */
    if (!f) return NO_ENTRY;
    files[fd] = f;
#ifdef __vita__
    setvbuf(f, NULL, _IONBF, 0);
    strcpy(file_paths[fd], p);
    file_positions[fd] = 0;
    file_generations[fd] = vita_resume_generation();
#endif
    return fd;
}

void card_rpc(u8 *r, u32 fno, u32 send, u32 recv) {
    static u32 last_vblank, last_switches;
    u64 begin = kernel_clock_us ? kernel_clock_us() : 0;
    ram = r;
    u32 fd = rd(send), port = rd(send + 4);
#ifdef __vita__
    FILE *f = card_stream(fd, 0);
#else
    FILE *f = fd < MAX_FILES ? files[fd] : NULL;
#endif
    const char *name = (const char *)mem(send + 20);
    char dir[1100], p[1100];
    int v = 0;
    switch (fno) {
    case 0xFE: wr(recv + 4, 0x20E); wr(recv + 8, 0x20E); return;      /* sceMcInit: MCSERV and MCMAN versions */
    case 1: {                                                          /* sceMcGetInfo: type, free clusters, formatted */
        u32 scratch = rd(send + 28), on = present(port, dir);
        if (!in_ram(scratch, 0xC0)) break;
        memset(mem(scratch), 0, 0xC0);
        wr(scratch, on ? 2 : 0);
        u64 allocated = on ? used(dir, 1) : 0;
        wr(scratch + 4, on && allocated < CLUSTERS ? CLUSTERS - allocated : 0);
        wr(scratch + 0x90, on);
        v = !on ? NO_CARD : seen[port & 1] ? 0 : -1;                  /* -1: a formatted card is new in the slot */
        seen[port & 1] = on;
        break;
    }
    case 2: v = open_file(rd(send), (char *)mem(send + 20), rd(send + 8)); break;
    case 3:
#ifdef __vita__
        if (fd < MAX_FILES) file_paths[fd][0] = 0;
#endif
        v = f ? fclose(f), files[fd] = NULL, 0 : DENIED; break;   /* sceMcClose */
    case 4:                                                            /* sceMcSeek: offset and origin (0, 1, 2) */
        v = f && !fseek(f, (s32)rd(send + 16), rd(send + 20)) ? (int)ftell(f) : DENIED;
#ifdef __vita__
        if (f && v == DENIED) {
            f = card_stream(fd, 1);
            v = f && !fseek(f, (s32)rd(send + 16), rd(send + 20)) ? (int)ftell(f) : DENIED;
        }
#endif
        break;
    case 5: {                                                          /* sceMcRead straight into the buffer: nothing for the callback */
        u32 size = rd(send + 12), buf = rd(send + 24), scratch = rd(send + 28);
        if (in_ram(scratch, 8)) wr(scratch, 0), wr(scratch + 4, 0);
        v = f && in_ram(buf, size) ? (fseek(f, 0, SEEK_CUR), (int)fread(mem(buf), 1, size, f)) : DENIED;
#ifdef __vita__
        if (f && ferror(f)) {
            f = card_stream(fd, 1);
            v = f && in_ram(buf, size) ? (int)fread(mem(buf), 1, size, f) : DENIED;
        }
#endif
        break;
    }
    case 6: {                                                          /* sceMcWrite: unaligned head in the request, rest from the RAM */
        u32 head = rd(send + 20), size = rd(send + 12), buf = rd(send + 24);
        if (!f || head > 16 || !in_ram(buf, size)) { v = DENIED; break; }
        fseek(f, 0, SEEK_CUR);
        v = (int)fwrite(mem(send + 32), 1, head, f) + (int)fwrite(mem(buf), 1, size, f);
#ifdef __vita__
        /* Retrying overwrites the same range, including a partially completed write. */
        if (ferror(f)) {
            f = card_stream(fd, 1);
            v = f ? (int)fwrite(mem(send + 32), 1, head, f) + (int)fwrite(mem(buf), 1, size, f) : DENIED;
        }
#endif
        break;
    }
    case 10: v = f ? fflush(f) : DENIED; break;                       /* sceMcFlush */
    case 13: {                                                         /* sceMcGetDir: «/DIR/PATTERN» */
        if (!path(rd(send), name, p)) { v = NO_CARD; break; }
        if (!rd(send + 8)) {
            char *slash = strrchr(p, '/');
            snprintf(listing.pattern, sizeof listing.pattern, "%s", slash + 1);
            *slash = 0;
            snprintf(listing.dir, sizeof listing.dir, "%s", p);
            listing.next = 0;
        }
        v = get_dir(rd(send + 16), (s32)rd(send + 12));
        break;
    }
    case 14:                                                           /* sceMcSetFileInfo: only renaming (flag 16) changes the folder */
        if (!path(rd(send), name, p)) { v = NO_CARD; break; }
        if (rd(send + 8) & 16) {
            snprintf(dir, sizeof dir, "%s", p);
            char *slash = strrchr(dir, '/');
            const char *to = (const char *)mem(rd(send + 16) + 32);
            if (strchr(to, '/') || strstr(to, "..")) { v = DENIED; break; }
            snprintf(slash + 1, sizeof dir - (slash + 1 - dir), "%.31s", to);
            v = rename(p, dir) ? NO_ENTRY : 0;
        } else {
            struct stat st;
            v = stat(p, &st) ? NO_ENTRY : 0;
        }
        break;
    case 15: {                                                         /* sceMcDelete */
        struct stat st;
        if (!path(rd(send), name, p)) v = NO_CARD;
        else if (stat(p, &st)) v = NO_ENTRY;
        else if (S_ISDIR(st.st_mode)) v = rmdir(p) ? NOT_EMPTY : 0;
        else v = unlink(p) ? DENIED : 0;
        break;
    }
    case 16: case 17:                                                  /* sceMcFormat and sceMcUnformat: the folder is always formatted */
        v = present(rd(send + 4), dir) ? 0 : NO_CARD;
        break;
    default: break;                                                    /* thread priority (20), 21, 53, sceMcGetEntSpace (18): 0 */
    }
#ifdef __vita__
    if (fd < MAX_FILES && files[fd]) {
        long position = ftell(files[fd]);
        if (position >= 0) file_positions[fd] = position;
    }
#endif
    wr(recv, (u32)v);
    if (fno == 1) return;                                              /* GetInfo is polled every frame */
    /* vblank, real µs of this call (0 without a clock) and, since the previous card call, vblanks and EE thread switches */
    printf("card %u %s %d vblank %u us %u since %u vblanks %u switches\n", fno, fno == 2 || fno == 13 || fno == 14 || fno == 15 ? name : "-", v,
           kernel_vblanks, kernel_clock_us ? (u32)(kernel_clock_us() - begin) : 0, kernel_vblanks - last_vblank, kernel_switches - last_switches);
    last_vblank = kernel_vblanks, last_switches = kernel_switches;
}
