/* sstest cases for module group 2 (plan 002 S2): gpu.c (tag "GPU ") and gp0.c (tag "GP0 "). Included by sstest.c.
 * Returns 0 if it ran the case, -1 if the name is not one of this group's.
 *
 *   gpu        ss_roundtrip over VRAM and the LoadImage counter; cont loads/moves/stores images and digests VRAM,
 *              guest RAM it wrote and the trace text (which carries the counter).
 *   gp0_poly   A = a textured quad half fed, B = an A0 upload half fed; cont finishes the quad and draws.
 *   gp0_upload A = an A0 upload half fed, B = the quad half fed; cont finishes the upload and draws.
 *   gp0_addr   the pending command's packet address survives (it is only visible in an abort message).
 * The GP0 cases save and load "GPU ,GP0 ": the drawing cont reads and writes VRAM, which is outside gp0.c's own
 * state, so VRAM is carried by the GPU section. The guest RAM the scenarios touch (rects, env) is rewritten by
 * cont before it is read, so mem.c's section is not needed. gp0_draw is host config: set to 1 by every
 * scenario and cont. Digests use no field the case does not control (no clock, no addresses of host objects). */
#include <direct.h>
#include <process.h>

#include "gp0.h"

#define G2_RECT 0x80120000u
#define G2_SRC 0x80100000u
#define G2_DST 0x80110000u
#define G2_ENV 0x80130000u

static Cpu g2_cpu;

static void g2_call(void (*fn)(Cpu *), u32 a0, u32 a1, u32 a2, u32 a3) {
    memset(&g2_cpu, 0, sizeof g2_cpu);
    g2_cpu.r[4] = a0;
    g2_cpu.r[5] = a1;
    g2_cpu.r[6] = a2;
    g2_cpu.r[7] = a3;
    fn(&g2_cpu);
}

static void g2_setrect(int x, int y, int w, int h) {
    mem_w16(G2_RECT, (u16)x);
    mem_w16(G2_RECT + 2, (u16)y);
    mem_w16(G2_RECT + 4, (u16)w);
    mem_w16(G2_RECT + 6, (u16)h);
}

static void g2_vram_fill(u32 seed) {
    for (u32 i = 0; i < GPU_VRAM_W * GPU_VRAM_H; i++) gpu_vram[i] = (u16)(i * 40503u ^ seed);
}

/* trace text of what cont does: rt_trace writes a file; digest it. Per process name (mutants run in parallel). */
static char g2_tracepath[600];
static void g2_trace_begin(void) {
    const char *t = getenv("TEMP");
    snprintf(g2_tracepath, sizeof g2_tracepath, "%s\\sstest_g2_%d.trace", t ? t : ".", _getpid());
    if (rt_trace_open(g2_tracepath)) rt_abort("sstest g2: cannot write %s", g2_tracepath);
}
static u64 g2_trace_end(u64 h) {
    char buf[8192];
    size_t n;
    FILE *f;
    rt_trace_close();
    f = fopen(g2_tracepath, "rb");
    if (!f) rt_abort("sstest g2: cannot read %s", g2_tracepath);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) h = ss_fnv(h, buf, n);
    fclose(f);
    remove(g2_tracepath);
    return h;
}

static u64 g2_vram_digest(u64 h) { return ss_fnv(h, gpu_vram, sizeof gpu_vram); }

/* ---- gpu.c ---- */
static void gpu_scn(u32 seed, int loads) {
    g2_vram_fill(seed);
    g2_setrect(500, 200, 2, 2);
    for (int i = 0; i < loads; i++) g2_call(hle_LoadImage, G2_RECT, G2_SRC, 0, 0);
}
static void gpu_a(void) { gpu_scn(0x1111u, 3); }
static void gpu_b(void) { gpu_scn(0x7777u, 4); } /* load_count 3 -> 7 */

static u64 gpu_cont(void) {
    u64 h = 0;
    g2_trace_begin();
    for (u32 i = 0; i < 8; i++) mem_w16(G2_SRC + 2 * i, (u16)(0x4000u + i));
    g2_setrect(10, 20, 4, 2);
    g2_call(hle_LoadImage, G2_RECT, G2_SRC, 0, 0);
    g2_setrect(0, 0, 16, 8); /* moves what the saved VRAM held */
    g2_call(hle_MoveImage, G2_RECT, 300, 100, 0);
    g2_call(hle_StoreImage, G2_RECT, G2_DST, 0, 0);
    for (u32 i = 0; i < 64; i++) {
        u32 v = mem_r32(G2_DST + 4 * i);
        h = ss_fnv(h, &v, 4);
    }
    h = g2_vram_digest(h);
    return g2_trace_end(h);
}

/* ---- gp0.c ---- */
static u32 g2_xy(int x, int y) { return ((u32)y << 16) | ((u32)x & 0x7FFu); }

static void g2_feed(const u32 *w, int n, u32 addr) {
    for (int i = 0; i < n; i++) gp0_write(w[i], addr + 4u * (u32)i);
}

