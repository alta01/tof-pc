/* libpad replacement (R2, input in R4 Track A). Arguments are in c->r[4..7], the result in c->r[2].
 * Return conventions are from the listings (address cited per function).
 *
 * pad_vsync (called by libetc.c once per advanced video frame) writes both PadInitDirect buffers
 * from input_provider. Buffer layout (psx-spx "Standard Controllers", libpad direct buffer):
 *     [0] status: 0x00 ok, 0xFF no controller
 *     [1] type<<4 | halfword count: 0x41 digital pad, 0x73 analog pad
 *     [2] ~buttons & 0xFF   (psx-spx halfword 1 low byte: SELECT L3 R3 START UP RIGHT DOWN LEFT)
 *     [3] ~buttons >> 8     (high byte: L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE), 0 = pressed
 *     [4..7] rx ry lx ly    (analog pad only)
 * The game's reader 80042e14 accepts type 0x40/0x50/0x70 (byte 1 & 0xF0) and returns
 * (~b2 << 8) | ~b3, so a pressed button is a 1 bit there (listing 80042e80..80042e9c).
 *
 * Environment: TOF_PAD_WATCH=<file> makes pad_vsync write one line per frame (the real-run
 * oracle of tests/test_pad.py):
 *     <frame> <buttons hex4> <b0 b1 b2 b3 hex8> <game word hex4> <map u8 x8 hex> <mask u16 x8 hex>
 *         <buffer b4..b7 hex8> <game stick bytes hex8>
 * <game word> is the halfword at 0x800A7ABC read at the START of pad_vsync, i.e. what the game's
 * poller 80042ffc computed from the buffer of an earlier frame (the poller runs from the VSync
 * callback, so that is the previous frame's buffer). The next two fields are the game's
 * button-remap tables (bytes at 0x8009D970, halfwords at 0x8009D978) that the poller's helper
 * 80042f38 reads; the last is the game's copy of the analog bytes (0x800A7AA8, 7AAA, 7AA4, 7AA6 =
 * buffer bytes 4..7, listing 80043078..800430e4), read at the same moment as the word.
 *
 * Environment: TOF_RAM_WATCH=<file>;<spec>[,<spec>...] (diagnostic, read-only, no guest writes) makes
 * pad_vsync write one line per frame: "<frame> <v1> <v2> ..." in decimal (signed kinds signed). A spec
 * is <hexaddr>:<kind>, kind one of u8 s8 u16 s16 u32 s32, address with an optional 0x prefix, aligned
 * to its size, at most 32 specs. The first line is the header "# frame <hexaddr>:<kind> ...". The
 * values are read at the START of pad_vsync, the same moment as the game word above. A malformed value
 * or an unopenable file aborts the run. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input.h"
#include "music.h"

#define PAD_GAME_WORD 0x800A7ABCu
#define PAD_REMAP_BYTES 0x8009D970u
#define PAD_REMAP_MASKS 0x8009D978u

static u32 pad_buf[2];

/* What was last written per port (and traced). len 2 = "no controller" (0xFF, 0x00). */
typedef struct PadState {
    u8 b[8];
    u8 len;
} PadState;
static PadState pad_last[2];

static FILE *watch;
static int watch_tried;

InputProvider input_provider;

#define RAMW_MAX 32
typedef struct RamSpec {
    u32 addr;
    u8 size;   /* 1, 2 or 4 */
    u8 sign;
} RamSpec;
static RamSpec ramw[RAMW_MAX];
static int ramw_n;
static FILE *ramw_f;
static int ramw_tried;

