/* zlib stream decoder for natives that replace a game's zlib uncompress (runtime/ee_inflate.c). */
#pragma once
enum { EE_INFLATE_OK = 0, EE_INFLATE_OTHER = -1 };
/* Decodes a whole zlib stream from in[0..in_len) into out[0..cap). EE_INFLATE_OK with *out_len set, or EE_INFLATE_OTHER for
 * anything zlib 1.1.4 might treat differently: the caller then runs the game's own code. */
/* Each block in order: type 0 stored, 1 fixed, 2 dynamic, with HLIT + HDIST lengths of a dynamic one (zlib 1.1.4 allocates
 * that many uInt for them), so a native can repeat zlib's allocations. More than max_blocks blocks gives EE_INFLATE_OTHER. */
typedef struct { unsigned short type, lengths; } EeInflateBlock;
int ee_inflate_zlib(const unsigned char *in, unsigned in_len, unsigned char *out, unsigned cap, unsigned *out_len,
                    EeInflateBlock *blocks, unsigned max_blocks, unsigned *n_blocks);
