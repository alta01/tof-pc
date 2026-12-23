/* GPU command recorder (plan 007 item 1.1). Logs, in order, every operation that changes gpu_vram during a video
 * frame, with everything needed to replay it. SDL-free. Off by default: each hook site is one `if (gpucmd_active)`.
 *
 * The software rasteriser stays authoritative. A display-only hardware renderer (item 1.2) replays this log at N x
 * scale. So the log is complete (every VRAM mutation) and self-contained (uploaded pixels are copied: later
 * operations may overwrite the source before the consumer reads the log).
 *
 * Recording is at the raster_* call level, not raw GP0 words: gp0.c hooks right after each raster_fill /
 * raster_poly / raster_line / raster_rect / raster_copy / raster_upload call with the arguments it passed (after,
 * because the mutant gates match the text before the call; recording reads neither VRAM nor the raster result), so
 * decoding, gp0_draw, gp0_prims_off and the E5 offset are already resolved and replay is "restore gpu_state, call
 * the same raster_* function". Each drawing command carries a full copy of gpu_state (deliberate: the pixel
 * pipeline reads clip, mask, texture window and dither from it).
 *
 * libgpu HLE (gpu.c) writes VRAM directly and ignores the mask bits (ClearImage, LoadImage, MoveImage); those are the
 * separate GC_RAW_* kinds. A save-state load replaces all of VRAM: GC_RESYNC (the consumer must re-read gpu_vram;
 * when resync snapshots are on, as in r3 --gpucmd-verify, the record also carries a copy of VRAM so replay alone
 * reproduces it).
 *
 * Memory: growable buffers per frame, capped (GPUCMD_CAP_BYTES). A frame that would exceed the cap stops recording
 * and is marked `overflow`: the consumer must resync from gpu_vram. The recorder never aborts the game.
 *
 * TEST ONLY: env TOF_GPUCMD_FAULT=drop-fill (or drop-poly) makes the recorder skip GC_FILL (GC_POLY) records (r3
 * --gpucmd-verify must then report a mismatch). Read by gpucmd_enable(1); any other value is refused (exit 2). The
 * game sends no GP0 02 in the title or opening, so the disc gate uses drop-poly and a synthetic driver uses drop-fill.
 *
 * PGXP (pgxp.h): while pgxp_on, gpucmd_rec_poly looks each vertex up by its raw GP0 value (the vertex minus the E5
 * offset) and stores, beside each, its sub-pixel position on a hit or its integer position on a miss (per vertex, so a
 * shared vertex lands at the same place in every polygon); GcCmd.pgxp is set when any vertex hit.
 * A save-state load (gpucmd_rec_resync) clears the PGXP table; gpucmd_frame_end advances its epoch. */
#ifndef TOF_GPUCMD_H
#define TOF_GPUCMD_H

#include "gp0.h"
#include "raster.h"

typedef enum {
    GC_FILL,        /* raster_fill (GP0 02): x, y, w, h, rgb */
    GC_POLY,        /* raster_poly: vertices in the pool, flags, tex */
    GC_LINE,        /* raster_line (polyline: any vertex count) */
    GC_RECT,        /* raster_rect: one vertex (top-left), w, h, flags, tex */
    GC_COPY,        /* raster_copy (GP0 80, honours E6): x, y = source, dx, dy = destination, w, h */
    GC_UPLOAD,      /* raster_upload (GP0 A0, honours E6): x, y, w, h, w*h pixels in the pixel pool */
    GC_RAW_FILL,    /* libgpu ClearImage: ignores E6; rgb = the 15-bit pixel */
    GC_RAW_UPLOAD,  /* libgpu LoadImage: ignores E6; w*h pixels in the pixel pool */
    GC_RAW_MOVE,    /* libgpu MoveImage: ignores E6; source snapshotted first; x, y = source, dx, dy = destination */
    GC_RESYNC       /* VRAM was replaced wholesale; npix is 0 or the whole 1024x512 (snapshots on) */
} GcKind;

