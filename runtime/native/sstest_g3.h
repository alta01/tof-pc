/* sstest cases for module group 3 (plan 002 S2): spu_core.c + spu_reverb.c ("SPU "), spu.c ("SPUH"), sound.c ("SND ").
 * Included by sstest.c. Returns 0 if it ran the case, -1 if the name is not one of this group's.
 *
 * Why the scenarios look as they do: ss_roundtrip (sstest.c) proves a skipped field two ways. Saving right after a
 * load must equal the loaded state, so every saved field must differ between scenario A and scenario B (a skipped
 * field keeps B's value). And cont must behave the same after the load, which checks that the field matters.
 * Fields that cannot matter in a unit test (spu.c xfer_mode, which is only ever written; sound.c t2.configured,
 * which can only be 0 before the first SetRCnt) are covered by the first check alone. */
#include "rtb1.h"
#include "sound.h"
#include "spu.h"

/* ---- SPU core + reverb ---- */

/* 4 ADPCM blocks of pseudo-random nibbles: block 0 loop start, block 3 carries last_flag (3 = end + repeat,
 * 1 = end, voice stops). */
static void g3_adpcm(u8 *blk, u32 seed, u8 last_flag) {
    for (u32 i = 0; i < 4; i++) {
        u8 *b = blk + 16 * i;
        b[0] = (u8)(((i + seed) % 4) << 4 | (2 + (i + seed) % 5));
        b[1] = i == 0 ? 4 : (i == 3 ? last_flag : 0);
        for (u32 j = 2; j < 16; j++) b[j] = (u8)((seed * 37u + i * 11u + j * 5u) * 2654435761u >> 13);
    }
}

/* A reverb register value that varies with off and v (the work-area addresses must not be a regular series: writes of
 * one channel would then be overwritten by the other's a few steps later, and the effect would vanish). */
static u16 g3_rv(u32 off, u32 v) { return (u16)(((off * 0x9E37u) ^ (v * 0x1357u) ^ (off >> 1) * 0x31u) & 0x3FFF); }

static const u32 g3_len1[4] = {150, 333, 111, 290};  /* samples rendered after key on (mid-block stop) */
static const u32 g3_len2[4] = {37, 20, 61, 14};      /* samples rendered after the key off */
static const u32 g3_kon[4] = {0x008F, 0x0556, 0x0C21, 0x03D8}; /* each includes voice 3 + v, the NON voice */
static const u32 g3_koff[4] = {0x4, 0x10, 0x2, 0x8};
static s16 g3_lr[2 * 400];

/* A SPU state that depends on v (0..3): different RAM, registers (volumes, pitch, ADSR, NON, PMON, EON, reverb
 * registers), voices at different points in different phases, an unflushed FIFO of 3 + v halfwords at a different
 * transfer address, a different noise generator position. rev: SPUCNT bit 7 (reverb on) during the scene. */
