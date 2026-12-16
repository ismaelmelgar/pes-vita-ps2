/* split_check without a 32 MB copy (tools/boot.py prepare_split pastes this file into pes6-vita's split.c, before
 * split_check_report, and points split_run at blocks_before/blocks_check): pes5boot had no memory left for the copy.
 * The EE RAM is cut into 4 KB blocks. A sampled job hashes every block before the split (P), keeps a copy of the blocks the
 * loop is known to write (the learned set L) and runs the split (S). Blocks whose hash changed outside L join L, and that
 * sample only learns. Otherwise S of L is saved, P of L is put back and core 0 reruns the loop serially on the real RAM
 * through split.c's check() (shadow = the RAM itself: check() then compares scratchpad and registers), then the RAM of L is
 * compared byte by byte (diff_ranges, same exclusions) and S is put back, so what is drawn still comes from the split. A
 * block the serial run changed outside L is a difference too (the split left it as it was); it keeps the serial bytes. */
#define BLK 4096u
#define NBLK (0x2000000u / BLK)
#define LMAX 512u                            /* 2 MB of P and 2 MB of S */
static u64 blk_hash[NBLK];
static u16 lset[LMAX];
static u8 in_l[NBLK];
static u32 lcount;
static u8 *blk_p, *blk_s;
static unsigned long long blk_learned, blk_over, blk_us, blk_worst, blk_n;
/* Each sample hashes the whole EE RAM two or three times on core 0, inside the game's draw (the 299fe94 freezes: ~650 ms per
 * learning sample, ~1300 per compared one). A smaller window would miss blocks the split wrote outside L, and the serial rerun
 * would apply their writes twice: the pass stays whole, and its cost per sample is written to the report. */
static u32 blk_t0;

/* u32 lanes read in place: GCC makes it 13 NEON instructions per 32 bytes on the Vita, against ~56 for the u64 rotates through
 * a stack copy (~325 ms per 32 MB pass on core 0 in 299fe94). */
static u64 hash_block(const u8 *p) {
    u32 h[8] = {0};
    const u32 *w = (const void *)p;          /* blocks are 4 KB aligned in the EE RAM */
    for (u32 i = 0; i < BLK / 4; i += 8)
        for (int k = 0; k < 8; k++) h[k] = (h[k] << 7 | h[k] >> 25) ^ w[i + k];
    u32 a = h[0] ^ h[2] << 1 ^ h[4] << 2 ^ h[6] << 3, b = h[1] ^ h[3] << 1 ^ h[5] << 2 ^ h[7] << 3;
    return (u64)a << 32 | b;
}

static u8 *blocks_alloc(void) {
#ifdef __vita__
    void *p = NULL;
    SceUID b = sceKernelAllocMemBlock("split_check", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 2 * LMAX * BLK, NULL);
    return b >= 0 && sceKernelGetMemBlockBase(b, &p) >= 0 ? p : NULL;
#else
    return malloc(2 * LMAX * BLK);
#endif
}

static void blocks_learn(u32 i) {
    if (in_l[i]) return;
    if (lcount < LMAX) in_l[i] = 1, lset[lcount++] = i;
    else blk_over++;
}

/* Blocks inside the stacks check() leaves out: their bytes are not compared, so they are only learned. */
static int blocks_skipped(u32 a, u32 sp) {
    u32 lo = sp > 0x10000 ? sp - 0x10000 : 0;
    return (a + BLK > 0x1FEF000u && a < 0x1FFF000u) || (a + BLK > lo && a < sp);
}

static int blocks_before(EE *c, EE *pre) {
    if (!blk_p && !(blk_p = blocks_alloc())) { ck.no_memory = 1; return 0; }
    blk_s = blk_p + LMAX * BLK;
    blk_t0 = (u32)now_us();
    for (u32 i = 0; i < NBLK; i++) blk_hash[i] = hash_block(c->ram + i * BLK);
    for (u32 k = 0; k < lcount; k++) memcpy(blk_p + k * BLK, c->ram + lset[k] * BLK, BLK);
    memcpy(shadow_spr, c->spr, sizeof shadow_spr);
    *pre = *c;
    return 1;
}