/* TOF_RAM_WATCH: "<file>;<spec>[,<spec>...]" parsed once; any defect aborts (fail closed). */
static void ramw_init(void) {
    const char *env = getenv("TOF_RAM_WATCH");
    char path[512];
    const char *semi, *p;
    ramw_tried = 1;
    if (!env || !*env) return;
    semi = strchr(env, ';');
    if (!semi || semi == env || (size_t)(semi - env) >= sizeof path)
        rt_abort("pad: TOF_RAM_WATCH needs '<file>;<spec>[,<spec>...]', got '%s'", env);
    memcpy(path, env, (size_t)(semi - env));
    path[semi - env] = 0;
    p = semi + 1;
    for (;;) {
        char *end;
        unsigned long a;
        const char *kind;
        RamSpec *s;
        if (ramw_n == RAMW_MAX) rt_abort("pad: TOF_RAM_WATCH has more than %d specs", RAMW_MAX);
        s = &ramw[ramw_n];
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
        if (!isxdigit((unsigned char)*p)) rt_abort("pad: TOF_RAM_WATCH spec %d: bad hex address at '%s'", ramw_n + 1, p);
        a = strtoul(p, &end, 16);
        if (*end != ':' || a > 0xFFFFFFFFul) rt_abort("pad: TOF_RAM_WATCH spec %d: bad address or missing ':' at '%s'", ramw_n + 1, p);
        s->addr = (u32)a;
        kind = end + 1;
        end = (char *)kind;
        while (*end && *end != ',') end++;
        s->sign = kind[0] == 's';
        if ((kind[0] != 'u' && kind[0] != 's') || kind[1] == 0) s->size = 0;
        else if ((size_t)(end - kind) == 2 && kind[1] == '8') s->size = 1;
        else if ((size_t)(end - kind) == 3 && kind[1] == '1' && kind[2] == '6') s->size = 2;
        else if ((size_t)(end - kind) == 3 && kind[1] == '3' && kind[2] == '2') s->size = 4;
        else s->size = 0;
        if (!s->size) rt_abort("pad: TOF_RAM_WATCH spec %d: unknown kind '%.*s' (want u8 s8 u16 s16 u32 s32)", ramw_n + 1, (int)(end - kind), kind);
        if (s->addr & (u32)(s->size - 1)) rt_abort("pad: TOF_RAM_WATCH spec %d: address %08x is not aligned to %d", ramw_n + 1, s->addr, s->size);
        ramw_n++;
        if (!*end) break;
        p = end + 1;
    }
    ramw_f = fopen(path, "wb");
    if (!ramw_f) rt_abort("pad: TOF_RAM_WATCH %s cannot be opened", path);
    fputs("# frame", ramw_f);
    for (int i = 0; i < ramw_n; i++)
        fprintf(ramw_f, " %x:%c%d", ramw[i].addr, ramw[i].sign ? 's' : 'u', ramw[i].size * 8);
    fputc('\n', ramw_f);
    fflush(ramw_f);
}

/* One line per call: every value read now, printed in decimal (signed kinds sign-extended). */
static void ramw_line(u32 frame) {
    fprintf(ramw_f, "%u", frame);
    for (int i = 0; i < ramw_n; i++) {
        const RamSpec *s = &ramw[i];
        u32 raw;
        if (s->size == 1) raw = mem_r8(s->addr);
        else if (s->size == 2) raw = mem_r16(s->addr);
        else raw = mem_r32(s->addr);
        if (!s->sign) fprintf(ramw_f, " %u", raw);
        else if (s->size == 1) fprintf(ramw_f, " %d", (int)(s8)raw);
        else if (s->size == 2) fprintf(ramw_f, " %d", (int)(s16)raw);
        else fprintf(ramw_f, " %d", (int)(s32)raw);
    }
    fputc('\n', ramw_f);
    fflush(ramw_f);
}

/* TOF_DEBUG_FLAGS: re-enable the developers' on-screen debug output that the retail game keeps but never
 * switches on (main clears these flags at boot; no retail code sets them). Opt-in, off by default, and it
 * WRITES GUEST STATE every video frame, as a cheat device does: never use it for playtests, replays that
 * must match, or save states meant for play. Comma list:
 *   perf    halfword 0x800A7A00 |= 0x0006: the frame-draw function 800418d8 prints the two usage lines
 *           (bits 0x02 and 0x04 gate the two calls to 80047980; TCRF's US code 300a7a00 0006).
 *   values  byte 0x800A7A08 = 1: debug values in 8001739c, 8001e8e8 and the main task
 *           (TCRF's US code 300a7a08 0001).
 * Deliberately not offered: 0x800A7A04 (set by the DEBUG00 dev-kit check in main) and the word at 0x80010004.
 * Every path behind them calls 0x8020xxxx, code that only existed in an 8 MB dev kit's RAM. The 0x7A08 paths
 * check 0x80010004 first, so "values" refuses to run if that word is ever non-zero.
 * Measured 2026-11-28 on live session 20261112-111738 (30,000 main-loop frames, headless): "values" kept the
 * replay in sync (same video frames, CD commands and sectors as a run without it) and only added text such as
 * "[BG work 15 Pos 0,200,4096]". "perf" changed frame pacing (30,239 video frames instead of 31,037), so an
 * input script drifts and the replay ends somewhere else. Cause not diagnosed. */
