/* Included before translated code (cc -include): hardware writes notify the kernel. */
#include "kernel.h"
#undef ST
/* As ST in ee.h while the address is in the RAM (it cannot be a hardware register); the rest, out of line (kernel_store). */
#define ST(T, a, x) do { u32 a_ = (a); T v_ = (T)(x); \
    if (__builtin_expect(a_ < 0x2000000u, 1)) memcpy(ram + a_, &v_, sizeof v_); \
    else { u64 b_ = 0; memcpy(&b_, &v_, sizeof v_); kernel_store(c, a_, b_, sizeof v_); } } while (0)
