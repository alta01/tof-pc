"""Independent SPU voice-path oracle (R4 Track B1): replays a native/spu.h log from zeroed SPU RAM
and registers and writes the s16 stereo samples.

    python -I tests/spu_oracle.py <log_dir> <out.raw> [n_samples]

Written from out/ref/soundprocessingunitspu.txt (psx-spx) WITHOUT reading native/spu_core.c.
Sources by tag:  [page] = the SPU page,  [xa] = out/ref/cdromformat.txt "XA-ADPCM" (the page says the
SPU shift/filter byte is "reportedly same as for CD-XA (see there)": the filter tables and the
decode_28_nibbles rule come from there),  [recall] = NOT on either page (listed in the report).
Where the page is ambiguous the reading taken is marked  AMBIGUOUS:  and listed in the report.

Log (spu.h):  W <sample> <off hex> <value hex>  |  D <sample> <addr hex> <len> <file>   (file = payload
in <log_dir>); one extra last line  E <sample>  (written by spu_log_close) gives the length. Events
tagged with sample s land before sample s is rendered.

Exit 0 ok, 2 refused (reason on stderr, "spu: ..."), so the C side and this one refuse the same things.
"""
import os
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import reverb_oracle  # noqa: E402  (Track B2: the reverb unit)

RAM_SIZE = 0x80000

# 512-entry gaussian table, copied from the page's table by script (scratchpad b1_gauss.py, which also
# checks the page's own "each four values sum to 7F7Fh..7F81h" statement on what it parsed).
GAUSS = [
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
]
assert len(GAUSS) == 512

# [xa] pos_xa_adpcm_table[0..4] = (0, +60, +115, +98, +122), neg_xa_adpcm_table[0..4] = (0, 0, -52, -55, -60)
# Filters 5..15 are not on the page. AMBIGUOUS, chosen: zero coefficients (as DuckStation src/core/spu.cpp).
FILTERS = [(0, 0), (60, 0), (115, -52), (98, -55), (122, -60)] + [(0, 0)] * 11

ATTACK, DECAY, SUSTAIN, RELEASE = range(4)


class Refuse(Exception):
    pass


def s16(x):
    x &= 0xFFFF
    return x - 0x10000 if x & 0x8000 else x


def clamp16(x):
    return -0x8000 if x < -0x8000 else (0x7FFF if x > 0x7FFF else x)


def vol15(v):
    """[page] Direct Volume Mode: bits 0-14 = volume/2 (-4000h..+3FFFh = -8000h..+7FFEh); bit 15 = sweep."""
    return s16((v & 0x7FFF) << 1)


