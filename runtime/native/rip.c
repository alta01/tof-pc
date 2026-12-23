/* Opt-in rip capture (rip.h). One file per requested frame N: <dump_dir>/rip_<N>.txt, holding the
 * main-loop frames N-3..N. The main loop waits on VSync twice per game frame and the ordering table
 * is built a game frame ahead of the one it draws, so the window spans two game frames.
 * One record per line, space separated, '\n' endings:
 *   F <frame>                          capture begins for a main-loop frame
 *   G <frame> vx vy vz r11 r12 r13 r21 r22 r23 r31 r32 r33 trx try trz sf sx sy sz
 *                                      one GTE RTP pass: s16 model vertex, s16 rotation matrix
 *                                      (control regs 0..4, row-major), s32 translation (regs 5..7),
 *                                      sf, and the saturated SX/SY and SZ3 that were pushed
 *   P <frame> cmd n clut tpage (x y u v rgb) * n
 *                                      one polygon: cmd 2 hex digits, n 3 or 4, clut/tpage 4 hex
 *                                      digits (0000 untextured), x y signed (before the drawing
 *                                      offset), u v 0..255, rgb 6 hex digits */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rip.h"

#define RIP_MAX 64
#define RIP_SPAN 4 /* main-loop frames per capture: N-3..N */

int rip_on;
static char dir[1024];
static unsigned want[RIP_MAX];
static FILE *fp[RIP_MAX];
static int nwant;
static unsigned cur = ~0u; /* last main-loop frame seen */
static int atexit_set;

static void rip_close(void) {
    for (int i = 0; i < nwant; i++)
        if (fp[i]) { fclose(fp[i]); fp[i] = 0; }
    rip_on = 0;
}

void rip_config(const char *dump_dir, const unsigned *frames, int nframes) {
    snprintf(dir, sizeof dir, "%s", dump_dir);
    nwant = nframes > RIP_MAX ? RIP_MAX : nframes;
    memcpy(want, frames, (size_t)nwant * sizeof want[0]);
    if (!atexit_set) { atexit(rip_close); atexit_set = 1; }
}

void rip_frame(unsigned mainloop) {
    int on = 0;
    if (mainloop == cur) return;
    cur = mainloop;
    for (int i = 0; i < nwant; i++) {
        int active = mainloop <= want[i] && mainloop + RIP_SPAN > want[i];
        if (active && !fp[i]) {
            char path[1100];
            snprintf(path, sizeof path, "%s/rip_%u.txt", dir, want[i]);
            fp[i] = fopen(path, "wb");
            if (!fp[i]) fprintf(stderr, "rip: cannot write %s\n", path);
        } else if (!active && fp[i]) {
            fclose(fp[i]);
            fp[i] = 0;
        }
        if (active && fp[i]) {
            fprintf(fp[i], "F %u\n", mainloop);
            on = 1;
        }
    }
    rip_on = on;
}

void rip_gte(s32 vx, s32 vy, s32 vz, const u32 *ctrl, int sf, u32 sxy, u32 sz) {
    s32 m[9];
    for (int k = 0; k < 9; k++) m[k] = (s16)(ctrl[k / 2] >> (16 * (k & 1)));
    for (int i = 0; i < nwant; i++) {
        if (!fp[i]) continue;
        fprintf(fp[i], "G %u %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %u\n", cur, vx, vy, vz, m[0], m[1],
                m[2], m[3], m[4], m[5], m[6], m[7], m[8], (s32)ctrl[5], (s32)ctrl[6], (s32)ctrl[7], sf,
                (s32)(s16)(sxy & 0xFFFFu), (s32)(s16)(sxy >> 16), sz & 0xFFFFu);
    }
}

void rip_poly(u32 cmd, int n, u32 clut, u32 tpage, const s32 *x, const s32 *y, const u32 *u, const u32 *v,
              const u32 *rgb) {
    for (int i = 0; i < nwant; i++) {
        if (!fp[i]) continue;
        fprintf(fp[i], "P %u %02x %d %04x %04x", cur, cmd & 0xFFu, n, clut & 0xFFFFu, tpage & 0xFFFFu);
        for (int k = 0; k < n; k++)
            fprintf(fp[i], " %d %d %u %u %06x", x[k], y[k], u[k], v[k], rgb[k] & 0xFFFFFFu);
        fputc('\n', fp[i]);
    }
}
