/* sstest cases for module group 4 (plan 002 S2): cd, pad, card, input_script. Included by sstest.c. Returns 0 if it
 * ran the case, -1 if the name is not one of this group's.
 * Cases: cd, pad, card (ss_roundtrip each) and inps (the replay position is stateless: its section is empty).
 * Outside state kept identical by hand (other groups' modules are stubs here): rt_time is set explicitly at the
 * start of every scenario step and of cont, and rt.c's event queue is drained (by rt_deliver_one) before each save
 * and at the end of cont. The card images and the fake disc are files the case writes under TOF_SSTEST_DIR. */
#include <process.h>

#include "input.h"
#include "rtb1.h"

#define G4_RAM 0x80100000u

static const char *g4_path(const char *name) {
    static char p[8][640];
    static int k;
    const char *d = getenv("TOF_SSTEST_DIR");
    char *o = p[k++ & 7];
    snprintf(o, sizeof p[0], "%s\\g4_%d_%s", d && *d ? d : ".", _getpid(), name);
    return o;
}

static u64 g4_log; /* digest of what the test's guest callbacks saw */
static void g4_logw(u32 tag, u32 a, u32 b) {
    u32 v[3];
    v[0] = tag;
    v[1] = a;
    v[2] = b;
    g4_log = ss_fnv(g4_log, v, sizeof v);
}
static u64 g4_ramhash(u64 h, u32 addr, u32 n) {
    for (u32 i = 0; i < n; i++) {
        u8 b = mem_r8(addr + i);
        h = ss_fnv(h, &b, 1);
    }
    return h;
}
static u64 g4_hv(u64 h, u32 v) { return ss_fnv(h, &v, 4); }

/* ---------------------------------------------------------------- cd */

#define CD_CBA_SYNC 0x80010100u
#define CD_CBA_READY 0x80010200u
#define CD_CBA_DATA 0x80010300u
#define CD_CBB_SYNC 0x80010400u
#define CD_CBB_READY 0x80010500u
#define CD_CBB_DATA 0x80010600u
#define CD_SECTORS 128u
#define G4_CB(fn, tag) \
    static void fn(Cpu *c) { g4_logw(tag, c->r[4], mem_r8(RT_STACK_BASE)); }
G4_CB(cd_cba_sync, 1)
G4_CB(cd_cba_ready, 2)
G4_CB(cd_cba_data, 3)
G4_CB(cd_cbb_sync, 4)
G4_CB(cd_cbb_ready, 5)
G4_CB(cd_cbb_data, 6)

static u32 g4_hle(void (*fn)(Cpu *), u32 a, u32 b, u32 d) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[4] = a;
    c.r[5] = b;
    c.r[6] = d;
    fn(&c);
    return c.r[2];
}
static void cd_ctl(u32 com, u32 param) { g4_hle(hle_CdControl, com, param, 0); }
/* Setloc to an LBA between 30 and 99, as BCD minute 0, second 2, frame (lba + 150 - 150 = lba). */
static void cd_setloc(u32 lba) {
    mem_w8(G4_RAM, 0);
    mem_w8(G4_RAM + 1, 2);
    mem_w8(G4_RAM + 2, (u8)(((lba / 10) << 4) | (lba % 10)));
    mem_w8(G4_RAM + 3, 0);
    cd_ctl(2, G4_RAM);
}
static void cd_setmode(u32 m) {
    mem_w8(G4_RAM + 0x10, (u8)m);
    cd_ctl(0x0E, G4_RAM + 0x10);
}
static void cd_callbacks(u32 sy, u32 rd, u32 da) {
    g4_hle(hle_CdSyncCallback, sy, 0, 0);
    g4_hle(hle_CdReadyCallback, rd, 0, 0);
    g4_hle(hle_CdDataCallback, da, 0, 0);
}
static void cd_drain(void) {
    while (rt_deliver_one()) {
    }
}
static void cd_getsector(u32 dst, u32 words) { g4_hle(hle_CdGetSector, dst, words, 0); }

