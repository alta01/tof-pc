/* HD texture keys (plan 007 item 3.1). SDL-free; r3 builds only (not part of the runtime contract: nothing in rt.h,
 * rtx.h, raster.h or gp0.h includes or declares this, so the decomp cache key does not see it).
 *
 * A texture page is identified by what it looks like: the key is FNV-1a 64 (offset 14695981039346656037, prime
 * 1099511628211, the constants of gp0.c) over the 256 x 256 x 4 RGBA bytes that tools/vram_texture.decode produces for
 * the page, row-major, R G B A. tools/upscale keys indexes the HD files of a model under the same key, so the runtime
 * can find a replacement from gpu_vram alone. STP and index-0 transparency are not part of the HD file; a drawer takes
 * them from the original texel. Pages that decode to the same pixels share a key and so a replacement.
 *
 * (tpage, clut) are the GP0 words as the libgpu packets carry them (tpage: bits 0-3 page x / 64, bit 4 page y / 256,
 * bits 7-8 depth 0 4-bit, 1 8-bit, 2/3 15-bit; clut: bits 0-5 x / 16, bits 6-14 y), exactly tools/rip/build.py
 * _texture. A 15-bit page ignores clut. */
#ifndef TOF_HDKEY_H
#define TOF_HDKEY_H

#include "rt.h"

#define HDKEY_PAGE_BYTES (256 * 256 * 4)

/* Writes the page's 256 x 256 RGBA bytes. 0 ok; -1 refused (a CLUT that extends past the VRAM edge, which
 * vram_texture.decode refuses with ValueError). vram: 1024 x 512 words. */
int hdkey_decode(const u16 *vram, u32 tpage, u32 clut, u8 *rgba);
/* FNV-1a 64 of a decoded page (HDKEY_PAGE_BYTES of RGBA): the key. */
u64 hdkey_fnv(const u8 *rgba);
/* The key of a page. 0 ok (*key set); -1 refused as above (*key untouched). */
int hdkey_page(const u16 *vram, u32 tpage, u32 clut, u64 *key);
/* The (tpage, clut) words of a draw's RTex fields (VRAM pixels, depth 0..2). */
u32 hdkey_tpage(u32 page_x, u32 page_y, u32 depth);
u32 hdkey_clut(u32 clut_x, u32 clut_y);

#ifndef HDKEY_NO_CENSUS
#include "gpucmd.h"
/* --hd-census (r3 --renderer hardware): hit-rate census of the textured draws against a model's keys.txt. */
int hdkey_census_open(const char *out_path, const char *model_dir, char *err, size_t errn); /* 0 ok, -1 err filled */
void hdkey_census_frame(const GcFrame *f, const u16 *vram, u32 frame); /* once per presented frame, log + VRAM at frame end */
void hdkey_census_close(void);                                          /* writes the summary (file and stderr) */
#endif

#endif
