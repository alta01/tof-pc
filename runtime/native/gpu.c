/* libgpu replacement. LoadImage, StoreImage, MoveImage and ClearImage act on gpu_vram directly;
 * everything that draws is traced (with the raw packet / environment bytes) and handed to the GP0
 * stream (gp0.h): DrawOTag / DrawOTagEnv walk the list, DrawPrim and PutDrawEnv send one packet.
 * PutDispEnv / SetDispMask set gpu_display for the presenter.
 *
 * Guest state the original library keeps in game RAM and that this file keeps there too (so a
 * ResetGraph / DrawSyncCallback sequence behaves as in the listing):
 *   0x800A18AA  u8   debug level (SetGraphDebug)
 *   0x800A18B4  u32  DrawSync callback (DrawSyncCallback)
 * ResetGraph(0|3|5) zeroes the 0x80 bytes at 0x800A18A8, which clears both.
 *
 * Each function cites its original address; arguments are in c->r[4..7], the result in c->r[2]. */
#include <stdio.h>
#include <stdlib.h>

#include "gp0.h"
#include "gpucmd.h"

void rt_io_file(const char *path, const void *data, size_t n); /* rt.c; declared where used (headers are in the decomp cache key) */

#define GFX_STATE 0x800A18A8u
#define GFX_STATE_SIZE 0x80u
#define GFX_DEBUG 0x800A18AAu
#define GFX_DSCB 0x800A18B4u
#define GFX_DRAWENV 0x800A18B8u /* copy of the last DRAWENV given to PutDrawEnv/DrawOTagEnv */
#define GFX_DISPENV 0x800A1914u /* copy of the last DISPENV given to PutDispEnv */
#define GFX_TABLE 0x800A18A0u   /* pointer to libgpu's GPU function table */
#define GFX_TYPE 0x800A1848u    /* graph type word (8008793c / 80087950) */
#define OT_STATIC 0x800A1968u   /* static tag packet ClearOTag(R) links the table head to */
#define OT_STATIC_NEXT 0x800A1954u
#define DRAWENV_SIZE 0x5Cu /* PutDrawEnv copies 0x5c bytes (8008834c) */
#define DISPENV_SIZE 0x14u /* PutDispEnv copies 0x14 bytes (80088518) */

u16 gpu_vram[GPU_VRAM_W * GPU_VRAM_H];

static char dump_dir[512];
static int dump_set;
static u32 load_count; /* LoadImage calls so far: the n in "gpu LoadImage <n> ..." and load_<n>.bin */

void gpu_set_dump_dir(const char *dir) {
    if (!dir || !dir[0]) {
        dump_set = 0;
        return;
    }
    if (strlen(dir) >= sizeof dump_dir) rt_abort("gpu_set_dump_dir: path too long");
    strcpy(dump_dir, dir);
    dump_set = 1;
}

/* The exact boot-gate trace line for a LoadImage (no newline). Returns snprintf's result. */
int gpu_format_loadimage(char *buf, size_t cap, u32 n, s32 x, s32 y, s32 w, s32 h, u32 src) {
    return snprintf(buf, cap, "gpu LoadImage %u %d %d %d %d %08x", n, x, y, w, h, src);
}

int gpu_dump_vram_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    static u8 row[GPU_VRAM_W * 3];
    if (!f) return -1;
    if (fprintf(f, "P6\n%u %u\n255\n", GPU_VRAM_W, GPU_VRAM_H) < 0) {
        fclose(f);
        return -1;
    }
    for (u32 y = 0; y < GPU_VRAM_H; y++) {
        for (u32 x = 0; x < GPU_VRAM_W; x++) {
            u16 v = gpu_vram[y * GPU_VRAM_W + x];
            u32 r = v & 31, g = (v >> 5) & 31, b = (v >> 10) & 31; /* bit 15 (mask) is dropped */
            row[x * 3 + 0] = (u8)((r << 3) | (r >> 2));
            row[x * 3 + 1] = (u8)((g << 3) | (g >> 2));
            row[x * 3 + 2] = (u8)((b << 3) | (b >> 2));
        }
        if (fwrite(row, 1, sizeof row, f) != sizeof row) {
            fclose(f);
            return -1;
        }
    }
    return fclose(f) == 0 ? 0 : -1;
}

