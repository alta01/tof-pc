/* COP0 and GTE (COP2) register state.
 *
 * COP0: only mfc0/mtc0 on Status (r12) and Cause (r13). Anything else (rfe, other registers)
 * aborts. The game uses these only to set the CU2 bit in SR before touching the GTE.
 *
 * GTE: a register file of 32 data + 32 control registers with the write/read behaviour psx-spx
 * ("GTE Registers") states precisely. GTE commands (cop2 with bit 25) are implemented ONE AT A
 * TIME, only when the boot actually reaches them, each exactly per psx-spx ("GTE Commands",
 * "GTE Overview/Flags"); any other command aborts naming it. Any register read whose result is not simply the stored
 * value and that is not implemented here aborts with the register number. */
#include "rtx.h"
#ifndef GTE_VERIFY_HARNESS /* tools/decomp/verify.py links this file alone: no rip, HLE or savestate */
#include "rip.h"
#include "pgxp.h"
#endif

#define OP_COP0 0x10u
#define OP_COP2 0x12u
#define OP_LWC2 0x32u
#define OP_SWC2 0x3Au

static struct {
    u32 sr;
    u32 cause;
} cop0; /* initial SR = 0 is an assumption: the game's own InitGeom ORs CU2 into whatever is there */

static u32 gte_d[32]; /* data registers, stored as written (width handling is in gte_read_d) */
static u32 gte_c[32]; /* control registers */

u32 cpu_cop0_sr(void) { return cop0.sr; }

void rt_cop0(Cpu *c, u32 pc, u32 insn) {
    u32 rs = (insn >> 21) & 31, rt = (insn >> 16) & 31, rd = (insn >> 11) & 31;
    if ((insn >> 26) != OP_COP0 || (insn & (1u << 25)))
        rt_abort("cop0 operation insn 0x%08x at pc 0x%08x is not implemented (rfe/tlb ops)", insn, pc);
    if (rs == 0) { /* MFC0 */
        u32 v;
        if (rd == 12) v = cop0.sr;
        else if (rd == 13) v = cop0.cause;
        else rt_abort("mfc0 of cop0 register %u (insn 0x%08x at pc 0x%08x) is not implemented", rd, insn, pc);
        if (rt) c->r[rt] = v;
    } else if (rs == 4) { /* MTC0 */
        u32 v = c->r[rt];
        if (rd == 12) cop0.sr = v; /* stored whole: read-only/zero bits are not modelled */
        else if (rd == 13) cop0.cause = v & 0x300u; /* psx-spx: only the software interrupt bits 8-9 are writable */
        else rt_abort("mtc0 of cop0 register %u (insn 0x%08x at pc 0x%08x) is not implemented", rd, insn, pc);
    } else {
        rt_abort("cop0 insn 0x%08x at pc 0x%08x: rs=%u is not implemented", insn, pc, rs);
    }
}

/* ---- GTE data registers (psx-spx "GTE Registers", data 0..31) ---- */

static u32 lzcr_of(u32 v) {
    /* LZCR: number of leading bits equal to the sign bit of LZCS (32 for 0 and -1). */
    u32 bit = v >> 31, n = 0;
    while (n < 32 && ((v >> (31 - n)) & 1) == bit) n++;
    return n;
}

/* ORGB (and IRGB, which reads the same): IR1..3 / 80h, each saturated to 0..1Fh, packed 5:5:5; no FLAG bits
 * (psx-spx "cop2r29 - ORGB"). Read by the 15-bit colour fades 80048fb0, 800490cc and 80049200, kinds 1..5 of
 * the handler table at 80094c24. */
static u32 orgb(void) {
    u32 v = 0;
    for (int i = 0; i < 3; i++) {
        s32 ir = (s16)gte_d[9 + i];
        u32 x = ir < 0 ? 0u : (u32)ir >> 7;
        v |= (x > 0x1Fu ? 0x1Fu : x) << (5 * i);
    }
    return v;
}

static u32 gte_read_d(u32 r, u32 pc, u32 insn) {
    switch (r) {
    case 1: case 3: case 5:       /* VZ0..2 */
    case 8: case 9: case 10: case 11: /* IR0..3: signed 16-bit, read sign-extended */
        return (u32)(s32)(s16)gte_d[r];
    case 7:                       /* OTZ */
    case 16: case 17: case 18: case 19: /* SZ0..3: unsigned 16-bit, read zero-extended */
        return gte_d[r] & 0xFFFFu;
    case 15:                      /* SXYP reads back SXY2 */
        return gte_d[14];
    case 31:                      /* LZCR computed from LZCS */
        return lzcr_of(gte_d[30]);
    case 28: case 29:             /* IRGB, ORGB */
        return orgb();
    case 23:
        rt_abort("GTE data register %u read (insn 0x%08x at pc 0x%08x): prohibited, not implemented", r, insn, pc);
        return 0;
    default:                      /* 32-bit plain: VXYn, RGBC, SXY0-2, RGB0-2, MAC0-3, LZCS */
        return gte_d[r];
    }
}

