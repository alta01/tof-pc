/* SPU reverb unit (R4 Track B2), from out/ref/soundprocessingunitspu.txt "SPU Reverb Registers / Formula /
 * Notes / Reverb Buffer Resampling". The rules and every choice where the page is unclear are listed at the
 * top of tests/reverb_oracle.py (CHOICE 1..10); this file implements the same reading.
 * Summary: the formula runs on every second call (calls 1,3,5.. after reset) on the 39-tap-FIR-downsampled
 * input; the up-sampled output (zero-stuffing + the same FIR, gain 2) is returned on every call. */
#include <string.h>

#include "spu.h"

#define NTAP 39
static const s16 fir[NTAP] = {
    -0x0001, 0x0000, 0x0002, 0x0000, -0x000A, 0x0000, 0x0023, 0x0000, -0x0067, 0x0000, 0x010A, 0x0000, -0x0268,
    0x0000,  0x0534, 0x0000, -0x0B90, 0x0000, 0x2806, 0x4000, 0x2806, 0x0000, -0x0B90, 0x0000, 0x0534, 0x0000,
    -0x0268, 0x0000, 0x010A, 0x0000, -0x0067, 0x0000, 0x0023, 0x0000, -0x000A, 0x0000, 0x0002, 0x0000, -0x0001,
};

enum {
    R_ESA = 0x1A2, R_DAPF1 = 0x1C0, R_DAPF2 = 0x1C2, R_VIIR = 0x1C4, R_VCOMB1 = 0x1C6, R_VWALL = 0x1CE,
    R_VAPF1 = 0x1D0, R_VAPF2 = 0x1D2, R_MLSAME = 0x1D4, R_MRSAME = 0x1D6, R_DLSAME = 0x1E0, R_DRSAME = 0x1E2,
    R_MLDIFF = 0x1E4, R_MRDIFF = 0x1E6, R_DLDIFF = 0x1F0, R_DRDIFF = 0x1F2, R_MLAPF1 = 0x1F4, R_MLAPF2 = 0x1F8,
    R_VLIN = 0x1FC, R_VRIN = 0x1FE
};

/* left comb address registers COMB1..4 (the right one is +2) */
static const u16 comb_reg[4] = {0x1D8, 0x1DC, 0x1E8, 0x1EC};

static struct {
    u32 n;   /* calls since reset */
    u32 esa; /* last ESA seen, in bytes */
    int have_esa;
    u32 cur;                /* BufferAddress, bytes */
    s32 xl[NTAP], xr[NTAP]; /* input history, newest first */
    s32 zl[NTAP], zr[NTAP]; /* zero-stuffed output history, newest first */
} st;

static s32 sat16(s64 x) { return x < -0x8000 ? -0x8000 : (x > 0x7FFF ? 0x7FFF : (s32)x); }

static s32 firsum(const s32 *h, int shift) {
    s64 a = 0;
    int j;
    for (j = 0; j < NTAP; j++) a += (s64)fir[j] * h[j];
    return sat16(a >> shift);
}

static void push(s32 *h, s32 v) {
    int j;
    for (j = NTAP - 1; j > 0; j--) h[j] = h[j - 1];
    h[0] = v;
}

void spu_reverb_reset(void) { memset(&st, 0, sizeof st); }

typedef struct Ctx {
    const u16 *regs;
    u32 esa, size, cur;
} Ctx;

/* work-area address: BufferAddress + units*8 + extra, wrapped inside ESA..0x80000 */
static u32 waddr(const Ctx *c, s32 units, s32 extra) {
    s64 rel = (s64)(c->cur - c->esa) + (s64)units * 8 + extra;
    rel %= (s64)c->size;
    if (rel < 0) rel += c->size;
    return c->esa + (u32)rel;
}
static s32 rd16(u32 a) { return (s16)(spu_ram[a] | spu_ram[a + 1] << 8); }
static void wr16(u32 a, s32 v) {
    spu_ram[a] = (u8)v;
    spu_ram[a + 1] = (u8)(v >> 8);
}