static void g3_spu_scene(u32 v, int rev) {
    u8 blk[64];
    spu_reset();
    g3_adpcm(blk, v, 3);
    spu_dma_write(0x1000, blk, 64);
    g3_adpcm(blk, v + 5, 1);
    spu_dma_write(0x1100, blk, 64);
    spu_reg_write(0x1AA, (u16)(0xC000 | (rev ? 0x80 : 0) | (9 + v) << 10 | v << 8));
    spu_reg_write(0x180, (u16)(0x3000 + v * 0x111));
    spu_reg_write(0x182, (u16)(0x2800 + v * 0x77));
    spu_reg_write(0x184, (u16)(0x2000 + v * 0x100));
    spu_reg_write(0x186, (u16)(0x1800 + v * 0x40));
    for (u32 off = 0x1C0; off < 0x200; off += 2) spu_reg_write(off, g3_rv(off, v));
    /* the comb taps read a few steps behind the same-reflection writes, so the reverb output is not silent */
    spu_reg_write(0x1D8, (u16)(g3_rv(0x1D4, v) - 3));
    spu_reg_write(0x1DA, (u16)(g3_rv(0x1D6, v) - 3));
    spu_reg_write(0x1DC, (u16)(g3_rv(0x1D4, v) - 5));
    spu_reg_write(0x1DE, (u16)(g3_rv(0x1D6, v) - 5));
    spu_reg_write(0x1E8, (u16)(g3_rv(0x1E4, v) - 3));
    spu_reg_write(0x1EA, (u16)(g3_rv(0x1E6, v) - 3));
    spu_reg_write(0x1EC, (u16)(g3_rv(0x1E4, v) - 7));
    spu_reg_write(0x1EE, (u16)(g3_rv(0x1E6, v) - 7));
    spu_reg_write(0x1FC, (u16)(0x3000 + v));
    spu_reg_write(0x1FE, (u16)(0x2C00 + v));
    spu_reg_write(0x1A2, (u16)(v == 3 ? 0 : 0x6000 + v * 0x200)); /* ESA: work area 0x30000 + v * 0x1000, v = 3: all RAM */
    spu_reg_write(0x198, (u16)(0x0007 | v << 3));    /* EON */
    spu_reg_write(0x194, (u16)(1u << (3 + v)));      /* NON */
    spu_reg_write(0x190, (u16)(0x0A | v << 4));      /* PMON */
    for (u32 n = 0; n < 12; n++) {
        spu_reg_write(n * 16 + 0, (u16)(0x1800 + n * 0x100 + v * 0x31));
        spu_reg_write(n * 16 + 2, (u16)(0x1400 + n * 0x130 + v * 0x17));
        spu_reg_write(n * 16 + 4, (u16)(n % 3 == 1 ? 0x3000 + v * 0x100 : 0x600 + n * 0x230 + v * 0x90));
        spu_reg_write(n * 16 + 6, (u16)(n & 1 ? 0x220 : 0x200));
        spu_reg_write(n * 16 + 8, (u16)((n & 1 ? 0x8000 : 0) | (n % 5 + 2) << 10 | (n % 4 + 3) << 4 | (n % 3 + 10)));
        spu_reg_write(n * 16 + 10, (u16)((n & 1 ? 0x8000 : 0) | (n % 4 + 4) << 8 | (n & 2 ? 0x20 : 0) | (n % 5 + 4)));
    }
    spu_reg_write(0x188, (u16)g3_kon[v]);
    spu_render(g3_lr, g3_len1[v]);
    spu_reg_write(0x18C, (u16)g3_koff[v]);
    spu_render(g3_lr, g3_len2[v]);
    spu_reg_write(0x1A6, (u16)(0x2000 + v * 0x200)); /* manual transfer address, then an unflushed FIFO */
    for (u32 i = 0; i < 3 + v; i++) spu_reg_write(0x1A8, (u16)(0x1111u * (i + 1) + v));
}

static void spu_core_a(void) { g3_spu_scene(0, 0); } /* reverb never stepped: have_esa = 0, history all zero */
static void spu_core_b(void) { g3_spu_scene(1, 1); }
static void spu_rev_a(void) { g3_spu_scene(2, 1); }  /* reverb stepped an odd number of times, in both */
static void spu_rev_b(void) { g3_spu_scene(1, 1); }
/* A has stepped the reverb with ESA 0 (so BufferAddress != 0 tells a seen ESA of 0 from none), B has not stepped it. */
static void spu_rev0_a(void) { g3_spu_scene(3, 1); }
static void spu_rev0_b(void) { g3_spu_scene(1, 0); }

/* Key a fresh voice on and one off, flush the FIFO (manual transfer mode), render, key another voice on, render,
 * then digest the samples, all of SPU RAM, ENDX, ENVX and the sample clock. SPUCNT is rewritten here (noise
 * step/shift, reverb on), so the registers that matter for the continuation are the ones the scene left. */