static void gte_write_d(u32 r, u32 v, u32 pc, u32 insn) {
    switch (r) {
    case 15: /* SXYP: writing pushes the SXY FIFO: SXY0 <- SXY1 <- SXY2 <- value */
        gte_d[12] = gte_d[13];
        gte_d[13] = gte_d[14];
        gte_d[14] = v;
        break;
    case 28: /* IRGB: IR1..3 = (5-bit R/G/B fields) * 0x80 */
        gte_d[9] = (v & 0x1Fu) * 0x80u;
        gte_d[10] = ((v >> 5) & 0x1Fu) * 0x80u;
        gte_d[11] = ((v >> 10) & 0x1Fu) * 0x80u;
        gte_d[28] = v & 0x7FFFu;
        break;
    case 23: case 29: case 31:
        rt_abort("GTE data register %u written (insn 0x%08x at pc 0x%08x): read-only/prohibited, "
                 "not implemented", r, insn, pc);
        break;
    default:
        gte_d[r] = v;
        break;
    }
}

/* ---- GTE control registers (psx-spx, control 0..31) ---- */

static u32 gte_read_c(u32 r, u32 pc, u32 insn) {
    switch (r) {
    case 4: case 12: case 20:     /* R33, L33, B33: signed 16-bit */
    case 26:                      /* H: unsigned 16-bit but read back sign-extended (hardware quirk) */
    case 27: case 29: case 30:    /* DQA, ZSF3, ZSF4: signed 16-bit */
        return (u32)(s32)(s16)gte_c[r];
    case 31: /* FLAG: bit 31 reads as the OR of bits 30..23 and 18..13 (psx-spx "GTE Control Registers") */
        return (gte_c[31] & 0x7FFFF000u) | ((gte_c[31] & 0x7F87E000u) ? 0x80000000u : 0u);
    default:                      /* 32-bit plain, and the packed 16-bit pairs (RT/LLM/LCM words) */
        return gte_c[r];
    }
}

static void gte_write_c(u32 r, u32 v) {
    gte_c[r] = r == 31 ? (v & 0x7FFFF000u) : v; /* FLAG: bits 0-11 are not writable; bit 31 is derived */
}

/* ---- GTE commands (psx-spx "GTE Commands"): helpers ---- */
#define GTE_MAC0 24
#define GTE_IR0 8
#define FLAG gte_c[31]

/* MACi (i = 1..3) accumulate in 44 bits signed; psx-spx sets flag bit 31-i (positive) or 28-i
 * (negative) on overflow. None of the implemented commands can reach that (SQR, GPF and OP
 * products stay below 2^33; MVMVA refuses a partial sum outside the range itself), so an
 * out-of-range value here is refused instead of being given an unverified flag/wrap behaviour.
 * The stored register is the value >> (sf*12), truncated to 32 bits. */
static void gte_mac(int i, s64 v, int sf) {
    if (v > 0x7FFFFFFFFFFLL || v < -0x80000000000LL)
        rt_abort("GTE MAC%d value out of the 44-bit range: overflow flags not modelled", i);
    gte_d[GTE_MAC0 + i] = (u32)(s32)(v >> (sf ? 12 : 0));
}

/* IRi (i = 1..3) = MACi saturated to -8000h..7FFFh, or 0..7FFFh when lm = 1; saturation sets
 * flag bit 25-i (IR1 bit 24, IR2 bit 23, IR3 bit 22). */
static void gte_ir(int i, int lm) {
    s32 m = (s32)gte_d[GTE_MAC0 + i];
    s32 lo = lm ? 0 : -0x8000;
    if (m > 0x7FFF) { m = 0x7FFF; FLAG |= 1u << (25 - i); }
    else if (m < lo) { m = lo; FLAG |= 1u << (25 - i); }
    gte_d[GTE_IR0 + i] = (u32)m;
}

static s32 gte_irv(int i) { return (s16)gte_d[GTE_IR0 + i]; }

/* SQR (cmd 28h, 5 cycles): MAC1..3 = IR1..3 squared >> (sf*12); IR1..3 = MAC1..3 (lm applies).
 * FLAG is cleared first. Reached from Square0 (8008afbc: insn 0x4aa00428, sf=0, lm=1). */