/* ---- helpers ---- */
static void get_rect(const char *fn, u32 p, s32 *x, s32 *y, s32 *w, s32 *h) {
    if (!p) rt_abort("%s: null RECT pointer", fn);
    *x = (s16)mem_r16(p);
    *y = (s16)mem_r16(p + 2);
    *w = (s16)mem_r16(p + 4);
    *h = (s16)mem_r16(p + 6);
    /* An empty or oversized rectangle means different things to the hardware (0 = 1024 wide) and
     * to the library; no caller is known to use one, so refuse rather than guess. */
    if (*w <= 0 || *h <= 0 || *w > (s32)GPU_VRAM_W || *h > (s32)GPU_VRAM_H)
        rt_abort("%s: unsupported rect %d,%d %dx%d (w 1..1024, h 1..512 only)", fn, *x, *y, *w, *h);
}

/* VRAM index of pixel (x + i, y + j), wrapping at the VRAM edges. */
static u32 vidx(s32 x, s32 y, s32 i, s32 j) {
    return (((u32)(y + j)) & (GPU_VRAM_H - 1)) * GPU_VRAM_W + (((u32)(x + i)) & (GPU_VRAM_W - 1));
}

/* Append n guest bytes from addr as hex to buf (cap bytes total). */
static size_t hexcat(char *buf, size_t cap, size_t len, u32 addr, u32 n) {
    for (u32 i = 0; i < n && len + 3 < cap; i++) len += (size_t)snprintf(buf + len, cap - len, "%02x", mem_r8(addr + i));
    return len;
}

static char tb[4096];

static void queue_drawsync(void) {
    if (mem_r32(GFX_DSCB)) rt_event_push(EV_DRAWSYNC, 0, 0);
}

void gpu_drawsync_deliver(void) {
    u32 cb = mem_r32(GFX_DSCB);
    if (cb) {
        rt_trace("gpu DrawSyncCallback-deliver %08x", cb);
        rt_call_guest(cb, 0, 0);
    }
}

/* ---- libgpu HLE ---- */

/* ResetGraph(mode) 8008796c. Modes 0, 3 and 5 re-initialise: the listing (80087978..80087a74)
 * zeroes the 0x80 bytes at 0x800A18A8 (dropping the DrawSync callback and debug level), resets
 * the GPU (80089f90), then sets
 *   state[0] = GPU type, state[1] = 1,
 *   state[4] = u16 at 0x800A1928 + type*4, state[6] = u16 at 0x800A1934 + type*4,
 *   0x800A18B8..+0x5c = 0xFF (the "last DRAWENV" that GetDrawEnv reads back),
 *   0x800A1914..+0x14 = 0xFF (the "last DISPENV" that GetDispEnv reads back and PutDispEnv
 *                             compares against),
 * and returns state[0] (80087a70). Other modes only flush (80087a7c) and return 0 here.
 * GPU type: 80089f90 returns 8008a394's result for mode&7 == 0 (else 0). 8008a394 issues
 * GP1(10h) with info index 7 and compares GPUREAD&0xFFFFFF with 2; psx-spx: that read returns 2
 * on the 208-pin GPU (all but the earliest consoles), and then, with mode&8 clear, 8008a394
 * returns 1 (8008a428). ASSUMPTION (not derivable from the listing): the emulated GPU is the
 * 208-pin one, so mode 0 gives type 1. Modes 3 and 5 give type 0 (80089f90 returns 0 for them). */
void hle_ResetGraph(Cpu *c) {
    u32 mode = c->r[4];
    u32 m = mode & 7u;
    rt_trace("gpu ResetGraph %u", mode);
    if (m == 0 || m == 3 || m == 5) {
        u32 type = m == 0 ? 1u : 0u;
        if (m == 0 && (mode & 8u)) rt_abort("ResetGraph(%u): mode bit 3 changes the GPU type result (ra=0x%08x)", mode, c->r[31]);
        for (u32 i = 0; i < GFX_STATE_SIZE; i++) mem_w8(GFX_STATE + i, 0);
        mem_w8(GFX_STATE, (u8)type);
        mem_w8(GFX_STATE + 1, 1);
        mem_w16(GFX_STATE + 4, mem_r16(0x800A1928u + type * 4u));
        mem_w16(GFX_STATE + 6, mem_r16(0x800A1934u + type * 4u));
        for (u32 i = 0; i < DRAWENV_SIZE; i++) mem_w8(GFX_DRAWENV + i, 0xFF);
        for (u32 i = 0; i < DISPENV_SIZE; i++) mem_w8(GFX_DISPENV + i, 0xFF);
        gp0_reset();
        c->r[2] = type;
        return;
    }
    c->r[2] = 0;
}