static u64 spu_cont(void) {
    u64 h = 0;
    spu_reg_write(0x188, 1u << 5);
    spu_reg_write(0x18C, 1u << 2);
    spu_reg_write(0x1AA, 0xE990); /* enable, unmute, reverb, noise step 1 shift 10, FIFO -> RAM: flushes the FIFO */
    spu_reg_write(0x1AA, 0xE980);
    spu_render(g3_lr, 40);
    h = ss_fnv(h, g3_lr, 40 * 4);
    spu_reg_write(0x188, 1u << 9);
    spu_render(g3_lr, 300);
    h = ss_fnv(h, g3_lr, 300 * 4);
    h = ss_fnv(h, spu_ram, SPU_RAM_SIZE);
    for (u32 n = 0; n < 12; n++) {
        u16 e = spu_reg_read(n * 16 + 0xC);
        h = ss_fnv(h, &e, 2);
    }
    u16 endx[2] = {spu_reg_read(0x19C), spu_reg_read(0x19E)};
    h = ss_fnv(h, endx, 4);
    return ss_fnv(h, &spu_samples, 8);
}

/* ---- libspu HLE ---- */

static void g3_hle_scene(u32 v) {
    static Cpu c;
    spu_reset();
    c.r[4] = 0x20000u + v * 0x4008u;
    hle_SpuSetTransferStartAddr(&c);
    c.r[4] = 1u - v;
    hle_SpuSetTransferMode(&c);
    c.r[4] = 0x80012340u + v * 0x80u;
    hle_SpuSetIRQCallback(&c);
    c.r[4] = 1u - v;
    hle_SpuSetReverb(&c);
}
static void hle_a(void) { g3_hle_scene(0); }
static void hle_b(void) { g3_hle_scene(1); }

static u64 hle_cont(void) {
    static Cpu c;
    u64 h = 0;
    for (u32 i = 0; i < SPU_RAM_SIZE; i++) spu_ram[i] = (u8)(i * 131u + 7u);
    for (u32 i = 0; i < 48; i++) mem_w8(0x80010000u + i, (u8)(i * 9u + 3u));
    c.r[4] = 0x80011000u; /* SpuRead and SpuWrite both work at the saved transfer address */
    c.r[5] = 24;
    hle_SpuRead(&c);
    h = ss_fnv(h, &c.r[2], 4);
    for (u32 i = 0; i < 24; i++) {
        u8 b = mem_r8(0x80011000u + i);
        h = ss_fnv(h, &b, 1);
    }
    c.r[4] = 0x80010000u;
    c.r[5] = 48;
    hle_SpuWrite(&c);
    h = ss_fnv(h, &c.r[2], 4);
    h = ss_fnv(h, spu_ram, SPU_RAM_SIZE);
    c.r[4] = 0x80012999u;
    hle_SpuSetIRQCallback(&c); /* returns the previous callback */
    h = ss_fnv(h, &c.r[2], 4);
    c.r[4] = 2; /* neither on nor off: returns the saved state */
    hle_SpuSetReverb(&c);
    h = ss_fnv(h, &c.r[2], 4);
    c.r[4] = 1;
    hle_SpuSetTransferMode(&c);
    return ss_fnv(h, &c.r[2], 4);
}

/* ---- sound.c ---- */

#define G3_HANDLER 0x80070000u
#define G3_TICK_CLASS 0xF2000002u
static u32 g3_ticks;
static u64 g3_hh; /* digest of what the tick handler saw */
static u64 g3_sink_h;