static void gte_sqr(u32 insn) {
    int sf = (insn >> 19) & 1, lm = (insn >> 10) & 1;
    FLAG = 0;
    for (int i = 1; i <= 3; i++) {
        gte_mac(i, (s64)gte_irv(i) * gte_irv(i), sf);
        gte_ir(i, lm);
    }
}

/* Colour FIFO push: RGB0 <- RGB1 <- RGB2 <- (CODE, B, G, R) with R/G/B = MAC1..3 >> 4 saturated to
 * 00h..FFh; saturation sets flag bits 21 (R), 20 (G), 19 (B). CODE = RGBC bits 24-31. */
static void gte_color_push(void) {
    u32 px = gte_d[6] & 0xFF000000u;
    gte_d[20] = gte_d[21];
    gte_d[21] = gte_d[22];
    for (int i = 1; i <= 3; i++) {
        s32 v = (s32)gte_d[GTE_MAC0 + i] >> 4;
        if (v < 0) { v = 0; FLAG |= 1u << (22 - i); }
        else if (v > 0xFF) { v = 0xFF; FLAG |= 1u << (22 - i); }
        px |= (u32)v << (8 * (i - 1));
    }
    gte_d[22] = px;
}

/* GPF (cmd 3Dh, 5 cycles): MAC1..3 = IR1..3 * IR0 >> (sf*12); IR1..3 = MAC1..3 (lm applies);
 * then a colour FIFO push. FLAG is cleared first. Reached from 8008b058 (insn 0x4b90003d:
 * sf=0, lm=0). */
static void gte_gpf(u32 insn) {
    int sf = (insn >> 19) & 1, lm = (insn >> 10) & 1;
    FLAG = 0;
    for (int i = 1; i <= 3; i++) {
        gte_mac(i, (s64)gte_irv(i) * gte_irv(0), sf);
        gte_ir(i, lm);
    }
    gte_color_push();
}

/* GPL (cmd 3Eh, 5 cycles), general purpose interpolation with base: MAC1..3 = (MAC1..3 << (sf*12) +
 * IR1..3 * IR0) >> (sf*12), each from the MAC value already in the register (a signed 32-bit word);
 * IR1..3 = MAC1..3 (lm applies); then a colour FIFO push. FLAG is cleared first (psx-spx "GTE General
 * Purpose Calculation Commands"). The sum goes through gte_mac's 44-bit check: MAC << 12 alone stays
 * inside it (|MAC| <= 2^31, so 2^43), and only a sum past it is refused. Reached from 8008b264 (insn
 * 0x4ba8003e: sf=1, lm=0) at the start of the Gorotan fight (session 20261215-230420, frame 503282)
 * and when warping into map 0x10a (OPEN-ITEMS 2026-12-07). */
static void gte_gpl(u32 insn) {
    int sf = (insn >> 19) & 1, lm = (insn >> 10) & 1;
    FLAG = 0;
    for (int i = 1; i <= 3; i++) {
        s64 base = (s64)(s32)gte_d[GTE_MAC0 + i] * (sf ? 0x1000 : 1);
        gte_mac(i, base + (s64)gte_irv(i) * gte_irv(0), sf);
        gte_ir(i, lm);
    }
    gte_color_push();
}

/* OP (cmd 0Ch, 6 cycles), the cross product of IR with the rotation matrix diagonal
 * D1 = R11, D2 = R22, D3 = R33 (control registers 0 low half, 2 low half, 4 low half):
 *   MAC1 = (IR3*D2 - IR2*D3), MAC2 = (IR1*D3 - IR3*D1), MAC3 = (IR2*D1 - IR1*D2), each >> (sf*12);
 *   IR1..3 = MAC1..3 (lm applies). FLAG is cleared first. Reached from 8008bb94 (insn 0x4b78000c:
 *   sf=1, lm=0). Each sum is at most 2^32 in magnitude, so the 44-bit check cannot fire. */
static void gte_op(u32 insn) {
    int sf = (insn >> 19) & 1, lm = (insn >> 10) & 1;
    s64 d1 = (s16)gte_c[0], d2 = (s16)gte_c[2], d3 = (s16)gte_c[4];
    s64 i1 = gte_irv(1), i2 = gte_irv(2), i3 = gte_irv(3);
    FLAG = 0;
    gte_mac(1, i3 * d2 - i2 * d3, sf);
    gte_mac(2, i1 * d3 - i3 * d1, sf);
    gte_mac(3, i2 * d1 - i1 * d2, sf);
    for (int i = 1; i <= 3; i++) gte_ir(i, lm);
}

