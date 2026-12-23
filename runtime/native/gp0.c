/* GP0 command stream (R3, Track A): word-stream assembler, state commands E1-E6, DMA channel 2
 * linked-list walk, and the census.
 *
 * Sources (psx-spx, https://psx-spx.consoledev.net/graphicsprocessingunitgpu/, section "GPU
 * Command Summary" and the pages it links; DMA at /dmachannels/, section "Linked List DMA").
 *
 * STREAM MODEL. GP0 sees 32-bit words only. gp0_write() feeds one word; a command is assembled
 * from the first word's opcode (command_words() gives the word count per class) and may span
 * list nodes. A walk that ends with a command still pending is refused: rt_abort naming the
 * opcode and the packet address. "Packet address" everywhere below = the guest address of the
 * command's FIRST word.
 *
 * DECODE RULES (each is pinned by tests/test_gp0.py, with mutants):
 *   00 NOP, 01 clear cache (1 word, no effect here), 02 fill (3 words: colour, x/y, w/h;
 *     x = w & 3F0, y = (w>>16) & 1FF, width = ((w & 3FF) + 0F) & ~0F, height = (w>>16) & 1FF;
 *     nothing is drawn when either is 0; "Masking and Rounding for FILL Command parameters").
 *   20-3F polygon: bit4 gouraud, bit3 quad, bit2 textured, bit1 semi, bit0 raw. Words =
 *     1 + nv*(1+tex) + gouraud*(nv-1). Per vertex: [colour (gouraud, vertices 1..)] xy [uv].
 *     First uv word's high half = CLUT (x = 16*(c & 3F), y = (c>>6) & 1FF), second uv word's
 *     high half = texture page attribute (bits 0-8 and 11 copied into the E1 fields; bits 9,
 *     10, 12, 13 are NOT changed by it).
 *   40-5F line: bit4 gouraud, bit3 polyline, bit1 semi. Single: 3 words flat, 4 gouraud.
 *     Polyline: the first two vertices are unconditional, then a word whose (w & F000F000) ==
 *     50005000, sitting where a vertex's FIRST word would be (the colour word when gouraud),
 *     terminates the list (psx-spx "GPU Render Line Commands").
 *   60-7F rectangle: bit2 textured, bit1 semi, bit0 raw, bits 3-4 size (0 variable, 1 1x1,
 *     2 8x8, 3 16x16). Words = 2 + tex + (size == 0). Variable size word: width = w & 3FF,
 *     height = (w>>16) & 1FF; a rectangle with width or height 0 draws nothing.
 *   80 VRAM->VRAM (4 words), A0 CPU->VRAM (3 words + ceil(w*h/2) data words; low halfword
 *     first): sizes use the COPY masks, x & 3FF, y & 1FF, w = ((w-1) & 3FF)+1, h = ((h-1) &
 *     1FF)+1 ("Masking for COPY Commands parameters": size 0 means the maximum).
 *   C0-DF VRAM->CPU: refused (the runtime has no GP0 read path).
 *   E1 draw mode, E2 texture window, E3/E4 drawing area, E5 offset, E6 mask: see gp0_state().
 *   03-1E, E0, E7-EF and FF are one-word NOPs: DuckStation src/core/gpu.cpp command table
 *   [page] (lines 444-517 at upstream aed2604, 2026-11-19); FF since its commit 13b398ac (2021, "Treat 0xFF
 *   commands as nops. Fixes slowdown in Soviet Strike and 40 Winks"); psx-spx calls E7-EF
 *   "Mirrors of GP0(00h) - NOP (?)". Threads of Fate sends FF: its fade (8003a940) modes 1/3
 *   fall through into the mode 4 divide by the duration 0x800a7940, which only mode 4 sets;
 *   at 0 the R3000 quotient is -1 and the 0x62 rect's first word becomes FFFFFFFF, so
 *   DuckStation and PCSX-Redux draw no overlay; not checked on hardware (Rue, Ghost Temple;
 *   docs/DECOMP-LESSONS.md 2026-11-29).
 *   Every other opcode (1F interrupt request, F0-FE) is refused: the point is to hear about
 *   the first game that sends one.
 * Vertex x/y are the low 11 bits of each half, sign-extended, then the E5 offset is ADDED
 * (no wrap). Drawing-area Y is read as 10 bits (E3/E4 bits 10-19): that is the 208-pin GPU
 * layout; the 160-pin GPU has 9 bits (10-18). hle_ResetGraph (gpu.c) assumes the 208-pin GPU,
 * and for values below 512 (all of VRAM) the two are identical. A texture page colour depth
 * of 3 (reserved, same as 2 on the hardware) is refused, as gp0.h says.
 *
 * DITHER (R_DITHER) = E1 bit 9 AND the command is one the hardware dithers (psx-spx "24bit
 * RGB to 15bit RGB Dithering"): polygons only when gouraud or modulated (textured and not
 * raw), lines always, rectangles never.
 *
 * RTex is always handed to raster_poly / raster_rect (also for untextured primitives): page,
 * depth and semi come from gpu_state (after a polygon's texpage attribute), the CLUT from the
 * uv word (0 when untextured).
 *
 * DMA2 WALK. gpu_walk_list(addr): header = (words << 24) | next; the node's words go to GP0,
 * then the walk stops when next & 0x800000 (psx-spx: the normal end marker is FFFFFF, any
 * address with bit 23 set ends it); otherwise it continues at 0x80000000 | (next & WALK_ADDR_MASK)
 * (RT_RAM_SIZE - 1, word-aligned: 0x1FFFFC for 2 MB; 8 MB still fits under the bit-23 end marker).
 * More than 1<<20 nodes = a loop: rt_abort. gpu_send_packet(addr): one node of
 * mem_r8(addr+3) words from addr+4, no link.
 *
 * CENSUS FILES. gp0_census_open(path) names the directory; three files are written there:
 *   gpu_census.txt (path itself, written at close), one line per opcode, ascending:
 *       "<op 2 hex> <count> <first frame> <first packet address 8 hex>"
 *     count = commands completed with that opcode; frame = libetc_frames() at its completion.
 *   gpu_lists.txt, one line per walk or packet, in order:
 *       "<frame> <start 8 hex> <nodes> <commands> <fnv1a-64 16 hex> <walk|packet>"
 *     start = the list's first node (for a packet: its address). commands = commands
 *     COMPLETED during it. hash = FNV-1a 64 (offset 14695981039346656037, prime 1099511628211)
 *     over every word fed to GP0 during it, each word as its 4 little-endian bytes (node
 *     headers are not hashed). Two lines with the same hash drew the same thing.
 *   gpu_lastlist.txt, written at close: for the most recent complete gpu_walk_list walk of
 *     each start address (the 16 most recent starts are kept), sorted by start:
 *       "list <start 8 hex> <frame> <commands>"
 *     then one line per command, in order:
 *       "<op 2 hex> <packet address 8 hex> <raw words, 8 hex each, space separated>"
 *     A CPU->VRAM command lists only its 3 header words followed by "data=<n>" (the data
 *     word count). A polyline lists its terminator word too. No decoding is done: an
 *     independent oracle decodes the raw words itself.
 * Nothing is written unless gp0_census_open was called.
 * gpu_lists.txt lines are collected in lists_buf and handed to rt_io_line in chunks, so under r3's
 * writer thread (rt_io_async) a stalled disk no longer blocks the main thread here (live HANG
 * 2026-11-20, session 20261120-215340: main thread in NtWriteFile for 30 s). The bytes on disk are the same. */