static void blocks_check_in(EE *c, const EE *pre, void (*fn)(EE *restrict), int loop) {
    u32 fresh = 0, n = lcount;
    for (u32 i = 0; i < NBLK; i++)
        if (!in_l[i] && hash_block(c->ram + i * BLK) != blk_hash[i]) blocks_learn(i), fresh++;
    if (fresh) { blk_learned++; return; }    /* P of those blocks was not kept: the next sample checks them */
    for (u32 k = 0; k < n; k++) {
        u8 *r = c->ram + lset[k] * BLK;
        memcpy(blk_s + k * BLK, r, BLK), memcpy(r, blk_p + k * BLK, BLK);
    }
    unsigned long long samples = ck.samples[loop], bad = ck.bad[loop];
    shadow = c->ram;
    check(c, pre, fn, loop);
    shadow = NULL;
    u32 sp = (u32)pre->r[29], lo = sp > 0x10000 ? sp - 0x10000 : 0, at[8][2], outside = 0;
    unsigned found = 0;
#ifndef __vita__
    static int fault = -1;                   /* LIVE_SPLIT_CHECK_FAULT=1 (Mac self-test): one wrong split byte, must be reported */
    if (fault < 0) fault = getenv("LIVE_SPLIT_CHECK_FAULT") != NULL;
    if (fault && n) fault = 0, blk_s[100] ^= 1;
#endif
    if (ck.samples[loop] != samples) {       /* the serial run did not trap */
        for (u32 k = 0; k < n && found <= 8; k++) {
            u32 a = lset[k] * BLK;
            found = diff_ranges(blk_s + k * BLK, c->ram + a, BLK, a, 0x1FEF000u - a, 0x1FFF000u - a, lo - a, sp - a, at, found);
        }
        for (u32 i = 0; i < NBLK; i++)
            if (!in_l[i] && hash_block(c->ram + i * BLK) != blk_hash[i]) {
                if (!blocks_skipped(i * BLK, sp) && !outside++ && found < 8) at[found][0] = i * BLK, at[found][1] = i * BLK + BLK, found++;
                blocks_learn(i);
            }
    }
    for (u32 k = 0; k < n; k++) memcpy(c->ram + lset[k] * BLK, blk_s + k * BLK, BLK);
    if (!found) return;
    if (ck.bad[loop] == bad) ck.bad[loop]++;     /* check() saw no register or scratchpad difference: count the sample here */
    if (bad) return;                             /* only the first differing sample is written */
    char *o = ck.first[loop];
    size_t size = sizeof ck.first[loop], len = strlen(o);
    if (!len) len += snprintf(o, size, "frame %u (split job %llu, worker from iteration %u):", split_frame, st.jobs[loop], mid);
    for (unsigned i = 0; i < found && i < 8 && len < size; i++) {
        char where[96];
        slot_of(c->ram, at[i][0], where, sizeof where);
        len += snprintf(o + len, size - len, " %08x-%08x (%s)", at[i][0], at[i][1], where);
    }
    if (found > 8 && len < size) len += snprintf(o + len, size - len, " and more");
    if (outside && len < size) len += snprintf(o + len, size - len, "; %u blocks changed only by the serial run", outside);
}

static void blocks_check(EE *c, const EE *pre, void (*fn)(EE *restrict), int loop) {
    blocks_check_in(c, pre, fn, loop);
    u32 us = (u32)now_us() - blk_t0;
    blk_us += us, blk_n++;
    if (us > blk_worst) blk_worst = us;
}

static void blocks_report(FILE *f) {
    if (!check_every || ck.no_memory) return;
    fprintf(f, "Split check: %u blocks of 4 KB compared, %llu samples spent learning them, core 0 %.3f ms per sample "
            "(worst %.3f)%s", lcount, blk_learned, blk_n ? blk_us / 1000.0 / blk_n : 0.0, blk_worst / 1000.0, blk_over ? "" : "\n");
    if (blk_over) fprintf(f, ", %llu blocks over the %u-block limit\n", blk_over, LMAX);
}