/* MAC1..3 = (T*1000h + M*V) >> (sf*12) for the matrix whose first control register is `base`
 * (cell (r,c) is the signed half (3r+c)&1 of control register base + (3r+c)/2). The sum is
 * accumulated T, then cells 1..3 in turn, with the 44-bit range checked after every addition
 * (psx-spx "GTE Overview/MAC"): a partial sum outside the range is refused rather than guessed
 * (what the wrapped accumulator then yields is not specified). Shared by MVMVA, RTPS, RTPT. */
static void gte_mulmat(u32 base, const s64 t[3], const s64 vec[3], int sf, u32 insn, u32 pc) {
    for (int r = 0; r < 3; r++) {
        s64 acc = t[r] * 0x1000;
        for (int col = 0; col < 3; col++) {
            u32 k = (u32)(3 * r + col);
            s64 m = (s16)(gte_c[base + k / 2] >> (16 * (k & 1)));
            acc += m * vec[col];
            if (acc > 0x7FFFFFFFFFFLL || acc < -0x80000000000LL)
                rt_abort("GTE insn 0x%08x at pc 0x%08x: partial sum leaves the 44-bit range "
                         "(wrap behaviour not modelled)", insn, pc);
        }
        gte_mac(r + 1, acc, sf);
    }
}

/* MVMVA (cmd 12h, 8 cycles): MAC = (T*1000h + M*V) >> (sf*12), IR = MAC (lm applies), where
 *   mx (bits 18-17): 0 rotation matrix (ctrl 0-4), 1 light matrix (ctrl 8-12), 2 colour (16-20),
 *                    3 is a garbage matrix: refused;
 *   v  (bits 16-15): 0..2 = V0..V2 (data 0/1, 2/3, 4/5: x,y in the low/high half of the even
 *                    register, z in the odd one), 3 = (IR1, IR2, IR3);
 *   cv (bits 14-13): 0 TR (ctrl 5-7), 1 BK (ctrl 13-15), 3 none (zero), 2 = FC: refused (psx-spx:
 *                    the far colour vector triggers a hardware bug whose result is not modelled).
 * Matrix cell (row r, col c) is the signed half (3r+c)&1 of control register base + (3r+c)/2.
 * The sum is accumulated T, then row cell 1..3 in turn, with the 44-bit range checked after every
 * addition (psx-spx "GTE Overview/MAC"): a partial sum outside the range is refused rather than
 * guessed (what the wrapped accumulator then yields is not specified). FLAG is cleared first.
 * Reached from 8008b6e8 (insn 0x4a486012: sf=1, mx=0, v=0, cv=3, lm=0). */
static void gte_mvmva(u32 insn, u32 pc) {
    int sf = (insn >> 19) & 1, lm = (insn >> 10) & 1;
    u32 mx = (insn >> 17) & 3, v = (insn >> 15) & 3, cv = (insn >> 13) & 3;
    s64 vec[3], t[3] = {0, 0, 0};
    if (mx == 3) rt_abort("MVMVA with mx=3 (garbage matrix), insn 0x%08x at pc 0x%08x: not modelled", insn, pc);
    if (cv == 2) rt_abort("MVMVA with cv=2 (far colour bug), insn 0x%08x at pc 0x%08x: not modelled", insn, pc);
    if (v == 3) {
        for (int i = 0; i < 3; i++) vec[i] = gte_irv(i + 1);
    } else {
        vec[0] = (s16)gte_d[2 * v];
        vec[1] = (s16)(gte_d[2 * v] >> 16);
        vec[2] = (s16)gte_d[2 * v + 1];
    }
    if (cv == 0) for (int i = 0; i < 3; i++) t[i] = (s32)gte_c[5 + i];
    if (cv == 1) for (int i = 0; i < 3; i++) t[i] = (s32)gte_c[13 + i];
    FLAG = 0;
    gte_mulmat(mx == 0 ? 0u : mx == 1 ? 8u : 16u, t, vec, sf, insn, pc);
    for (int i = 1; i <= 3; i++) gte_ir(i, lm);
}

/* NCCS (cmd 1Bh, 17 cycles), normal colour colour, single vector (psx-spx "GTE Lighting Commands"):
 *   IR = MAC = (LLM * V0) >> (sf*12)              light matrix, ctrl 8-12, no translation;
 *   IR = MAC = (BK * 1000h + LCM * IR) >> (sf*12) colour matrix ctrl 16-20, background colour ctrl 13-15;
 *   MAC1..3 = ((R, G, B) * IR1..3 << 4) >> (sf*12)  R, G, B the unsigned bytes 0..2 of RGBC (data 6);
 *   IR1..3 = MAC1..3; colour FIFO push.
 * lm applies to every IR saturation. FLAG is cleared first. The two matrix products go through
 * gte_mulmat (44-bit partial sums refused, as for MVMVA); the colour product is at most
 * 255 * 7FFFh << 4, inside the range. Reached from 80038600 (insn 0x4b08041b: sf=1, lm=1) when warping
 * into maps 0x0e4, 0x105, 0x106, 0x10c and 0x10d (OPEN-ITEMS 2026-12-07). */