def decode_block(blk, old, older):
    """[page] 16-byte block: byte0 shift (bits 0-3) / filter (bits 4-7), byte1 flags, bytes 2.. nibbles
    (LSBs = 1st sample). [xa] decode_28_nibbles: s = (t<<12 >> shift) + (old*f0 + older*f1 + 32)/64, clamped;
    "reserved shift 13..15 act as 9" ([xa]; assumed for the SPU too: AMBIGUOUS).
    AMBIGUOUS: the /64 is taken as an arithmetic shift right by 6 (floor), as the hardware shifts.
    AMBIGUOUS: the page has filters 0..4 only; 5..15 take zero coefficients (FILTERS). -> (samples[28], flags)"""
    shift = blk[0] & 0xF
    filt = blk[0] >> 4
    if shift > 12:
        shift = 9
    f0, f1 = FILTERS[filt]
    out = []
    for j in range(28):
        b = blk[2 + j // 2]
        t = (b >> 4) & 0xF if j & 1 else b & 0xF
        if t >= 8:
            t -= 16
        s = ((t << 12) >> shift) + ((old * f0 + older * f1 + 32) >> 6)
        s = clamp16(s)
        out.append(s)
        older, old = old, s
    return out, blk[1]


class Voice:
    def __init__(self):
        self.started = False
        self.addr = 0          # current byte address of the current block
        self.buf = [0] * 31    # [0..2] = last 3 samples of the previous block, [3..30] = current block
        self.counter = 0       # [page] pitch counter: bit12+ = sample in block, bits 4-11 = gauss index
        self.flags = 0
        self.endx = 0
        self.phase = RELEASE
        self.level = 0
        self.actr = 0          # ADSR step counter
        self.outx = 0          # VxOUTX: this tick's post-envelope amplitude (PMON input of the next voice)


class SPU:
    def __init__(self):
        self.ram = bytearray(RAM_SIZE)
        self.r = [0] * 0x200          # register halfwords, r[off // 2]
        self.v = [Voice() for _ in range(24)]
        self.fifo = []
        self.xfer = 0
        self.reverb_seen = False
        # noise generator state ([page] "SPU Noise Generator"). AMBIGUOUS: the page gives no power-on Level; 0 is taken
        # (the parity bit then shifts a 1 in on the first step, so the generator is not stuck)
        self.noise_timer = 0
        self.noise_level = 0
        reverb_oracle.reset()

    # ---- helpers ----------------------------------------------------------------------------
    def pair(self, base):
        return self.r[base // 2] | (self.r[base // 2 + 1] << 16)

    # ---- DMA / FIFO --------------------------------------------------------------------------
    def dma(self, addr, data):
        if addr + len(data) > RAM_SIZE:
            raise Refuse("spu: dma write of %d bytes at 0x%05x runs past SPU RAM" % (len(data), addr))
        self.ram[addr:addr + len(data)] = data

    def flush_fifo(self):
        n = len(self.fifo) * 2
        if self.xfer + n > RAM_SIZE:
            raise Refuse("spu: manual write of %d bytes at 0x%05x runs past SPU RAM" % (n, self.xfer))
        for w in self.fifo:
            self.ram[self.xfer] = w & 0xFF
            self.ram[self.xfer + 1] = w >> 8
            self.xfer += 2
        self.fifo = []

    # ---- registers ---------------------------------------------------------------------------
    def check_inputs(self):
        cnt = self.r[0xAA // 2 + 0x80]
        # [page] ATTR bit0 = I2SA (CD-ROM) input enable, bit1 = I2SB (PIO) input enable; AVOL 1B0/1B2, BVOL 1B4/1B6
        # CD audio (bit 0, CD reverb bit 2) is accepted with any volume: no CD source exists, the input is silence
        if cnt & 2 and (self.r[0x1B4 // 2] or self.r[0x1B6 // 2]):
            raise Refuse("spu: external audio input enabled with nonzero volume")

    def write(self, off, val):
        if off & 1 or off >= 0x400:
            raise Refuse("spu: bad register offset 0x%x" % off)
        val &= 0xFFFF
        if off < 0x180:
            n, reg = off >> 4, off & 0xF
            if reg in (0, 2):
                if val & 0x8000:
                    raise Refuse("spu: voice %d volume sweep (0x%04x at +0x%03x)" % (n, val, off))
            if reg == 0xC:
                self.v[n].level = s16(val)   # [page] ENVX is writable ("jump to a level")
            self.r[off // 2] = val
            return
        if off in (0x180, 0x182):
            if val & 0x8000:
                raise Refuse("spu: main volume sweep (0x%04x at +0x%03x)" % (val, off))
        if off in (0x188, 0x18A, 0x18C, 0x18E):
            self.r[off // 2] = val
            base = 0 if off in (0x188, 0x18C) else 16
            for i in range(16 if base == 0 else 8):
                if val >> i & 1:
                    (self.key_on if off < 0x18C else self.key_off)(base + i)
            return
        if off in (0x190, 0x192, 0x194, 0x196):
            self.r[off // 2] = val      # PMON / NON: plain storage, looked at every tick
            return
        if off in (0x19C, 0x19E):
            return    # [page] ENDX read-only; the written value is overwritten by hardware
        if off == 0x1A6:
            self.r[off // 2] = val
            self.xfer = val * 8
            return
        if off == 0x1A8:
            if len(self.fifo) >= 32:
                raise Refuse("spu: transfer FIFO overflow (more than 32 halfwords)")
            self.fifo.append(val)
            self.r[off // 2] = val
            return
        if off == 0x1AA:
            if val & 0x40:
                raise Refuse("spu: SPU IRQ enable (SPUCNT 0x%04x)" % val)
            if val >> 4 & 3 == 3:
                raise Refuse("spu: SPU RAM read through the FIFO (SPUCNT 0x%04x)" % val)
            self.r[off // 2] = val
            self.check_inputs()
            if val >> 4 & 3 == 1:
                self.flush_fifo()
            return
        if off == 0x1AC:
            if val != 4:
                raise Refuse("spu: RAM_CTRL 0x%04x (only 0x0004 is modelled)" % val)
            self.r[off // 2] = val
            return
        if off == 0x1AE or 0x1B8 <= off <= 0x1BA or 0x200 <= off < 0x260:
            return    # [page] read-only status / internal current volumes: writes have no effect
        self.r[off // 2] = val
        if 0x1B0 <= off <= 0x1B6:
            self.check_inputs()

    def read(self, off):
        if off < 0x180:
            n, reg = off >> 4, off & 0xF
            if reg == 0xC:
                return self.v[n].level & 0xFFFF
            return self.r[off // 2]
        if off in (0x19C, 0x19E):
            lo = 0 if off == 0x19C else 16
            return sum(self.v[lo + i].endx << i for i in range(16 if lo == 0 else 8))
        if off == 0x1AE:
            cnt = self.r[0x1AA // 2]
            return (cnt & 0x3F) | ((cnt >> 5 & 1) << 7)
        if off in (0x1B8, 0x1BA):
            return vol15(self.r[(off - 0x38) // 2]) & 0xFFFF
        if 0x200 <= off < 0x260:
            n = (off - 0x200) >> 2
            return vol15(self.r[(n * 0x10 + (off & 2)) // 2]) & 0xFFFF
        return self.r[off // 2]

    # ---- voice control -----------------------------------------------------------------------
    def fetch(self, v):
        if v.addr < 0x1000:
            raise Refuse("spu: voice reads capture-buffer area 0x%05x" % v.addr)
        blk = bytes(self.ram[(v.addr + k) & (RAM_SIZE - 1)] for k in range(16))
        return blk

    def load_block(self, n, v):
        """Read + decode the block at v.addr into buf[3..30]; [page] loop-start flag copies the
        current address to the repeat register (+0xE)."""
        blk = self.fetch(v)
        smp, flags = decode_block(blk, v.buf[30], v.buf[29])
        v.buf[0:3] = v.buf[28:31]
        v.buf[3:] = smp
        v.flags = flags
        if flags & 4:
            self.r[n * 8 + 7] = v.addr >> 3

    def key_on(self, n):
        v = self.v[n]
        v.started = True
        v.endx = 0
        ssa = self.r[n * 8 + 3]
        v.addr = ssa * 8
        # [recall] KON also copies the start address into the repeat register (the page only says it is
        # copied to the current address); decoder history cleared at key on ([recall]).
        self.r[n * 8 + 7] = ssa
        v.buf = [0] * 31
        v.counter = 0
        self.load_block(n, v)
        v.buf[0:3] = [0, 0, 0]
        v.phase = ATTACK
        v.level = 0
        v.actr = 0

    def key_off(self, n):
        v = self.v[n]
        if v.phase != RELEASE:
            v.phase = RELEASE
            v.actr = 0

    # ---- ADSR --------------------------------------------------------------------------------
    def adsr_tick(self, n, v):
        a1, a2 = self.r[n * 8 + 4], self.r[n * 8 + 5]
        if v.phase == ATTACK:
            exp, dec, shift, step = bool(a1 >> 15 & 1), False, a1 >> 10 & 0x1F, a1 >> 8 & 3
            allones = (step | shift << 2) == 0x7F
        elif v.phase == DECAY:
            exp, dec, shift, step = True, True, a1 >> 4 & 0xF, 0
            allones = shift == 0x1F
        elif v.phase == SUSTAIN:
            exp, dec, shift, step = bool(a2 >> 15 & 1), bool(a2 >> 14 & 1), a2 >> 8 & 0x1F, a2 >> 6 & 3
            allones = (step | shift << 2) == 0x7F
        else:
            exp, dec, shift, step = bool(a2 >> 5 & 1), True, a2 & 0x1F, 0
            allones = shift == 0x1F
        # [page] Envelope Operation
        astep = 7 - step
        if dec:
            astep = ~astep
        astep <<= max(0, 11 - shift)
        cinc = 0x8000 >> max(0, shift - 11)
        if exp and not dec and v.level > 0x6000:
            if shift < 10:
                astep >>= 2
            elif shift >= 11:
                cinc >>= 2
            else:
                astep >>= 1
                cinc >>= 1
        elif exp and dec:
            # AMBIGUOUS: "AdsrStep*AdsrLevel/8000h" taken as an arithmetic shift right by 15 (floor)
            astep = (astep * v.level) >> 15
        if not allones:
            cinc = max(cinc, 1)
        v.actr += cinc
        if v.actr & 0x8000:
            # AMBIGUOUS: the page never resets the counter; it must be cleared on a step for
            # "AdsrCycles = 1 SHL Max(0,ShiftValue-11)" to hold
            v.actr = 0
            v.level += astep
            if not dec:
                v.level = max(-0x8000, min(0x7FFF, v.level))
            else:
                v.level = max(v.level, 0)
        # phase changes: Attack ends at 7FFFh, Decay ends at the sustain level (N+1)*800h [page]
        if v.phase == ATTACK and v.level == 0x7FFF:
            v.phase, v.actr = DECAY, 0
        elif v.phase == DECAY and v.level <= ((a1 & 0xF) + 1) * 0x800:
            v.phase, v.actr = SUSTAIN, 0

    # ---- noise -------------------------------------------------------------------------------
    def noise_tick(self):
        """[page] once per 44.1 kHz tick: Timer -= NoiseStep (4..7 = 4 + ATTR bits 9-8); the parity bit is taken from
        the Level BEFORE it is shifted; Level = Level*2 + parity (16 bit) when Timer < 0; the timer is reloaded with
        (20000h SHR NoiseShift) (ATTR bits 13-10) up to twice, each time only while it is still negative."""
        attr = self.r[0x1AA // 2]
        shift = attr >> 10 & 0xF
        self.noise_timer -= 4 + (attr >> 8 & 3)
        lv = self.noise_level
        parity = ((lv >> 15) ^ (lv >> 12) ^ (lv >> 11) ^ (lv >> 10) ^ 1) & 1
        if self.noise_timer < 0:
            self.noise_level = (lv * 2 + parity) & 0xFFFF
        for _ in range(2):
            if self.noise_timer < 0:
                self.noise_timer += 0x20000 >> shift

    # ---- one voice, one sample ---------------------------------------------------------------
    def voice_sample(self, n, v):
        idx = v.counter >> 12
        i = (v.counter >> 4) & 0xFF
        new, old, older, oldest = v.buf[3 + idx], v.buf[2 + idx], v.buf[1 + idx], v.buf[idx]
        out = ((GAUSS[0xFF - i] * oldest) >> 15) + ((GAUSS[0x1FF - i] * older) >> 15) \
            + ((GAUSS[0x100 + i] * old) >> 15) + ((GAUSS[i] * new) >> 15)
        out = clamp16(out)
        # [page] NON bit n: the noise Level replaces the ADPCM sample; the block walk below goes on as usual.
        # AMBIGUOUS: taken to replace the interpolated sample BEFORE the envelope and the volumes.
        if self.pair(0x194) >> n & 1:
            out = s16(self.noise_level)
        out = (out * v.level) >> 15
        v.outx = out      # AMBIGUOUS: VxOUTX = post-envelope, pre-L/R-volume amplitude of this tick
        vl = vol15(self.r[n * 8])
        vr = vol15(self.r[n * 8 + 1])
        l, r = (out * vl) >> 15, (out * vr) >> 15
        self.adsr_tick(n, v)
        step = self.r[n * 8 + 2]
        if n > 0 and self.pair(0x190) >> n & 1:
            # [page] Factor = OUTX(n-1) + 8000h (this tick's value: voices run 0..23); Step sign-expanded from 16 to
            # 32 bit, (Step * Factor) SAR 15, then AND FFFFh, all BEFORE the 3FFFh clip
            factor = self.v[n - 1].outx + 0x8000
            step = ((s16(step) * factor) >> 15) & 0xFFFF
        if step > 0x3FFF:
            step = 0x4000
        v.counter += step
        if v.counter >> 12 >= 28:
            v.counter -= 28 << 12
            fl = v.flags
            if fl & 1:
                v.endx = 1
                v.addr = (self.r[n * 8 + 7] * 8) & (RAM_SIZE - 1)
                if not fl & 2:
                    v.phase, v.level, v.actr = RELEASE, 0, 0
            else:
                v.addr = (v.addr + 16) & (RAM_SIZE - 1)
            self.load_block(n, v)
        return l, r

    def render(self, nsamp, out):
        for _ in range(nsamp):
            cnt = self.r[0x1AA // 2]
            dl = dr = sl = sr = 0
            eon = self.pair(0x198)
            self.noise_tick()
            for n in range(24):
                v = self.v[n]
                if not v.started:
                    v.outx = 0
                    continue
                l, r = self.voice_sample(n, v)
                dl += l
                dr += r
                if eon >> n & 1:
                    sl += l
                    sr += r
            dl, dr = clamp16(dl), clamp16(dr)
            sl, sr = clamp16(sl), clamp16(sr)
            wl = wr = 0
            if cnt & 0x80:
                # same split as spu_core.c: the send mix goes in BEFORE vLIN/vRIN, the wet signal comes back BEFORE
                # EVOLL/EVOLR (applied below); called once per sample, only while SPUCNT bit 7 is set
                try:
                    wl, wr = reverb_oracle.step(self.r, self.ram, sl, sr)
                except reverb_oracle.Refuse as e:
                    raise Refuse(str(e))
                wl, wr = clamp16(wl), clamp16(wr)
            ml = clamp16(dl + ((wl * s16(self.r[0x184 // 2])) >> 15))
            mr = clamp16(dr + ((wr * s16(self.r[0x186 // 2])) >> 15))
            ol = clamp16((ml * vol15(self.r[0x180 // 2])) >> 15)
            orr = clamp16((mr * vol15(self.r[0x182 // 2])) >> 15)
            if not (cnt & 0x8000 and cnt & 0x4000):   # [page] bit15 = enable, bit14 = unmute (0 = mute)
                ol = orr = 0
            out.append(ol)
            out.append(orr)


def replay(log_dir, n_override=None, probes=()):
    """Replay <log_dir>/spu.log -> list of s16 (L, R interleaved). probes = [(sample, off)]: each read()
    is taken after `sample` samples were rendered and before the events tagged `sample` land; with
    probes the result is (samples, {(sample, off): value})."""
    log_dir = pathlib.Path(log_dir)
    events = []
    end = None
    for ln in (log_dir / "spu.log").read_text().splitlines():
        p = ln.split()
        if not p:
            continue
        if p[0] == "W":
            events.append((int(p[1]), "W", int(p[2], 16), int(p[3], 16)))
        elif p[0] == "D":
            events.append((int(p[1]), "D", int(p[2], 16), (log_dir / p[4]).read_bytes()[:int(p[3])]))
        elif p[0] == "E":
            end = int(p[1])
        else:
            raise ValueError("bad log line: " + ln)
    total = n_override if n_override is not None else end
    if total is None:
        total = max([e[0] for e in events] + [0])
    spu = SPU()
    out = []
    got = {}
    t = 0
    ei = 0
    while True:
        for (ps, off) in probes:
            if ps == t:
                got[(ps, off)] = spu.read(off)
        if t >= total:
            break
        while ei < len(events) and events[ei][0] <= t:
            _, kind, a, b = events[ei]
            if kind == "W":
                spu.write(a, b)
            else:
                spu.dma(a, b)
            ei += 1
        spu.render(1, out)
        t += 1
    return (out, got) if probes else out


def main(argv):
    if len(argv) not in (3, 4):
        print(__doc__)
        return 1
    try:
        out = replay(argv[1], int(argv[3]) if len(argv) == 4 else None)
    except Refuse as e:
        print(str(e), file=sys.stderr)
        return 2
    with open(argv[2], "wb") as f:
        f.write(struct.pack("<%dh" % len(out), *out))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