/* every GpuState field different between set 0 (A) and set 1 (B); depth is never 3 */
static void g2_states(int set) {
    u32 e1[2] = {3u | 1u << 4 | 1u << 5 | 1u << 7 | 1u << 9 | 1u << 12, 5u | 2u << 5 | 2u << 7 | 1u << 10 | 1u << 11 | 1u << 13};
    u32 e2[2] = {1u | 2u << 5 | 3u << 10 | 4u << 15, 5u | 6u << 5 | 7u << 10 | 8u << 15};
    u32 e3[2] = {2u | 3u << 10, 4u | 5u << 10};
    u32 e4[2] = {200u | 100u << 10, 300u | 150u << 10};
    u32 e5[2] = {5u | 7u << 11, 0x7FDu | 9u << 11}; /* B: x = -3 */
    u32 e6[2] = {1u, 2u};
    u32 w[6];
    w[0] = 0xE1000000u | e1[set];
    w[1] = 0xE2000000u | e2[set];
    w[2] = 0xE3000000u | e3[set];
    w[3] = 0xE4000000u | e4[set];
    w[4] = 0xE5000000u | e5[set];
    w[5] = 0xE6000000u | e6[set];
    g2_feed(w, 6, 0x80100000u);
}

/* every GpuDisplay field different between set 0 and 1, through the HLE entry points */
static void g2_display(int set) {
    static const int d[2][8] = {{0, 0, 320, 240, 10, 12, 640, 480}, {16, 32, 256, 224, 3, 4, 512, 448}};
    for (int i = 0; i < 8; i++) mem_w16(G2_ENV + 2u * (u32)i, (u16)d[set][i]);
    mem_w8(G2_ENV + 0x10, (u8)(set == 0));
    mem_w8(G2_ENV + 0x11, (u8)(set == 1));
    for (int i = 0; i <= set; i++) g2_call(hle_PutDispEnv, G2_ENV, 0, 0, 0); /* updates: 1 vs 2 more */
    g2_call(hle_SetDispMask, (u32)(set == 0), 0, 0, 0);
}

/* a small upload that finished: leaves its bookkeeping in the stream, nothing pending */
static void g2_small_upload(void) {
    const u32 w[5] = {0xA0000000u, g2_xy(16, 16), 2u | 2u << 16, 0x7C007C01u, 0x03E003E1u};
    gp0_draw = 0; /* raster_upload is not implemented: the upload is collected and dropped */
    g2_feed(w, 5, 0x80101000u);
    gp0_draw = 1;
}
/* a 6x3 upload at (100,40), 5 of its 9 data words received */
static void g2_big_upload_pending(void) {
    const u32 w[8] = {0xA0000000u, g2_xy(100, 40), 6u | 3u << 16, 0x11112222u, 0x33334444u, 0x55556666u, 0x77778888u, 0x1234ABCDu};
    g2_feed(w, 8, 0x80200000u);
}
static const u32 g2_upload_rest[4] = {0x0A0B0C0Du, 0x1A1B1C1Du, 0x2A2B2C2Du, 0x3A3B3C3Du};

/* a textured quad (opcode 2C, 9 words), 4 of them fed */
static u32 g2_quadw[9];
static void g2_quad_build(u32 tpage) {
    g2_quadw[0] = 0x2C808080u;
    g2_quadw[1] = g2_xy(30, 30);
    g2_quadw[2] = 0x40100000u | 0x0805u; /* clut 0x4010 (x 256, y 256), uv (5, 8) */
    g2_quadw[3] = g2_xy(70, 30);
    g2_quadw[4] = (tpage << 16) | 0x2005u; /* uv (5, 32); the high half is the texture page attribute */
    g2_quadw[5] = g2_xy(30, 70);
    g2_quadw[6] = 0x0805u + 0x2000u;
    g2_quadw[7] = g2_xy(70, 70);
    g2_quadw[8] = 0x2020u;
}
static void g2_quad_pending(void) {
    g2_quad_build(0x0020u); /* tpage: semi 1 */
    g2_small_upload();
    g2_feed(g2_quadw, 4, 0x80100000u);
}

static void gp0_scn(int set, int quad) {
    gp0_draw = 1;
    gp0_reset();
    g2_states(set);
    g2_display(set);
    g2_vram_fill(set ? 0x3C3Cu : 0xA5A5u);
    if (quad) g2_quad_pending();
    else g2_big_upload_pending();
}

/* what cont draws after finishing the pending command: reads the drawing state (clip, offset, texpage, mask) */
static u64 g2_draw_digest(void) {
    u64 h = 0;
    /* no rectangles: raster_rect refuses texture flip, which the A state sets. Uploads are not implemented by the
     * rasteriser either (rect.c), so the upload fields (up_x.., upbuf) cannot show in VRAM: only up_words (when the
     * upload ends) shows in cont; the others are covered by the "load then save again equals A" check. */
    const u32 tri[4] = {0x20FF8040u, g2_xy(60, 60), g2_xy(100, 64), g2_xy(70, 90)};
    const u32 ttri[7] = {0x26808080u, g2_xy(20, 20), 0x40100000u | 0x0402u, g2_xy(50, 22), 0x00200000u | 0x1020u, g2_xy(30, 52), 0x2040u};
    const u32 line[3] = {0x42FFFFFFu, g2_xy(5, 5), g2_xy(90, 40)};
    const u32 fill[3] = {0x02102030u, 200u | 300u << 16, 32u | 16u << 16};
    const u32 copy[4] = {0x80000000u, g2_xy(20, 20), g2_xy(400, 100), 24u | 24u << 16};
    g2_feed(tri, 4, 0x80300200u);
    g2_feed(ttri, 7, 0x80300100u);
    g2_feed(line, 3, 0x80300000u);
    g2_feed(fill, 3, 0x80300300u);
    g2_feed(copy, 4, 0x80300400u);
    h = g2_vram_digest(h);
    h = ss_fnv(h, &gpu_state, sizeof gpu_state);
    h = ss_fnv(h, &gpu_display, sizeof gpu_display);
    return h;
}

