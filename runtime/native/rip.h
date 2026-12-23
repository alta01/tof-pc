/* Opt-in "rip" capture: one text log per requested main-loop frame N (r3 --rip-at N) with the GTE
 * vertex transforms (G records) and the GP0 polygons (P records) of main-loop frames N-3..N (two game frames), so a builder
 * can later rebuild 3D models from one frame. Off unless a rip frame is active: rip_on is 0 and the
 * hooks in cpu.c / gp0.c cost one test. Record formats: see rip.c. */
#ifndef TOF_RIP_H
#define TOF_RIP_H

#include "rtx.h"

extern int rip_on; /* 1 while a rip frame is being captured */

/* dump_dir: where rip_<N>.txt is written; frames: the requested N values (copied). */
void rip_config(const char *dump_dir, const unsigned *frames, int nframes);
/* The main-loop VSync count reached mainloop (idempotent for repeats of the same value). */
void rip_frame(unsigned mainloop);
/* One RTP vertex pass, after the SXY push. ctrl = the 32 GTE control registers, sxy/sz = SXY2/SZ3. */
void rip_gte(s32 vx, s32 vy, s32 vz, const u32 *ctrl, int sf, u32 sxy, u32 sz);
/* One complete polygon (GP0 0x20-0x3F). x/y raw packet coordinates (before the drawing offset),
 * u/v 0 when untextured, rgb per vertex (flat polygons repeat the first colour). */
void rip_poly(u32 cmd, int n, u32 clut, u32 tpage, const s32 *x, const s32 *y, const u32 *u, const u32 *v,
              const u32 *rgb);

#endif