/* SetGraphDebug(level) 80087ae0: stores the byte at 0x800A18AA, returns the old one. */
void hle_SetGraphDebug(Cpu *c) {
    u32 old = mem_r8(GFX_DEBUG);
    mem_w8(GFX_DEBUG, (u8)c->r[4]);
    if (c->r[4] & 0xFFu) rt_trace("gpu SetGraphDebug %u", c->r[4] & 0xFFu);
    c->r[2] = old;
}

/* DrawSyncCallback(cb) 80087bf0: stores cb at 0x800A18B4, returns the previous one. */
void hle_DrawSyncCallback(Cpu *c) {
    u32 old = mem_r32(GFX_DSCB);
    mem_w32(GFX_DSCB, c->r[4]);
    rt_trace("gpu DrawSyncCallback %08x prev=%08x", c->r[4], old);
    c->r[2] = old;
}

/* SetDispMask(mask) 80087c50: turns the display on (1) or off (0). Result unused. */
void hle_SetDispMask(Cpu *c) {
    rt_trace("gpu SetDispMask %u", c->r[4]);
    gpu_display.enabled = c->r[4] & 1u;
    c->r[2] = 0;
}

/* DrawSync(mode) 80087ce8 returns the table call's result: 0 = idle (drawing is instant). */
void hle_DrawSync(Cpu *c) {
    rt_trace("gpu DrawSync %d", (s32)c->r[4]);
    c->r[2] = 0;
}

/* ClearImage(rect, r, g, b) 80087e6c: the GPU fill command (colour = r | g<<8 | b<<16). The fill
 * stores the 15-bit colour (b>>3)<<10 | (g>>3)<<5 | (r>>3) with bit 15 = 0. Real hardware
 * quantises the fill rectangle to 16-pixel columns; that is NOT modelled, the exact rectangle is
 * filled (wrapping at the VRAM edges). Result unused: 0. */
void hle_ClearImage(Cpu *c) {
    s32 x, y, w, h;
    u32 r = c->r[5] & 0xFFu, g = c->r[6] & 0xFFu, b = c->r[7] & 0xFFu;
    u16 px = (u16)(((b >> 3) << 10) | ((g >> 3) << 5) | (r >> 3));
    get_rect("ClearImage", c->r[4], &x, &y, &w, &h);
    rt_trace("gpu ClearImage %d %d %d %d %u %u %u", x, y, w, h, r, g, b);
    if (gpucmd_active) gpucmd_rec_raw_fill(x, y, w, h, px);
    for (s32 j = 0; j < h; j++)
        for (s32 i = 0; i < w; i++) gpu_vram[vidx(x, y, i, j)] = px;
    c->r[2] = 0;
}

/* LoadImage(rect, src) 80087f94: guest RAM -> VRAM, w*h 16-bit pixels, row-major. Result: 0. */
void hle_LoadImage(Cpu *c) {
    s32 x, y, w, h;
    u32 src = c->r[5], n = load_count++;
    get_rect("LoadImage", c->r[4], &x, &y, &w, &h);
    gpu_format_loadimage(tb, sizeof tb, n, x, y, w, h, src);
    rt_trace("%s", tb);
    if (dump_set) { /* through rt_io_file: with r3's writer thread a busy disk cannot stall the game here */
        char path[640];
        u16 *px = malloc((size_t)(w * h) * 2u + 2u);
        if (!px) rt_abort("LoadImage: out of memory for %s/load_%u.bin", dump_dir, n);
        snprintf(path, sizeof path, "%s/load_%u.bin", dump_dir, n);
        for (s32 i = 0; i < w * h; i++) px[i] = mem_r16(src + 2u * (u32)i); /* little-endian host: same bytes */
        rt_io_file(path, px, (size_t)(w * h) * 2u);
        free(px);
    }
    if (gpucmd_active) gpucmd_rec_raw_upload(x, y, w, h, src);
    for (s32 j = 0; j < h; j++)
        for (s32 i = 0; i < w; i++) gpu_vram[vidx(x, y, i, j)] = mem_r16(src + 2u * (u32)(j * w + i));
    c->r[2] = 0;
}