#include <stdio.h>
#include <stdlib.h>

#include "raster.h"
#include "gpucmd.h"
#include "rip.h"

void rt_io_line(FILE *f, const char *s, size_t n); /* rt.c; declared where used (headers are in the decomp cache key) */
void rt_io_drain(void);

GpuState gpu_state;
GpuDisplay gpu_display;
int gp0_draw;
int gp0_prims_off;
void (*gp0_overlay)(void);
int gp0_hud;
u32 (*gp0_backdrop)(u32 bgr);

#define CMD_MAX 2048u /* longest command accepted, in words (polylines) */
#define WALK_NODE_MAX (1u << 20)
#define WALK_ADDR_MASK ((RT_RAM_SIZE - 1u) & ~3u) /* 0x1FFFFC at 2 MB; plan 009 */
#define LAST_SLOTS 16u
#define OVERLAY_RUN 1024u  /* slots that make a run the world's ordered table */
#define OVERLAY_ABOVE 16u  /* the overlay goes this many slots before the table's end */

/* ---- the stream state ---- */
typedef struct Stream {
    u32 w[CMD_MAX];
    u32 n;        /* words of the pending command so far (0 = idle) */
    u32 need;     /* total words, 0 = polyline (open ended) */
    u32 op, addr; /* first word's opcode and guest address */
    int upload;   /* 1 while collecting the data words of an A0 */
    u32 up_x, up_y, up_w, up_h, up_hw, up_words, up_total, up_got;
} Stream;
static Stream st;
static u16 upbuf[GPU_VRAM_W * GPU_VRAM_H];
static RVert pv[CMD_MAX];

void gp0_reset(void) {
    memset(&gpu_state, 0, sizeof gpu_state);
    st.n = 0;
    st.upload = 0;
}

/* ---- census / lists bookkeeping ---- */
typedef struct CmdRec { u32 off, n, addr, extra; } CmdRec;
typedef struct Rec {
    u32 *w;
    u32 nw, wcap;
    CmdRec *c;
    u32 nc, ccap;
    u32 start, frame, stamp;
} Rec;

static struct {
    int open;
    char path[512], dir[512];
    FILE *lists;
    struct { u32 count, frame, addr; } op[256];
    Rec cur; /* the walk being recorded */
    Rec last[LAST_SLOTS];
    u32 nlast, stamp;
    char lists_buf[16384]; /* gpu_lists.txt lines not yet handed to rt_io_line */
    size_t lists_len;
} cen;