static u64 gp0_poly_cont(void) {
    gp0_draw = 1;
    g2_feed(g2_quadw + 4, 5, 0x80100010u);
    return g2_draw_digest();
}
static u64 gp0_upload_cont(void) {
    gp0_draw = 0; /* the upload ends (raster_upload is not implemented); then draw */
    g2_feed(g2_upload_rest, 4, 0x80200020u);
    gp0_draw = 1;
    return g2_draw_digest();
}

static void gp0_poly_a(void) { gp0_scn(0, 1); }
static void gp0_poly_b(void) { gp0_scn(1, 0); }
static void gp0_up_a(void) { gp0_scn(0, 0); }
static void gp0_up_b(void) { gp0_scn(1, 1); }

static int g2_case(const char *name) {
    if (!strcmp(name, "gpu")) {
        ss_roundtrip("gpu", "GPU ", gpu_a, gpu_b, gpu_cont);
        return 0;
    }
    if (!strcmp(name, "gp0_poly")) {
        ss_roundtrip("gp0_poly", "GPU ,GP0 ", gp0_poly_a, gp0_poly_b, gp0_poly_cont);
        return 0;
    }
    if (!strcmp(name, "gp0_upload")) {
        ss_roundtrip("gp0_upload", "GPU ,GP0 ", gp0_up_a, gp0_up_b, gp0_upload_cont);
        return 0;
    }
    if (!strcmp(name, "gp0_addr")) { /* st.addr only shows in an abort message: finish the quad with a reserved texpage depth */
        SsBuf a = {0};
        gp0_draw = 1;
        gp0_scn(0, 1);
        save_tags("GP0 ", &a);
        gp0_scn(1, 0); /* a different pending command at a different address */
        load_tags(&a);
        g2_quad_build(3u << 7); /* depth 3 */
        g2_feed(g2_quadw + 4, 5, 0x80100010u);
        printf("gp0_addr=NOT ABORTED\n");
        return 0;
    }
    if (!strcmp(name, "gp0_upload_abort") || !strcmp(name, "gp0_census")) {
        /* The upload geometry (up_x, up_y, up_w, up_h) only reaches raster_upload, which aborts (rect.c) and names it:
         * finish the loaded upload with drawing on and the message shows what was loaded. up_total only reaches the
         * census file (the "data=<n>" of gpu_lastlist.txt): finish it inside a walk with the census open. */
        SsBuf a = {0};
        gp0_scn(0, 0);
        save_tags("GP0 ", &a);
        gp0_scn(1, 1);
        load_tags(&a);
        if (!strcmp(name, "gp0_upload_abort")) {
            g2_feed(g2_upload_rest, 4, 0x80200020u);
            printf("gp0_upload_abort=NOT ABORTED\n");
            return 0;
        } else {
            char dir[600], path[700], line[512];
            int found = 0;
            const char *t = getenv("TEMP");
            FILE *f;
            gp0_draw = 0;
            snprintf(dir, sizeof dir, "%s\\sstest_g2_%d_census", t ? t : ".", _getpid());
            _mkdir(dir);
            snprintf(path, sizeof path, "%s\\gpu_census.txt", dir);
            mem_w32(0x80300000u, (4u << 24) | 0xFFFFFFu);
            for (u32 i = 0; i < 4; i++) mem_w32(0x80300004u + 4 * i, g2_upload_rest[i]);
            gp0_census_open(path);
            gpu_walk_list(0x80300000u);
            gp0_census_close();
            snprintf(path, sizeof path, "%s\\gpu_lastlist.txt", dir);
            f = fopen(path, "r");
            if (!f) rt_abort("sstest g2: no %s", path);
            while (fgets(line, sizeof line, f))
                if (strstr(line, "data=9")) found = 1;
            fclose(f);
            snprintf(path, sizeof path, "%s\\gpu_lastlist.txt", dir);
            remove(path);
            snprintf(path, sizeof path, "%s\\gpu_census.txt", dir);
            remove(path);
            snprintf(path, sizeof path, "%s\\gpu_lists.txt", dir);
            remove(path);
            _rmdir(dir);
            if (!found) rt_abort("gp0_census: the loaded upload did not end with data=9 in gpu_lastlist.txt");
            printf("gp0_census=ok\n");
            return 0;
        }
    }
    return -1;
}
