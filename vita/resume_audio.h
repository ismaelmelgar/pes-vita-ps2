#ifndef PES6_VITA_RESUME_AUDIO_H
#define PES6_VITA_RESUME_AUDIO_H
#include <psp2/audioout.h>
#include "resume.h"

typedef struct { int port; unsigned generation; } VitaAudioPort;
static inline int vita_audio_ready(VitaAudioPort *a, int grain, int rate) {
    unsigned generation = vita_resume_generation();
    if (a->port >= 0 && a->generation != generation) {
        sceAudioOutReleasePort(a->port);
        a->port = -1;
    }
    a->generation = generation;
    if (a->port < 0) a->port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, grain, rate, SCE_AUDIO_OUT_MODE_STEREO);
    if (a->port < 0) { sceKernelDelayThread(100000); return 0; }
    return 1;
}
static inline void vita_audio_output(VitaAudioPort *a, const void *samples) {
    if (sceAudioOutOutput(a->port, samples) < 0) {
        sceAudioOutReleasePort(a->port);
        a->port = -1;
        sceKernelDelayThread(100000);
    }
}
#endif