/* StoreImage(rect, dst) 80087ff4: VRAM -> guest RAM. Result: 0. */
void hle_StoreImage(Cpu *c) {
    s32 x, y, w, h;
    u32 dst = c->r[5];
    get_rect("StoreImage", c->r[4], &x, &y, &w, &h);
    rt_trace("gpu StoreImage %d %d %d %d %08x", x, y, w, h, dst);
    for (s32 j = 0; j < h; j++)
        for (s32 i = 0; i < w; i++) mem_w16(dst + 2u * (u32)(j * w + i), gpu_vram[vidx(x, y, i, j)]);
    c->r[2] = 0;
}

/* MoveImage(rect, x, y) 80088054: VRAM -> VRAM. The original returns -1 when w or h is 0 (that
 * case is kept; other unsupported sizes abort). Source is snapshotted first, so overlapping
 * moves are well defined (the hardware's row order for overlaps is not modelled). Result: 0. */
void hle_MoveImage(Cpu *c) {
    static u16 tmp[GPU_VRAM_W * GPU_VRAM_H];
    s32 x, y, w, h, dx = (s16)c->r[5], dy = (s16)c->r[6];
    u32 p = c->r[4];
    if (p && ((s16)mem_r16(p + 4) == 0 || (s16)mem_r16(p + 6) == 0)) {
        rt_trace("gpu MoveImage empty -> -1");
        c->r[2] = (u32)-1;
        return;
    }
    get_rect("MoveImage", p, &x, &y, &w, &h);
    rt_trace("gpu MoveImage %d %d %d %d -> %d %d", x, y, w, h, dx, dy);
    if (gpucmd_active) gpucmd_rec_raw_move(x, y, w, h, dx, dy);
    for (s32 j = 0; j < h; j++)
        for (s32 i = 0; i < w; i++) tmp[j * w + i] = gpu_vram[vidx(x, y, i, j)];
    for (s32 j = 0; j < h; j++)
        for (s32 i = 0; i < w; i++) gpu_vram[vidx(dx, dy, i, j)] = tmp[j * w + i];
    c->r[2] = 0;
}

/* DrawPrim(p) 80088280: DrawSync(0), then sends p[3] words starting at p+4 to the GPU. Traced
 * with the raw bytes (tag word included). Result unused: 0. */
void hle_DrawPrim(Cpu *c) {
    u32 p = c->r[4], words = mem_r8(p + 3);
    size_t len = (size_t)snprintf(tb, sizeof tb, "gpu DrawPrim %08x words=%u ", p, words);
    hexcat(tb, sizeof tb, len, p, 4u + 4u * words);
    rt_trace("%s", tb);
    gpu_send_packet(p);
    c->r[2] = 0;
}

/* DrawOTag(ot) 800882dc: the ordered-table DMA (channel 2, linked list), done synchronously. If a
 * DrawSync callback is set it is delivered later as an EV_DRAWSYNC event. Result unused: 0. */
void hle_DrawOTag(Cpu *c) {
    rt_trace("gpu DrawOTag %08x", c->r[4]);
    gpu_walk_list(c->r[4]);
    queue_drawsync();
    c->r[2] = 0;
}

/* Build the DR_ENV packet in env+0x1c exactly as the original does: 80088d2c (recompiled; pure
 * bit-packing of the clip/offset/texture-window/draw-mode words, no hardware access) is called
 * with a0 = env+0x1c, a1 = env (8008839c..800883a4, 80088464..8008846c). */
static void build_drenv(Cpu *c, u32 env) {
    Cpu sub = *c;
    sub.r[4] = env + 0x1Cu;
    sub.r[5] = env;
    sub.r[29] = c->r[29] - 0x40u;
    rt_dispatch(&sub, 0x80088D2Cu);
}

