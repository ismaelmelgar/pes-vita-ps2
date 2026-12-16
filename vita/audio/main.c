// pes6-vita audio: play ADX clips from S_SOUND.AFS and 0_SOUND.AFS (copied to ux0:data/pes6vita/).
// Cross: next commentary clip. Circle: next 0_SOUND clip. START: exit.
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdlib.h>
#include <string.h>
#include "adx.h"
#include "debugScreen.h"

#define DIR "ux0:data/pes6vita/"
#define GRAIN 1024              // Samples per sceAudioOutOutput call (48 kHz: 21 ms)

static afs_t afs[2];            // 0: S_SOUND (commentary), 1: 0_SOUND (music)
static const char *names[2] = {"S_SOUND.AFS", "0_SOUND.AFS"};
static uint32_t next_i[2];
static volatile int req = -1, quit;                   // Request from the interface to the audio thread
static volatile int cur_afs = -1, cur_i, cur_ch, cur_rate, cur_cpu;  // State to display
static volatile uint32_t cur_secs10;
static char log_buf[4096];

// Load and decode the next valid ADX entry in an AFS. Return stereo s16 PCM (malloc) and its length.
static int16_t *load_next(int w, uint32_t *frames) {
    for (uint32_t tries = 0; tries < afs[w].n; tries++) {
        uint32_t i = next_i[w]++ % afs[w].n, n;
        uint8_t *d = afs_read(&afs[w], i, &n);
        adx_t x;
        if (!d) continue;
        int16_t *pcm = adx_open(&x, d, n) ? NULL : malloc((size_t)x.samples * 4);
        if (pcm) {
            x.loop = 0;   // Shortcut: no loop, play the clip once; decode in chunks if needed
            uint32_t g = 0, k;
            int16_t t[512 * 2];
            while ((k = adx_decode(&x, t, 512))) {
                for (uint32_t j = 0; j < k; j++, g++) {
                    pcm[g * 2] = t[j * x.ch];
                    pcm[g * 2 + 1] = t[j * x.ch + x.ch - 1];   // Mono: same channel on both sides
                }
            }
            *frames = g; cur_afs = w; cur_i = i; cur_ch = x.ch; cur_rate = x.rate; cur_secs10 = g * 10 / x.rate;
            free(d);
            return pcm;
        }
        free(d);
    }
    return NULL;
}

static int audio_thread(SceSize a, void *p) {
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, GRAIN, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    static int16_t bufs[2][GRAIN * 2];          // The console reads one buffer while the other is written
    int turn = 0;
    int16_t *pcm = NULL;
    uint32_t frames = 0, step = 0;
    uint64_t pos = 0;                           // pos and step in 48.16 fixed point (source samples)
    uint64_t busy = 0, t0 = sceKernelGetProcessTimeWide();
    while (!quit) {
        uint64_t s = sceKernelGetProcessTimeWide();
        int16_t *out = bufs[turn ^= 1];
        if (req >= 0) {
            int w = req; req = -1;
            int16_t *n = load_next(w, &frames);
            if (n) {
                free(pcm); pcm = n; pos = 0; step = ((uint64_t)cur_rate << 16) / 48000;
                size_t l = strlen(log_buf);
                if (l < sizeof log_buf - 80)
                    snprintf(log_buf + l, 80, "%s %u: %d channel(s) %d Hz %u.%u s\n", names[w], cur_i, cur_ch, cur_rate, cur_secs10 / 10, cur_secs10 % 10);
            }
        }
        for (int i = 0; i < GRAIN; i++) {   // remuestreo a 48 kHz
            uint32_t k = pos >> 16;
            if (!pcm || k + 1 >= frames) { out[i * 2] = out[i * 2 + 1] = 0; if (pcm && k + 1 >= frames) { free(pcm); pcm = NULL; } continue; }
            for (int c = 0; c < 2; c++) out[i * 2 + c] = pcm_at(pcm, frames, pos, c);
            pos += step;
        }
        busy += sceKernelGetProcessTimeWide() - s;
        sceAudioOutOutput(port, out);      // Wait for the previous buffer to finish: the thread sleeps here
        uint64_t now = sceKernelGetProcessTimeWide();
        if (now - t0 >= 1000000) { cur_cpu = busy * 1000 / (now - t0); busy = 0; t0 = now; }  // In tenths of a percent
    }
    sceAudioOutReleasePort(port);
    return 0;
}

int main(void) {
    psvDebugScreenInit();
    int ok = 1;
    for (int w = 0; w < 2; w++) {
        char p[64];
        snprintf(p, sizeof p, DIR "%s", names[w]);
        if (afs_open(&afs[w], p)) { psvDebugScreenPrintf("Missing %s\n", p); ok = 0; }
    }
    SceCtrlData pad;
    uint32_t old = 0;
    if (ok) {
        SceUID t = sceKernelCreateThread("audio", audio_thread, 0x10000100, 0x10000, 0, 0, NULL);
        sceKernelStartThread(t, 0, NULL);
        psvDebugScreenPrintf("pes6-vita audio\n\nCross: commentary (S_SOUND)\nCircle: music (0_SOUND)\nSTART: exit\n\n");
        for (;;) {
            sceCtrlPeekBufferPositive(0, &pad, 1);
            uint32_t press = pad.buttons & ~old; old = pad.buttons;
            if (press & SCE_CTRL_START) break;
            if (press & SCE_CTRL_CROSS) req = 0;
            if (press & SCE_CTRL_CIRCLE) req = 1;
            psvDebugScreenPrintf("\e[8;1H%-14s entry %-6d %dch %d Hz %u.%u s    \nAudio thread CPU: %d.%d %%   \n",
                cur_afs < 0 ? "(none)" : names[cur_afs], cur_i, cur_ch, cur_rate, cur_secs10 / 10, cur_secs10 % 10, cur_cpu / 10, cur_cpu % 10);
            sceKernelDelayThread(33000);
        }
        quit = 1;
        sceKernelWaitThreadEnd(t, NULL, NULL);
    } else {
        psvDebugScreenPrintf("\nCopy AFS files to " DIR "\nSTART to exit.\n");
        do { sceCtrlPeekBufferPositive(0, &pad, 1); sceKernelDelayThread(50000); } while (!(pad.buttons & SCE_CTRL_START));
    }
    // Summary for ux0:data/pes6vita/audio.txt
    FILE *f = fopen(DIR "audio.txt", "w");
    if (f) {
        fprintf(f, "%sAudio thread CPU (last second): %d.%d %%\n", ok ? log_buf : "Missing an AFS\n", cur_cpu / 10, cur_cpu % 10);
        fclose(f);
    }
    sceKernelExitProcess(0);
    return 0;
}
