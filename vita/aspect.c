#include "aspect.h"
#ifndef __vita__
#include <stdlib.h>
#include <string.h>
#endif

int aspect_wide = 1;
/* Preserve the exact float bits previously embedded in translated code: 0x3F333333, 0x3F400000. */
float aspect_cull[2] = {0.7f, 0.75f};
void aspect_set(int wide) {
    aspect_wide = wide != 0;
    aspect_cull[0] = aspect_wide ? 0.7f : 1.0f;
    aspect_cull[1] = aspect_wide ? 0.75f : 1.0f;
}
/* A 12.4 screen edge around 2048 (0x8000) moved 4/3 as far from the center (1/aspect_cull[1]); unchanged in 4:3. */
unsigned aspect_edge(unsigned edge) {
    if (!aspect_wide) return edge;
    int half = (int)(edge - 0x8000u);
    return 0x8000u + (unsigned)(half * 4 / 3);
}

#ifndef __vita__
/* Host parity/measurement runs use the same setting as Vita debug.txt. */
__attribute__((constructor)) static void aspect_host(void) {
    const char *value = getenv("PES_ASPECT");
    if (value) aspect_set(strcmp(value, "4:3") != 0);
}
#endif