static int cd_ready;
static void cd_prep(void) {
    if (cd_ready) return;
    FILE *f = fopen(g4_path("disc.bin"), "wb");
    if (!f) rt_abort("sstest cd: cannot create the fake disc");
    for (u32 s = 0; s < CD_SECTORS; s++) {
        u8 sec[CD_RAW];
        for (u32 j = 0; j < CD_RAW; j++) sec[j] = (u8)(s * 131u + j * 7u + (j >> 8) * 13u);
        fwrite(sec, 1, sizeof sec, f);
    }
    fclose(f);
    if (cd_open(g4_path("disc.bin"))) rt_abort("sstest cd: cannot open the fake disc");
    rt_register(CD_CBA_SYNC, cd_cba_sync);
    rt_register(CD_CBA_READY, cd_cba_ready);
    rt_register(CD_CBA_DATA, cd_cba_data);
    rt_register(CD_CBB_SYNC, cd_cbb_sync);
    rt_register(CD_CBB_READY, cd_cbb_ready);
    rt_register(CD_CBB_DATA, cd_cbb_data);
    cd_ready = 1;
}

/* State A: callbacks A, debug 3, double speed + whole sector mode (0xA0), reading, sector 30 buffered and read up
 * to byte 24 (data callback not yet fired), next LBA 31, a Setloc to 55 still pending, next sector due 452584. */
static void cd_a(void) {
    cd_prep();
    rt_time = 1000;
    g4_hle(hle_CdInit, 0, 0, 0);
    cd_callbacks(CD_CBA_SYNC, CD_CBA_READY, CD_CBA_DATA);
    g4_hle(hle_CdSetDebug, 3, 0, 0);
    cd_setmode(0xA0);
    cd_setloc(30);
    cd_ctl(6, 0); /* ReadN: motor, reading, due = 1000 + 225792 */
    rt_time = 300000;
    cd_drain(); /* the sync event, then one tick (sector 30); the next is due at 452584 */
    cd_getsector(G4_RAM + 0x1000, 3);
    cd_setloc(55);
    cd_drain();
}

/* State B differs in every saved field: callbacks B, debug 7, mode 0, stopped (motor and reading 0), loc_lba 40
 * without a pending Setloc, next LBA 0, no sector buffered (sec_valid 0) but the old position, end and
 * data_fired of sector 40 (read to its user-data end), sector_due 0. */
static void cd_b(void) {
    rt_time = 2000;
    g4_hle(hle_CdInit, 0, 0, 0);
    cd_callbacks(CD_CBB_SYNC, CD_CBB_READY, CD_CBB_DATA);
    cd_setmode(0);
    cd_setloc(40);
    cd_ctl(0x15, 0); /* SeekL: next LBA 40, Setloc applied */
    cd_ctl(6, 0);    /* due = 2000 + 451584 */
    rt_time = 460000;
    cd_drain();                         /* sync events, then the tick of sector 40 */
    cd_getsector(G4_RAM + 0x2000, 512); /* to 2072 = end of user data: data_fired, EV_DATA queued */
    cd_drain();
    g4_hle(hle_CdInit, 0, 0, 0); /* sec_valid 0, next LBA 0, due 0; position, end, data_fired, loc_lba stay */
    cd_callbacks(CD_CBB_SYNC, CD_CBB_READY, CD_CBB_DATA);
    cd_setmode(0);
    g4_hle(hle_CdSetDebug, 7, 0, 0);
    cd_ctl(8, 0); /* Stop: motor 0, reading 0 */
    cd_drain();
}

/* Everything runs from state A: the rest of the buffered sector (position, end, data callback flag, buffer),
 * the status byte (motor, reading), two ticks (due time, mode's period, next LBA, sector size), a ReadN that
 * applies the pending Setloc (loc_pending, loc_lba), then the setters' old values (debug level, callbacks). */
static u64 cd_cont(void) {
    u64 h = 0;
    g4_log = 0;
    rt_time = 600000;
    cd_ctl(1, 0); /* Nop: a sync event whose status byte shows motor and reading */
    cd_getsector(G4_RAM + 0x3000, 512); /* 24 -> 2072: queues the data callback once */
    h = g4_ramhash(h, G4_RAM + 0x3000, 2048);
    cd_getsector(G4_RAM + 0x4000, 70); /* 2072 -> 2352: only fits in whole-sector mode */
    h = g4_ramhash(h, G4_RAM + 0x4000, 280);
    for (int k = 0; k < 4; k++) h = g4_hv(h, (u32)rt_deliver_one()); /* sync, data, tick of sector 31, none */
    cd_getsector(G4_RAM + 0x5000, 8);
    h = g4_ramhash(h, G4_RAM + 0x5000, 32);
    rt_time = 700000;
    for (int k = 0; k < 2; k++) h = g4_hv(h, (u32)rt_deliver_one()); /* tick of sector 32, none */
    cd_getsector(G4_RAM + 0x5100, 8);
    h = g4_ramhash(h, G4_RAM + 0x5100, 32);
    rt_time = 800000;
    cd_ctl(6, 0); /* applies the pending Setloc: next LBA 55, due 800000 + 225792 */
    rt_time = 1100000;
    for (int k = 0; k < 3; k++) h = g4_hv(h, (u32)rt_deliver_one()); /* sync, tick of sector 55, none */
    cd_getsector(G4_RAM + 0x5200, 8);
    h = g4_ramhash(h, G4_RAM + 0x5200, 32);
    cd_ctl(8, 0);
    while (rt_deliver_one()) {
    }
    h = g4_hv(h, g4_hle(hle_CdSetDebug, 0, 0, 0));
    h = g4_hv(h, g4_hle(hle_CdSyncCallback, 0, 0, 0));
    h = g4_hv(h, g4_hle(hle_CdReadyCallback, 0, 0, 0));
    h = g4_hv(h, g4_hle(hle_CdDataCallback, 0, 0, 0));
    return ss_fnv(h, &g4_log, sizeof g4_log);
}