static void gte_nccs(u32 insn, u32 pc) {
    int sf = (insn >> 19) & 1, lm = (insn >> 10) & 1;
    s64 vec[3], none[3] = {0, 0, 0}, bk[3];
    vec[0] = (s16)gte_d[0];
    vec[1] = (s16)(gte_d[0] >> 16);
    vec[2] = (s16)gte_d[1];
    FLAG = 0;
    gte_mulmat(8u, none, vec, sf, insn, pc);
    for (int i = 1; i <= 3; i++) gte_ir(i, lm);
    for (int i = 0; i < 3; i++) {
        vec[i] = gte_irv(i + 1);
        bk[i] = (s32)gte_c[13 + i];
    }
    gte_mulmat(16u, bk, vec, sf, insn, pc);
    for (int i = 1; i <= 3; i++) gte_ir(i, lm);
    for (int i = 1; i <= 3; i++) {
        s64 col = (gte_d[6] >> (8 * (i - 1))) & 0xFFu;
        gte_mac(i, (col * gte_irv(i)) * 16, sf);
        gte_ir(i, lm);
    }
    gte_color_push();
}

/* ---- Perspective transformation and Z averaging ---- */

static const u8 unr_table[0x101] = { /* psx-spx "GTE Division Inaccuracy": unr_table[000h..100h] */
    0xFF,0xFD,0xFB,0xF9,0xF7,0xF5,0xF3,0xF1,0xEF,0xEE,0xEC,0xEA,0xE8,0xE6,0xE4,0xE3,
    0xE1,0xDF,0xDD,0xDC,0xDA,0xD8,0xD6,0xD5,0xD3,0xD1,0xD0,0xCE,0xCD,0xCB,0xC9,0xC8,
    0xC6,0xC5,0xC3,0xC1,0xC0,0xBE,0xBD,0xBB,0xBA,0xB8,0xB7,0xB5,0xB4,0xB2,0xB1,0xB0,
    0xAE,0xAD,0xAB,0xAA,0xA9,0xA7,0xA6,0xA4,0xA3,0xA2,0xA0,0x9F,0x9E,0x9C,0x9B,0x9A,
    0x99,0x97,0x96,0x95,0x94,0x92,0x91,0x90,0x8F,0x8D,0x8C,0x8B,0x8A,0x89,0x87,0x86,
    0x85,0x84,0x83,0x82,0x81,0x7F,0x7E,0x7D,0x7C,0x7B,0x7A,0x79,0x78,0x77,0x75,0x74,
    0x73,0x72,0x71,0x70,0x6F,0x6E,0x6D,0x6C,0x6B,0x6A,0x69,0x68,0x67,0x66,0x65,0x64,
    0x63,0x62,0x61,0x60,0x5F,0x5E,0x5D,0x5D,0x5C,0x5B,0x5A,0x59,0x58,0x57,0x56,0x55,
    0x54,0x53,0x53,0x52,0x51,0x50,0x4F,0x4E,0x4D,0x4D,0x4C,0x4B,0x4A,0x49,0x48,0x48,
    0x47,0x46,0x45,0x44,0x43,0x43,0x42,0x41,0x40,0x3F,0x3F,0x3E,0x3D,0x3C,0x3C,0x3B,
    0x3A,0x39,0x39,0x38,0x37,0x36,0x36,0x35,0x34,0x33,0x33,0x32,0x31,0x31,0x30,0x2F,
    0x2E,0x2E,0x2D,0x2C,0x2C,0x2B,0x2A,0x2A,0x29,0x28,0x28,0x27,0x26,0x26,0x25,0x24,
    0x24,0x23,0x22,0x22,0x21,0x20,0x20,0x1F,0x1E,0x1E,0x1D,0x1D,0x1C,0x1B,0x1B,0x1A,
    0x19,0x19,0x18,0x18,0x17,0x16,0x16,0x15,0x15,0x14,0x14,0x13,0x12,0x12,0x11,0x11,
    0x10,0x0F,0x0F,0x0E,0x0E,0x0D,0x0D,0x0C,0x0C,0x0B,0x0A,0x0A,0x09,0x09,0x08,0x08,
    0x07,0x07,0x06,0x06,0x05,0x05,0x04,0x04,0x03,0x03,0x02,0x02,0x01,0x01,0x00,0x00,
    0x00 };

