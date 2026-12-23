/* Fill, rectangles/sprites, VRAM copy and in-list upload (R3, Track D).
 *
 * Rectangles (psx-spx "GPU Render Rectangle Commands"): "screen coords and texture coords are both
 * incremented during rendering the rectangle pixels", so pixel (i, j) samples texel
 * ((u + i) & 0xFF, (v + j) & 0xFF); the texture window is applied inside pix_texel. Rectangles are
 * never dithered (the caller does not pass R_DITHER). Flipped sprites (E1 bits 12/13) are refused.
 *
 * VRAM->VRAM copy (psx-spx "VRAM to VRAM blitting", "Wrapping", "Masking for COPY Commands"):
 * source and destination wrap at the 1024x512 VRAM edges; a destination pixel with bit 15 set is
 * left alone when E6 check is on; written pixels get bit 15 |= E6 set. psx-spx gives no order for
 * overlapping rectangles, so the source rectangle is snapshotted first (the copy behaves as if
 * through a buffer; see the unsure list in the Track D report).
 *
 * Upload is not used by this disc so far and is refused. */
#include "raster.h"

/* Fill Rectangle in VRAM (psx-spx "GPU Memory Transfer Commands", "Masking and Rounding for FILL"):
 * the 24-bit colour becomes BGR555 (r>>3 in bits 0-4, g>>3 in 5-9, b>>3 in 10-14); the fill ignores the
 * drawing area, the drawing offset and E6, always writes, and bit 15 is 0. It is not dithered. gp0.c
 * has already applied the x/w/y/h masking and rounding. [psx-spx recall] the fill wraps at the 1024x512
 * VRAM edges, as raster_copy does. */
void raster_fill(s32 x, s32 y, s32 w, s32 h, u32 rgb) {
    s32 i, j;
    u16 c = (u16)(((rgb & 0xFFu) >> 3) | ((((rgb >> 8) & 0xFFu) >> 3) << 5) | ((((rgb >> 16) & 0xFFu) >> 3) << 10));
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++) gpu_vram[(((u32)(y + j)) & 511u) * GPU_VRAM_W + (((u32)(x + i)) & 1023u)] = c;
}

void raster_rect(const RVert *v, s32 w, s32 h, u32 flags, const RTex *t) {
    s32 i, j;
    if (gpu_state.flip_x || gpu_state.flip_y)
        rt_abort("rect: texture flip not implemented (not seen on this disc yet)");
    for (j = 0; j < h; j++) {
        for (i = 0; i < w; i++) {
            u16 texel = 0;
            if (flags & R_TEX) texel = pix_texel(t, (v->u + (u32)i) & 0xFFu, (v->v + (u32)j) & 0xFFu);
            pix_plot(v->x + i, v->y + j, v->rgb, texel, flags, t);
        }
    }
}

static u16 copy_buf[GPU_VRAM_W * GPU_VRAM_H];

void raster_copy(s32 sx, s32 sy, s32 dx, s32 dy, s32 w, s32 h) {
    s32 i, j;
    u16 setbit = (u16)((gpu_state.mask_set ? 1u : 0u) << 15);
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++)
            copy_buf[j * w + i] = gpu_vram[(((u32)(sy + j)) & 511u) * GPU_VRAM_W + (((u32)(sx + i)) & 1023u)];
    for (j = 0; j < h; j++) {
        for (i = 0; i < w; i++) {
            u16 *d = &gpu_vram[(((u32)(dy + j)) & 511u) * GPU_VRAM_W + (((u32)(dx + i)) & 1023u)];
            if (gpu_state.mask_check && (*d & 0x8000u)) continue;
            *d = (u16)(copy_buf[j * w + i] | setbit);
        }
    }
}

void raster_upload(s32 x, s32 y, s32 w, s32 h, const u16 *px) {
    (void)px;
    rt_abort("rect: fill/upload not implemented (not seen on this disc yet) (upload %d,%d %dx%d)", x, y, w, h);
}
