/* Measure lists.c without drawing, on the Mac or with qemu-arm: cc -O2 vita/gfx/bench.c vita/gfx/lists.c vita/aspect.c -o
 * build/lists-bench; build/lists-bench build/lists.bin [VUELTAS]. One frame between bench_begin and bench_end
 * for instruction counting. */
#include <time.h>
#include "replay.h"

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    if (argc < 2) { fputs("usage: lists-bench LISTAS [VUELTAS]\n", stderr); return 1; }
    const char *error = replay_read(argv[1]);
    if (error) { fprintf(stderr, "%s: %s\n", error, argv[1]); return 1; }
    unsigned laps = argc > 2 ? atoi(argv[2]) : 100, frames = laps * frame_count, draws = 0;
    double first = 0, rest = 0, worst = 0;
    for (unsigned i = 0; i < frames; i++) {
        double t = now();
        __asm__ volatile(".global bench_begin\nbench_begin:" ::: "memory");
        const Scene *s = replay(i);
        __asm__ volatile(".global bench_end\nbench_end:" ::: "memory");
        t = now() - t;
        draws += s->draws;
        if (i) rest += t, worst = t > worst ? t : worst;
        else first = t;
    }
    printf("%u frames, %u batches per frame: first %.3f ms; subsequent frames %.3f ms average, %.3f worst\n",
           frames, draws / frames, first, rest / (frames - 1 > 0 ? frames - 1 : 1), worst);
    replay_warnings(stdout);
    return 0;
}
