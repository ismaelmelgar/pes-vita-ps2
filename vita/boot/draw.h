#pragma once
int boot_draw_init(void);
/* At each frame start: deliver previous submissions. Return 1 if this frame is undrawn (Vita only, when late). */
int boot_draw_frame(unsigned char *ram, unsigned frame, unsigned scene);
void boot_draw_sync(void);                 /* Wait for list copies before reading from disc */
void boot_draw_before(void);               /* at 0x120E80: waits for the copies of the last frame handed over */
void boot_draw_release(unsigned release);  /* at 0x139150: waits for the copies reading that packet block */
void boot_draw_times(unsigned frames);     /* copy waits per thread, with the phase times */
/* For boot.c's per-frame detail of the worst frames: running totals since boot (µs with kernel_clock_us) and the buffer the
 * game is filling now (its sends and bytes, handed over by the next boot_draw_frame). */
typedef struct { unsigned long long collect_us, copy_wait_us, copy_bytes, copy_blocks; unsigned sends, bytes; } BootDrawCounts;
void boot_draw_counts(BootDrawCounts *to);
/* What the drawing side did with game frame `frame`'s sends, as text (lists.c time, its copy wait, draws, vertices, textures
 * uploaded and their bytes, the OpenGL upload): 0 if that frame was not drawn or is no longer kept (the last 256 frames). */
int boot_draw_frame_note(unsigned frame, char *out, unsigned long size);
/* Options (debug.txt on the Vita, BOOT_* on the Mac): copiacola, publico, lod and lodms as in vita/live (README). */
extern int boot_copy_queue, boot_publico;
extern unsigned boot_copy_min;   /* copiamin= (draw.c) */
extern unsigned boot_lod, boot_lod_ms;
void boot_draw_finish(void);
unsigned boot_buttons(unsigned frame, unsigned automatic);
#ifdef __vita__
unsigned boot_vita_buttons(void);
void boot_analog(unsigned char *axes);
int boot_video_init(void);
extern unsigned boot_tandas;               /* Steps per transition batch (tandas= in debug.txt; 0, all at once) */
extern unsigned boot_pausas;               /* ms before a pause in long setups (pausas= in debug.txt; 0, none) */
int boot_draw_setup(void);                 /* Main thread: vitaGL, shaders, semaphores and copies */
void boot_draw_loop(void);                 /* Main thread (core 1): draw game submissions */
#endif
