/* R3 presenter, SDL-free part (Track E): crop the displayed rectangle out of VRAM as 24-bit RGB.
 * Built into r3.exe next to present.c, and #included by native/presenttest.c (the gate driver).
 *
 * The rectangle is gpu_display's (x, y, w, h), wrapped at the VRAM edges (a display start near
 * x = 1023 or y = 511 continues at 0, as the GPU's scan-out does). Each 15-bit pixel is
 * expanded with the same formula as gpu_dump_vram_ppm: R = bits 0-4, G = 5-9, B = 10-14, bit 15
 * dropped, channel c5 -> (c5 << 3) | (c5 >> 2).
 *
 * Refused (rt_abort, exit 3) until a run reaches them: rgb24 (a different pixel layout),
 * interlace (two fields), a width outside 1..1024 or a height outside 1..512, and an output
 * buffer that is too small. Display off is not a refusal: it returns -1. */
#include <stdio.h>

#include "present.h"

int present_capture(u8 *out, size_t cap, s32 *w, s32 *h) {
    s32 dw = gpu_display.w, dh = gpu_display.h;
    if (!gpu_display.enabled) return -1;
    if (gpu_display.rgb24) rt_abort("present: 24-bit colour display (isrgb24) is not implemented");
    if (gpu_display.interlace) rt_abort("present: interlaced display (isinter) is not implemented");
    if (dw < 1 || dw > (s32)GPU_VRAM_W || dh < 1 || dh > (s32)GPU_VRAM_H)
        rt_abort("present: display size %dx%d outside 1..%ux1..%u", dw, dh, GPU_VRAM_W, GPU_VRAM_H);
    if ((size_t)dw * (size_t)dh * 3u > cap)
        rt_abort("present: %dx%d needs %u bytes, buffer holds %u", dw, dh, (unsigned)((size_t)dw * dh * 3),
                 (unsigned)cap);
    for (s32 j = 0; j < dh; j++) {
        u32 vy = (u32)(gpu_display.y + j) & (GPU_VRAM_H - 1u);
        u8 *p = out + (size_t)j * (size_t)dw * 3u;
        for (s32 i = 0; i < dw; i++) {
            u32 vx = (u32)(gpu_display.x + i) & (GPU_VRAM_W - 1u);
            u16 v = gpu_vram[vy * GPU_VRAM_W + vx];
            u32 r = v & 31u, g = (v >> 5) & 31u, b = (v >> 10) & 31u; /* bit 15 is dropped */
            *p++ = (u8)((r << 3) | (r >> 2));
            *p++ = (u8)((g << 3) | (g >> 2));
            *p++ = (u8)((b << 3) | (b >> 2));
        }
    }
    *w = dw;
    *h = dh;
    return dw * dh * 3;
}

int present_dump_ppm(const char *path) {
    static u8 buf[GPU_VRAM_W * GPU_VRAM_H * 3u];
    s32 w, h;
    FILE *f;
    int n = present_capture(buf, sizeof buf, &w, &h);
    if (n < 0) return -1;
    f = fopen(path, "wb");
    if (!f) return -1;
    if (fprintf(f, "P6\n%d %d\n255\n", w, h) < 0 || fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}
