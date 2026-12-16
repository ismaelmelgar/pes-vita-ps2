/* Equality checks for translated roots merged by tools/live.py (INLINE / native_inline.c).
 * The generated code is the same translated C with direct callees inlined. On a host, LIVE_NATIVE_CHECK=1 or
 * BOOT_NATIVE_CHECK=1 runs both versions from identical state every NATIVE_INLINE_EVERY-th call (default 16),
 * compares all registers, RAM and scratchpad, and keeps the translated result. Roots that touch MMIO must not use
 * this checker: executing them twice would repeat their external side effects. */
#include "ee.h"
#ifndef __vita__
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

int native_inline_translated;

#ifndef __vita__
int native_inline_check(EE *c, u32 address, void (*fast)(EE *restrict), void (*slow)(EE *restrict)) {
    static int check = -1;
    static unsigned every;
    static unsigned long calls, checked;
    static u8 *ram0, *ram1, spr0[0x4000], spr1[0x4000];
    static EE ee0, ee1;
    if (check < 0) {
        check = getenv("LIVE_NATIVE_CHECK") != NULL || getenv("BOOT_NATIVE_CHECK") != NULL;
        every = getenv("NATIVE_INLINE_EVERY") ? (unsigned)atoi(getenv("NATIVE_INLINE_EVERY")) : 16;
        if (!every) every = 1;
        if (check && (!(ram0 = malloc(32u << 20)) || !(ram1 = malloc(32u << 20)))) {
            fputs("native_inline_check: out of memory\n", stderr);
            exit(1);
        }
    }
    if (!check || calls++ % every) return 0;
    ee0 = *c;
    memcpy(ram0, c->ram, 32u << 20);
    memcpy(spr0, c->spr, sizeof spr0);
    fast(c);
    ee1 = *c;
    memcpy(ram1, c->ram, 32u << 20);
    memcpy(spr1, c->spr, sizeof spr1);
    *c = ee0;
    memcpy(c->ram, ram0, 32u << 20);
    memcpy(c->spr, spr0, sizeof spr0);
    native_inline_translated = 1;
    slow(c);
    native_inline_translated = 0;
    if (memcmp(&ee1, c, sizeof *c)) {
        size_t i = 0;
        const u8 *a = (const u8 *)&ee1, *b = (const u8 *)c;
        while (i < sizeof *c && a[i] == b[i]) i++;
        fprintf(stderr, "native_inline 0x%x: EE byte %zu differs (call %lu)\n", address, i, calls);
        exit(1);
    }
    if (memcmp(ram1, c->ram, 32u << 20)) {
        size_t i = 0;
        while (i < (32u << 20) && ram1[i] == c->ram[i]) i++;
        fprintf(stderr, "native_inline 0x%x: RAM 0x%zx differs (call %lu)\n", address, i, calls);
        exit(1);
    }
    if (memcmp(spr1, c->spr, sizeof spr1)) {
        size_t i = 0;
        while (i < sizeof spr1 && spr1[i] == c->spr[i]) i++;
        fprintf(stderr, "native_inline 0x%x: scratchpad 0x%zx differs (call %lu)\n", address, i, calls);
        exit(1);
    }
    checked++;
    if (!(checked & (checked - 1)) && checked >= 64)
        printf("native_inline: %lu checked calls identical (0x%x)\n", checked, address);
    return 1;
}
#endif