#define DBG_PERF_FLAGS 0x800A7A00u
#define DBG_VALUES_FLAG 0x800A7A08u
#define DBG_DEVKIT_GUARD 0x80010004u
static int dbg_tried, dbg_perf, dbg_values;

static void dbg_init(void) {
    const char *env = getenv("TOF_DEBUG_FLAGS"), *p;
    dbg_tried = 1;
    if (!env || !*env) return;
    for (p = env; *p;) {
        size_t n = strcspn(p, ",");
        if (n == 4 && !strncmp(p, "perf", 4)) dbg_perf = 1;
        else if (n == 6 && !strncmp(p, "values", 6)) dbg_values = 1;
        else rt_abort("pad: TOF_DEBUG_FLAGS: unknown flag '%.*s' (want perf, values)", (int)n, p);
        p += n;
        if (*p == ',') p++;
    }
    fprintf(stderr, "r3: TOF_DEBUG_FLAGS%s%s: debug output on, guest state is modified\n", dbg_perf ? " perf" : "",
            dbg_values ? " values" : "");
}

static void dbg_apply(void) {
    if (dbg_perf) mem_w16(DBG_PERF_FLAGS, (u16)(mem_r16(DBG_PERF_FLAGS) | 0x0006u));
    if (dbg_values) {
        if (mem_r32(DBG_DEVKIT_GUARD) != 0)
            rt_abort("pad: TOF_DEBUG_FLAGS values: word %08x is %08x, not 0; the debug paths would call dev-kit RAM",
                     DBG_DEVKIT_GUARD, mem_r32(DBG_DEVKIT_GUARD));
        mem_w8(DBG_VALUES_FLAG, 1);
    }
}

/* TOF_WARP=<map hex>@<video frame>: once, at the first video frame >= <frame>, request a map load the way the
 * game's own helper 80041e4c does (map to 0x800A79D8, then 1 to 0x800A79F8). The main task 80041edc then
 * loads that map at entry 0 (800420c4..80042104: 8001b500(1, map), 80070e98(map, 0)). For exploring maps
 * (cut content, debug rooms); writes guest state, so the same caveats as TOF_DEBUG_FLAGS apply. The map
 * table (archive section 6 file 1, loaded to 0x8009A8C0 by 80070e30) has 640 slots, so 0..0x27F. */
#define WARP_MAP 0x800A79D8u
#define WARP_REQ 0x800A79F8u
static int warp_tried, warp_pending;
static u32 warp_map, warp_frame;

static void warp_init(void) {
    const char *env = getenv("TOF_WARP");
    char *end;
    warp_tried = 1;
    if (!env || !*env) return;
    warp_map = (u32)strtoul(env, &end, 16);
    if (end == env || *end != '@' || warp_map > 0x27Fu)
        rt_abort("pad: TOF_WARP wants '<map hex 0..27f>@<video frame>', got '%s'", env);
    env = end + 1;
    warp_frame = (u32)strtoul(env, &end, 10);
    if (end == env || *end) rt_abort("pad: TOF_WARP: bad video frame in '%s'", getenv("TOF_WARP"));
    warp_pending = 1;
}

static void warp_apply(u32 frame) {
    if (!warp_pending || frame < warp_frame) return;
    warp_pending = 0;
    mem_w32(WARP_MAP, warp_map);
    mem_w32(WARP_REQ, 1);
    fprintf(stderr, "r3: TOF_WARP map 0x%03x requested at video frame %u\n", warp_map, frame);
    rt_trace("warp map %03x frame %u", warp_map, frame);
}

/* The quick menu's "Warp to map": the same request as TOF_WARP, applied by the next pad_vsync. 0 = refused (map out of
 * range, no effect). */
int warp_request(u32 map) {
    if (map > 0x27Fu) return 0;
    warp_tried = 1; /* a later pad_vsync must not re-read TOF_WARP over this request */
    warp_map = map;
    warp_frame = 0;
    warp_pending = 1;
    return 1;
}

