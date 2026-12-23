/* HD texture replacement for the hardware renderer (plan 007 items 3.3, 3.4). r3.exe only (SDL3 GPU); used by hwr.c.
 *
 * A model is a directory (assets/textures/hd/<model>, or any path) with keys.json (written by `py -3.14 -m
 * tools.upscale keys --model NAME`: page key -> HD file stem) and the HD PNGs <stem>.png, square, 256 k pixels a side
 * (k = 1..16; the upscaler writes k = 4). The page key is hdkey.h's: FNV-1a 64 over the decoded 256 x 256 RGBA page.
 *
 * Keys are computed from gpu_vram at frame end and cached per (tpage, clut) until a write of the frame touches the
 * page's VRAM area or its CLUT row (hwr.c passes the frame's written-rows mask, HwRows). A draw uses HD only when the
 * cached key is valid and its page and CLUT were not written earlier in the same frame; otherwise it draws the 1x
 * texels and is counted (written-this-frame, key pending, loading, miss, refused, failed).
 *
 * Loading: PNGs decode (SDL_LoadPNG) on worker threads and are uploaded to RGBA8 GPU textures at the start of the next
 * consumed frame; while loading, a page draws its 1x texels. LRU budget of GPU memory (default 1024 MB, env
 * TOF_HD_BUDGET_MB): the least recently drawn textures not drawn this frame are released. TEST ONLY: TOF_HD_SYNC=1
 * loads synchronously at the first draw that needs a texture (deterministic, for the gates).
 *
 * --hd-dump-misses DIR: every distinct page whose key is computed and not in the model is written once as
 * DIR/<16-hex key>.png (the decoded 256 x 256 RGBA, SDL_SavePNG), and at close DIR/misses.txt gets one line per miss:
 * "key tpage clut first_frame draws" (hex key, tpage and clut as 4-hex GP0 words, decimal frame and draw count). */
#ifndef TOF_HDTEX_H
#define TOF_HDTEX_H

#include <stddef.h>
#include <stdio.h>

#include "rt.h"

/* The VRAM rows written in a frame: bit b of row y = VRAM pixels [16 b, 16 b + 15] of row y. */
typedef u64 HwRows[512];

/* dev: the SDL_GPUDevice hwr draws on. dump_dir may be NULL. 0 ok; -1 with the reason in err (nothing kept). */
int hdtex_open(void *dev, const char *model_dir, const char *dump_dir, char *err, size_t errn);
int hdtex_on(void);
void hdtex_close(void);                /* releases the textures, stops the workers, writes misses.txt */
void hdtex_frame_begin(void);          /* uploads the pages the workers finished (before the frame's draws) */
/* A textured draw of page (tpage, clut) (hdkey_tpage / hdkey_clut words). written_before: the page or its CLUT was
 * written earlier in this frame. 1 = draw with HD: *tex (SDL_GPUTexture *) and *k (HD pixels per 1x texel). */
int hdtex_draw(u32 tpage, u32 clut, int written_before, void **tex, u32 *k);
/* 1 when the page's VRAM area or (4/8-bit) its CLUT entries intersect the rows mask. */
int hdtex_touched(const u64 *rows, u32 tpage, u32 clut);
/* After the frame's draws: keys for the pages that wanted one and were not written this frame (from vram, the
 * frame-end gpu_vram), then invalidation of every cached key whose page the frame wrote, then the LRU budget. */
void hdtex_frame_end(const u64 *rows, const u16 *vram, u32 frame);
/* The frame was not replayed (a resync): forget its counts and every cached key. */
void hdtex_frame_abort(void);
void hdtex_report(FILE *f);            /* one "hd: ..." line when on */

#endif