static void g3_handler(Cpu *c) {
    g3_ticks++;
    g3_hh = ss_fnv(g3_hh, &rt_cycles, 8);
    c->r[2] = 0;
}
static void g3_sink(const s16 *lr, u32 n) {
    g3_sink_h = ss_fnv(g3_sink_h, &n, 4);
    g3_sink_h = ss_fnv(g3_sink_h, lr, n * 4u);
}
static void g3_bios(Cpu *c, u32 n, u32 a0, u32 a1, u32 a2, u32 a3) {
    c->r[9] = n;
    c->r[4] = a0;
    c->r[5] = a1;
    c->r[6] = a2;
    c->r[7] = a3;
    rt_bios(c, 0xB0);
}
/* The tick event, opened once (the BIOS event table is group 1's state and is not saved here). */
static void g3_open_event(void) {
    static int done;
    static Cpu c;
    if (done) return;
    done = 1;
    rt_register(G3_HANDLER, g3_handler);
    g3_bios(&c, 0x08, G3_TICK_CLASS, 2, 0x1000, G3_HANDLER);
    g3_bios(&c, 0x0C, c.r[2], 0, 0, 0);
}
static void g3_crit(int on) {
    static Cpu c;
    c.r[4] = on ? 1u : 2u;
    rt_syscall(&c, 0x80012340u, 0x0Cu);
}

/* A: timer 2 running with IRQ, period 240008, two ticks pending (the first frame ran inside a critical section).
 * B: later in time, a different period, no IRQ, stopped, nothing pending. */
static void snd_a(void) {
    spu_reset();
    g3_open_event();
    sound_timer2_set(30000, 0x1000);
    sound_timer2_run(1);
    g3_crit(1);
    sound_frame();
    g3_crit(0);
}
static void snd_b(void) {
    spu_reset();
    g3_open_event();
    while (sound_deliver_pending()) {}
    sound_timer2_set(0x44E8, 0);
    sound_frame();
    sound_frame();
    sound_timer2_run(0);
}
/* A: nothing ever configured (needs a fresh process: t2.configured is 0 only until the first SetRCnt). */
static void snd_unconf_a(void) {
    spu_reset();
    g3_open_event();
}
static void snd_unconf_b(void) { snd_b(); }

static u64 snd_cont(void) {
    u64 h = 0;
    g3_ticks = 0;
    g3_hh = g3_sink_h = 0;
    sound_audio_sink = g3_sink;
    while (sound_deliver_pending()) h = ss_fnv(h, &g3_ticks, 4);
    h = ss_fnv(h, &g3_ticks, 4);
    for (int f = 0; f < 3; f++) {
        sound_frame();
        h = ss_fnv(h, &rt_cycles, 8);
        h = ss_fnv(h, &g3_ticks, 4);
    }
    sound_audio_sink = 0;
    h = ss_fnv(h, &g3_hh, 8);
    return ss_fnv(h, &g3_sink_h, 8);
}

static int g3_case(const char *name) {
    if (!strcmp(name, "spu_core")) {
        ss_roundtrip("spu_core", "SPU ", spu_core_a, spu_core_b, spu_cont);
        return 0;
    }
    if (!strcmp(name, "spu_rev")) {
        ss_roundtrip("spu_rev", "SPU ", spu_rev_a, spu_rev_b, spu_cont);
        return 0;
    }
    if (!strcmp(name, "spu_rev0")) {
        ss_roundtrip("spu_rev0", "SPU ", spu_rev0_a, spu_rev0_b, spu_cont);
        return 0;
    }
    if (!strcmp(name, "spu_hle")) {
        ss_roundtrip("spu_hle", "SPUH", hle_a, hle_b, hle_cont);
        return 0;
    }
    if (!strcmp(name, "sound")) {
        ss_roundtrip("sound", "SND ", snd_a, snd_b, snd_cont);
        return 0;
    }
    if (!strcmp(name, "sound_unconf")) {
        ss_roundtrip("sound_unconf", "SND ", snd_unconf_a, snd_unconf_b, snd_cont);
        return 0;
    }
    if (!strcmp(name, "sound_unconf_start")) { /* t2.configured is saved: after loading the power-on state, StartRCnt(2) must refuse */
        SsBuf a = {0};
        snd_unconf_a();
        ss_save_module("SND ", &a);
        snd_unconf_b();
        load_module_ok("SND ", a.p, a.n);
        sound_timer2_run(1);
        printf("sound_unconf_start=no abort\n");
        return 0;
    }
    return -1;
}