static void lists_flush(void) {
    if (cen.lists_len) rt_io_line(cen.lists, cen.lists_buf, cen.lists_len);
    cen.lists_len = 0;
}

static void lists_put(const char *s, int n) {
    if (n <= 0) return;
    if (cen.lists_len + (size_t)n > sizeof cen.lists_buf) lists_flush();
    memcpy(cen.lists_buf + cen.lists_len, s, (size_t)n);
    cen.lists_len += (size_t)n;
}

static int in_walk;
static u32 walk_cmds;
static u64 walk_hash;

static void rec_word(Rec *r, u32 w) {
    if (r->nw == r->wcap) {
        r->wcap = r->wcap ? r->wcap * 2 : 1024;
        r->w = (u32 *)realloc(r->w, r->wcap * sizeof(u32));
        if (!r->w) rt_abort("gp0: out of memory recording a list");
    }
    r->w[r->nw++] = w;
}

static CmdRec *rec_cmd(Rec *r) {
    if (r->nc == r->ccap) {
        r->ccap = r->ccap ? r->ccap * 2 : 256;
        r->c = (CmdRec *)realloc(r->c, r->ccap * sizeof(CmdRec));
        if (!r->c) rt_abort("gp0: out of memory recording a list");
    }
    return &r->c[r->nc++];
}

static void hash_word(u32 w) {
    for (int i = 0; i < 4; i++) {
        walk_hash ^= (u8)(w >> (8 * i));
        walk_hash *= 1099511628211ull;
    }
}

/* ---- state commands ---- */
static s32 sext(u32 v, int bits) { return (s32)(v << (32 - bits)) >> (32 - bits); }

static void apply_tpage(u32 a) {
    gpu_state.tp_x = (a & 0xFu) * 64u;
    gpu_state.tp_y = ((a >> 4) & 1u) * 256u;
    gpu_state.semi = (a >> 5) & 3u;
    gpu_state.depth = (a >> 7) & 3u;
    gpu_state.tex_disable = (a >> 11) & 1u;
    if (gpu_state.depth == 3)
        rt_abort("gp0: texture page colour depth 3 (reserved) in packet at 0x%08x", st.addr);
}

/* E1-E6, psx-spx "GP0(E1h) ... GP0(E6h)". */
static void gp0_state(u32 w) {
    switch (w >> 24) {
    case 0xE1:
        apply_tpage(w & 0x9FFu); /* bits 0-8 and 11 */
        gpu_state.dither = (w >> 9) & 1u;
        gpu_state.draw_display = (w >> 10) & 1u;
        gpu_state.flip_x = (w >> 12) & 1u;
        gpu_state.flip_y = (w >> 13) & 1u;
        break;
    case 0xE2:
        gpu_state.tw_mask_x = w & 0x1Fu;
        gpu_state.tw_mask_y = (w >> 5) & 0x1Fu;
        gpu_state.tw_off_x = (w >> 10) & 0x1Fu;
        gpu_state.tw_off_y = (w >> 15) & 0x1Fu;
        break;
    case 0xE3:
        gpu_state.clip_x0 = (s32)(w & 0x3FFu);
        gpu_state.clip_y0 = (s32)((w >> 10) & 0x3FFu);
        break;
    case 0xE4:
        gpu_state.clip_x1 = (s32)(w & 0x3FFu);
        gpu_state.clip_y1 = (s32)((w >> 10) & 0x3FFu);
        break;
    case 0xE5:
        gpu_state.off_x = sext(w & 0x7FFu, 11);
        gpu_state.off_y = sext((w >> 11) & 0x7FFu, 11);
        break;
    case 0xE6:
        gpu_state.mask_set = w & 1u;
        gpu_state.mask_check = (w >> 1) & 1u;
        break;
    }
}

/* ---- drawing commands ---- */
static void vert(RVert *v, u32 vw, u32 rgb) {
    v->x = sext(vw & 0x7FFu, 11) + gpu_state.off_x;
    v->y = sext((vw >> 16) & 0x7FFu, 11) + gpu_state.off_y;
    v->rgb = rgb;
    v->u = v->v = 0;
}

static void make_tex(RTex *t, u32 clut) {
    t->page_x = gpu_state.tp_x;
    t->page_y = gpu_state.tp_y;
    t->depth = gpu_state.depth;
    t->clut_x = (clut & 0x3Fu) * 16u;
    t->clut_y = (clut >> 6) & 0x1FFu;
    t->semi = gpu_state.semi;
}

