/* SPU register model and voice path (R4 Track B1): 24 ADPCM voices, 4-point gaussian interpolation,
 * ADSR, voice/main volume, EON reverb send, noise generator (NON), pitch modulation (PMON), ENDX, the transfer
 * registers and the oracle log.
 * Rules: out/ref/soundprocessingunitspu.txt ("the page", psx-spx) and, for the ADPCM filter tables,
 * out/ref/cdromformat.txt "XA-ADPCM" (the SPU page says the shift/filter byte is the same as CD-XA).
 * Tags: [page], [xa], [recall] (not on either page); AMBIGUOUS marks a reading chosen where the
 * page is not clear (listed in the Track B1 report). The reverb unit is spu_reverb.c (Track B2).
 *
 * Register offsets are bytes from 0x1F801C00. Voice n: +0x10*n: 00 VOLL, 02 VOLR, 04 PITCH,
 * 06 SSA, 08 ADSR1, 0A ADSR2, 0C ENVX, 0E LSAX. */
#include <math.h>
#include <stdio.h>

#include "spu.h"

u8 spu_ram[SPU_RAM_SIZE];
u64 spu_samples;

enum { RELEASE, ATTACK, DECAY, SUSTAIN }; /* RELEASE = 0 so the zeroed power-on state is every voice off */

typedef struct Voice {
    int started;
    u32 addr;       /* byte address of the current block */
    s32 buf[31];    /* [0..2] last three samples of the previous block, [3..30] the current block */
    u32 counter;    /* [page] pitch counter: bit 12 up = sample in block, bits 4-11 = gauss index */
    u32 flags;
    u32 endx;
    int phase;
    s32 level;
    u32 actr;
    s32 outx;       /* post-envelope, pre-L/R-volume sample of the current tick: PMON input of the next voice */
} Voice;

static u16 regs[SPU_REG_SIZE / 2];
static Voice vox[24];
static u16 fifo[32];
static u32 fifo_n;
static u32 xfer_addr;
static s32 noise_timer;
static u32 noise_level;

/* Softened voices (spu_soften): host only, so beside vox, which save states hold. */
#define SOFT_K 0.120355f /* a one-pole low-pass at 900 Hz: 1 - exp(-2 pi 900 / 44100) */
void (*spu_key_hook)(u32 voice, u16 pitch, u16 adsr1, u16 adsr2);
static u32 soft;
static float soft_lp[24][2][2]; /* voice, left/right, two poles */

void spu_soften(u32 voice) { soft |= 1u << voice; }

void spu_soften_clear(void) {
    soft = 0;
    memset(soft_lp, 0, sizeof soft_lp);
}

static s32 softened(float *y, s32 x) {
    y[0] += SOFT_K * ((float)x - y[0]);
    y[1] += SOFT_K * (y[0] - y[1]);
    return (s32)lrintf(y[1] + .2f * ((float)x - y[1]));
}

