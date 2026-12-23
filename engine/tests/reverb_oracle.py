"""SPU reverb oracle (R4 Track B2), written from out/ref/soundprocessingunitspu.txt ("SPU Reverb
Registers", "SPU Reverb Formula", "Notes", "Reverb Buffer Resampling") BEFORE native/spu_reverb.c, without
reading the C.  Stdlib only.

    import reverb_oracle
    reverb_oracle.reset()
    out_l, out_r = reverb_oracle.step(regs, ram, in_l, in_r)    # one call per 44100 Hz output sample

regs = the whole SPU register file as halfwords (regs[off // 2], 0x200 entries), ram = bytearray(0x80000)
(the work area is real SPU RAM and is read and written in place).  in_* = the mix of the EON voices
BEFORE vLIN/vRIN; the result is the wet signal BEFORE the output volume (EVOLL/EVOLR).

Rules followed ([page] = the psx-spx page above) and the choices where the page is unclear (CHOICE n):

  Formula, "Reverb Formula" lines, in the page's order: Lin/Rin, SAME (L-to-L, R-to-R), DIFF (note the page's
  cross terms: mLDIFF uses [dRDIFF], mRDIFF uses [dLDIFF]), COMB (4 taps), APF1, APF2, output.
  Notes: "values written to memory are saturated to -8000h..+7FFFh"; "multiplication results are divided by
  +8000h"; "All memory addresses are relative to the current BufferAddress, and wrapped within ESA..7FFFEh";
  end of tick: BufferAddress = MAX(ESA, (BufferAddress+2) AND 7FFFEh); writing ESA sets BufferAddress to ESA.
  Address registers are in units of 8 bytes (page: "addresses in SPU memory (divided by 8)"; the disp registers
  dAPF1/dAPF2 are relative to the src registers, in the same unit).
  Resampling, "Reverb Buffer Resampling": the same 39-tap FIR for the way in (44100 -> 22050) and out.

  CHOICE 1 (which samples run the formula): the formula runs on every SECOND call to step() (calls 1, 3, 5 ...
           counting from 0 after reset(), i.e. the second sample of each pair); the page says only "wait one
           22050Hz cycle".
  CHOICE 2 (left/right timing): the page says the hardware spends one 44100 cycle on left and the next on
           right; here both channels are computed in the same 22050 tick, in the page's formula (shown
           simultaneously), and the 22050 tick has ONE BufferAddress.
  CHOICE 3 (down filter): y = sum(FIR[j] * x[n-j]) >> 15 over the last 39 44100 Hz inputs (x[n] = the current
           call's input, saturated to 16 bit), saturated to 16 bit; evaluated only on formula calls. The
           filter is applied BEFORE vLIN/vRIN (both linear; the page lists the volume as part of "Input from
           Mixer"). DC gain of the table = 7FFEh/8000h = 1.
  CHOICE 4 (up filter): zero-stuff the 22050 Hz formula output into a 44100 Hz stream (value on formula
           calls, 0 on the others), FIR it with the same table, result = (sum >> 14), i.e. gain 2 so that DC
           passes at unity (the table's DC gain is 1 for the 22050 Hz input but 1/2 once zero-stuffed; the page
           gives no gain, so this is a choice), saturated to 16 bit. Runs on EVERY call; before the first
           formula result the output is 0.
  CHOICE 5 (rounding): every ">> 15" is an arithmetic shift (floor), no rounding offset.
  CHOICE 6 (intermediate saturation): products are NOT saturated; Lin is not saturated; every value written
           to memory is saturated (page); Lout is saturated after the comb sum and after each all-pass stage
           (what the next stage sees is what memory holds).
  CHOICE 7 (vIIR = -8000h): the page's "bug" paragraph is not specified precisely enough to implement, so
           step() raises Refuse for it (the C aborts).
  CHOICE 8 (ESA change detection): only the register file is visible, so a change of ESA (0x1A2) between two
           calls, and the first call after reset(), set BufferAddress = ESA; rewriting the same value is
           invisible.
  CHOICE 9 (smallest work area): ESA is 16 bits, so the work area is never empty (>= 8 bytes); nothing to refuse.
  CHOICE 10 (all-pass read twice): the page's APF line names [mLAPF1-dAPF1] twice, the second after the write
           of [mLAPF1]; the second read is done literally (it differs from the first only when dAPF = 0 or
           the addresses wrap onto each other).
  Calls only happen while the reverb master enable is set (the spu_core contract); the page's "Reverb Disable"
  reads-only mode is therefore not modelled.
"""

RAM_SIZE = 0x80000