typedef struct GcCmd {
    GcKind kind;
    u32 flags;          /* R_* mask (GC_POLY, GC_LINE, GC_RECT) */
    GpuState st;        /* gpu_state when recorded (every kind; only the raster_* kinds read it) */
    RTex tex;           /* GC_POLY, GC_LINE, GC_RECT */
    u32 vert_off, nvert;/* range in GcFrame.vert */
    s32 x, y, w, h;
    s32 dx, dy;         /* GC_COPY, GC_RAW_MOVE destination */
    u32 rgb;            /* GC_FILL colour (0xBBGGRR); GC_RAW_FILL 15-bit pixel */
    u32 pix_off, npix;  /* range in GcFrame.pix (GC_UPLOAD, GC_RAW_UPLOAD, GC_RESYNC) */
    int hud;            /* 16:9: a flat interface piece on the display, to be squeezed by 3/4 around column hud_x */
    s32 hud_x;          /* VRAM column: the display's centre (GC_RECT, GC_LINE: at fixed places on the screen), or the left
                         * edge of its string (GC_POLY: small text and damage digits start at a projected point, which
                         * the GTE already squeezed; the letters' widths are not) */
    int pgxp;           /* GC_POLY: some vertex has a PGXP position; GcFrame.vxy[3 * (vert_off + i)] = x, y, w (w 0: integer) */
} GcCmd;

typedef struct GcFrame {
    const GcCmd *cmd;
    u32 n;              /* commands */
    const RVert *vert;
    const float *vxy;   /* PGXP x, y (VRAM pixels, offset applied), w per vertex; read only where GcCmd.pgxp */
    const u16 *pix;
    int overflow;       /* recording stopped at the cap: the log is incomplete, resync from gpu_vram */
    u32 frame;          /* the value passed to gpucmd_frame_end */
} GcFrame;

#define GPUCMD_CAP_BYTES (64u * 1024u * 1024u)

extern int gpucmd_active;                    /* 1 while recording; the hook sites test this */

void gpucmd_enable(int on);
int gpucmd_on(void);
void gpucmd_resync_snapshots(int on);        /* GC_RESYNC copies VRAM (needed to replay a log that contains one) */
void gpucmd_frame_end(u32 frame);            /* close the current frame's log, start a new one */
const GcFrame *gpucmd_last(void);            /* most recently closed frame (valid until the next frame_end); NULL if none */
void gpucmd_replay(const GcFrame *f);        /* re-run f through raster_* / direct writes into gpu_vram (sets gpu_state) */

/* Record hooks: gp0.c calls them right after the raster_* call, gpu.c right before its direct VRAM write. */
void gpucmd_rec_fill(s32 x, s32 y, s32 w, s32 h, u32 rgb);
void gpucmd_rec_poly(const RVert *v, int n, u32 flags, const RTex *t);
void gpucmd_rec_line(const RVert *v, int n, u32 flags, const RTex *t);
void gpucmd_rec_rect(const RVert *v, s32 w, s32 h, u32 flags, const RTex *t);
void gpucmd_rec_copy(s32 sx, s32 sy, s32 dx, s32 dy, s32 w, s32 h);
void gpucmd_rec_upload(s32 x, s32 y, s32 w, s32 h, const u16 *px);
void gpucmd_rec_raw_fill(s32 x, s32 y, s32 w, s32 h, u16 px);
void gpucmd_rec_raw_upload(s32 x, s32 y, s32 w, s32 h, u32 src); /* src = guest address of w*h u16, read here */
void gpucmd_rec_raw_move(s32 x, s32 y, s32 w, s32 h, s32 dx, s32 dy);
void gpucmd_rec_resync(void);

/* Counters since gpucmd_enable(1), for the verify summary. */
typedef struct GcStats { u32 frames, overflows; unsigned long long cmds, resyncs, kind[GC_RESYNC + 1]; } GcStats;
GcStats gpucmd_stats(void);

#endif