/* MAC0 stores the low 32 bits, with signed overflow flags from the wide result.
 * SX/SY, IR0 and OTZ use the wide intermediate before truncation (see PLAN-R4b).
 * Conversion to unsigned is defined modulo 2^32, including negative values. */
static void gte_mac0(s64 v, u32 pc, u32 insn) {
    (void)pc; (void)insn;
    if (v > 0x7FFFFFFFLL) FLAG |= 1u << 16;
    if (v < -0x80000000LL) FLAG |= 1u << 15;
    gte_d[GTE_MAC0] = (u32)v;
}

/* psx-spx "GTE Division Inaccuracy (for RTPS/RTPT commands)": the hardware UNR division
 * n = min(1FFFFh, ((H<<z)*d' + 8000h) >> 16), or 1FFFFh with FLAG bit 17 when H >= SZ3*2
 * (which includes SZ3 = 0). h and sz3 are the unsigned 16-bit register values. */
static u32 gte_unr_div(u32 h, u32 sz3) {
    if (h >= sz3 * 2u) { FLAG |= 1u << 17; return 0x1FFFFu; }
    u32 z = 0;
    while (z < 16 && !((sz3 >> (15 - z)) & 1)) z++; /* leading zeroes of the 16-bit SZ3 */
    u64 n = (u64)h << z, d = (u64)sz3 << z;
    u64 u = unr_table[(d - 0x7FC0u) >> 7] + 0x101u;
    d = (0x2000080u - d * u) >> 8;
    d = (0x0000080u + d * u) >> 8;
    n = (n * d + 0x8000u) >> 16;
    return n > 0x1FFFFu ? 0x1FFFFu : (u32)n;
}

static void gte_sxy_push(s32 sx, s32 sy) { /* SX/SY saturated to -400h..3FFh: FLAG bit 14 / 13 */
    if (sx > 0x3FF) { sx = 0x3FF; FLAG |= 1u << 14; } else if (sx < -0x400) { sx = -0x400; FLAG |= 1u << 14; }
    if (sy > 0x3FF) { sy = 0x3FF; FLAG |= 1u << 13; } else if (sy < -0x400) { sy = -0x400; FLAG |= 1u << 13; }
    gte_write_d(15, ((u32)sy << 16) | ((u32)sx & 0xFFFFu), 0, 0); /* SXYP write = SXY FIFO push */
}

/* One RTPS pass on vertex V<v> (psx-spx "GTE Coordinate Calculation Commands", RTPS/RTPT):
 *   MAC1..3 = (TR*1000h + RT*V) >> (sf*12); IR1..3 = MAC (lm applies) except that FLAG bit 22
 *   (IR3) is checked as if lm = 0, on MAC3 >> 12 when sf = 0 (the spec's IR3 quirk);
 *   SZ FIFO push of MAC3 >> ((1-sf)*12) saturated to 0..FFFFh (FLAG bit 18);
 *   n = UNR division of H by SZ3; MAC0 = n*IR1+OFX, SX2 = MAC0>>16; MAC0 = n*IR2+OFY, SY2 = MAC0>>16;
 *   MAC0 = n*DQA+DQB, IR0 = MAC0>>12 saturated to 0..1000h (FLAG bit 12).
 * ">>" is an arithmetic shift (floor): psx-spx writes "MAC0/10000h" for the screen coordinates
 * and "SAR" elsewhere; the hardware shifts. FLAG is not cleared here (the caller does). */