FIR = [
    -0x0001, 0x0000, 0x0002, 0x0000, -0x000A, 0x0000, 0x0023, 0x0000,
    -0x0067, 0x0000, 0x010A, 0x0000, -0x0268, 0x0000, 0x0534, 0x0000,
    -0x0B90, 0x0000, 0x2806, 0x4000, 0x2806, 0x0000, -0x0B90, 0x0000,
    0x0534, 0x0000, -0x0268, 0x0000, 0x010A, 0x0000, -0x0067, 0x0000,
    0x0023, 0x0000, -0x000A, 0x0000, 0x0002, 0x0000, -0x0001,
]
assert len(FIR) == 39

# register name -> byte offset from 0x1F801C00 ([page] "Reverb preset registers")
NAMES = ("dAPF1 dAPF2 vIIR vCOMB1 vCOMB2 vCOMB3 vCOMB4 vWALL vAPF1 vAPF2 mLSAME mRSAME mLCOMB1 mRCOMB1 "
         "mLCOMB2 mRCOMB2 dLSAME dRSAME mLDIFF mRDIFF mLCOMB3 mRCOMB3 mLCOMB4 mRCOMB4 dLDIFF dRDIFF "
         "mLAPF1 mRAPF1 mLAPF2 mRAPF2 vLIN vRIN").split()
OFF = {n: 0x1C0 + 2 * i for i, n in enumerate(NAMES)}
OFF["ESA"] = 0x1A2


class Refuse(Exception):
    pass


def s16(x):
    x &= 0xFFFF
    return x - 0x10000 if x & 0x8000 else x


def sat(x):
    return -0x8000 if x < -0x8000 else (0x7FFF if x > 0x7FFF else x)


_st = {}


def reset():
    _st.clear()
    _st.update(n=0, esa=None, cur=0, xl=[0] * 39, xr=[0] * 39, zl=[0] * 39, zr=[0] * 39)


reset()


def _fir(h, shift):
    return sat(sum(c * v for c, v in zip(FIR, h)) >> shift)


def step(regs, ram, in_l, in_r):
    st = _st
    R = lambda name: s16(regs[OFF[name] // 2])
    esa_units = regs[OFF["ESA"] // 2]
    esa = esa_units * 8
    if st["esa"] != esa:                         # CHOICE 8
        st["esa"], st["cur"] = esa, esa
    if R("vIIR") == -0x8000:
        raise Refuse("reverb: vIIR = -8000h (psx-spx 'Bug' paragraph) is not implemented")
    size = RAM_SIZE - esa

    # history, newest first
    st["xl"] = [sat(in_l)] + st["xl"][:-1]
    st["xr"] = [sat(in_r)] + st["xr"][:-1]
    run = st["n"] & 1 == 1                       # CHOICE 1
    st["n"] += 1

    yl = yr = 0
    if run:
        cur = st["cur"]

        def addr(reg_units, extra=0):
            # [page] relative to BufferAddress, wrapped within ESA..7FFFEh
            return esa + ((cur - esa + reg_units * 8 + extra) % size)

        def rd(a):
            return s16(ram[a] | ram[a + 1] << 8)

        def wr(a, v):
            v &= 0xFFFF
            ram[a] = v & 0xFF
            ram[a + 1] = v >> 8

        vIIR, vWALL = R("vIIR"), R("vWALL")
        lin = (R("vLIN") * _fir(st["xl"], 15)) >> 15
        rin = (R("vRIN") * _fir(st["xr"], 15)) >> 15
        u = lambda n: regs[OFF[n] // 2]          # unsigned register value = address units

        # SAME / DIFF reflections: [m] = (in + [d]*vWALL - [m-2])*vIIR + [m-2]
        def refl(inp, m, d):
            am = addr(u(m))
            prev = rd(addr(u(m), -2))
            val = (inp + ((rd(addr(u(d))) * vWALL) >> 15) - prev)
            wr(am, sat(((val * vIIR) >> 15) + prev))

        refl(lin, "mLSAME", "dLSAME")
        refl(rin, "mRSAME", "dRSAME")
        refl(lin, "mLDIFF", "dRDIFF")
        refl(rin, "mRDIFF", "dLDIFF")

        outs = []
        for side in "LR":
            o = 0
            for k in "1234":
                o += (R("vCOMB" + k) * rd(addr(u("m%sCOMB%s" % (side, k))))) >> 15
            o = sat(o)
            for k in "12":
                m, v, d = "m%sAPF%s" % (side, k), R("vAPF" + k), u("dAPF" + k)
                back = rd(addr(u(m) - d))
                o = sat(o - ((v * back) >> 15))
                wr(addr(u(m)), o)
                o = sat(((o * v) >> 15) + rd(addr(u(m) - d)))     # CHOICE 10: re-read after the write
            outs.append(o)
        yl, yr = outs
        st["cur"] = max(esa, (cur + 2) & 0x7FFFE)

    # zero-stuffed up-sampling, every call
    st["zl"] = [yl] + st["zl"][:-1]
    st["zr"] = [yr] + st["zr"][:-1]
    return _fir(st["zl"], 14), _fir(st["zr"], 14)