static void do_poly(void) {
    u32 op = st.op, nv = (op & 8u) ? 4u : 3u, tex = (op >> 2) & 1u, gour = (op >> 4) & 1u;
    u32 c0 = st.w[0] & 0xFFFFFFu, k = 1, clut = 0, tpage = 0, flags = 0;
    RVert v[4];
    RTex t;
    s32 rx[4], ry[4];
    for (u32 i = 0; i < nv; i++) {
        u32 rgb = c0;
        if (gour && i > 0) rgb = st.w[k++] & 0xFFFFFFu;
        rx[i] = sext(st.w[k] & 0x7FFu, 11);
        ry[i] = sext((st.w[k] >> 16) & 0x7FFu, 11);
        vert(&v[i], st.w[k++], rgb);
        if (tex) {
            u32 uv = st.w[k++];
            v[i].u = uv & 0xFFu;
            v[i].v = (uv >> 8) & 0xFFu;
            if (i == 0) clut = uv >> 16;
            if (i == 1) tpage = uv >> 16;
        }
    }
    if (tex) apply_tpage(tpage & 0x9FFu); /* bits 0-8 and 11 only */
    if (rip_on) {
        u32 ru[4], rv[4], rc[4];
        for (u32 i = 0; i < nv; i++) { ru[i] = v[i].u; rv[i] = v[i].v; rc[i] = v[i].rgb; }
        rip_poly(op, (int)nv, clut, tpage, rx, ry, ru, rv, rc);
    }
    if (gp0_prims_off) return;
    if (!gp0_draw) return;
    if (tex) flags |= R_TEX;
    if (gour) flags |= R_GOURAUD;
    if (op & 2u) flags |= R_SEMI;
    if (op & 1u) flags |= R_RAW;
    if (gpu_state.dither && (gour || (tex && !(op & 1u)))) flags |= R_DITHER;
    make_tex(&t, clut);
    raster_poly(v, (int)nv, flags, &t);
    if (gpucmd_active) gpucmd_rec_poly(v, (int)nv, flags, &t); /* gpucmd hooks follow the raster_* call: the mutant gates match the text before it */
}

static void do_line(void) {
    u32 op = st.op, gour = (op >> 4) & 1u, flags = 0;
    u32 nvert = 0, k = 1, c = st.w[0] & 0xFFFFFFu;
    RTex t;
    u32 last = (op & 8u) ? st.n - 1 : st.n; /* a polyline's last word is the terminator */
    while (k < last) {
        u32 rgb = c;
        if (gour && nvert > 0) rgb = st.w[k++] & 0xFFFFFFu;
        vert(&pv[nvert++], st.w[k++], rgb);
    }
    if (gp0_prims_off) return;
    if (!gp0_draw) return;
    make_tex(&t, 0); /* untextured: only semi (the E1 blend mode) is read */
    if (gour) flags |= R_GOURAUD;
    if (op & 2u) flags |= R_SEMI;
    if (gpu_state.dither) flags |= R_DITHER;
    raster_line(pv, (int)nvert, flags, &t);
    if (gpucmd_active) gpucmd_rec_line(pv, (int)nvert, flags, &t);
}

static void do_rect(void) {
    u32 op = st.op, tex = (op >> 2) & 1u, size = (op >> 3) & 3u, k = 1, flags = 0, clut = 0;
    s32 w, h;
    RVert v;
    RTex t;
    vert(&v, st.w[k++], st.w[0] & 0xFFFFFFu);
    if (tex) {
        u32 uv = st.w[k++];
        v.u = uv & 0xFFu;
        v.v = (uv >> 8) & 0xFFu;
        clut = uv >> 16;
    }
    if (size == 0) {
        u32 s = st.w[k++];
        w = (s32)(s & 0x3FFu);
        h = (s32)((s >> 16) & 0x1FFu);
    } else {
        w = h = size == 1 ? 1 : size == 2 ? 8 : 16;
    }
    if (!gp0_draw || w == 0 || h == 0) return;
    if (gp0_prims_off) return;
    if (tex) flags |= R_TEX;
    if (op & 2u) flags |= R_SEMI;
    if (tex && (op & 1u)) flags |= R_RAW;
    make_tex(&t, clut);
    raster_rect(&v, w, h, flags, &t);
    if (gpucmd_active) gpucmd_rec_rect(&v, w, h, flags, &t);
}

