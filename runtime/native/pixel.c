/* Per-pixel pipeline (R3, Track B): texel fetch and one-pixel plot.
 *
 * Source: psx-spx, https://psx-spx.consoledev.net/graphicsprocessingunitgpu/ . Sections cited:
 * "Texture Attributes / Texture Window (GP0 E2h)", "Texture Page Attributes / VRAM 4bit, 8bit
 * CLUT, 15bit", "Semi-transparency", "Modulation (also known as Texture Blending)",
 * "24bit RGB to 15bit RGB Dithering", "GP0 E6h Mask Bit Setting".
 *
 * pix_texel(t, u, v)
 *   Texture window (E2, fields in 8-pixel units as stored in gpu_state):
 *       u' = (u & ~(mask_x * 8)) | ((off_x & mask_x) * 8), same for v with the y fields.
 *   Page: halfword (page_x + ..., page_y + v') of gpu_vram; X wraps at 1024, Y at 512.
 *   4-bit: halfword at page_x + u'/4, texel = (hw >> (4 * (u' & 3))) & 15 (LOW nibble = leftmost
 *          texel); 8-bit: halfword at page_x + u'/2, (hw >> (8 * (u' & 1))) & 255 (low byte first);
 *          CLUT entry = gpu_vram[(clut_y) * 1024 + (clut_x + index)]. 15-bit: the halfword itself.
 *   depth 3 (reserved) never reaches here (gp0.c refuses it): abort.
 *
 * pix_plot(x, y, rgb, texel, flags, t)  (t is only needed for the blend mode t->semi)
 *   1. drawing area clip (E3/E4, inclusive); anything outside VRAM is dropped.
 *   2. textured: texel 0x0000 is fully transparent (nothing written); 0x8000 is black, drawn.
 *   3. colour in 8 bits per channel. Untextured: the command colour. Textured: the 5-bit texel
 *      channel is taken as texel8 = t5 * 8; modulation (unless R_RAW):
 *          c8 = min(255, texel8 * vertex8 / 128) = min(255, (t5 * vertex8) >> 4)
 *      (psx-spx: finalChannel = texel * vertexColour / 128, "assuming all channels are 8-bit";
 *      expanding the 5-bit texel as t5 << 3 is my choice, see the report). R_RAW: c5 = t5 directly.
 *   4. dither (R_DITHER; not for R_RAW textures: no modulation, no 8-bit value to dither): the
 *      offset table[y & 3][x & 3] is added to the 8-bit channel, saturated to 0..255, then >> 3.
 *      Without dither the 5-bit value is c8 >> 3 (truncation).
 *   5. semi transparency (R_SEMI; textured: only when texel bit 15 is set, any depth): per 5-bit
 *      channel with B = destination, F = the pixel from step 4: mode 0 (B+F)>>1, 1 B+F,
 *      2 B-F, 3 B+(F>>2), each clamped to 0..31. (psx-spx "Semi-transparency".)
 *   6. mask (E6): mask_check and destination bit 15 set -> no write. Written bit 15 =
 *      mask_set | (texel bit 15 when textured).
 */
#include "raster.h"

u16 pix_texel(const RTex *t, u32 u, u32 v) {
    const GpuState *g = &gpu_state;
    u32 mx = g->tw_mask_x, my = g->tw_mask_y;
    u = (u & ~(mx * 8u)) | ((g->tw_off_x & mx) * 8u);
    v = (v & ~(my * 8u)) | ((g->tw_off_y & my) * 8u);
    u &= 255u;
    v &= 255u;
    u32 row = ((t->page_y + v) & (GPU_VRAM_H - 1u)) * GPU_VRAM_W;
    switch (t->depth) {
    case 0: {
        u16 hw = gpu_vram[row + ((t->page_x + (u >> 2)) & (GPU_VRAM_W - 1u))];
        u32 idx = (hw >> (4u * (u & 3u))) & 15u;
        return gpu_vram[(t->clut_y & (GPU_VRAM_H - 1u)) * GPU_VRAM_W + ((t->clut_x + idx) & (GPU_VRAM_W - 1u))];
    }
    case 1: {
        u16 hw = gpu_vram[row + ((t->page_x + (u >> 1)) & (GPU_VRAM_W - 1u))];
        u32 idx = (hw >> (8u * (u & 1u))) & 255u;
        return gpu_vram[(t->clut_y & (GPU_VRAM_H - 1u)) * GPU_VRAM_W + ((t->clut_x + idx) & (GPU_VRAM_W - 1u))];
    }
    case 2:
        return gpu_vram[row + ((t->page_x + u) & (GPU_VRAM_W - 1u))];
    }
    rt_abort("pix_texel: texture depth %u", t->depth);
    return 0;
}

/* psx-spx dither offsets, [y & 3][x & 3]. */
static const s8 dither_tab[4][4] = {
    {-4, 0, -3, 1},
    {2, -2, 3, -1},
    {-3, 1, -4, 0},
    {3, -1, 2, -2},
};

static u32 blend(u32 mode, u32 b, u32 f) {
    s32 r;
    switch (mode) {
    case 0: r = (s32)((b + f) >> 1); break;
    case 1: r = (s32)(b + f); break;
    case 2: r = (s32)b - (s32)f; break;
    default: r = (s32)(b + (f >> 2)); break;
    }
    return r < 0 ? 0u : r > 31 ? 31u : (u32)r;
}

void pix_plot(s32 x, s32 y, u32 rgb, u16 texel, u32 flags, const RTex *t) {
    const GpuState *g = &gpu_state;
    if (x < g->clip_x0 || x > g->clip_x1 || y < g->clip_y0 || y > g->clip_y1) return;
    if (x < 0 || x >= (s32)GPU_VRAM_W || y < 0 || y >= (s32)GPU_VRAM_H) return;
    u16 *dst = &gpu_vram[(u32)y * GPU_VRAM_W + (u32)x];
    u32 tex = flags & R_TEX;
    u32 c[3];
    if (tex && texel == 0) return;
    if (tex && (flags & R_RAW)) {
        c[0] = texel & 31u;
        c[1] = (texel >> 5) & 31u;
        c[2] = (texel >> 10) & 31u;
    } else {
        u32 v8[3] = {rgb & 255u, (rgb >> 8) & 255u, (rgb >> 16) & 255u};
        s32 d = (flags & R_DITHER) ? dither_tab[y & 3][x & 3] : 0;
        for (int i = 0; i < 3; i++) {
            s32 c8;
            if (tex) {
                u32 t5 = (u32)(texel >> (5 * i)) & 31u;
                c8 = (s32)((t5 * v8[i]) >> 4); /* up to 494: the saturation to 255 is the clamp below */
            } else {
                c8 = (s32)v8[i];
            }
            c8 += d;
            c8 = c8 < 0 ? 0 : c8 > 255 ? 255 : c8;
            c[i] = (u32)c8 >> 3;
        }
    }
    if ((flags & R_SEMI) && (!tex || (texel & 0x8000u))) {
        u32 b = *dst;
        c[0] = blend(t->semi, b & 31u, c[0]);
        c[1] = blend(t->semi, (b >> 5) & 31u, c[1]);
        c[2] = blend(t->semi, (b >> 10) & 31u, c[2]);
    }
    if (g->mask_check && (*dst & 0x8000u)) return;
    *dst = (u16)(c[0] | (c[1] << 5) | (c[2] << 10) | ((g->mask_set | (tex ? (u32)(texel >> 15) : 0u)) << 15));
}
