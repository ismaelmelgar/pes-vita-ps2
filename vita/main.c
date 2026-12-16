/* Ball, Scene_Dispatch and Task_RunFrame diagnostics. External data at ux0:data/pes6vita/. */
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "debugScreen.h"
#include "ee.h"

#define DIR "ux0:data/pes6vita/"
unsigned int _newlib_heap_size_user = 160 << 20;
unsigned int sceUserMainThreadStackSize = 1 << 20;

static jmp_buf trap;
static u32 trap_pc;
void ee_trap(EE *c, u32 pc) { (void)c; trap_pc = pc; longjmp(trap, 1); }
void f_00285100(EE *c);

static FILE *report;
static void say(const char *fmt, ...) {
    char s[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    psvDebugScreenPrintf("%s", s);
    if (report) { fputs(s, report); fflush(report); }
}

static void *load(const char *path, size_t capacity, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    rewind(f);
    void *p = *size <= capacity ? calloc(1, capacity) : NULL;
    if (p && fread(p, 1, *size, f) != *size) { free(p); p = NULL; }
    fclose(f);
    return p;
}

/* cases.bin: case count, then per case: steps, input count, output count, gpr[32], f12, (address, value) pairs. */
static u8 *ram;
static u32 *cases, end;

static void bench(void) {
    u32 count = cases[0], same = 0, close = 0, bad = 0;
    u64 steps = 0, us = 0;
    static EE cpu;
    static u8 spr[0x4000], mmio[16];
    static u32 old[8192];
    EE *c = &cpu;
    for (int round = 0; round < 10; round++) {
        u32 *p = cases + 1;
        for (u32 k = 0; k < count; k++) {
            if ((size_t)(p - cases) + 36 > end) { say("incomplete cases.bin\n"); return; }
            u32 nin = p[1], nout = p[2], *gpr = p + 3, *io = p + 36, total = nin + nout;
            if (nin > 8192 || nout > 8192 || total > 8192 || (u32)(io - cases) + 2 * total > end) { say("invalid cases.bin\n"); return; }
            for (u32 i = 0; i < total; i++)
                if (io[2 * i] > (32u << 20) - 4) { say("cases.bin: address outside RAM\n"); return; }
            for (u32 i = 0; i < total; i++) old[i] = *(u32 *)(ram + io[2 * i]);
            for (u32 i = 0; i < nin; i++) *(u32 *)(ram + io[2 * i]) = io[2 * i + 1];
            memset(c, 0, sizeof *c);
            c->ram = ram; c->spr = spr; c->io = mmio;
            memset(spr, 0, sizeof spr);
            for (int i = 0; i < 32; i++) ee_w32sx(c, i, gpr[i]);
            memcpy(&c->f[12], &p[35], 4);
            c->vf[0][3] = 1.0f;
            ee_fpu_mode();
            if (setjmp(trap)) { say("unsupported instruction at %08x\n", trap_pc); return; }
            u64 t = sceKernelGetProcessTimeWide();
            f_00285100(c);
            us += sceKernelGetProcessTimeWide() - t;
            steps += p[0];
            int diff = 0;
            for (u32 i = nin; i < total; i++) {
                u32 got = *(u32 *)(ram + io[2 * i]), want = io[2 * i + 1];
                if (got == want) continue;
                float d = fabsf(ee_float(got) - ee_float(want)), m = fabsf(ee_float(want));
                diff = d <= 0.01f || d <= m * 1e-5f ? (diff ? diff : 1) : 2;
                if (diff == 2) break;
            }
            if (!round) { same += diff == 0; close += diff == 1; bad += diff == 2; }
            for (u32 i = total; i--;) *(u32 *)(ram + io[2 * i]) = old[i];
            p = io + 2 * total;
        }
    }
    say("%u cases: %u identical, %u rounding, %u different\n", count, same, close, bad);
    say("%.2f us per call; %.1f ns per PS2 instruction\n", (double)us / (count * 10), us * 1000.0 / steps);
    say("=> %.0f thousand PS2 instructions per 20 ms frame on one core\n", 20000.0 * steps / us / 1000);
}

static int bench_thread(SceSize size, void *arg) { (void)size; (void)arg; bench(); return 0; }

/* One core after another. The fourth is system-reserved and only accessible through CapUnlocker. */
static void bench_cores(void) {
    size_t n;
    ram = load(DIR "ram.bin", 32 << 20, &n);
    cases = load(DIR "cases.bin", 8 << 20, &n);
    if (!ram || !cases || n < 4 || n % 4 || !cases[0]) {
        say("Missing valid data in " DIR "\nCopy ram.bin and cases.bin (see README).\n");
        free(ram); free(cases); return;
    }
    end = n / 4;
    for (int core = 0; core < 4; core++) {
        say("--- core %d\n", core);
        SceUID t = sceKernelCreateThread("bench", bench_thread, 0x10000100, 1 << 20, 0, 0x10000 << core, NULL);
        int err = t < 0 ? t : sceKernelStartThread(t, 0, NULL);
        if (err < 0) { say("unavailable (%08x)\n", err); if (t >= 0) sceKernelDeleteThread(t); continue; }
        sceKernelWaitThreadEnd(t, NULL, NULL);
        sceKernelDeleteThread(t);
    }
    free(ram); free(cases);
}

static u8 *initial, *scratch, *expected, *task_expected;
static int frame_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    static EE cpu;
    static u8 spr[0x4000], io[16];
    EE *c = &cpu;
    u64 times[3][20];
    for (int phase = 0; phase < 2; phase++) {
        for (int k = 0; k < 20; k++) {
            memcpy(ram, initial, 32 << 20);
            memset(c, 0, sizeof *c);
            c->ram = ram; c->spr = spr; c->io = io;
            c->host_io = 1;
            memcpy(c->spr, scratch, 0x4000);
            ee_w32sx(c, 28, 0x3EF370u); ee_w32sx(c, 29, 0x1FFF000u); ee_w32sx(c, 31, 0x01FFFFF0u);
            c->vf[0][3] = 1.0f; c->q = 1.0f;
            ee_fpu_mode();
            if (setjmp(trap)) {
                say("target without code/unsupported instruction: %08x\n", trap_pc);
                return 0;
            }
            u64 start = sceKernelGetProcessTimeWide();
            ee_dispatch(c, phase ? 0x120E80 : 0x17A3C0);
            times[phase][k] = sceKernelGetProcessTimeWide() - start;
        }
        u32 bad = 0, close = 0;
        /* Same tolerance and sole exclusion (temporary stack) as test_frame.compare. */
        for (u32 a = 0; a < (32u << 20); a += 4) {
            if (a >= 0x1FEF000 && a < 0x1FFF000) continue;
            u32 got, want;
            memcpy(&got, ram + a, 4); memcpy(&want, (phase ? task_expected : expected) + a, 4);
            if (got == want) continue;
            double x = ee_float(got), y = ee_float(want);
            if (fabs(x - y) <= fmax(0.01, fabs(y) * 1e-5)) close++;
            else { if (bad < 4) say("RAM %08x: %08x expected %08x\n", a, got, want); bad++; }
        }
        say("%s RAM vs Mac: %u different, %u within tolerance\n",
            phase ? "Task_RunFrame" : "Scene_Dispatch", bad, close);
    }
    for (int k = 0; k < 20; k++) times[2][k] = times[0][k] + times[1][k];
    const char *names[] = {"Scene_Dispatch", "Task_RunFrame", "Total CPU (two independent entries)"};
    for (int phase = 0; phase < 3; phase++) {
        for (int i = 1; i < 20; i++) {
            u64 t = times[phase][i]; int j = i;
            while (j && times[phase][j - 1] > t) { times[phase][j] = times[phase][j - 1]; j--; }
            times[phase][j] = t;
        }
        say("%s: median %.3f ms, worst %.3f ms; fits in 20 ms: %s\n",
            names[phase], (times[phase][9] + times[phase][10]) / 2000.0,
            times[phase][19] / 1000.0, times[phase][19] <= 20000 ? "YES" : "NO");
    }
    return 0;
}

