/* ISO boot audio: audio.irx effects (vita/audio/sfx.c) and CRI ADXT tracks (vita/audio/voz.c, adxt.c). Banks
 * are uploaded by the game: SIF DMA to IOP RAM and commands 0x2200001E/1F/24/25/26/30/21 to server 0x770
 * (docs/AUDIO.md), plus slot table 0x2200002C. On Vita, a core 3 (or 2) thread mixes with sceAudioOut, as in
 * vita/live/main.c; on the Mac, BOOT_WAV=RUTA dumps one audio frame (48000/50 samples) per iteration,
 * deterministically. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../runtime/kernel.h"
#include "../audio/sfx.h"
#include "../audio/voz.h"
#include "../audio/adxt.h"
#include "sound.h"
#ifdef __vita__
#include <psp2/audioout.h>
#include "../resume_audio.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#endif

#define IOP_RAM (2u << 20)
static u8 iop[IOP_RAM];                       /* What the EE uploads through SIF DMA */

static struct { int kind, index; u32 addr, size; } pend;   /* The command arrives before its data: handle it with the DMA */
static int type, index_, sfx_on, voz_on;
static u32 staging, spu_at, bd_base[8], bd_seen;
static u32 slot_map[8];                       /* 0x2200002C: slot, SdDt, HD and BD bytes */
static u8 sdt_loaded, hd_loaded;
SoundStats sound_stats;
int sound_sfx = 1, sound_voz = 1;

#ifdef __vita__
static SceKernelLwMutexWork sfx_lock;
static int sfx_lock_init;
static void sfx_lock_acquire(void) { if (sfx_lock_init) sceKernelLockLwMutex(&sfx_lock, 1, NULL); }
static void sfx_lock_release(void) { if (sfx_lock_init) sceKernelUnlockLwMutex(&sfx_lock, 1); }
#else
static void sfx_lock_acquire(void) {}
static void sfx_lock_release(void) {}
#endif

static void slots(void) {
    for (int k = 0; k < 8; k++) {
        u32 m = slot_map[k], s = m >> 8 & 0xFF, h = m >> 16 & 0xFF, b = m >> 24 & 7;
        if (!m && k) continue;
        sfx_slot(k, s < 8 && sdt_loaded >> s & 1 ? (int)s : -1, h < 8 && hd_loaded >> h & 1 ? (int)h : -1, bd_base[b]);
    }
}

static void sif(EE *c, u32 src, u32 dst, u32 size) {
    dst &= IOP_RAM - 1;
    if (size > IOP_RAM - dst || (src & 0x1FFFFFF) + size > 32u << 20) return;
    memcpy(iop + dst, ee_ptr(c, src), size);
    if (!pend.kind || dst != pend.addr) return;
    if (pend.kind == 1 || pend.kind == 2) {
        /* audio.irx copies them to its memory: later BD chunks overwrite these addresses. sfx.c does not copy
         * them, so save them here; release the previous copy one load later in case the mixer still reads it. */
        static u8 *kept[2][8][2];
        u8 **k = kept[pend.kind - 1][pend.index], *copy = malloc(size);
        if (!copy) { pend.kind = 0; return; }
        memcpy(copy, iop + dst, size);
        sfx_lock_acquire();
        if (!(pend.kind == 1 ? sfx_sdt : sfx_hd)(pend.index, copy, size)) {
            free(k[1]), k[1] = k[0], k[0] = copy;
            if (pend.kind == 1) sdt_loaded |= 1 << pend.index;
            else hd_loaded |= 1 << pend.index;
            slots();
        } else free(copy);
        sfx_lock_release();
    } else if (pend.kind == 3) {
        u32 n = pend.size < size ? pend.size : size;
        if (!sfx_bd(spu_at, iop + dst, n)) sound_stats.bank_bytes += n;
        spu_at += pend.size;
    }
    pend.kind = 0;
}

