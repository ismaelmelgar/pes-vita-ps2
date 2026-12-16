/* Host harness: no kernel or MMIO, as in tools/measure_frame.py. */
#include <fenv.h>
#include <setjmp.h>
#include "ee.h"

static jmp_buf trap;
static u32 trap_pc;
static int trapped;
void ee_trap(EE *c, u32 pc) { (void)c; trapped = 1; trap_pc = pc; longjmp(trap, 1); }

/* Bit 32 indicates a trap: address zero is also an unknown target. */
u64 run_frame(u8 *ram, const u8 *spr, u32 entry, void (*trace)(EE *, u32)) {
    static EE cpu;
    static u8 scratch[0x4000], io[16];
    EE *c = &cpu;
    fenv_t env;
    memset(c, 0, sizeof *c);
    c->ram = ram; c->spr = scratch; c->io = io;
    c->host_io = 1; c->trace = trace;
    memcpy(c->spr, spr, 0x4000);
    ee_w32sx(c, 28, 0x3EF370u); ee_w32sx(c, 29, 0x1FFF000u); ee_w32sx(c, 31, 0x01FFFFF0u);
    c->vf[0][3] = 1.0f; c->q = 1.0f;
    fegetenv(&env); ee_fpu_mode();
    trap_pc = 0; trapped = 0;
    if (!setjmp(trap)) ee_dispatch(c, entry);
    fesetenv(&env);
    return trapped ? (1ull << 32) | trap_pc : 0;
}