void gp0_overlay_rect(s32 x, s32 y, s32 w, s32 h, u32 rgb) {
    GpuState saved = gpu_state;
    s32 x0 = x + gpu_state.off_x, y0 = y + gpu_state.off_y, x1 = x0 + w - 1, y1 = y0 + h - 1;
    /* 16:9: the renderer squeezes it by 3/4 around the centre, so a sixth of the width more shows at each side */
    s32 side = gp0_hud ? (gpu_state.clip_x1 - gpu_state.clip_x0 + 1) / 6 : 0;
    RVert at = {0};
    RTex tex;
    if (!gp0_draw || gp0_prims_off) return;
    if (x0 < gpu_state.clip_x0 - side) x0 = gpu_state.clip_x0 - side;
    if (y0 < gpu_state.clip_y0) y0 = gpu_state.clip_y0;
    if (x1 > gpu_state.clip_x1 + side) x1 = gpu_state.clip_x1 + side;
    if (y1 > gpu_state.clip_y1) y1 = gpu_state.clip_y1;
    if (x0 > x1 || y0 > y1) return;
    gpu_state.mask_set = gpu_state.mask_check = 0;
    gpu_state.flip_x = gpu_state.flip_y = 0; /* raster_rect refuses a flip */
    make_tex(&tex, 0);
    tex.semi = 1; /* B+F */
    at.x = x0;
    at.y = y0;
    at.rgb = rgb;
    if (gpucmd_active) gpucmd_rec_rect(&at, x1 - x0 + 1, y1 - y0 + 1, R_SEMI, &tex);
    if (x0 < gpu_state.clip_x0) at.x = x0 = gpu_state.clip_x0;
    if (x1 > gpu_state.clip_x1) x1 = gpu_state.clip_x1;
    if (x0 <= x1) raster_rect(&at, x1 - x0 + 1, y1 - y0 + 1, R_SEMI, &tex);
    gpu_state = saved;
}

static void size_copy(u32 s, u32 *w, u32 *h) {
    *w = (((s & 0x3FFu) - 1u) & 0x3FFu) + 1u;
    *h = ((((s >> 16) & 0x1FFu) - 1u) & 0x1FFu) + 1u;
}

/* ---- the assembler ---- */
/* Total words of the command starting with word w; 0 = open ended (polyline). */
static u32 command_words(u32 w) {
    u32 op = w >> 24;
    if (op == 0x00 || op == 0x01) return 1;
    if (op == 0x02) return 3;
    /* one-word NOPs (header comment): no effect, execute() only counts them */
    if (op >= 0x03 && op <= 0x1E) return 1;
    if (op == 0xE0) return 1;
    if (op >= 0xE7 && op <= 0xEF) return 1;
    if (op == 0xFF) return 1;
    if (op >= 0x20 && op <= 0x3F) {
        u32 nv = (op & 8u) ? 4u : 3u, tex = (op >> 2) & 1u, gour = (op >> 4) & 1u;
        return 1 + nv * (1 + tex) + gour * (nv - 1);
    }
    if (op >= 0x40 && op <= 0x5F) {
        if (op & 8u) return 0;
        return (op & 0x10u) ? 4 : 3;
    }
    if (op >= 0x60 && op <= 0x7F) return 2 + ((op >> 2) & 1u) + (((op >> 3) & 3u) == 0 ? 1u : 0u);
    if (op >= 0x80 && op <= 0x9F) return 4;
    if (op >= 0xA0 && op <= 0xBF) return 3;
    if (op >= 0xC0 && op <= 0xDF)
        rt_abort("gp0: VRAM->CPU command 0x%02X (word 0x%08x) is not supported (packet at 0x%08x)", op, w, st.addr);
    if (op >= 0xE1 && op <= 0xE6) return 1;
    rt_abort("gp0: unknown opcode 0x%02X (word 0x%08x) in packet at 0x%08x", op, w, st.addr);
    return 0;
}

/* The opcodes command_words answers without aborting (a pending command can only have one of these). */
static int op_known(u32 op) {
    return op <= 0x1Eu || (op >= 0x20u && op <= 0xBFu) || (op >= 0xE0u && op <= 0xEFu) || op == 0xFFu;
}

static void census_command(u32 extra_words) {
    u32 op = st.op;
    if (cen.op[op].count++ == 0) {
        cen.op[op].frame = libetc_frames();
        cen.op[op].addr = st.addr;
    }
    if (in_walk) {
        walk_cmds++;
        if (cen.open) {
            CmdRec *r = rec_cmd(&cen.cur);
            r->off = cen.cur.nw;
            r->n = (op >= 0xA0 && op <= 0xBF) ? 3u : st.n;
            r->addr = st.addr;
            r->extra = extra_words;
            for (u32 i = 0; i < r->n; i++) rec_word(&cen.cur, st.w[i]);
        }
    }
}