/* Command {cmd, a, b, c} for audio.irx. Handle bank-loading commands here; the rest in sfx.c. */
void sound_command(const u32 w[4]) {
    if (!sfx_on) return;
    u32 cmd = w[0] & 0x1FFFFFFFu, a = w[1];
    sound_stats.commands++;
    switch (cmd) {
    case 0x0200001E: type = (int)a; return;                          /* 0 SdDt, 1 HD, 2 BD */
    case 0x0200001F: index_ = (int)(a & 7); return;
    case 0x02000026: pend.kind = 1, pend.index = index_, pend.addr = a & (IOP_RAM - 1); return;      /* SdDt at this address */
    case 0x02000024: pend.kind = 2, pend.index = index_, pend.addr = a & (IOP_RAM - 1); return;      /* HD */
    case 0x02000025: staging = a & (IOP_RAM - 1); return;            /* BD: chunks passing through here */
    case 0x02000030:                                                 /* BD: sound RAM address of the next chunk */
        spu_at = a;
        /* Shortcut: a BD index may arrive in several parts; its base is the lowest address seen */
        if (!(bd_seen >> index_ & 1) || a < bd_base[index_]) {
            sfx_lock_acquire();
            bd_base[index_] = a, bd_seen |= 1 << index_, slots();
            sfx_lock_release();
        }
        return;
    case 0x02000021: pend.kind = 3, pend.addr = staging, pend.size = a; return;  /* BD chunk to sound RAM */
    case 0x0200002C:
        sfx_lock_acquire();
        slot_map[a & 7] = a; slots();
        sfx_lock_release();
        return;
    }
    sfx_command(w);
}

#ifdef __vita__
#define GRAIN 1024                                /* 21.3 ms at 48 kHz, as in vita/live/main.c */
#define AUDIO_BUFS 3                              /* 1 playing/draining in HW, 1 ready to hand off, 1 being mixed */
static int16_t audio_bufs[AUDIO_BUFS][GRAIN * 2];
static SceUID audio_free_sema = -1, audio_ready_sema = -1;

/* Producer (core 3, fallback core 2): mixes the next block while audio_out_thread blocks inside sceAudioOutOutput.
 * On PS Vita, sceAudioOutOutput returns with only ~1 hardware tick (~64 samples / 1.33 ms) left in the port, so mixing
 * synchronously between calls drained sceAudioOutGetRestSample to 0 whenever mix+preemption exceeded ~1.33 ms. */
static int audio_mix_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    for (int w = 0;; ) {
        sceKernelWaitSema(audio_free_sema, 1, NULL);
        int16_t *out = audio_bufs[w];
        SceUInt64 t = sceKernelGetProcessTimeWide();
        memset(out, 0, sizeof audio_bufs[0]);
        if (sfx_on) { sfx_lock_acquire(); sfx_mix(out, GRAIN); sfx_lock_release(); }
        if (voz_on) voz_mix(out, GRAIN);
        t = sceKernelGetProcessTimeWide() - t;
        sound_stats.mix_us += t;
        if (t > sound_stats.mix_worst_us) sound_stats.mix_worst_us = t;
        if (++w == AUDIO_BUFS) w = 0;
        sceKernelSignalSema(audio_ready_sema, 1);
    }
    return 0;
}

/* Consumer (core 2 at highest user priority): submits an already-mixed block immediately after the previous call returns
 * (~5 us CPU per 21.3 ms, avoiding system-core preemptions on core 3). Releases the previous buffer only after the next
 * Output returns (~20 ms after hardware finished reading it). */
static int audio_out_thread(SceSize size, void *arg) {
    (void)size; (void)arg;
    VitaAudioPort audio = {.port = -1};
    for (int r = 0, have_prev = 0;; ) {
        sceKernelWaitSema(audio_ready_sema, 1, NULL);
        while (!vita_audio_ready(&audio, GRAIN, SFX_RATE)) sound_stats.port_error = audio.port;
        int16_t *out = audio_bufs[r];
        if (++r == AUDIO_BUFS) r = 0;
        if (sound_stats.blocks++ > 2 && sceAudioOutGetRestSample(audio.port) <= 0) sound_stats.underruns++;   /* queue ran dry */
        vita_audio_output(&audio, out);
        if (have_prev) sceKernelSignalSema(audio_free_sema, 1);
        else have_prev = 1;
    }
    return 0;
}