/* ---------------------------------------------------------------- pad */

static PadInput g4_pi[2];
static void g4_prov(u32 frame, int port, PadInput *in) {
    (void)frame;
    *in = g4_pi[port];
}
static void g4_setpi(int port, int connected, int analog, u16 buttons, u8 rx, u8 ry, u8 lx, u8 ly) {
    memset(&g4_pi[port], 0, sizeof g4_pi[port]);
    g4_pi[port].connected = (u8)connected;
    g4_pi[port].analog = (u8)analog;
    g4_pi[port].buttons = buttons;
    g4_pi[port].rx = rx;
    g4_pi[port].ry = ry;
    g4_pi[port].lx = lx;
    g4_pi[port].ly = ly;
}
static void pad_init(u32 b0, u32 b1) { g4_hle(hle_PadInitDirect, b0, b1, 0); }

#define PAD_A0 (G4_RAM)
#define PAD_A1 (G4_RAM + 0x100)
#define PAD_B0 (G4_RAM + 0x1000)
#define PAD_B1 (G4_RAM + 0x1100)

/* State A: buffers at PAD_A0/A1; port 0 digital CROSS+UP, port 1 digital L1+START written at frame 1. */
static void pad_a(void) {
    input_provider = g4_prov;
    g4_setpi(0, 1, 0, PAD_CROSS | PAD_UP, 0x80, 0x80, 0x80, 0x80);
    g4_setpi(1, 1, 0, PAD_L1 | PAD_START, 0x80, 0x80, 0x80, 0x80);
    pad_init(PAD_A0, PAD_A1);
    pad_vsync(1);
}
/* State B: other buffers; port 0 disconnected, port 1 analog with sticks. */
static void pad_b(void) {
    input_provider = g4_prov;
    g4_setpi(0, 0, 0, 0, 0, 0, 0, 0);
    g4_setpi(1, 1, 1, PAD_SELECT, 0x11, 0x22, 0x33, 0x44);
    pad_init(PAD_B0, PAD_B1);
    pad_vsync(1);
}
/* Continue from A: PadInfoMode reads pad_last; a frame that repeats A's answers must trace nothing (pad_last
 * bytes and length), a different frame traces both ports and writes the buffers (pad_buf). */
static u64 pad_cont(void) {
    u64 h = 0;
    FILE *f;
    int ch;
    h = g4_hv(h, g4_hle(hle_PadInfoMode, 0, 1, 0));
    h = g4_hv(h, g4_hle(hle_PadInfoMode, 0x10, 1, 0));
    for (u32 i = 0; i < 8; i++) { /* the buffers' RAM is outside this module: start both runs from zeros */
        mem_w8(PAD_A0 + i, 0);
        mem_w8(PAD_A1 + i, 0);
        mem_w8(PAD_B0 + i, 0);
        mem_w8(PAD_B1 + i, 0);
    }
    if (rt_trace_open(g4_path("pad_trace.txt"))) rt_abort("sstest pad: cannot open the trace");
    g4_setpi(0, 1, 0, PAD_CROSS | PAD_UP, 0x80, 0x80, 0x80, 0x80);
    g4_setpi(1, 1, 0, PAD_L1 | PAD_START, 0x80, 0x80, 0x80, 0x80);
    pad_vsync(2);
    g4_setpi(0, 1, 0, PAD_SQUARE | PAD_CIRCLE, 0x80, 0x80, 0x80, 0x80);
    g4_setpi(1, 1, 1, PAD_R2, 0x55, 0x66, 0x77, 0x88);
    pad_vsync(3);
    rt_trace_close();
    f = fopen(g4_path("pad_trace.txt"), "rb");
    if (!f) rt_abort("sstest pad: cannot read the trace");
    while ((ch = fgetc(f)) != EOF) {
        u8 b = (u8)ch;
        h = ss_fnv(h, &b, 1);
    }
    fclose(f);
    remove(g4_path("pad_trace.txt"));
    h = g4_ramhash(h, PAD_A0, 8);
    h = g4_ramhash(h, PAD_A1, 8);
    h = g4_ramhash(h, PAD_B0, 8);
    h = g4_ramhash(h, PAD_B1, 8);
    h = g4_hv(h, g4_hle(hle_PadInfoMode, 0, 1, 0));
    h = g4_hv(h, g4_hle(hle_PadInfoMode, 0x10, 1, 0));
    return h;
}