static void copy_guest(u32 dst, u32 src, u32 n) { /* 80083a1c, the original's byte copy */
    for (u32 i = 0; i < n; i++) mem_w8(dst + i, mem_r8(src + i));
}

/* PutDrawEnv(env) 8008834c: DRAWENV is 0x5c bytes. Guest-visible effects, per the listing:
 *   1. the DR_ENV packet at env+0x1c is built (80088d2c),
 *   2. env[0x1c] |= 0x00FFFFFF (800883b8..800883c8: tag.next = end of list),
 *   3. the packet is sent to the GPU through the library's function table (only traced here),
 *   4. the 0x5c-byte env is copied to 0x800A18B8 (800883e0..800883ec) for GetDrawEnv.
 * Returns env. (With debug level >= 2 the original also prints via a function pointer; there is
 * no console here.) */
void hle_PutDrawEnv(Cpu *c) {
    u32 env = c->r[4];
    size_t len;
    build_drenv(c, env);
    mem_w32(env + 0x1C, mem_r32(env + 0x1C) | 0x00FFFFFFu);
    len = (size_t)snprintf(tb, sizeof tb, "gpu PutDrawEnv %08x ", env);
    hexcat(tb, sizeof tb, len, env, DRAWENV_SIZE);
    rt_trace("%s", tb);
    gpu_walk_list(env + 0x1Cu); /* one packet: its next field is the end marker */
    copy_guest(GFX_DRAWENV, env, DRAWENV_SIZE);
    c->r[2] = env;
}

/* DrawOTagEnv(ot, env) 8008840c: like PutDrawEnv, but step 2 is
 * env[0x1c] = (env[0x1c] & 0xFF000000) | (ot & 0x00FFFFFF) (80088484..8008849c), so the packet
 * links to the table. Copies env to 0x800A18B8 (800884b8..800884c4). Result unused: 0. */
void hle_DrawOTagEnv(Cpu *c) {
    u32 ot = c->r[4], env = c->r[5];
    size_t len;
    build_drenv(c, env);
    mem_w32(env + 0x1C, (mem_r32(env + 0x1C) & 0xFF000000u) | (ot & 0x00FFFFFFu));
    len = (size_t)snprintf(tb, sizeof tb, "gpu DrawOTagEnv %08x env=%08x ", ot, env);
    hexcat(tb, sizeof tb, len, env, DRAWENV_SIZE);
    rt_trace("%s", tb);
    gpu_walk_list(env + 0x1Cu); /* the DR_ENV packet, then the table it links to */
    copy_guest(GFX_DRAWENV, env, DRAWENV_SIZE);
    queue_drawsync();
    c->r[2] = 0;
}

/* Four s16 at a (cached copy) equal four s16 at b (lhu+sign-extend vs lh, as the listing). */
static int rect_eq(u32 a, u32 b) {
    for (u32 i = 0; i < 8; i += 2)
        if ((s16)mem_r16(a + i) != (s16)mem_r16(b + i)) return 0;
    return 1;
}

/* PutDispEnv(env) 80088518: DISPENV is 0x14 bytes (disp RECT 0, screen RECT 8, isinter 0x10,
 * isrgb24 0x11, pad0 0x12, pad1 0x13). The GP1 display commands it sends are only traced (raw
 * env bytes); the guest-visible effects, followed exactly from the listing, are on env->pad0 and
 * on the cache at 0x800A1914 that GetDispEnv (80088a10) reads:
 *   part 1 (80088598..): unless the cache word at +0x10 equals env's and the disp rects are
 *       equal, the display mode is sent and env.pad0 = 8 (800886f8);
 *   part 2 (800886fc..): unless the cache screen rect equals env's and env.pad0 == 8,
 *       env.pad0 = GraphType (8008877c: the word at 0x800A1848, via 80087950) and the screen
 *       position is sent;
 *   finally the 0x14 bytes of env are copied to the cache (800889e0..800889f0). Returns env. */