static void gte_rtp(u32 v, int sf, int lm, int last, u32 pc, u32 insn) {
    s64 vec[3], t[3];
    vec[0] = (s16)gte_d[2 * v];
    vec[1] = (s16)(gte_d[2 * v] >> 16);
    vec[2] = (s16)gte_d[2 * v + 1];
    for (int i = 0; i < 3; i++) t[i] = (s32)gte_c[5 + i];
    gte_mulmat(0, t, vec, sf, insn, pc);
    gte_ir(1, lm);
    gte_ir(2, lm);
    {
        s32 m3 = (s32)gte_d[GTE_MAC0 + 3], chk = sf ? m3 : (m3 >> 12);
        if (chk > 0x7FFF || chk < -0x8000) FLAG |= 1u << 22;
        { /* stored IR3: clamp MAC3 per lm, without touching FLAG */
            s32 lo3 = lm ? 0 : -0x8000, s = m3 > 0x7FFF ? 0x7FFF : m3 < lo3 ? lo3 : m3;
            gte_d[GTE_IR0 + 3] = (u32)s;
        }
        {
            s64 z = sf ? m3 : (m3 >> 12); /* SZ3 = MAC3 SAR ((1-sf)*12) */
            if (z > 0xFFFF) { z = 0xFFFF; FLAG |= 1u << 18; }
            else if (z < 0) { z = 0; FLAG |= 1u << 18; }
            gte_d[16] = gte_d[17];
            gte_d[17] = gte_d[18];
            gte_d[18] = gte_d[19];
            gte_d[19] = (u32)z;
        }
    }
    {
        u32 n = gte_unr_div(gte_c[26] & 0xFFFFu, gte_d[19]);
        s64 mx, my;
        mx = (s64)n * gte_irv(1);
#ifndef GTE_VERIFY_HARNESS
        if (rt_wide) mx = mx * 3 / 4;
#endif
        mx += (s32)gte_c[24];
        gte_mac0(mx, pc, insn);
        my = (s64)n * gte_irv(2) + (s32)gte_c[25];
        gte_mac0(my, pc, insn);
        gte_sxy_push((s32)(mx >> 16), (s32)(my >> 16));
#ifndef GTE_VERIFY_HARNESS
        if (rip_on) rip_gte((s32)vec[0], (s32)vec[1], (s32)vec[2], gte_c, sf, gte_d[14], gte_d[19]);
        if (pgxp_on) pgxp_rtp(vec, gte_c, sf, lm, gte_d[14], gte_d[19]); /* display-only shadow (pgxp.h) */
#endif
        if (last) { /* RTPT depth cueing uses V2 only; screen flags accumulate for all three. */
            s64 m0 = (s64)n * (s16)gte_c[27] + (s32)gte_c[28];
            s32 ir0;
            gte_mac0(m0, pc, insn);
            ir0 = (s32)(m0 >> 12);
            if (ir0 > 0x1000) { ir0 = 0x1000; FLAG |= 1u << 12; }
            else if (ir0 < 0) { ir0 = 0; FLAG |= 1u << 12; }
            gte_d[GTE_IR0] = (u32)ir0;
        }
    }
}

/* RTPS (cmd 01h, 15 cycles) on V0; RTPT (cmd 30h, 23 cycles) repeats it on V0, V1, V2, FLAG being
 * cleared once at the start. Reached from 8006a74c (RTPT, insn 0x4a280030: sf=1, lm=0) and
 * 8006a7b0 (RTPS). */
static void gte_rtps(u32 insn, u32 pc) {
    FLAG = 0;
    gte_rtp(0, (insn >> 19) & 1, (insn >> 10) & 1, 1, pc, insn);
}
static void gte_rtpt(u32 insn, u32 pc) {
    FLAG = 0;
    for (u32 v = 0; v < 3; v++) gte_rtp(v, (insn >> 19) & 1, (insn >> 10) & 1, v == 2, pc, insn);
}

/* OTZ = MAC0 >> 12 saturated to 0..FFFFh (FLAG bit 18). */
static void gte_otz(s64 mac0, u32 pc, u32 insn) {
    s32 o;
    gte_mac0(mac0, pc, insn);
    o = (s32)(mac0 >> 12);
    if (o > 0xFFFF) { o = 0xFFFF; FLAG |= 1u << 18; }
    else if (o < 0) { o = 0; FLAG |= 1u << 18; }
    gte_d[7] = (u32)o;
}

/* AVSZ3 (cmd 2Dh, 5 cycles): MAC0 = ZSF3*(SZ1+SZ2+SZ3), OTZ = MAC0 >> 12. Reached from 8006a790. */
static void gte_avsz3(u32 insn, u32 pc) {
    FLAG = 0;
    gte_otz((s64)(s16)gte_c[29] * (gte_d[17] + gte_d[18] + gte_d[19]), pc, insn);
}

/* AVSZ4 (cmd 2Eh, 6 cycles): MAC0 = ZSF4*(SZ0+SZ1+SZ2+SZ3), OTZ = MAC0 >> 12 (psx-spx "GTE
 * Coordinate Calculation Commands", AVSZ3/AVSZ4; ZSF4 = control 30, signed 16 bit; SZn unsigned
 * 16 bit). Reached from 8001211c (insn 0x4b68002e), the quad polygon-list builder at 80011f90. */
static void gte_avsz4(u32 insn, u32 pc) {
    FLAG = 0;
    gte_otz((s64)(s16)gte_c[30] * ((gte_d[16] & 0xFFFFu) + (gte_d[17] & 0xFFFFu) + (gte_d[18] & 0xFFFFu) +
                                   (gte_d[19] & 0xFFFFu)), pc, insn);
}

/* NCLIP (cmd 06h, 8 cycles): MAC0 = SX0*SY1 + SX1*SY2 + SX2*SY0 - SX0*SY2 - SX1*SY0 - SX2*SY1
 * (psx-spx "GTE Coordinate Calculation Commands", NCLIP). SXn/SYn are the signed halves of SXY0..2
 * (data 12..14). FLAG is cleared first; MAC0 wraps with overflow flags 16/15.
 * Reached from 80011ecc (insn 0x4b400006), the polygon-list builder at 80011e0c. */