static int start_audio_thread(const char *name, SceKernelThreadEntry entry, int prio, int fallback_prio, SceSize stack, int core) {
    SceUID t = sceKernelCreateThread(name, entry, prio, stack, 0, 0x10000 << core, NULL);
    if (t < 0) t = sceKernelCreateThread(name, entry, fallback_prio, stack, 0, 0x10000 << core, NULL);
    if (t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0) return 1;
    if (t >= 0) sceKernelDeleteThread(t);
    return 0;
}
void sound_finish(void) {}
#else
static FILE *wav;
static u32 wav_samples;
void sound_finish(void) {
    if (!wav) return;
    printf("sound: %u commands, %llu bank bytes, %u ADX clips, %u seconds\n", sound_stats.commands, sound_stats.bank_bytes,
           voz_stats.clips, wav_samples / SFX_RATE);
    u32 bytes = wav_samples * 4, riff = bytes + 36;
    fseek(wav, 4, SEEK_SET); fwrite(&riff, 4, 1, wav);
    fseek(wav, 40, SEEK_SET); fwrite(&bytes, 4, 1, wav);
    fclose(wav);
    wav = NULL;
}
#endif

int sound_init(const char *iso_path, int sfx, int voz) {
#ifndef __vita__
    const char *path = getenv("BOOT_WAV");
    if (!path) return 0;                          /* On the Mac, only when dumping: without it runs are unchanged */
    if (!(wav = fopen(path, "wb"))) return 0;
    fwrite("RIFF\0\0\0\0WAVEfmt \x10\0\0\0\1\0\2\0\x80\xbb\0\0\0\xee\2\0\4\0\x10\0data\0\0\0\0", 1, 44, wav);
#endif
    if (sfx) sfx_init(), kernel_sif_dma = sif, sfx_on = 1;
    if (voz && voz_init(iso_path)) adxt_reset(), voz_on = 1;
#ifdef __vita__
    if (sfx_on || voz_on) {
        if (sceKernelCreateLwMutex(&sfx_lock, "sfx_lock", 0, 0, NULL) >= 0) sfx_lock_init = 1;
        audio_free_sema = sceKernelCreateSema("audio_free", 0, AUDIO_BUFS, AUDIO_BUFS, NULL);
        audio_ready_sema = sceKernelCreateSema("audio_ready", 0, 0, AUDIO_BUFS, NULL);
        if (audio_free_sema >= 0 && audio_ready_sema >= 0) {
            int mix_ok = 0;
            for (int core = 3; core >= 2; core--) {   /* core 3 with CapUnlocker; otherwise core 2 */
                if (start_audio_thread("audio_mix", audio_mix_thread, 80, 0x10000100 - 2, 0x10000, core)) {
                    sound_stats.core = core;
                    mix_ok = 1;
                    break;
                }
            }
            if (mix_ok && !start_audio_thread("audio_out", audio_out_thread, 64, 0x10000100 - 4, 0x4000, 2))
                start_audio_thread("audio_out", audio_out_thread, 64, 0x10000100 - 4, 0x4000, sound_stats.core);
        }
    }
#endif
    return sfx_on || voz_on;
}

/* Once per main-loop iteration, on the game thread. */
void sound_frame(u8 *ram) {
    if (voz_on) adxt_sync(ram);
#ifndef __vita__
    if (!wav) return;
    static int16_t pcm[960 * 2];
    memset(pcm, 0, sizeof pcm);
    if (sfx_on) sfx_mix(pcm, 960);
    if (voz_on) voz_mix(pcm, 960);
    fwrite(pcm, 4, 960, wav);
    wav_samples += 960;
#endif
}