static void execute(void) {
    u32 op = st.op;
    if (op >= 0xA0 && op <= 0xBF) { /* header complete: collect the data words */
        u32 w, h;
        size_copy(st.w[2], &w, &h);
        st.up_x = st.w[1] & 0x3FFu;
        st.up_y = (st.w[1] >> 16) & 0x1FFu;
        st.up_w = w;
        st.up_h = h;
        st.up_hw = w * h;
        st.up_words = st.up_total = (st.up_hw + 1) / 2;
        st.up_got = 0;
        st.upload = 1;
        return;
    }
    census_command(0);
    if (op == 0x02) {
        u32 x = st.w[1] & 0x3F0u, y = (st.w[1] >> 16) & 0x1FFu;
        u32 w = ((st.w[2] & 0x3FFu) + 0xFu) & ~0xFu, h = (st.w[2] >> 16) & 0x1FFu;
        if (gp0_draw && w && h) raster_fill((s32)x, (s32)y, (s32)w, (s32)h, st.w[0] & 0xFFFFFFu);
        if (gpucmd_active && gp0_draw && w && h) gpucmd_rec_fill((s32)x, (s32)y, (s32)w, (s32)h, st.w[0] & 0xFFFFFFu);
    } else if (op >= 0x20 && op <= 0x3F) {
        do_poly();
    } else if (op >= 0x40 && op <= 0x5F) {
        do_line();
    } else if (op >= 0x60 && op <= 0x7F) {
        do_rect();
    } else if (op >= 0x80 && op <= 0x9F) {
        u32 w, h;
        size_copy(st.w[3], &w, &h);
        if (gp0_draw)
            raster_copy((s32)(st.w[1] & 0x3FFu), (s32)((st.w[1] >> 16) & 0x1FFu), (s32)(st.w[2] & 0x3FFu),
                        (s32)((st.w[2] >> 16) & 0x1FFu), (s32)w, (s32)h);
        if (gpucmd_active && gp0_draw)
            gpucmd_rec_copy((s32)(st.w[1] & 0x3FFu), (s32)(st.w[1] >> 16 & 0x1FFu), (s32)(st.w[2] & 0x3FFu),
                            (s32)(st.w[2] >> 16 & 0x1FFu), (s32)w, (s32)h);
    } else if (op >= 0xE1 && op <= 0xE6) {
        gp0_state(st.w[0]);
    }
    st.n = 0;
}

static void upload_done(void) {
    st.n = 3; /* the header words are still in st.w, for the record */
    census_command(st.up_total);
    if (gp0_draw) raster_upload((s32)st.up_x, (s32)st.up_y, (s32)st.up_w, (s32)st.up_h, upbuf);
    if (gpucmd_active && gp0_draw) gpucmd_rec_upload((s32)st.up_x, (s32)st.up_y, (s32)st.up_w, (s32)st.up_h, upbuf);
    st.upload = 0;
    st.n = 0;
}

void gp0_write(u32 word, u32 addr) {
    if (in_walk) hash_word(word);
    if (st.upload) {
        if (st.up_got < st.up_hw) upbuf[st.up_got++] = (u16)word;
        if (st.up_got < st.up_hw) upbuf[st.up_got++] = (u16)(word >> 16);
        if (--st.up_words == 0) upload_done();
        return;
    }
    /* before either store below: a polyline's terminator is stored too */
    if (st.n >= CMD_MAX) rt_abort("gp0: command 0x%02X longer than %u words in packet at 0x%08x", st.op, CMD_MAX, st.addr);
    if (st.n == 0) {
        st.addr = addr;
        st.op = word >> 24;
        st.need = command_words(word);
    } else if (st.need == 0) { /* polyline: is this word the terminator? */
        u32 gour = (st.op >> 4) & 1u, min = gour ? 4u : 3u, per = gour ? 2u : 1u;
        if (st.n >= min && (st.n - min) % per == 0 && (word & 0xF000F000u) == 0x50005000u) {
            st.w[st.n++] = word;
            execute();
            return;
        }
    }
    st.w[st.n++] = word;
    if (st.need && st.n == st.need) execute();
}

static void check_idle(u32 node) {
    if (st.upload)
        rt_abort("gp0: list ended inside the CPU->VRAM data of command 0x%02X (%u of %u halfwords, packet at 0x%08x, last node 0x%08x)",
                 st.op, st.up_got, st.up_hw, st.addr, node);
    if (st.n)
        rt_abort("gp0: list ended with command 0x%02X unfinished (%u words so far, packet at 0x%08x, last node 0x%08x)", st.op,
                 st.n, st.addr, node);
}

/* ---- walks ---- */
static void walk_begin(void) {
    in_walk = 1;
    walk_cmds = 0;
    walk_hash = 14695981039346656037ull;
    cen.cur.nw = cen.cur.nc = 0;
}

static void walk_end(u32 start, u32 nodes, int is_walk) {
    u32 frame = libetc_frames();
    char line[96];
    int n;
    in_walk = 0;
    if (!cen.open) return;
    n = snprintf(line, sizeof line, "%u %08x %u %u %016llx %s\n", frame, start, nodes, walk_cmds, (unsigned long long)walk_hash,
                 is_walk ? "walk" : "packet");
    lists_put(line, n);
    if (is_walk) { /* keep it as the latest list for this start address */
        Rec *s = 0;
        Rec t;
        for (u32 i = 0; i < cen.nlast; i++)
            if (cen.last[i].start == start) s = &cen.last[i];
        if (!s && cen.nlast < LAST_SLOTS) s = &cen.last[cen.nlast++];
        if (!s) { /* replace the oldest */
            s = &cen.last[0];
            for (u32 i = 1; i < cen.nlast; i++)
                if (cen.last[i].stamp < s->stamp) s = &cen.last[i];
        }
        t = *s;
        *s = cen.cur;
        s->start = start;
        s->frame = frame;
        s->stamp = ++cen.stamp;
        cen.cur = t;
    }
}