/* TOF_PLAYER=<character id hex>@<video frame>: from the first video frame >= <frame>, make the first scene entity
 * with that character id the player, through the game's own set_player (80051344; script native 0x2e, which the
 * blue test floor 0x268 uses to make Maya, id 0x1d, the player). Scene = *0x800A7C6C: +0x1c player entity,
 * +0x20 entity count, +0x28 entity array (0x9c bytes each: +0x40 character id, +0x44 kind, 1 = actor,
 * +0x48 actor). 80051344 releases the old scene player; then, as the test floor's script does, script native
 * 0x03 (8004f7f8) sets 0x800A7CB4 (player control on; the actor input path 8001e2b8 runs only while it is set,
 * and dialogue and cutscenes clear it with native 0x04) and hands the pad to the scene player's actor through
 * 8001e7b4. If control is already on, 80051344 does that hand-over itself. The request waits (one log line)
 * until such an entity exists, so it can follow a TOF_WARP. Each hand-over remembers the entity that was the scene
 * player before it (+0x1c), so the quick menu can hand the pad back (player_request(0)) while the map is the same.
 * Writes guest state through game code: the same caveats as TOF_WARP. */
#define SCENE_PTR 0x800A7C6Cu
#define CUR_MAP 0x800A7E10u
#define SET_PLAYER_FN 0x80051344u
#define CONTROL_ON_FN 0x8004F7F8u
#define CONTROL_FLAG 0x800A7CB4u
static int player_tried, player_pending, player_waiting;
static u32 player_char, player_frame;  /* player_char 0: hand back to player_prev */
static u32 player_prev, player_set, player_map; /* the last hand-over: the entity before, the entity after, the map */

static void player_init(void) {
    const char *env = getenv("TOF_PLAYER");
    char *end;
    player_tried = 1;
    if (!env || !*env) return;
    player_char = (u32)strtoul(env, &end, 16);
    if (end == env || *end != '@' || player_char > 0xFFFFu)
        rt_abort("pad: TOF_PLAYER wants '<character id hex>@<video frame>', got '%s'", env);
    env = end + 1;
    player_frame = (u32)strtoul(env, &end, 10);
    if (end == env || *end) rt_abort("pad: TOF_PLAYER: bad video frame in '%s'", getenv("TOF_PLAYER"));
    player_pending = 1;
}

/* The scene (*SCENE_PTR) if it looks valid, else 0. */
static u32 player_scene(void) {
    u32 scene = mem_r32(SCENE_PTR);
    return scene >= 0x80000000u && scene < 0x80000000u + RT_RAM_SIZE ? scene : 0;
}

/* The first actor entity with character id `id` in the scene, or 0. */
static u32 player_find(u32 id) {
    u32 scene = player_scene(), n, arr;
    if (!scene) return 0;
    n = mem_r32(scene + 0x20);
    arr = mem_r32(scene + 0x28);
    if (n > 256 || arr < 0x80000000u || arr >= 0x80000000u + RT_RAM_SIZE) return 0;
    for (u32 i = 0; i < n; i++) {
        u32 e = arr + i * 0x9Cu;
        if (mem_r16(e + 0x40) == id && mem_r8(e + 0x44) == 1 && mem_r32(e + 0x48)) return e;
    }
    return 0;
}

int player_present(void) {
    u32 scene = player_scene();
    return scene && mem_r32(scene + 0x1c);
}

int player_can_return(void) {
    u32 scene = player_scene();
    return scene && player_prev && mem_r32(CUR_MAP) == player_map && mem_r32(scene + 0x1c) == player_set;
}

int player_available(u32 id) {
    u32 scene = player_scene(), e = player_find(id);
    return e && mem_r32(scene + 0x1c) != e;
}

int player_request(u32 id) {
    if (id ? !player_available(id) : !player_can_return()) return 0;
    if (!player_tried) player_init(); /* a later pad_vsync must not re-read TOF_PLAYER over this request */
    player_char = id;
    player_frame = 0;
    player_pending = 1;
    return 1;
}

static void player_apply(u32 frame) {
    u32 e, before;
    if (!player_pending || frame < player_frame) return;
    if (player_char) e = player_find(player_char);
    else e = player_can_return() ? player_prev : 0;
    if (!e) {
        if (!player_char) { /* the map changed since the menu asked: nothing to hand back */
            player_pending = 0;
            return;
        }
        if (!player_waiting) fprintf(stderr, "r3: TOF_PLAYER 0x%x: no such actor in the scene yet, waiting\n", player_char);
        player_waiting = 1;
        return;
    }
    player_pending = player_waiting = 0;
    before = mem_r32(player_scene() + 0x1c);
    rt_call_guest(SET_PLAYER_FN, e, 0);
    if (!mem_r32(CONTROL_FLAG)) rt_call_guest(CONTROL_ON_FN, 0, 0);
    if (player_char) {
        player_prev = before;
        player_set = e;
        player_map = mem_r32(CUR_MAP);
    } else player_prev = 0; /* handed back: nothing more to return to */
    fprintf(stderr, "r3: TOF_PLAYER 0x%x: entity %08x actor %08x is the player at video frame %u (control %u)\n",
            player_char ? player_char : mem_r16(e + 0x40), e, mem_r32(e + 0x48), frame, mem_r32(CONTROL_FLAG));
    rt_trace("player %x entity %08x frame %u", player_char, e, frame);
}