static void frame_cores(void) {
    for (int slot = 1; slot <= 4; slot += 3) {
        char path[128]; size_t n;
        snprintf(path, sizeof path, DIR "frame-%02d.ram.bin", slot);
        initial = load(path, 32 << 20, &n);
        if (initial && n != (32 << 20)) { free(initial); initial = NULL; }
        snprintf(path, sizeof path, DIR "frame-%02d.spr.bin", slot);
        scratch = load(path, 0x4000, &n);
        if (scratch && n != 0x4000) { free(scratch); scratch = NULL; }
        snprintf(path, sizeof path, DIR "frame-%02d.expected.bin", slot);
        expected = load(path, 32 << 20, &n);
        if (expected && n != (32 << 20)) { free(expected); expected = NULL; }
        snprintf(path, sizeof path, DIR "frame-%02d.task-expected.bin", slot);
        task_expected = load(path, 32 << 20, &n);
        if (task_expected && n != (32 << 20)) { free(task_expected); task_expected = NULL; }
        ram = malloc(32 << 20);
        if (!initial || !scratch || !expected || !task_expected || !ram) {
            say("Frame %02d: missing valid data or RAM.\nCopy frame-%02d.{ram,spr,expected,task-expected}.bin to " DIR "\n", slot, slot);
        } else for (int core = 0; core <= 3; core += 3) {
            say("--- frame %02d core %d\n", slot, core);
            SceUID t = sceKernelCreateThread("frame", frame_thread, 0x10000100, 1 << 20, 0, 0x10000 << core, NULL);
            int err = t < 0 ? t : sceKernelStartThread(t, 0, NULL);
            if (err < 0) say("unavailable (%08x)\n", err);
            else sceKernelWaitThreadEnd(t, NULL, NULL);
            if (t >= 0) sceKernelDeleteThread(t);
        }
        free(initial); free(scratch); free(expected); free(task_expected); free(ram);
    }
}

int main(void) {
    psvDebugScreenInit();
    scePowerSetArmClockFrequency(444);
    report = fopen(DIR "result.txt", "w");
    SceKernelFreeMemorySizeInfo mem = {sizeof mem};
    sceKernelGetFreeMemorySize(&mem);
    say("pes6-vita diagnostic, build " BUILD_ID "\nCPU %d MHz, free RAM %d KB\n\n", scePowerGetArmClockFrequency(), mem.size_user / 1024);
    bench_cores();
    frame_cores();
    if (report) fclose(report);
    psvDebugScreenPrintf("\nPress buttons to test them. START exits.\n");
    SceCtrlData pad;
    u32 last = 0;
    do {
        sceCtrlReadBufferPositive(0, &pad, 1);
        if (pad.buttons != last) psvDebugScreenPrintf("buttons %08x\n", last = pad.buttons);
    } while (!(pad.buttons & SCE_CTRL_START));
    sceKernelExitProcess(0);
}
