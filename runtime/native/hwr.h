/* Display-only hardware renderer (plan 007 items 1.2/1.3; r3.exe only, SDL3 GPU, D3D12/DXIL).
 *
 * The software GPU (gp0.c, pixel.c, poly.c, rect.c) stays authoritative: guest VRAM reads, save states and every gate
 * use gpu_vram. hwr never writes gpu_vram, gpu_state or guest memory. It replays each closed gpucmd log (gpucmd.h)
 * on the graphics card into its own VRAM target (raw 16-bit PS1 words, R16_UINT, 1024S x 512S), and present.c shows
 * the display rectangle from that target instead of the CPU-converted present_capture pixels.
 *
 * Fallback = resync: on the first frame, a GC_RESYNC record, a log overflow, or anything hwr does not implement, the
 * whole gpu_vram (the end-of-frame state at that point) is uploaded and the rest of that log is skipped. A frame may
 * be lower resolution after a resync, never wrong. Resyncs are counted per reason (hwr_report).
 *
 * TEST ONLY: env TOF_HWR_FAULT=blend swaps blend modes 0 and 1 in the shader (the exactness gate must then see many
 * differing pixels); any other non-empty value is refused (exit 2). TOF_HWR_FAIL_INIT=1 makes hwr_init fail so the
 * software fallback can be exercised. */
#ifndef TOF_HWR_H
#define TOF_HWR_H

#include <stddef.h>
#include <stdio.h>

#include "gpucmd.h"

/* device: the SDL_GPUDevice of the presenter's "gpu" renderer. scale: S, 1..9 (a scale the device cannot create falls
 * back to the largest it can, with a stderr line; hwr_scale() says which). 0 ok; -1 with the reason in err and nothing
 * left allocated. TEST ONLY: TOF_HWR_DITHER_HIRES=1 keeps dithering above 1x (the exactness check of the scale gate). */
int hwr_init(void *device, int scale, char *err, size_t errn);
/* Remakes the target at a new scale (1..9) and resyncs on the next consume. The display texture is released too, so
 * a caller that wraps it must drop its wrapper first. 0 ok, -1 failed (hwr_ok() is then 0). */
int hwr_set_scale(int scale);
void hwr_close(void);                 /* releases everything; safe when not initialised */
int hwr_ok(void);                     /* initialised and no GPU call has failed since */
int hwr_scale(void);
/* Replays one closed log into the target (records and submits a command buffer). 0 ok; -1 when a GPU call failed:
 * hwr_ok() is 0 from then on and the reason went to stderr once. f == NULL is a frame with nothing recorded. */
int hwr_consume(const GcFrame *f);
/* The displayed rectangle (VRAM x, y, w, h; wraps like present_core.c) converted to an RGBA8 texture of
 * (w S) x (h S), as an SDL_GPUTexture*. The texture is kept until the size changes or hwr_close. NULL on failure. */
void *hwr_display(s32 x, s32 y, s32 w, s32 h);
/* Downloads the target (synchronous: waits for the GPU) as 1024 x 512 words, nearest sample of each S x S block.
 * 0 ok, -1 on failure. */
int hwr_read_vram(u16 *out);
/* TEST ONLY (present.c, TOF_HWR_SHOT): the last display texture, (w S) x (h S), as a binary PPM. 0 ok. */
int hwr_shot(const char *path);
/* One line of counters ("hwr: ...") to f; with HD textures on, also "hwr: hd records ..." and hdtex's "hd: ..." line. */
void hwr_report(FILE *f);
/* HD texture replacement (plan 007 3.3, hdtex.h) on the running renderer: model_dir holds keys.json and the HD PNGs;
 * dump_dir (or NULL) gets the missing pages (--hd-dump-misses). 0 ok; -1 with the reason in err (HD stays off). */
int hwr_hd_open(const char *model_dir, const char *dump_dir, char *err, size_t errn);
int hwr_hd_on(void); /* HD textures are being drawn (the renderer works and hwr_hd_open succeeded) */
/* TEST ONLY (present.c, TOF_HWR_HASH): FNV-1a 64 over the whole target, 1024S x 512S words as bytes (synchronous). */
int hwr_hash_vram(unsigned long long *hash);

#endif