/* [page] 512-entry gaussian table, copied from the page by script (b1_gauss.py). */
static const s16 gauss[512] = {
    -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0001,
    0x0001, 0x0001, 0x0001, 0x0002, 0x0002, 0x0002, 0x0003, 0x0003,
    0x0003, 0x0004, 0x0004, 0x0005, 0x0005, 0x0006, 0x0007, 0x0007,
    0x0008, 0x0009, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E,
    0x000F, 0x0010, 0x0011, 0x0012, 0x0013, 0x0015, 0x0016, 0x0018,
    0x0019, 0x001B, 0x001C, 0x001E, 0x0020, 0x0021, 0x0023, 0x0025,
    0x0027, 0x0029, 0x002C, 0x002E, 0x0030, 0x0033, 0x0035, 0x0038,
    0x003A, 0x003D, 0x0040, 0x0043, 0x0046, 0x0049, 0x004D, 0x0050,
    0x0054, 0x0057, 0x005B, 0x005F, 0x0063, 0x0067, 0x006B, 0x006F,
    0x0074, 0x0078, 0x007D, 0x0082, 0x0087, 0x008C, 0x0091, 0x0096,
    0x009C, 0x00A1, 0x00A7, 0x00AD, 0x00B3, 0x00BA, 0x00C0, 0x00C7,
    0x00CD, 0x00D4, 0x00DB, 0x00E3, 0x00EA, 0x00F2, 0x00FA, 0x0101,
    0x010A, 0x0112, 0x011B, 0x0123, 0x012C, 0x0135, 0x013F, 0x0148,
    0x0152, 0x015C, 0x0166, 0x0171, 0x017B, 0x0186, 0x0191, 0x019C,
    0x01A8, 0x01B4, 0x01C0, 0x01CC, 0x01D9, 0x01E5, 0x01F2, 0x0200,
    0x020D, 0x021B, 0x0229, 0x0237, 0x0246, 0x0255, 0x0264, 0x0273,
    0x0283, 0x0293, 0x02A3, 0x02B4, 0x02C4, 0x02D6, 0x02E7, 0x02F9,
    0x030B, 0x031D, 0x0330, 0x0343, 0x0356, 0x036A, 0x037E, 0x0392,
    0x03A7, 0x03BC, 0x03D1, 0x03E7, 0x03FC, 0x0413, 0x042A, 0x0441,
    0x0458, 0x0470, 0x0488, 0x04A0, 0x04B9, 0x04D2, 0x04EC, 0x0506,
    0x0520, 0x053B, 0x0556, 0x0572, 0x058E, 0x05AA, 0x05C7, 0x05E4,
    0x0601, 0x061F, 0x063E, 0x065C, 0x067C, 0x069B, 0x06BB, 0x06DC,
    0x06FD, 0x071E, 0x0740, 0x0762, 0x0784, 0x07A7, 0x07CB, 0x07EF,
    0x0813, 0x0838, 0x085D, 0x0883, 0x08A9, 0x08D0, 0x08F7, 0x091E,
    0x0946, 0x096F, 0x0998, 0x09C1, 0x09EB, 0x0A16, 0x0A40, 0x0A6C,
    0x0A98, 0x0AC4, 0x0AF1, 0x0B1E, 0x0B4C, 0x0B7A, 0x0BA9, 0x0BD8,
    0x0C07, 0x0C38, 0x0C68, 0x0C99, 0x0CCB, 0x0CFD, 0x0D30, 0x0D63,
    0x0D97, 0x0DCB, 0x0E00, 0x0E35, 0x0E6B, 0x0EA1, 0x0ED7, 0x0F0F,
    0x0F46, 0x0F7F, 0x0FB7, 0x0FF1, 0x102A, 0x1065, 0x109F, 0x10DB,
    0x1116, 0x1153, 0x118F, 0x11CD, 0x120B, 0x1249, 0x1288, 0x12C7,
    0x1307, 0x1347, 0x1388, 0x13C9, 0x140B, 0x144D, 0x1490, 0x14D4,
    0x1517, 0x155C, 0x15A0, 0x15E6, 0x162C, 0x1672, 0x16B9, 0x1700,
    0x1747, 0x1790, 0x17D8, 0x1821, 0x186B, 0x18B5, 0x1900, 0x194B,
    0x1996, 0x19E2, 0x1A2E, 0x1A7B, 0x1AC8, 0x1B16, 0x1B64, 0x1BB3,
    0x1C02, 0x1C51, 0x1CA1, 0x1CF1, 0x1D42, 0x1D93, 0x1DE5, 0x1E37,
    0x1E89, 0x1EDC, 0x1F2F, 0x1F82, 0x1FD6, 0x202A, 0x207F, 0x20D4,
    0x2129, 0x217F, 0x21D5, 0x222C, 0x2282, 0x22DA, 0x2331, 0x2389,
    0x23E1, 0x2439, 0x2492, 0x24EB, 0x2545, 0x259E, 0x25F8, 0x2653,
    0x26AD, 0x2708, 0x2763, 0x27BE, 0x281A, 0x2876, 0x28D2, 0x292E,
    0x298B, 0x29E7, 0x2A44, 0x2AA1, 0x2AFF, 0x2B5C, 0x2BBA, 0x2C18,
    0x2C76, 0x2CD4, 0x2D33, 0x2D91, 0x2DF0, 0x2E4F, 0x2EAE, 0x2F0D,
    0x2F6C, 0x2FCC, 0x302B, 0x308B, 0x30EA, 0x314A, 0x31AA, 0x3209,
    0x3269, 0x32C9, 0x3329, 0x3389, 0x33E9, 0x3449, 0x34A9, 0x3509,
    0x3569, 0x35C9, 0x3629, 0x3689, 0x36E8, 0x3748, 0x37A8, 0x3807,
    0x3867, 0x38C6, 0x3926, 0x3985, 0x39E4, 0x3A43, 0x3AA2, 0x3B00,
    0x3B5F, 0x3BBD, 0x3C1B, 0x3C79, 0x3CD7, 0x3D35, 0x3D92, 0x3DEF,
    0x3E4C, 0x3EA9, 0x3F05, 0x3F62, 0x3FBD, 0x4019, 0x4074, 0x40D0,
    0x412A, 0x4185, 0x41DF, 0x4239, 0x4292, 0x42EB, 0x4344, 0x439C,
    0x43F4, 0x444C, 0x44A3, 0x44FA, 0x4550, 0x45A6, 0x45FC, 0x4651,
    0x46A6, 0x46FA, 0x474E, 0x47A1, 0x47F4, 0x4846, 0x4898, 0x48E9,
    0x493A, 0x498A, 0x49D9, 0x4A29, 0x4A77, 0x4AC5, 0x4B13, 0x4B5F,
    0x4BAC, 0x4BF7, 0x4C42, 0x4C8D, 0x4CD7, 0x4D20, 0x4D68, 0x4DB0,
    0x4DF7, 0x4E3E, 0x4E84, 0x4EC9, 0x4F0E, 0x4F52, 0x4F95, 0x4FD7,
    0x5019, 0x505A, 0x509A, 0x50DA, 0x5118, 0x5156, 0x5194, 0x51D0,
    0x520C, 0x5247, 0x5281, 0x52BA, 0x52F3, 0x532A, 0x5361, 0x5397,
    0x53CC, 0x5401, 0x5434, 0x5467, 0x5499, 0x54CA, 0x54FA, 0x5529,
    0x5558, 0x5585, 0x55B2, 0x55DE, 0x5609, 0x5632, 0x565B, 0x5684,
    0x56AB, 0x56D1, 0x56F6, 0x571B, 0x573E, 0x5761, 0x5782, 0x57A3,
    0x57C3, 0x57E2, 0x57FF, 0x581C, 0x5838, 0x5853, 0x586D, 0x5886,
    0x589E, 0x58B5, 0x58CB, 0x58E0, 0x58F4, 0x5907, 0x5919, 0x592A,
    0x593A, 0x5949, 0x5958, 0x5965, 0x5971, 0x597C, 0x5986, 0x598F,
    0x5997, 0x599E, 0x59A4, 0x59A9, 0x59AD, 0x59B0, 0x59B2, 0x59B3,
};

