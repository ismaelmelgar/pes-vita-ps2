/* Entry point for testing translated code on the PC (tools/test_ball.py). */
#include <fenv.h>
#include <setjmp.h>
#include "ee.h"

static jmp_buf trap;
static u32 trap_pc;
void ee_trap(EE *c, u32 pc) { (void)c; trap_pc = pc; longjmp(trap, 1); }

void f_00285100(EE *c);

/* Return 0, or the address of the unsupported instruction reached. */
u32 run_ball(u8 *ram, const u32 *gpr, float f12) {
    static EE cpu;
    static u8 scratch[0x4000], io[16];
    EE *c = &cpu;
    fenv_t env;
    memset(c, 0, sizeof *c);
    c->ram = ram; c->spr = scratch; c->io = io;
    memset(scratch, 0, sizeof scratch);
    for (int i = 0; i < 32; i++) ee_w32sx(c, i, gpr[i]);
    c->f[12] = f12;
    c->vf[0][3] = 1.0f;
    fegetenv(&env);
    ee_fpu_mode();
    trap_pc = 0;
    if (!setjmp(trap)) f_00285100(c);
    fesetenv(&env);
    return trap_pc;
}