static void reflect(const Ctx *c, s32 in, u32 m, u32 d, s32 viir, s32 vwall) {
    u32 am = waddr(c, c->regs[m / 2], 0);
    s32 prev = rd16(waddr(c, c->regs[m / 2], -2));
    s64 val = (s64)in + (((s64)rd16(waddr(c, c->regs[d / 2], 0)) * vwall) >> 15) - prev;
    wr16(am, sat16(((val * viir) >> 15) + prev));
}

void spu_reverb_step(const u16 *regs, s32 in_l, s32 in_r, s32 *out_l, s32 *out_r) {
    Ctx c;
    s32 yl = 0, yr = 0, viir = (s16)regs[R_VIIR / 2], vwall = (s16)regs[R_VWALL / 2];
    u32 esa = (u32)regs[R_ESA / 2] * 8;
    int run;
    if (!st.have_esa || st.esa != esa) {
        st.have_esa = 1;
        st.esa = esa;
        st.cur = esa;
    }
    if (viir == -0x8000) rt_abort("spu reverb: vIIR = -8000h (psx-spx 'Bug' paragraph) is not implemented");
    push(st.xl, sat16(in_l));
    push(st.xr, sat16(in_r));
    run = (int)(st.n & 1);
    st.n++;
    if (run) {
        s32 lin, rin, side;
        c.regs = regs;
        c.esa = esa;
        c.size = SPU_RAM_SIZE - esa;
        c.cur = st.cur;
        lin = (s32)(((s64)(s16)regs[R_VLIN / 2] * firsum(st.xl, 15)) >> 15);
        rin = (s32)(((s64)(s16)regs[R_VRIN / 2] * firsum(st.xr, 15)) >> 15);
        reflect(&c, lin, R_MLSAME, R_DLSAME, viir, vwall);
        reflect(&c, rin, R_MRSAME, R_DRSAME, viir, vwall);
        reflect(&c, lin, R_MLDIFF, R_DRDIFF, viir, vwall);
        reflect(&c, rin, R_MRDIFF, R_DLDIFF, viir, vwall);
        for (side = 0; side < 2; side++) {
            s64 o = 0;
            s32 oo;
            int k;
            for (k = 0; k < 4; k++)
                o += ((s64)(s16)regs[(R_VCOMB1 + 2 * k) / 2] * rd16(waddr(&c, regs[(comb_reg[k] + 2 * side) / 2], 0))) >> 15;
            oo = sat16(o);
            for (k = 0; k < 2; k++) {
                u32 mreg = (k ? R_MLAPF2 : R_MLAPF1) + (side ? 2u : 0u);
                s32 v = (s16)regs[(k ? R_VAPF2 : R_VAPF1) / 2];
                s32 m = regs[mreg / 2], d = regs[(k ? R_DAPF2 : R_DAPF1) / 2];
                s32 back = rd16(waddr(&c, m - d, 0));
                oo = sat16(oo - (((s64)v * back) >> 15));
                wr16(waddr(&c, m, 0), oo);
                oo = sat16((((s64)oo * v) >> 15) + rd16(waddr(&c, m - d, 0)));
            }
            if (side) yr = oo; else yl = oo;
        }
        st.cur = (st.cur + 2) & 0x7FFFE;
        if (st.cur < esa) st.cur = esa;
    }
    push(st.zl, yl);
    push(st.zr, yr);
    *out_l = firsum(st.zl, 14);
    *out_r = firsum(st.zr, 14);
}

/* Save state (savestate.h): the reverb unit's whole state, called from spu_core_ss. Saves every field of st: the call
 * counter (its parity picks the calls that run the formula), the last ESA and its seen flag, BufferAddress, and the four
 * 39-tap histories. Nothing is left out: the unit has no host state. */
#include "savestate.h"

void spu_reverb_ss(SsIo *io) {
    SS(io, st.n);
    SS(io, st.esa);
    SS(io, st.have_esa);
    SS(io, st.cur);
    /* waddr keeps an even cur below SPU_RAM_SIZE in range, so rd16/wr16's second byte is in SPU RAM */
    ss_refuse(io, st.cur & 1u, "reverb buffer address 0x%x is odd", st.cur);
    ss_refuse(io, st.cur >= SPU_RAM_SIZE, "reverb buffer address 0x%x is past SPU RAM", st.cur);
    SS_ARR(io, st.xl);
    SS_ARR(io, st.xr);
    SS_ARR(io, st.zl);
    SS_ARR(io, st.zr);
}