/* The node before which gp0_overlay runs, 0 none. A slot is an empty node 4 bytes under the slot before it (primitives
 * may hang between them). A list that does not end is left to the walk to refuse. */
static u32 overlay_mark(u32 addr) {
    u32 slot = 0, run = 0, mark = 0;
    for (u32 nodes = 0; nodes < WALK_NODE_MAX; nodes++) {
        u32 hdr = mem_r32(addr);
        if (!(hdr >> 24)) {
            run = addr == slot - 4u ? run + 1u : 1u;
            slot = addr;
            if (run >= OVERLAY_RUN) mark = addr + 4u * OVERLAY_ABOVE;
        }
        if (hdr & 0x800000u) return mark;
        addr = (hdr & WALK_ADDR_MASK) | 0x80000000u; /* KSEG0, as in the walk */
    }
    return 0;
}

void gpu_walk_list(u32 addr) {
    u32 start = addr, nodes = 0;
    u32 mark = gp0_overlay || rt_wide ? overlay_mark(addr) : 0;
    gp0_hud = rt_wide && !mark;
    walk_begin();
    for (;;) {
        u32 hdr = mem_r32(addr), n = hdr >> 24;
        if (++nodes > WALK_NODE_MAX)
            rt_abort("gp0: list from 0x%08x does not end after %u nodes (loop?), last node 0x%08x", start, WALK_NODE_MAX, addr);
        if (mark && addr == mark) {
            gp0_hud = rt_wide;
            if (gp0_overlay) gp0_overlay();
        }
        for (u32 i = 0; i < n; i++) {
            u32 at = addr + 4 + 4 * i, w = mem_r32(at);
            if (gp0_backdrop && n - i >= 8u && w >> 24 == 0x38u && !(mem_r32(at + 4) & 0xffffu) && (mem_r32(at + 12) & 0xffffu) == 0x200u) {
                for (u32 k = 0; k < 8u; k++, at += 4u) {
                    w = mem_r32(at);
                    gp0_write(k & 1u ? w : (w & 0xff000000u) | gp0_backdrop(w & 0xffffffu), at);
                }
                i += 7u;
                continue;
            }
            if (gp0_backdrop && n - i >= 5u && w >> 24 == 0x28u && !(mem_r32(at + 4) & 0xffffu) && (mem_r32(at + 8) & 0xffffu) == 0x200u)
                w = 0x28000000u | gp0_backdrop(w & 0xffffffu);
            gp0_write(w, at);
        }
        if (hdr & 0x800000u) break;
        addr = 0x80000000u | (hdr & WALK_ADDR_MASK);
    }
    check_idle(addr);
    gp0_hud = 0;
    walk_end(start, nodes, 1);
}

void gpu_send_packet(u32 addr) {
    u32 n = mem_r8(addr + 3);
    walk_begin();
    for (u32 i = 0; i < n; i++) gp0_write(mem_r32(addr + 4 + 4 * i), addr + 4 + 4 * i);
    check_idle(addr);
    walk_end(addr, 1, 0);
}

/* ---- census files ---- */
void gp0_census_open(const char *path) {
    size_t n, d = 0;
    char p[640];
    if (!path || !path[0]) return;
    n = strlen(path);
    if (n >= sizeof cen.path) rt_abort("gp0_census_open: path too long");
    memset(&cen.op, 0, sizeof cen.op);
    strcpy(cen.path, path);
    for (size_t i = 0; i < n; i++)
        if (path[i] == '/' || path[i] == '\\') d = i + 1;
    memcpy(cen.dir, path, d);
    cen.dir[d] = 0;
    snprintf(p, sizeof p, "%sgpu_lists.txt", cen.dir);
    cen.lists = fopen(p, "w");
    if (!cen.lists) rt_abort("gp0_census_open: cannot write %s", p);
    cen.lists_len = 0;
    cen.open = 1;
}

static int by_start(const void *a, const void *b) {
    u32 x = ((const Rec *)a)->start, y = ((const Rec *)b)->start;
    return x < y ? -1 : x > y;
}