/* ---------------------------------------------------------------- card */

#define CARD_STR G4_RAM
#define CARD_ENT (G4_RAM + 0x200)
#define CARD_BUF 0x80110000u
#define CARD_BUF2 0x80120000u

static u32 g4_bios(u32 table, u32 n, u32 a0, u32 a1, u32 a2) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[4] = a0;
    c.r[5] = a1;
    c.r[6] = a2;
    c.r[9] = n;
    rt_bios(&c, table);
    return c.r[2];
}
#define BB(n, a0, a1, a2) g4_bios(0xB0, n, a0, a1, a2)
#define BA(n, a0, a1, a2) g4_bios(0xA0, n, a0, a1, a2)

static u32 card_ev[4];
static const u32 card_spec[4] = {0x4, 0x8000, 0x100, 0x2000}; /* IOE ERROR TIMEOUT NEWCARD */

static u32 card_path(const char *s) {
    u32 a = CARD_STR;
    do mem_w8(a++, (u8)*s); while (*s++);
    return CARD_STR;
}
static u32 card_events(void) { /* TestEvent each of the four: a bit mask of the pending ones (and clears them) */
    u32 m = 0;
    for (int i = 0; i < 4; i++) m |= (BB(0x0B, card_ev[i], 0, 0) & 1u) << i;
    return m;
}
static void card_fill(u32 addr, u32 n, u32 seed) {
    for (u32 i = 0; i < n; i++) mem_w8(addr + i, (u8)(i * 31u + seed * 17u + (i >> 8)));
}
static void card_mk(const char *name, u32 blocks, u32 seed) {
    u32 fd = BB(0x32, card_path(name), 0x200u | (blocks << 16), 0);
    card_fill(CARD_BUF, blocks * 8192u, seed);
    BB(0x35, fd, CARD_BUF, blocks * 8192u);
    BB(0x36, fd, 0, 0);
}
static void card_attach_both(void) {
    if (card_attach(0, g4_path("card0.mcr")) || card_attach(1, g4_path("card1.mcr")))
        rt_abort("sstest card: card_attach failed");
}
static int card_ready;
static void card_prep(void) {
    if (card_ready) return;
    for (int i = 0; i < 4; i++) {
        card_ev[i] = BB(0x08, 0xF4000001u, card_spec[i], 0x2000);
        BB(0x0C, card_ev[i], 0, 0);
    }
    card_attach_both(); /* both images are new: formatted and filled once, then reloaded by every scenario */
    BB(0x41, card_path("bu00:"), 0, 0);
    card_mk("bu00:SAVE-A", 2, 1);
    card_mk("bu00:SAVE-C", 1, 3);
    BB(0x41, card_path("bu10:"), 0, 0);
    card_mk("bu10:SAVE-X", 1, 4);
    card_mk("bu10:SAVE-B", 3, 5);
    card_ready = 1;
}

/* State A: both cards new, _new_card armed, fd 2 = SAVE-A (port 0, directory 1, 16384 bytes) read to 40, and a
 * firstfile("bu00:*") iterator at directory index 2. */
static void card_a(void) {
    card_prep();
    card_attach_both();
    BB(0x50, 0, 0, 0);
    u32 fd = BB(0x32, card_path("bu00:SAVE-A"), 0x0001, 0);
    BB(0x34, fd, CARD_BUF, 40);
    BB(0x42, card_path("bu00:*"), CARD_ENT, 0);
}
/* State B: both new-card flags cleared, not armed, fd 2 = SAVE-B (port 1, directory 2, 24576 bytes, read+async)
 * read to 7, fd 3 = SAVE-X, and a firstfile("bu10:SAVE*") iterator. */