static void pad_reset_state(void) {
    for (int i = 0; i < 2; i++) {
        pad_last[i].b[0] = 0xFF;
        pad_last[i].b[1] = 0x00;
        pad_last[i].len = 2;
    }
}

/* The bytes the buffer holds for one provider answer; returns how many (2 or 4 or 8). */
static int pad_encode(const PadInput *in, u8 out[8]) {
    u16 inv;
    if (!in || !in->connected) {
        out[0] = 0xFF;
        out[1] = 0x00;
        return 2;
    }
    inv = (u16)~in->buttons;
    out[0] = 0x00;
    out[1] = in->analog ? 0x73 : 0x41;
    out[2] = (u8)(inv & 0xFF);
    out[3] = (u8)(inv >> 8);
    if (!in->analog) return 4;
    out[4] = in->rx;
    out[5] = in->ry;
    out[6] = in->lx;
    out[7] = in->ly;
    return 8;
}

void pad_vsync(u32 frame) {
    u32 game_word = mem_r16(PAD_GAME_WORD);
    PadInput in0 = {0};
    u8 w0[8] = {0xFF, 0x00};
    const u8 stick[4] = {mem_r8(0x800A7AA8u), mem_r8(0x800A7AAAu), mem_r8(0x800A7AA4u), mem_r8(0x800A7AA6u)};

    if (!ramw_tried) ramw_init();
    if (ramw_f) ramw_line(frame);
    if (!dbg_tried) dbg_init();
    dbg_apply();
    if (!warp_tried) warp_init();
    warp_apply(frame);
    if (!player_tried) player_init();
    player_apply(frame);
    music_apply(frame);
    sfx_apply(frame);
    if (!watch_tried) {
        const char *wp = getenv("TOF_PAD_WATCH");
        watch_tried = 1;
        if (wp && *wp) {
            watch = fopen(wp, "wb");
            if (!watch) rt_abort("pad: TOF_PAD_WATCH %s cannot be opened", wp);
        }
    }
    for (int port = 0; port < 2; port++) {
        PadInput in = {0};
        u8 w[8] = {0};
        int n;
        if (input_provider) input_provider(frame, port, &in);
        n = pad_encode(input_provider ? &in : NULL, w);
        if (port == 0) {
            in0 = in;
            memcpy(w0, w, 8);
        }
        if (!pad_buf[port]) continue;
        for (int i = 0; i < n; i++) mem_w8(pad_buf[port] + (u32)i, w[i]);
        if (n != pad_last[port].len || memcmp(w, pad_last[port].b, (size_t)n) != 0) {
            char hex[17];
            for (int i = 0; i < n; i++) snprintf(hex + 2 * i, 3, "%02x", w[i]);
            rt_trace("pad state %u %d %s", frame, port, hex);
            memcpy(pad_last[port].b, w, (size_t)n);
            pad_last[port].len = (u8)n;
        }
    }
    if (watch && pad_buf[0]) {
        fprintf(watch, "%u %04x %02x%02x%02x%02x %04x ", frame, in0.connected ? in0.buttons : 0, w0[0], w0[1],
                w0[2], w0[3], game_word);
        for (int i = 0; i < 8; i++) fprintf(watch, "%02x", mem_r8(PAD_REMAP_BYTES + (u32)i));
        fputc(' ', watch);
        for (int i = 0; i < 8; i++) fprintf(watch, "%04x", mem_r16(PAD_REMAP_MASKS + 2u * (u32)i));
        fprintf(watch, " %02x%02x%02x%02x %02x%02x%02x%02x\n", w0[4], w0[5], w0[6], w0[7], stick[0], stick[1],
                stick[2], stick[3]);
        fflush(watch);
    }
}