static void gte_nclip(u32 insn, u32 pc) {
    s64 sx[3], sy[3];
    for (int i = 0; i < 3; i++) {
        sx[i] = (s16)gte_d[12 + i];
        sy[i] = (s16)(gte_d[12 + i] >> 16);
    }
    FLAG = 0;
    gte_mac0(sx[0] * sy[1] + sx[1] * sy[2] + sx[2] * sy[0] - sx[0] * sy[2] - sx[1] * sy[0] - sx[2] * sy[1], pc, insn);
}

void rt_cop2(Cpu *c, u32 pc, u32 insn) {
    u32 op = insn >> 26, rs = (insn >> 21) & 31, rt = (insn >> 16) & 31, rd = (insn >> 11) & 31;
    if (op == OP_LWC2 || op == OP_SWC2) {
        u32 addr = c->r[rs] + (u32)(s32)(s16)(insn & 0xFFFFu);
        if (op == OP_LWC2) gte_write_d(rt, mem_r32(addr), pc, insn);
        else mem_w32(addr, gte_read_d(rt, pc, insn));
        return;
    }
    if (op != OP_COP2) rt_abort("rt_cop2 called with insn 0x%08x at pc 0x%08x (opcode 0x%02x)", insn, pc, op);
    if (insn & (1u << 25)) {
        switch (insn & 0x3Fu) {
        case 0x28: gte_sqr(insn); return;
        case 0x3D: gte_gpf(insn); return;
        case 0x3E: gte_gpl(insn); return;
        case 0x1B: gte_nccs(insn, pc); return;
        case 0x0C: gte_op(insn); return;
        case 0x12: gte_mvmva(insn, pc); return;
        case 0x01: gte_rtps(insn, pc); return;
        case 0x30: gte_rtpt(insn, pc); return;
        case 0x2D: gte_avsz3(insn, pc); return;
        case 0x2E: gte_avsz4(insn, pc); return;
        case 0x06: gte_nclip(insn, pc); return;
        default:
            rt_abort("GTE command %u (0x%02x), insn 0x%08x at pc 0x%08x: GTE commands are not implemented",
                     insn & 0x3Fu, insn & 0x3Fu, insn, pc);
        }
    }
    switch (rs) {
    case 0: { u32 v = gte_read_d(rd, pc, insn); if (rt) c->r[rt] = v; break; } /* MFC2 */
    case 2: { u32 v = gte_read_c(rd, pc, insn); if (rt) c->r[rt] = v; break; } /* CFC2 */
    case 4: gte_write_d(rd, c->r[rt], pc, insn); break;                        /* MTC2 */
    case 6: gte_write_c(rd, c->r[rt]); break;                                  /* CTC2 */
    default:
        rt_abort("cop2 insn 0x%08x at pc 0x%08x: rs=%u is not implemented", insn, pc, rs);
    }
}

/* Raw GTE/COP0 state for the decomp verifier (tools/decomp/verify.py, GTE_TAIL): 66 words laid out
 * gte_d[0..31], gte_c[0..31], cop0.sr, cop0.cause, exactly as stored (no read/write side effects). */
void gte_state_get(u32 out[66]) {
    memcpy(out, gte_d, sizeof gte_d);
    memcpy(out + 32, gte_c, sizeof gte_c);
    out[64] = cop0.sr;
    out[65] = cop0.cause;
}
void gte_state_set(const u32 in[66]) {
    memcpy(gte_d, in, sizeof gte_d);
    memcpy(gte_c, in + 32, sizeof gte_c);
    cop0.sr = in[64];
    cop0.cause = in[65];
}

#ifndef GTE_VERIFY_HARNESS
/* patch_gte (8008c54c): the original patches the BIOS exception table (B0:56 GetC0Table +
 * FlushCache) so the BIOS saves/restores the GTE across exceptions. There is no BIOS here and
 * no exceptions: a no-op. */
void hle_patch_gte(Cpu *c) {
    (void)c;
    rt_trace("cpu patch_gte");
}

/* Save state (savestate.h). Saves: COP0 Status and Cause (cop0) and the GTE data and control register files.
 * Leaves out the Cpu registers: main's Cpu is its own section (savestate.c) and each task's is in task.c. */
#include "savestate.h"

void cpu_ss(SsIo *io) {
    SS(io, cop0);
    SS_ARR(io, gte_d);
    SS_ARR(io, gte_c);
}
#endif /* GTE_VERIFY_HARNESS */