/* [xa] pos_xa_adpcm_table / neg_xa_adpcm_table for filters 0..4; 5..15: see decode_block */
static const s32 filt0[16] = {0, 60, 115, 98, 122, /* reserved 5..15 */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const s32 filt1[16] = {0, 0, -52, -55, -60, /* reserved 5..15 */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

/* ---- log ------------------------------------------------------------------------------------ */
static FILE *slog;
static char logdir[512];
static u32 dma_count;

int spu_log_open(const char *dir) {
    char path[600];
    spu_log_close();
    if (strlen(dir) > sizeof logdir - 40) return -1;
    strcpy(logdir, dir);
    snprintf(path, sizeof path, "%s/spu.log", dir);
    slog = fopen(path, "wb");
    dma_count = 0;
    return slog ? 0 : -1;
}

void spu_log_close(void) {
    if (!slog) return;
    fprintf(slog, "E %llu\n", (unsigned long long)spu_samples); /* end marker: the oracle's length */
    fclose(slog);
    slog = 0;
}

/* ---- helpers -------------------------------------------------------------------------------- */
static s32 clamp16(s32 x) { return x < -0x8000 ? -0x8000 : (x > 0x7FFF ? 0x7FFF : x); }
static s32 vol15(u32 v) { return (s16)((v & 0x7FFF) << 1); } /* [page] direct volume: bits 0-14 = volume/2 */
static u32 pair(u32 base) { return regs[base / 2] | (u32)regs[base / 2 + 1] << 16; }

void spu_reset(void) {
    memset(regs, 0, sizeof regs);
    memset(vox, 0, sizeof vox);
    for (int i = 0; i < 24; i++) vox[i].phase = RELEASE;
    memset(spu_ram, 0, sizeof spu_ram);
    fifo_n = 0;
    xfer_addr = 0;
    noise_timer = 0;
    noise_level = 0; /* AMBIGUOUS: the page gives no power-on noise level; 0 (the parity bit then feeds in a 1 on the first step) */
    spu_samples = 0;
    spu_soften_clear();
    spu_reverb_reset();
}

/* ---- ADPCM ---------------------------------------------------------------------------------- */
/* [page] 16-byte block: byte 0 = shift (bits 0-3) / filter (bits 4-7), byte 1 = flags, bytes 2..15
 * nibbles (LSBs = 1st sample). [xa] decode_28_nibbles. Shift 13..15 acts as 9 ([xa]; assumed for the SPU
 * too: AMBIGUOUS). The /64 is an arithmetic shift right by 6 (AMBIGUOUS).
 * AMBIGUOUS: the page defines filters 0..4 only and does not say what 5..15 do. Chosen: the filter is the whole
 * high nibble (bits 4-7) and filters 5..15 have zero coefficients (decode as filter 0), as in DuckStation
 * (src/core/spu.cpp: 4-bit filter field, 16-entry tables zero past 4). The game reaches this: in Mint's opening a
 * sequence selects program 8 of a bank with 8 programs (its bound check at 8007f858 is count < program), so the
 * voice starts at an offset read past the program table (docs/learn/14-mint-adpcm-filter.md). */
static void decode_block(const u8 *blk, s32 *old, s32 *older, s32 *out) {
    u32 shift = blk[0] & 0xF, filt = blk[0] >> 4;
    if (shift > 12) shift = 9;
    for (int j = 0; j < 28; j++) {
        u32 b = blk[2 + j / 2];
        s32 t = (j & 1) ? (b >> 4) & 0xF : b & 0xF;
        if (t >= 8) t -= 16;
        s32 s = ((t * 4096) >> shift) + ((*old * filt0[filt] + *older * filt1[filt] + 32) >> 6);
        s = clamp16(s);
        out[j] = s;
        *older = *old;
        *old = s;
    }
}

static void load_block(u32 n, Voice *v) {
    u8 blk[16];
    s32 smp[28], old = v->buf[30], older = v->buf[29];
    if (v->addr < 0x1000) rt_abort("spu: voice %u reads capture-buffer area 0x%05x", n, v->addr);
    for (u32 k = 0; k < 16; k++) blk[k] = spu_ram[(v->addr + k) & (SPU_RAM_SIZE - 1)];
    decode_block(blk, &old, &older, smp);
    v->buf[0] = v->buf[28];
    v->buf[1] = v->buf[29];
    v->buf[2] = v->buf[30];
    for (int j = 0; j < 28; j++) v->buf[3 + j] = smp[j];
    v->flags = blk[1];
    if (blk[1] & 4) regs[n * 8 + 7] = (u16)(v->addr >> 3); /* [page] loop start: current address -> repeat */
}

static void key_on(u32 n) {
    Voice *v = &vox[n];
    u16 ssa = regs[n * 8 + 3];
    v->started = 1;
    v->endx = 0;
    v->addr = (u32)ssa * 8;
    /* [recall] KON also copies the start address into the repeat register; decoder history is cleared. */
    regs[n * 8 + 7] = ssa;
    memset(v->buf, 0, sizeof v->buf);
    v->counter = 0;
    load_block(n, v);
    v->buf[0] = v->buf[1] = v->buf[2] = 0;
    v->phase = ATTACK;
    v->level = 0;
    v->actr = 0;
    soft &= ~(1u << n);
    memset(soft_lp[n], 0, sizeof soft_lp[n]);
    if (spu_key_hook) spu_key_hook(n, regs[n * 8 + 2], regs[n * 8 + 4], regs[n * 8 + 5]);
}

static void key_off(u32 n) {
    Voice *v = &vox[n];
    if (v->phase != RELEASE) {
        v->phase = RELEASE;
        v->actr = 0;
    }
}

/* ---- ADSR ----------------------------------------------------------------------------------- */
static void adsr_tick(u32 n, Voice *v) {
    u32 a1 = regs[n * 8 + 4], a2 = regs[n * 8 + 5];
    int exp, dec, allones;
    s32 shift, step, astep, cinc;
    if (v->phase == ATTACK) {
        exp = a1 >> 15 & 1; dec = 0; shift = a1 >> 10 & 0x1F; step = a1 >> 8 & 3;
        allones = (step | shift << 2) == 0x7F;
    } else if (v->phase == DECAY) {
        exp = 1; dec = 1; shift = a1 >> 4 & 0xF; step = 0;
        allones = shift == 0x1F;
    } else if (v->phase == SUSTAIN) {
        exp = a2 >> 15 & 1; dec = a2 >> 14 & 1; shift = a2 >> 8 & 0x1F; step = a2 >> 6 & 3;
        allones = (step | shift << 2) == 0x7F;
    } else {
        exp = a2 >> 5 & 1; dec = 1; shift = a2 & 0x1F; step = 0;
        allones = shift == 0x1F;
    }
    /* [page] Envelope Operation depending on Shift/Step/Mode/Direction */
    astep = 7 - step;
    if (dec) astep = ~astep;
    astep = astep * (1 << (11 - shift > 0 ? 11 - shift : 0));
    cinc = 0x8000 >> (shift - 11 > 0 ? shift - 11 : 0);
    if (exp && !dec && v->level > 0x6000) {
        if (shift < 10) astep >>= 2;
        else if (shift >= 11) cinc >>= 2;
        else { astep >>= 1; cinc >>= 1; }
    } else if (exp && dec) {
        astep = (astep * v->level) >> 15; /* AMBIGUOUS: page "*AdsrLevel/8000h", taken as SAR 15 */
    }
    if (!allones && cinc < 1) cinc = 1;
    v->actr += (u32)cinc;
    if (v->actr & 0x8000) {
        v->actr = 0; /* AMBIGUOUS: the page never clears the counter; it must be for "1 SHL Max(0,Shift-11)" */
        v->level += astep;
        if (!dec) v->level = v->level < -0x8000 ? -0x8000 : (v->level > 0x7FFF ? 0x7FFF : v->level);
        else if (v->level < 0) v->level = 0;
    }
    if (v->phase == ATTACK && v->level == 0x7FFF) { v->phase = DECAY; v->actr = 0; }
    else if (v->phase == DECAY && v->level <= (s32)((a1 & 0xF) + 1) * 0x800) { v->phase = SUSTAIN; v->actr = 0; }
}

/* ---- noise generator ------------------------------------------------------------------------ */
/* [page] SPU Noise Generator, once per 44.1 kHz tick, shared by all voices; step = 4 + ATTR bits 9-8, shift = ATTR
 * bits 13-10, reload = 20000h SHR shift. Ticked before the voices in spu_render. */
static void noise_tick(void) {
    u32 attr = regs[0x1AA / 2], shift = attr >> 10 & 0xF, step = 4 + (attr >> 8 & 3);
    u32 parity = ((noise_level >> 15) ^ (noise_level >> 12) ^ (noise_level >> 11) ^ (noise_level >> 10) ^ 1) & 1;
    noise_timer -= (s32)step;
    if (noise_timer < 0) {
        noise_level = (noise_level * 2 + parity) & 0xFFFF;
        noise_timer += (s32)(0x20000u >> shift);
        if (noise_timer < 0) noise_timer += (s32)(0x20000u >> shift); /* reload again if still negative */
    }
}

/* ---- one voice, one sample ------------------------------------------------------------------ */
static void voice_sample(u32 n, Voice *v, s32 *l, s32 *r) {
    u32 idx = v->counter >> 12, i = (v->counter >> 4) & 0xFF, step;
    s32 out;
    out = ((gauss[0xFF - i] * v->buf[idx]) >> 15) + ((gauss[0x1FF - i] * v->buf[1 + idx]) >> 15) +
          ((gauss[0x100 + i] * v->buf[2 + idx]) >> 15) + ((gauss[i] * v->buf[3 + idx]) >> 15);
    out = clamp16(out);
    /* [page] NON bit n: the voice's sample is the noise level instead of the ADPCM interpolation output; the block
     * walk below (counter, ENDX, loop/repeat, block loads) is unchanged. AMBIGUOUS: the page does not say where the
     * noise enters the chain; taken as replacing the interpolated sample BEFORE the ADSR envelope and the voice volumes
     * ([recall] other emulators do the same; the page's "ADPCM Sample Rate has no effect on noise" fits). */
    if (pair(0x194) >> n & 1) out = (s16)noise_level;
    out = (out * v->level) >> 15;
    /* AMBIGUOUS: the page's VxOUTX is taken as this value (post-envelope, pre L/R volume), the same as the readable
     * "current ADSR volume x sample" amplitude; the voice n+1 of the same tick reads it, so voices run 0..23 in order. */
    v->outx = out;
    *l = (out * vol15(regs[n * 8])) >> 15;
    *r = (out * vol15(regs[n * 8 + 1])) >> 15;
    adsr_tick(n, v);
    step = regs[n * 8 + 2];
    if (n > 0 && (pair(0x190) >> n & 1)) { /* [page] PMON bit 0 is unused: voice 0 is not modulated */
        s32 factor = vox[n - 1].outx + 0x8000;        /* 0 .. 0xFFFF */
        s32 sx = (s32)(s16)step;                      /* hardware glitch on VxPitch > 7FFFh: sign expand */
        step = (u32)(((s64)sx * factor) >> 15) & 0xFFFFu; /* SAR 15, then kill the sign */
    }
    if (step > 0x3FFF) step = 0x4000;
    v->counter += step;
    if ((v->counter >> 12) >= 28) {
        v->counter -= 28u << 12;
        if (v->flags & 1) {
            v->endx = 1;
            v->addr = ((u32)regs[n * 8 + 7] * 8) & (SPU_RAM_SIZE - 1);
            if (!(v->flags & 2)) { v->phase = RELEASE; v->level = 0; v->actr = 0; }
        } else {
            v->addr = (v->addr + 16) & (SPU_RAM_SIZE - 1);
        }
        load_block(n, v);
    }
}

/* ---- transfers ------------------------------------------------------------------------------ */
void spu_dma_write(u32 addr, const u8 *src, u32 len) {
    if ((u64)addr + len > SPU_RAM_SIZE) rt_abort("spu: dma write of %u bytes at 0x%05x runs past SPU RAM", len, addr);
    if (slog) {
        char path[640];
        FILE *f;
        snprintf(path, sizeof path, "%s/dma_%u.bin", logdir, dma_count);
        f = fopen(path, "wb");
        if (f) {
            fwrite(src, 1, len, f);
            fclose(f);
        }
        fprintf(slog, "D %llu %x %u dma_%u.bin\n", (unsigned long long)spu_samples, addr, len, dma_count);
        dma_count++;
    }
    memcpy(spu_ram + addr, src, len);
}

static void flush_fifo(void) {
    u32 bytes = fifo_n * 2;
    if ((u64)xfer_addr + bytes > SPU_RAM_SIZE)
        rt_abort("spu: manual write of %u bytes at 0x%05x runs past SPU RAM", bytes, xfer_addr);
    for (u32 k = 0; k < fifo_n; k++) {
        spu_ram[xfer_addr++] = (u8)fifo[k];
        spu_ram[xfer_addr++] = (u8)(fifo[k] >> 8);
    }
    fifo_n = 0;
}

static void check_inputs(void) {
    u16 cnt = regs[0x1AA / 2];
    /* [page] ATTR bit 0 = I2SA (CD-ROM) input enable, bit 1 = I2SB (PIO); AVOL 1B0/1B2, BVOL 1B4/1B6.
     * CD audio (bit 0, CD reverb bit 2) is accepted with any volume: libspu sets it up at boot and the runtime has
     * no CD audio source (cd.c refuses Setmode XA/CD-DA), so the CD input is silence in the dry and reverb mixes. */
    if ((cnt & 2) && (regs[0x1B4 / 2] || regs[0x1B6 / 2])) rt_abort("spu: external audio input enabled with nonzero volume");
}

/* ---- registers ------------------------------------------------------------------------------ */
u16 spu_reg_read(u32 off) {
    if ((off & 1) || off >= SPU_REG_SIZE) rt_abort("spu: bad register read offset 0x%x", off);
    if (off < 0x180) {
        if ((off & 0xF) == 0xC) return (u16)vox[off >> 4].level;
        return regs[off / 2];
    }
    if (off == 0x19C || off == 0x19E) {
        u32 lo = off == 0x19C ? 0 : 16, cnt = off == 0x19C ? 16 : 8, bits = 0;
        for (u32 i = 0; i < cnt; i++) bits |= vox[lo + i].endx << i;
        return (u16)bits;
    }
    if (off == 0x1AE) {
        u16 cnt = regs[0x1AA / 2];
        return (u16)((cnt & 0x3F) | ((cnt >> 5 & 1) << 7)); /* [page] bits 5-0 mirror ATTR, bit 7 = ATTR bit 5; busy 0 */
    }
    if (off == 0x1B8 || off == 0x1BA) return (u16)vol15(regs[(off - 0x38) / 2]);
    if (off >= 0x200 && off < 0x260) return (u16)vol15(regs[(((off - 0x200) >> 2) * 0x10 + (off & 2)) / 2]);
    return regs[off / 2];
}

void spu_reg_write(u32 off, u16 val) {
    if ((off & 1) || off >= SPU_REG_SIZE) rt_abort("spu: bad register write offset 0x%x", off);
    if (slog) fprintf(slog, "W %llu %x %x\n", (unsigned long long)spu_samples, off, val);
    if (off < 0x180) {
        u32 n = off >> 4, reg = off & 0xF;
        if ((reg == 0 || reg == 2) && (val & 0x8000))
            rt_abort("spu: voice %u volume sweep (0x%04x at +0x%03x)", n, val, off);
        if (reg == 0xC) vox[n].level = (s16)val; /* [page] ENVX is writable */
        regs[off / 2] = val;
        return;
    }
    if ((off == 0x180 || off == 0x182) && (val & 0x8000))
        rt_abort("spu: main volume sweep (0x%04x at +0x%03x)", val, off);
    if (off >= 0x188 && off <= 0x18E) {
        u32 base = (off == 0x188 || off == 0x18C) ? 0 : 16, cnt = base == 0 ? 16 : 8;
        regs[off / 2] = val;
        for (u32 i = 0; i < cnt; i++)
            if (val >> i & 1) (off < 0x18C ? key_on : key_off)(base + i);
        return;
    }
    if (off == 0x190 || off == 0x192 || off == 0x194 || off == 0x196) { /* PMON / NON: stored, read live per tick */
        regs[off / 2] = val;
        return;
    }
    if (off == 0x19C || off == 0x19E) return; /* [page] ENDX is read-only */
    if (off == 0x1A6) {
        regs[off / 2] = val;
        xfer_addr = (u32)val * 8;
        return;
    }
    if (off == 0x1A8) {
        if (fifo_n >= 32) rt_abort("spu: transfer FIFO overflow (more than 32 halfwords)");
        fifo[fifo_n++] = val;
        regs[off / 2] = val;
        return;
    }
    if (off == 0x1AA) {
        if (val & 0x40) rt_abort("spu: SPU IRQ enable (SPUCNT 0x%04x)", val);
        if ((val >> 4 & 3) == 3) rt_abort("spu: SPU RAM read through the FIFO (SPUCNT 0x%04x)", val);
        regs[off / 2] = val;
        check_inputs();
        if ((val >> 4 & 3) == 1) flush_fifo();
        return;
    }
    if (off == 0x1AC) {
        if (val != 4) rt_abort("spu: RAM_CTRL 0x%04x (only 0x0004 is modelled)", val);
        regs[off / 2] = val;
        return;
    }
    if (off == 0x1AE || off == 0x1B8 || off == 0x1BA || (off >= 0x200 && off < 0x260)) return; /* [page] read-only */
    regs[off / 2] = val;
    if (off >= 0x1B0 && off <= 0x1B6) check_inputs();
}

/* ---- render --------------------------------------------------------------------------------- */
void spu_render(s16 *lr, u32 n) {
    for (u32 s = 0; s < n; s++) {
        u16 cnt = regs[0x1AA / 2];
        s32 dl = 0, dr = 0, sl = 0, sr = 0, wl = 0, wr = 0, ml, mr, ol, orr;
        u32 eon = pair(0x198);
        noise_tick();
        for (u32 v = 0; v < 24; v++) {
            s32 l, r;
            if (!vox[v].started) {
                vox[v].outx = 0; /* a voice that never ran contributes amplitude 0 (factor 1.0) to PMON */
                continue;
            }
            voice_sample(v, &vox[v], &l, &r);
            if (soft >> v & 1) { /* the dry mix only */
                dl += softened(soft_lp[v][0], l);
                dr += softened(soft_lp[v][1], r);
            } else {
                dl += l;
                dr += r;
            }
            if (eon >> v & 1) {
                sl += l;
                sr += r;
            }
        }
        dl = clamp16(dl);
        dr = clamp16(dr);
        sl = clamp16(sl);
        sr = clamp16(sr);
        if (cnt & 0x80) {
            /* Reverb contract: the send mix goes in BEFORE the reverb input volume vLIN/vRIN (0x1FC/0x1FE;
             * spu_reverb_step applies them); the wet signal comes back BEFORE the reverb output volume
             * EVOLL/EVOLR (0x184/0x186), which is applied here. Called only while ATTR bit 7 is set. */
            s32 rl = 0, rr = 0;
            spu_reverb_step(regs, sl, sr, &rl, &rr);
            wl = clamp16(rl);
            wr = clamp16(rr);
        }
        ml = clamp16(dl + ((wl * (s16)regs[0x184 / 2]) >> 15));
        mr = clamp16(dr + ((wr * (s16)regs[0x186 / 2]) >> 15));
        /* AMBIGUOUS: reverb output is added before the main volume (the page is silent on the order) */
        ol = clamp16((ml * vol15(regs[0x180 / 2])) >> 15);
        orr = clamp16((mr * vol15(regs[0x182 / 2])) >> 15);
        if (!((cnt & 0x8000) && (cnt & 0x4000))) ol = orr = 0; /* [page] bit 15 enable, bit 14 unmute (0 = mute) */
        lr[2 * s] = (s16)ol;
        lr[2 * s + 1] = (s16)orr;
        spu_samples++;
    }
}

/* Save state (savestate.h). Saves: SPU RAM, the sample clock (spu_samples), the register file, the 24 voices
 * (no pointers: ADPCM position, history, ADSR, ENDX, outx), the manual-transfer FIFO and its address, the noise
 * generator (timer, level) and, through spu_reverb_ss, the reverb unit's state. Leaves out: slog / logdir (the oracle
 * log is a host file) and dma_count (it only numbers the log's dma_N.bin files). A load refuses a voice counter, FIFO
 * count or transfer address that would index past a voice's buf, fifo or SPU RAM. */
#include "savestate.h"

void spu_core_ss(SsIo *io) {
    SS_ARR(io, spu_ram);
    SS(io, spu_samples);
    SS_ARR(io, regs);
    SS_ARR(io, vox);
    for (int i = 0; i < 24; i++) /* voice_sample reads buf[3 + (counter >> 12)] of 31 */
        ss_refuse(io, vox[i].counter >= (28u << 12), "voice %d counter 0x%x is not below 0x%x", i, vox[i].counter,
                  28u << 12);
    SS_ARR(io, fifo);
    SS(io, fifo_n);
    ss_refuse(io, fifo_n > 32u, "transfer FIFO holds %u halfwords, more than 32", fifo_n);
    SS(io, xfer_addr);
    ss_refuse(io, xfer_addr > SPU_RAM_SIZE, "transfer address 0x%x is past SPU RAM", xfer_addr);
    SS(io, noise_timer);
    SS(io, noise_level);
    spu_reverb_ss(io);
}