void hle_PutDispEnv(Cpu *c) {
    u32 env = c->r[4];
    size_t len = (size_t)snprintf(tb, sizeof tb, "gpu PutDispEnv %08x ", env);
    hexcat(tb, sizeof tb, len, env, DISPENV_SIZE);
    rt_trace("%s", tb);
    if (!(mem_r32(GFX_DISPENV + 0x10) == mem_r32(env + 0x10) && rect_eq(GFX_DISPENV, env)))
        mem_w8(env + 0x12, 8);
    if (!(rect_eq(GFX_DISPENV + 8, env + 8) && mem_r8(env + 0x12) == 8))
        mem_w8(env + 0x12, (u8)mem_r32(GFX_TYPE));
    copy_guest(GFX_DISPENV, env, DISPENV_SIZE);
    gpu_display.x = (s16)mem_r16(env);
    gpu_display.y = (s16)mem_r16(env + 2);
    gpu_display.w = (s16)mem_r16(env + 4);
    gpu_display.h = (s16)mem_r16(env + 6);
    gpu_display.sx = (s16)mem_r16(env + 8);
    gpu_display.sy = (s16)mem_r16(env + 10);
    gpu_display.sw = (s16)mem_r16(env + 12);
    gpu_display.sh = (s16)mem_r16(env + 14);
    gpu_display.interlace = mem_r8(env + 0x10);
    gpu_display.rgb24 = mem_r8(env + 0x11);
    gpu_display.updates++;
    c->r[2] = env;
}

/* ClearOTagR(ot, n) 800881d4: reverse-clears an ordered table. The original calls the table
 * entry at *(*0x800A18A0 + 0x2c) = 800891a0 (verified here, else refuse), which programs DMA
 * channel 6 (OTC): MADR = ot + 4n - 4, BCR = n, CHCR = 0x11000002, and waits for it. psx-spx
 * ("DMA Channels", channel 6 OTC): the channel writes, from the highest address down, the
 * 24-bit address of the previous word into each word, and 0x00FFFFFF into the last one (ot[0]).
 * Then the listing (80088238..80088268) overwrites two words: *0x800A1968 =
 * (0x800A1954 & 0xFFFFFF) | 0x04000000 and ot[0] = 0x800A1968 & 0xFFFFFF, i.e. the table head
 * links to a 4-word static packet that links on to 0x800A1954. n == 0 would be a 0x10000-word
 * transfer on the hardware: refused. Returns ot (v0 = s0 at 80088240). */
void hle_ClearOTagR(Cpu *c) {
    u32 ot = c->r[4], n = c->r[5];
    u32 tbl = mem_r32(GFX_TABLE);
    if (mem_r32(tbl + 0x2Cu) != 0x800891A0u)
        rt_abort("ClearOTagR: GPU table entry +0x2c is 0x%08x, not the DMA6 routine 800891a0 (ra=0x%08x)",
                 mem_r32(tbl + 0x2Cu), c->r[31]);
    if (n == 0 || n > 0x10000u) rt_abort("ClearOTagR: unsupported length %u (ra=0x%08x)", n, c->r[31]);
    rt_trace("gpu ClearOTagR %08x %u", ot, n);
    mem_w32(ot, 0x00FFFFFFu);
    for (u32 i = 1; i < n; i++) mem_w32(ot + 4u * i, (ot + 4u * (i - 1)) & 0x00FFFFFFu);
    mem_w32(OT_STATIC, (OT_STATIC_NEXT & 0x00FFFFFFu) | 0x04000000u);
    mem_w32(ot, OT_STATIC & 0x00FFFFFFu);
    c->r[2] = ot;
}

/* Save state (savestate.h). Saves: gpu_vram (the whole 1 MB), load_count (numbers the "gpu LoadImage <n>"
 * trace lines and load_<n>.bin dumps, so later trace text depends on it).
 * Leaves out: dump_dir / dump_set (host config: where the harness wants dumps), the scratch row, tb and tmp
 * (dead between calls). The libgpu guest state (DrawSync callback, debug level, env copies) lives in guest
 * RAM and is saved with mem.c; the display and drawing state are gp0.c's (gp0_ss). */
#include "savestate.h"

void gpu_ss(SsIo *io) {
    SS_ARR(io, gpu_vram);
    SS(io, load_count);
    if (io->load && gpucmd_active) gpucmd_rec_resync(); /* VRAM was replaced wholesale */
}
