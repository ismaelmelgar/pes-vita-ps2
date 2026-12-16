/* Host regression for split boundaries; no game data required.
 * cc -O2 -DEE_HOST -Iruntime tools/test_split_owner.c -o build/test_split_owner
 * build/test_split_owner
 * This checks ownership, not a reconstruction of the console's visual race. */
#include <assert.h>
#include <stdlib.h>
#include "../vita/live/split.c"

void ee_trap(EE *c, u32 pc) { (void)c; (void)pc; abort(); }
static void word(u8 *ram, u32 at, u32 value) { memcpy(ram + at, &value, 4); }
static u32 node(unsigned slot) { return 0x30000 + slot * 512; }
static void roster(u8 *ram) {
    for (unsigned i = 0; i < 23; i++) {
        u32 player = 0x10000 + i * 128, model = 0x20000 + i * 512;
        word(ram, 0x58E5B4 + i * 576, player);
        word(ram, player, model);
        ram[player + 44] = 1;
        word(ram, model + 16, node(i));
        ram[node(i)] = 1;
    }
}
static void list(u8 *ram, const unsigned *slots, unsigned count) {
    memset(ram + 0x510FF0, 0, 16);
    word(ram, 0x510FF4, node(slots[0]));
    for (unsigned i = 0; i < count; i++) word(ram, node(slots[i]) + 304, i + 1 < count ? node(slots[i + 1]) : 0);
}
int main(void) {
    u8 *ram = calloc(1, 32u << 20);
    assert(ram);
    roster(ram);
    assert(split_point(ram, 0) == 13);
    unsigned forward[] = {0, 1, 12, 2, 3, 4, 5, 6};
    list(ram, forward, 8);
    assert(split_point(ram, 1) == 0);  /* Keepers also serialize potential outfield IK inputs. */
    unsigned outfield[] = {2, 3, 4, 5, 6, 7, 8, 9};
    list(ram, outfield, 8);
    assert(split_point(ram, 1) == 4);  /* No keepers: known outfield suffix can still run. */
    unsigned reversed[] = {22, 21, 20, 19, 18, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0};
    list(ram, reversed, 18);
    assert(split_point(ram, 1) == 0);  /* Both keepers and the later referee stay on core 0. */
    unsigned attachment[] = {2, 3, 4, 7, 8, 24, 5, 6};
    ram[node(24)] = 1;
    list(ram, attachment, 8);
    assert(split_point(ram, 1) == 6);  /* Unknown ball/IK node extends the prefix. */
    ram[node(24)] = 0;
    assert(split_point(ram, 1) == 6);  /* Inactive objects do not weaken ownership. */
    word(ram, 0x58E5B4 + 12 * 576, 0);
    assert(split_point(ram, 1) == 0);  /* Missing roster: serial fallback. */
    puts("Split ownership: animation, reversed lists, attachments and fallback passed");
    free(ram);
    return 0;
}
