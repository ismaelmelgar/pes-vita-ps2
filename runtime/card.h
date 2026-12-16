/* PS2 memory card kept as a host folder per port (<card_root>/mc0, mc1): answers libmc's RPCs to MCSERV (0x80000400). */
#ifndef CARD_H
#define CARD_H
#include "ee.h"

extern const char *card_root;     /* NULL: no card in any slot */
/* Nominal capacity for UI meters; libmc's free allocation excludes formatting overhead. */
unsigned card_capacity_kb(void);
/* One RPC from libmc (sceSifCallRpc to 0x80000400): reads its request at send in the EE RAM and writes the result at recv. */
void card_rpc(u8 *ram, u32 fno, u32 send, u32 recv);
#endif