void gp0_census_close(void) {
    FILE *f;
    char p[640];
    if (!cen.open) return;
    cen.open = 0;
    lists_flush();
    rt_io_drain(); /* the writer thread may still hold lines for cen.lists: never fclose under it */
    fclose(cen.lists);
    cen.lists = 0;
    f = fopen(cen.path, "w");
    if (!f) rt_abort("gp0_census_close: cannot write %s", cen.path);
    for (u32 op = 0; op < 256; op++)
        if (cen.op[op].count) fprintf(f, "%02x %u %u %08x\n", op, cen.op[op].count, cen.op[op].frame, cen.op[op].addr);
    fclose(f);
    snprintf(p, sizeof p, "%sgpu_lastlist.txt", cen.dir);
    f = fopen(p, "w");
    if (!f) rt_abort("gp0_census_close: cannot write %s", p);
    qsort(cen.last, cen.nlast, sizeof cen.last[0], by_start);
    for (u32 i = 0; i < cen.nlast; i++) {
        const Rec *r = &cen.last[i];
        fprintf(f, "list %08x %u %u\n", r->start, r->frame, r->nc);
        for (u32 j = 0; j < r->nc; j++) {
            const CmdRec *c = &r->c[j];
            u32 op = r->w[c->off] >> 24;
            fprintf(f, "%02x %08x", op, c->addr);
            for (u32 k = 0; k < c->n; k++) fprintf(f, " %08x", r->w[c->off + k]);
            if (op >= 0xA0 && op <= 0xBF) fprintf(f, " data=%u", c->extra);
            fputc('\n', f);
        }
    }
    fclose(f);
}

/* Save state (savestate.h). Saves: gpu_state and gpu_display (no pointers, saved whole), and the GP0 stream
 * st field by field: the pending command's words (only the first n are live), the A0 upload bookkeeping and,
 * while an upload is collecting, the halfwords received so far in upbuf (live then, dead otherwise).
 * Leaves out: gp0_draw (a rendering switch the harness sets: host config), the census (cen, in_walk,
 * walk_cmds, walk_hash: host diagnostics, the walk flag is 0 outside a walk), pv (scratch inside do_line),
 * upbuf past up_got.
 * A load refuses what would index past st.w, upbuf or the census (n, op, the upload geometry and counts) and the
 * reserved texture depth 3 (gp0.c refuses it when set; pix_texel would abort), and two values that are not indexes
 * but abort on the first frame: a display size outside VRAM, and a pending command whose word count does not follow
 * from its opcode. */
#include "savestate.h"

void gp0_ss(SsIo *io) {
    /* gp0_write stores a word only while n < CMD_MAX, and an upload stores halfwords only while up_got < up_hw */
    ss_expect(io, st.n < CMD_MAX && st.up_got <= st.up_hw, "the GP0 stream state is out of range");
    SS(io, gpu_state);
    ss_refuse(io, gpu_state.depth > 2, "texture page depth %u (3 is reserved and refused when set)", gpu_state.depth);
    SS(io, gpu_display);
    /* present_capture aborts on a size outside VRAM while the display is on, every presented frame. (24-bit and
     * interlaced are real modes it does not implement yet, not damage: a headless run never presents them.) */
    ss_refuse(io, gpu_display.enabled && (gpu_display.w < 1 || gpu_display.w > (s32)GPU_VRAM_W || gpu_display.h < 1 ||
                                          gpu_display.h > (s32)GPU_VRAM_H),
              "display size %dx%d is outside 1..%u x 1..%u", gpu_display.w, gpu_display.h, GPU_VRAM_W, GPU_VRAM_H);
    SS(io, st.n);
    ss_refuse(io, st.n >= CMD_MAX, "pending command of %u words, the longest is %u", st.n, CMD_MAX - 1u);
    SS(io, st.need);
    SS(io, st.op);
    ss_refuse(io, st.op > 0xFFu, "command opcode 0x%x is not one byte", st.op);
    SS(io, st.addr);
    SS(io, st.upload);
    /* a pending command's length follows from its opcode; one that never reaches it fills st.w and aborts gp0_write
     * (a complete one only while its upload collects: the A0 header stays in st.w then) */
    ss_refuse(io, st.n && (!op_known(st.op) || st.need != command_words(st.op << 24) ||
                           (st.need && st.n >= st.need && !st.upload)),
              "pending command 0x%02x has %u of %u words", st.op, st.n, st.need);
    SS(io, st.up_x);
    SS(io, st.up_y);
    SS(io, st.up_w);
    ss_refuse(io, st.up_w > GPU_VRAM_W, "upload width %u is above %u", st.up_w, GPU_VRAM_W);
    SS(io, st.up_h);
    ss_refuse(io, st.up_h > GPU_VRAM_H, "upload height %u is above %u", st.up_h, GPU_VRAM_H);
    SS(io, st.up_hw);
    ss_refuse(io, st.up_hw != st.up_w * st.up_h, "upload of %u halfwords for %ux%u", st.up_hw, st.up_w, st.up_h);
    SS(io, st.up_words);
    ss_refuse(io, st.up_words > (st.up_hw + 1u) / 2u, "upload has %u words to come of %u", st.up_words,
              (st.up_hw + 1u) / 2u);
    ss_refuse(io, st.upload && st.up_words == 0, "an upload in progress with no words to come");
    SS(io, st.up_total);
    SS(io, st.up_got);
    ss_refuse(io, st.up_got > st.up_hw, "upload received %u halfwords of %u", st.up_got, st.up_hw);
    ss_io(io, st.w, st.n * sizeof st.w[0]);
    ss_io(io, upbuf, (st.upload ? st.up_got : 0u) * sizeof upbuf[0]);
}