static void card_b(void) {
    card_attach_both();
    BB(0x50, 0, 0, 0);
    BB(0x4E, 0, 0x3F, 0);
    BB(0x50, 0, 0, 0);
    BB(0x4E, 0x10, 0x3F, 0);
    u32 fd = BB(0x32, card_path("bu10:SAVE-B"), 0x8001, 0);
    BB(0x34, fd, CARD_BUF, 7);
    BB(0x32, card_path("bu10:SAVE-X"), 0x0001, 0);
    BB(0x42, card_path("bu10:SAVE*"), CARD_ENT, 0);
    card_events();
}
/* Continue from A. The card images are only read (they are not saved, and a write would make the two
 * continuations start from different images). The four BIOS events' pending bits live in bios.c (another
 * group): they are cleared at the start by TestEvent so both runs begin alike. */
static u64 card_cont(void) {
    u64 h = 0;
    card_events();
    BA(0xAB, 0, 0, 0); /* _card_info slot 0: NEWCARD or IOE from is_new */
    h = g4_hv(h, card_events());
    BA(0xAB, 0x10, 0, 0); /* slot 1 */
    h = g4_hv(h, card_events());
    h = g4_hv(h, BB(0x4E, 0, 0x3F, 0)); /* _card_write(0x3F, NULL): aborts unless _new_card armed it */
    h = g4_hv(h, card_events());
    BA(0xAB, 0, 0, 0);
    h = g4_hv(h, card_events());
    u32 n = BB(0x34, 2, CARD_BUF, 0x7000); /* the rest of fd 2: depends on port, first block, size, pos, mode */
    h = g4_hv(h, n);
    h = g4_hv(h, card_events());
    h = g4_ramhash(h, CARD_BUF, n < 0x7000u ? n : 0);
    h = g4_hv(h, BB(0x34, 3, CARD_BUF2, 16)); /* fd 3: -1 unless B's descriptor is still open */
    h = g4_hv(h, card_events());
    h = g4_hv(h, BB(0x43, CARD_ENT, 0, 0)); /* nextfile: the iterator */
    h = g4_ramhash(h, CARD_ENT, 40);
    h = g4_hv(h, BB(0x43, CARD_ENT, 0, 0));
    h = g4_hv(h, BB(0x36, 2, 0, 0)); /* close */
    return h;
}

/* ---------------------------------------------------------------- input script */

static void g4_remove_all(void) {
    remove(g4_path("disc.bin"));
    remove(g4_path("card0.mcr"));
    remove(g4_path("card1.mcr"));
    remove(g4_path("script.txt"));
}

static int g4_case(const char *name) {
    if (!strcmp(name, "cd")) {
        ss_roundtrip("cd", "CD  ", cd_a, cd_b, cd_cont);
        cd_close();
        g4_remove_all();
        return 0;
    }
    if (!strcmp(name, "pad")) {
        ss_roundtrip("pad", "PAD ", pad_a, pad_b, pad_cont);
        return 0;
    }
    if (!strcmp(name, "card")) {
        ss_roundtrip("card", "CARD", card_a, card_b, card_cont);
        g4_remove_all();
        return 0;
    }
    if (!strcmp(name, "inps")) {
        /* The player keeps no replay position: script_provider answers from the frame alone, in any order, and
         * the section is empty. */
        static const u32 order[] = {12, 3, 5, 1, 9, 5, 40, 0, 6};
        enum { N = sizeof order / sizeof order[0] };
        PadInput r1[N], r2[N];
        SsBuf b = {0};
        FILE *f = fopen(g4_path("script.txt"), "wb");
        if (!f) rt_abort("sstest inps: cannot write the script");
        fputs("3 CROSS\n5 ANALOG LX=10 RY=f0\n9 DISC\n12 START\n", f);
        fclose(f);
        if (input_script_open(g4_path("script.txt"))) rt_abort("sstest inps: script refused");
        for (int i = 0; i < N; i++) input_provider(order[i], 0, &r1[i]);
        for (int i = N - 1; i >= 0; i--) input_provider(order[i], 0, &r2[i]);
        for (int i = 0; i < N; i++)
            if (memcmp(&r1[i], &r2[i], sizeof r1[i])) rt_abort("inps: the answer for frame %u depends on the call order", order[i]);
        ss_save_module("INPS", &b);
        if (b.n) rt_abort("inps: the section holds %zu bytes; the player is stateless and must save none", b.n);
        ss_buf_free(&b);
        g4_remove_all();
        printf("inps=ok bytes=0 digest=%016llx\n", (unsigned long long)ss_fnv(0, r1, sizeof r1));
        return 0;
    }
    return -1;
}
