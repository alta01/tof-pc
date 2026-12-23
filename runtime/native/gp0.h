/* R3 contract: the GP0 command stream, the GPU drawing state and the display state.
 *
 * libgpu HLE (gpu.c) feeds the GPU exactly what the original library would send through DMA
 * channel 2 or the GP0 port: ordered tables (DrawOTag, DrawOTagEnv), single packets (DrawPrim,
 * PutDrawEnv). gp0.c assembles the words into commands (psx-spx "GPU Command Summary"), applies
 * the state commands E1-E6 to gpu_state and hands drawing commands to the rasteriser (raster.h).
 * Unknown opcodes abort with the opcode and the guest address of the packet.
 *
 * Owners: gp0.c = Track A; pixel.c = B; poly.c = C; rect.c = D; present.c/r3.c = E. */
#ifndef TOF_GP0_H
#define TOF_GP0_H

#include "rtx.h"

/* Drawing state set by GP0 E1..E6 (and by the texpage attribute of textured polygons, which
 * also updates the E1 texpage fields, as on the hardware). Raw fields, decoded per psx-spx. */
typedef struct GpuState {
    /* E1 draw mode */
    u32 tp_x, tp_y;    /* texture page base in VRAM pixels: bits 0-3 * 64, bit 4 * 256 */
    u32 semi;          /* bits 5-6: 0 B/2+F/2, 1 B+F, 2 B-F, 3 B+F/4 */
    u32 depth;         /* bits 7-8: 0 4-bit CLUT, 1 8-bit CLUT, 2 15-bit direct (3 = reserved: refuse) */
    u32 dither;        /* bit 9 */
    u32 draw_display;  /* bit 10: drawing to the displayed area allowed */
    u32 tex_disable;   /* bit 11 */
    u32 flip_x, flip_y;/* bits 12, 13: textured rectangle flip */
    /* E2 texture window, in 8-pixel units as sent */
    u32 tw_mask_x, tw_mask_y, tw_off_x, tw_off_y;
    /* E3 / E4 drawing area, inclusive VRAM coordinates */
    s32 clip_x0, clip_y0, clip_x1, clip_y1;
    /* E5 drawing offset, sign-extended 11-bit */
    s32 off_x, off_y;
    /* E6 mask bit */
    u32 mask_set, mask_check;
} GpuState;
extern GpuState gpu_state;

/* Display state set by PutDispEnv / SetDispMask (gpu.c). The presenter (present.c) shows the VRAM
 * rectangle (x, y, w, h) when enabled. rgb24 / interlace are recorded; the presenter refuses
 * them until a run reaches them. */
typedef struct GpuDisplay {
    s32 x, y, w, h;          /* DISPENV.disp */
    s32 sx, sy, sw, sh;      /* DISPENV.screen */
    u32 interlace, rgb24;    /* DISPENV.isinter, isrgb24 */
    u32 enabled;             /* SetDispMask(1) */
    u32 updates;             /* PutDispEnv calls so far */
} GpuDisplay;
extern GpuDisplay gpu_display;

/* 0 = decode and census only: commands are assembled and counted, E1-E6 are applied, nothing is
 * drawn. 1 = rasterise. Default 0 until the rasteriser tracks land (then the orchestrator flips it). */
extern int gp0_draw;
/* 1 = do not rasterise polygons, lines and rectangles (a cutscene skip in r3: nothing is shown, and this is most of a
 * frame's cost). Fills, uploads and VRAM copies still run, so textures loaded meanwhile are in VRAM afterwards. The
 * guest cannot read VRAM back (VRAM->CPU aborts), so this changes nothing the game can see. Host config, like gp0_draw. */
extern int gp0_prims_off;

void gp0_reset(void);                /* GPU power-on drawing state (called by ResetGraph modes 0/3/5) */
void gp0_write(u32 word, u32 addr);  /* one word to GP0; addr = guest address it came from (for aborts) */
void gpu_walk_list(u32 addr);        /* DMA2 linked list from addr: header (words << 24) | next, until next & 0x800000 */
void gpu_send_packet(u32 addr);      /* one packet: mem_r8(addr + 3) words from addr + 4 (DrawPrim) */

/* Host drawing inside a frame (dressfx.c). NULL by default. When set, a walk whose list holds the world's ordered table
 * (a descending run of at least 1024 empty slots) calls it once, 16 slots before that table's end: over the world,
 * under the HUD. A list without such a table makes no call. */
extern void (*gp0_overlay)(void);
/* 1 while the walk draws the interface: past the place where gp0_overlay runs, or anywhere in a list without the world's
 * table (menus, title). gp0_overlay's own rectangles count as interface: they are placed as in 4:3. Kept only with rt_wide. */
extern int gp0_hud;
/* Recolours the corners of full-width untextured backdrop quads as the list is walked, 0 none. Guest RAM is not touched. */
extern u32 (*gp0_backdrop)(u32 bgr);
/* A flat additive (B+F) rectangle at GTE coordinates, the drawing offset added and clipped to the drawing area. Leaves
 * gpu_state and the GP0 stream as they were; may be called from gp0_overlay. Honours gp0_draw and gp0_prims_off. */
void gp0_overlay_rect(s32 x, s32 y, s32 w, s32 h, u32 rgb);

/* Census: one line per opcode seen ("<op hex> <count> <first frame> <first packet addr>"),
 * written at close. No-op unless opened. */
void gp0_census_open(const char *path);
void gp0_census_close(void);

/* libetc.c: the VSync frame counter (what VSync(-1) returns). */
u32 libetc_frames(void);

#endif