/* PadInitDirect(buf1, buf2) 8008eb1c: stores both buffer pointers and marks each "no controller"
 * (byte 0 = 0xFF, byte 1 = 0; the original does exactly that, nothing else to the user buffers
 * until a controller answers). A null buffer is stored but not written. Returns 1 (the value the
 * original leaves in v0). */
void hle_PadInitDirect(Cpu *c) {
    pad_buf[0] = c->r[4];
    pad_buf[1] = c->r[5];
    rt_trace("pad PadInitDirect %08x %08x", pad_buf[0], pad_buf[1]);
    pad_reset_state();
    for (int i = 0; i < 2; i++) {
        if (!pad_buf[i]) continue;
        mem_w8(pad_buf[i], 0xFF);
        mem_w8(pad_buf[i] + 1, 0);
    }
    c->r[2] = 1;
}

/* PadStartCom() 8008c65c: returns 1 (v0 at its exit). */
void hle_PadStartCom(Cpu *c) {
    rt_trace("pad PadStartCom");
    c->r[2] = 1;
}

/* PadStopCom() 8008c67c: void; v0 at exit is a leftover of an internal call, 0 here. */
void hle_PadStopCom(Cpu *c) {
    rt_trace("pad PadStopCom");
    c->r[2] = 0;
}

/* PadGetState(port) 8008c6e8: 0 = PadStateDiscon. */
void hle_PadGetState(Cpu *c) {
    rt_trace("pad PadGetState %08x", c->r[4]);
    c->r[2] = 0;
}

/* PadInfoMode(port, selector, index) 8008c7b4. The provider represents fixed-mode
 * controllers: it supplies a normal 41h/73h response, never config commands.
 * Selector 1 reads the current type (internal +e8, assigned response ID >> 4 at
 * 8008f358..f364). Selectors 2/3/4 read config data (+e6/+e4/+e3, respectively),
 * zero until configuration replies populate it (8008ecac..ecb4, 8008da4c..da8c).
 * In particular selector 2 is NOT the normal packet's type: a digital pad has
 * current type 4 but no extended ID. No software mode table or rumble is offered.
 * Port encoding is 00h/10h (physical ports), low nibble = multitap slot; no tap.
 * Selector 100 reads a library transaction counter (+4c); not modelled here. */
void hle_PadInfoMode(Cpu *c) {
    u32 port = c->r[4], selector = c->r[5];
    rt_trace("pad PadInfoMode %08x %u %08x", port, selector, c->r[6]);
    if (port != 0 && port != 0x10u)
        rt_abort("pad PadInfoMode: unsupported port %08x (no multitap)", port);
    if (selector == 100)
        rt_abort("pad PadInfoMode: transaction counter is not modelled");
    c->r[2] = 0;
    if (selector == 1) {
        unsigned p = port >> 4;
        if (pad_buf[p] && pad_last[p].len >= 4 && pad_last[p].b[0] == 0)
            c->r[2] = pad_last[p].b[1] >> 4;
    }
}

/* PadSetActAlign(port, align*) 8008ca28, PadSetMainMode(port, offs, lock) 8008ca60 and
 * PadSetAct(port, act*, len) 8008caa8 return 1 when the command was accepted and 0 when the
 * pad channel is busy. Nothing is ever busy here, so 1. (The game spins on PadSetMainMode until
 * it returns non-zero, so 0 would hang it.) */
void hle_PadSetActAlign(Cpu *c) {
    rt_trace("pad PadSetActAlign %08x %08x", c->r[4], c->r[5]);
    c->r[2] = 1;
}

void hle_PadSetMainMode(Cpu *c) {
    rt_trace("pad PadSetMainMode %08x %08x %08x", c->r[4], c->r[5], c->r[6]);
    c->r[2] = 1;
}

void hle_PadSetAct(Cpu *c) {
    rt_trace("pad PadSetAct %08x %08x %08x", c->r[4], c->r[5], c->r[6]);
    c->r[2] = 1;
}

/* Save state (savestate.h). Saves the two PadInitDirect buffer addresses and what was last written (and traced)
 * per port; the latter feeds PadInfoMode and decides which later frames emit a "pad state" trace line.
 * Leaves out: watch, watch_tried, ramw*, ramw_f, ramw_tried (host diagnostic logs from environment variables) and
 * input_provider (a harness hook the host reinstalls). */
#include "savestate.h"

void pad_ss(SsIo *io) {
    SS_ARR(io, pad_buf);
    SS_ARR(io, pad_last);
}
