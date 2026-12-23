/* libspu replacement. R4 keeps only what must stay native: SpuInit (its original touches the DMA
 * control register), the transfer calls (SPU RAM uploads go to the SPU model with spu_dma_write; SpuRead copies back)
 * and SpuClearReverbWorkArea (a DMA zero fill). Every setter that only writes SPU registers
 * (SpuStart, SpuSetCommonAttr, SpuSetReverbModeParam, SpuSetReverb, SpuSetIRQ, SpuSetIRQCallback)
 * is recompiled from the game and writes the registers through _spu_RXX (hle.csv rows removed);
 * the hle_ bodies of SpuStart / SpuSetReverb / SpuSetIRQCallback below remain only because
 * native/gputest.c calls them. Argument layout and return values come from the listings
 * (address cited per function). Arguments are in c->r[4..7], the result in c->r[2]. */
#include "spu.h"

#define SPU_WRITE_MAX 0x7EFF0u /* SpuWrite clamps its size to this (8009191c) */

/* libspu's globals in the EXE's data (the names are mine; the addresses are from the listings). */
#define G_XFER_ADDR 0x800A6EA0u /* halfword: transfer address in 8-byte units (8008f9f8) */
#define G_SHIFT 0x800A6EB0u    /* address shift, 3 (8008f97c) */
#define G_REVERB_TABLE 0x800A72F8u /* reverb work-area start (8-byte units) per mode, 10 words (80091400..) */
#define G_MALLOC_HEAD 0x800A6EF0u  /* SpuMalloc block list head (8008f7cc, 8009092c) */
#define SHADOW_KEY 0x800C5598u /* SpuSetKey deferred-write shadow, 10 halfwords (8008f964) */

static u32 xfer_addr;   /* current transfer address (bytes) */
static u32 xfer_mode;   /* last SpuSetTransferMode argument */
static u32 irq_cb;      /* SpuSetIRQCallback */
static u32 reverb_on;   /* SpuSetReverb state */

static void spu_w(u32 off, u32 v) { spu_reg_write(off, (u16)v); }

/* SpuInit() 800903fc -> _SpuInit(0) 8008f72c, returns nothing. The original cannot run: its first
 * action reads and ORs 0xB0000 into the DMA control register (8008f8a8: *[0x800A6E98] |= 0xB0000,
 * 0x1F8010F0). This replacement does the rest of _SpuInit(0) -- every SPU register write in the
 * order of the listing (_spu_init 8008f88c, with a0 = 0), and every write to libspu's globals --
 * so the SPU model and the recompiled libspu see the state the original would leave. Registers
 * are written at SPU_REG_BASE directly; the original writes them through _spu_RXX (the word at
 * 0x800A6E88, 0x1F801C00 in the EXE's data).
 * Not reproduced: the SPUSTAT polls (8008f8fc, 8008fb98) and the busy delays (80090364), which
 * have no model state; the DMA control register; and the call to SpuStart (8008f76c), which the
 * game makes itself right after SpuInit (the run's first SpuStart does the same work: flag 0x6E78
 * is still 0). The manual 16-byte upload of _spu_writeByIO (8008fb0c: FIFO writes to 0x1A8 under
 * SPUCNT bits 4-5) is replaced by spu_dma_write of the same bytes to the same address; its
 * SPUCNT transfer-mode writes are skipped (SPUCNT ends at 0 before the final 0xC000 either way). */
void hle_SpuInit(Cpu *c) {
    rt_trace("spu SpuInit");
    /* _spu_init (8008f88c), a0 = 0 */
    mem_w32(0x800A6EA4u, 0);                           /* 8008f8c4 */
    mem_w32(0x800A6EA8u, 0);                           /* 8008f8cc */
    mem_w16(G_XFER_ADDR, 0);                           /* 8008f8d4 */
    spu_w(0x180, 0); spu_w(0x182, 0);                  /* 8008f8d8: main volume L/R */
    spu_w(0x1AA, 0);                                   /* 8008f8e4: SPUCNT */
    spu_w(0x180, 0); spu_w(0x182, 0);                  /* 8008f8f4 */
    mem_w32(0x800A6EACu, 2);                           /* 8008f970 */
    mem_w32(G_SHIFT, 3);                               /* 8008f97c */
    mem_w32(0x800A6EB4u, 8);                           /* 8008f988 */
    mem_w32(0x800A6EB8u, 7);                           /* 8008f994 */
    spu_w(0x1AC, 4);                                   /* 8008f9a4: transfer control */
    spu_w(0x184, 0); spu_w(0x186, 0);                  /* 8008f9ac: reverb volume L/R */
    spu_w(0x18C, 0xFFFF); spu_w(0x18E, 0xFFFF);        /* 8008f9b4: key off */
    spu_w(0x198, 0); spu_w(0x19A, 0);                  /* 8008f9bc: reverb on */
    for (u32 i = 0; i < 10; i++) mem_w16(SHADOW_KEY + 2 * i, 0); /* 8008f9c4 loop */
    mem_w16(G_XFER_ADDR, 0x200);                       /* 8008f9f8 */
    spu_w(0x190, 0); spu_w(0x192, 0); spu_w(0x194, 0); spu_w(0x196, 0); /* 8008f9fc: FM / noise */
    spu_w(0x1B0, 0); spu_w(0x1B2, 0); spu_w(0x1B4, 0); spu_w(0x1B6, 0); /* 8008fa0c: CD / ext volume */
    {   /* 8008fa1c: _spu_writeByIO(0x800A6EC8, 0x10): 16 bytes to the address in G_XFER_ADDR << 3 */
        u8 blk[16];
        u32 at = (u32)mem_r16(G_XFER_ADDR) << mem_r32(G_SHIFT);
        for (u32 i = 0; i < 16; i++) blk[i] = mem_r8(0x800A6EC8u + i);
        spu_w(0x1A6, mem_r16(G_XFER_ADDR));            /* 8008fb40 */
        spu_dma_write(at, blk, 16);
    }
    for (u32 v = 0; v < 24; v++) {                     /* 8008fa3c: 24 voices */
        spu_w(v * 16 + 0, 0);                          /* volume L */
        spu_w(v * 16 + 2, 0);                          /* volume R */
        spu_w(v * 16 + 4, 0x3FFF);                     /* pitch */
        spu_w(v * 16 + 6, 0x200);                      /* start address */
        spu_w(v * 16 + 8, 0);                          /* ADSR low */
        spu_w(v * 16 + 10, 0);                         /* ADSR high */
    }
    spu_w(0x188, 0xFFFF); spu_w(0x18A, 0xFF);          /* 8008fa74: key on, all 24 voices */
    spu_w(0x18C, 0xFFFF); spu_w(0x18E, 0xFF);          /* 8008faa4: key off */
    mem_w32(0x800A6EBCu, 1);                           /* 8008fadc */
    spu_w(0x1AA, 0xC000);                              /* 8008fae4: SPUCNT: enable + unmute */
    mem_w32(0x800A6EC0u, 0);                           /* 8008faec */
    mem_w32(0x800A6EC4u, 0);                           /* 8008faf4 */
    /* the rest of _SpuInit (8008f774) */
    mem_w32(0x800A6E1Cu, 0);                           /* 8008f78c */
    mem_w32(0x800A6E20u, 0);                           /* 8008f794 */
    mem_w32(0x800A6E2Cu, 0);                           /* 8008f798 */
    mem_w16(0x800A6E30u, 0);                           /* 8008f79c */
    mem_w16(0x800A6E32u, 0);                           /* 8008f7a0 */
    mem_w32(0x800A6E34u, 0);                           /* 8008f7a4 */
    mem_w32(0x800A6E38u, 0);                           /* 8008f7a8 */
    mem_w32(0x800A6E24u, mem_r32(G_REVERB_TABLE));     /* 8008f784, 8008f7b0 */
    spu_w(0x1A2, mem_r32(G_REVERB_TABLE));             /* 8008f7b4: 80090198(0xD1, table[0], 0): reverb work area start */
    mem_w32(0x800A6EE8u, 0);                           /* 8008f7c0 */
    mem_w32(0x800A6EECu, 0);                           /* 8008f7c8 */
    mem_w32(G_MALLOC_HEAD, 0);                         /* 8008f7d0 */
    mem_w32(0x800A6E18u, 0);                           /* 8008f7d8 */
    mem_w32(0x800A6EA4u, 0);                           /* 8008f7e0 */
    mem_w32(0x800A6E14u, 0);                           /* 8008f7e8 */
    mem_w32(0x800A6E40u, 0);                           /* 8008f7f0 */
    mem_w32(0x800A6E3Cu, 0);                           /* 8008f7f8 */
    mem_w32(0x800A6E74u, 0);                           /* 8008f800: SpuSetKey deferred mode off */
    c->r[2] = 0;
}

/* SpuStart() 8008f814: returns nothing. (Recompiled in the game build; see the header.) */
void hle_SpuStart(Cpu *c) {
    rt_trace("spu SpuStart");
    c->r[2] = 0;
}

/* SpuSetReverb(on_off) 800907dc: returns the reverb state afterwards. 0 -> off. 1 -> on, assuming
 * the reverb work area does not collide with allocated SPU memory (the original checks the
 * SpuMalloc table, which is empty unless the game uses SpuMalloc; SpuMalloc is not HLE'd and
 * would abort on its first hardware access). Other values leave the state unchanged. (Recompiled
 * in the game build.) */
void hle_SpuSetReverb(Cpu *c) {
    u32 m = c->r[4];
    if (m == 0) reverb_on = 0;
    else if (m == 1) reverb_on = 1;
    rt_trace("spu SpuSetReverb %u -> %u", m, reverb_on);
    c->r[2] = reverb_on;
}

/* SpuClearReverbWorkArea(mode) 8009139c: 0 on success, -1 for mode >= 10 (800913ac, 800913c8) or
 * when the area overlaps a SpuMalloc block (8009092c, 800913e4). The original zero-fills the area
 * by DMA (8008fe30 writes the DMA address/count/control registers, 0x800A6E8C/90/94) -- this
 * replacement fills the same bytes with spu_dma_write. The area is [start, 0x80000) with
 * start = table[mode] << shift, table = the guest's words at 0x800A72F8 (80091420-80091434);
 * mode 0 is the 0x80 bytes at 0xFFF0 << shift (800913fc-8009141c, shift = word 0x800A6EB0 = 3).
 * Never called in the 900-VSync boot, so this path is checked only by the listing. The
 * SpuMalloc check is refused rather than guessed: a non-empty block list aborts. */
void hle_SpuClearReverbWorkArea(Cpu *c) {
    u32 m = c->r[4];
    rt_trace("spu SpuClearReverbWorkArea %u", m);
    if (m >= 10u) {
        c->r[2] = (u32)-1;
        return;
    }
    if (mem_r32(G_MALLOC_HEAD))
        rt_abort("SpuClearReverbWorkArea(%u): SpuMalloc blocks exist (list head 0x%08x); the overlap check "
                 "(8009092c) is not modelled", m, mem_r32(G_MALLOC_HEAD));
    {
        u32 shift = mem_r32(G_SHIFT);
        u32 start = m ? mem_r32(G_REVERB_TABLE + 4u * m) << shift : 0xFFF0u << shift;
        u32 len = m ? (0x10000u - mem_r32(G_REVERB_TABLE + 4u * m)) << shift : 0x10u << shift;
        static u8 zeros[SPU_RAM_SIZE];
        if ((u64)start + len > SPU_RAM_SIZE)
            rt_abort("SpuClearReverbWorkArea(%u): area 0x%x + 0x%x runs past SPU RAM", m, start, len);
        spu_dma_write(start, zeros, len);
    }
    c->r[2] = 0;
}

/* SpuSetIRQCallback(cb) 8009168c: returns the previous callback. Never invoked (no SPU IRQs).
 * (Recompiled in the game build.) */
void hle_SpuSetIRQCallback(Cpu *c) {
    u32 old = irq_cb;
    irq_cb = c->r[4];
    rt_trace("spu SpuSetIRQCallback %08x prev=%08x", c->r[4], old);
    c->r[2] = old;
}

/* SpuWrite(addr, size) 8009191c: size clamped to 0x7EFF0, copied into SPU RAM at the current
 * transfer address, which then advances. Returns the (clamped) size. Running past the end of
 * SPU RAM aborts (the hardware would wrap; no caller is expected to do that). */
void hle_SpuWrite(Cpu *c) {
    u32 src = c->r[4], size = c->r[5];
    if (size > SPU_WRITE_MAX) size = SPU_WRITE_MAX;
    rt_trace("spu SpuWrite %08x %u to %05x", src, size, xfer_addr);
    if ((u64)xfer_addr + size > SPU_RAM_SIZE)
        rt_abort("SpuWrite of %u bytes at SPU address 0x%x runs past the end of SPU RAM", size, xfer_addr);
    {
        static u8 payload[SPU_WRITE_MAX];
        for (u32 i = 0; i < size; i++) payload[i] = mem_r8(src + i);
        spu_dma_write(xfer_addr, payload, size); /* the SPU model owns SPU RAM (and logs the upload) */
    }
    xfer_addr += size;
    c->r[2] = size;
}

/* SpuRead(dst, size) 800918bc: size clamped to 0x7EFF0 (800918c8), copied from SPU RAM at the
 * transfer address into guest RAM at dst; returns the clamped size (800918fc). The original
 * reaches DMA channel 4 through _spu_r (80090134 -> 8008fe30 modes 2, 0, 3: SPUCNT transfer mode 3,
 * then SPU -> RAM), which this runtime does not model, so the copy happens here, like SpuWrite.
 * The transfer address is spu.c's xfer_addr (SpuSetTransferStartAddr / SpuWrite keep it). Like
 * the original, the read does not move it. Afterwards, as at 800918f0: if the word 0x800A6EC0
 * is 0, the word 0x800A6EBC is cleared. Replaces the earlier decompiled 800918bc (an HLE entry
 * cannot also be a replacement). First reached after the Duke fight (live session
 * 20261114-130511: SpuSetTransferStartAddr 59010, then SPUCNT 0xc0b1 aborted the run). */
void hle_SpuRead(Cpu *c) {
    u32 dst = c->r[4], size = c->r[5];
    if (size > SPU_WRITE_MAX) size = SPU_WRITE_MAX;
    rt_trace("spu SpuRead %05x %u to %08x", xfer_addr, size, dst);
    if ((u64)xfer_addr + size > SPU_RAM_SIZE)
        rt_abort("SpuRead of %u bytes at SPU address 0x%x runs past the end of SPU RAM", size, xfer_addr);
    for (u32 i = 0; i < size; i++) mem_w8(dst + i, spu_ram[xfer_addr + i]);
    if (mem_r32(0x800A6EC0u) == 0) mem_w32(0x800A6EBCu, 0);
    c->r[2] = size;
}

/* SpuSetTransferStartAddr(addr) 8009197c: valid for 0x1010 <= addr <= 0x7FFF8, else returns 0
 * and changes nothing. On success returns the address rounded down to the 8-byte transfer unit
 * (the original's shift is the word 0x800A6EB0, which _spu_init sets to 3 at 8008f97c). */
void hle_SpuSetTransferStartAddr(Cpu *c) {
    u32 a = c->r[4];
    if (a - 0x1010u > 0x7EFE8u) {
        rt_trace("spu SpuSetTransferStartAddr %05x rejected", a);
        c->r[2] = 0;
        return;
    }
    if (a & 7u) rt_trace("spu SpuSetTransferStartAddr %05x is not 8-byte aligned, rounded down", a);
    xfer_addr = a & ~7u;
    rt_trace("spu SpuSetTransferStartAddr %05x", xfer_addr);
    c->r[2] = xfer_addr;
}

/* SpuSetTransferMode(mode) 800919dc: stores the mode; returns 1 for mode 1, else 0 (the original
 * leaves that value in v0 although the function is void). */
void hle_SpuSetTransferMode(Cpu *c) {
    xfer_mode = c->r[4];
    rt_trace("spu SpuSetTransferMode %u", xfer_mode);
    c->r[2] = xfer_mode == 1 ? 1u : 0u;
}

/* SpuIsTransferCompleted(flag) 80091a0c: transfers are instant, so always 1 (completed). */
void hle_SpuIsTransferCompleted(Cpu *c) {
    rt_trace("spu SpuIsTransferCompleted %u", c->r[4]);
    c->r[2] = 1;
}

/* Save state (savestate.h). Saves the four statics above: the transfer address, the last transfer mode, the IRQ
 * callback (a guest address, not a host pointer) and the reverb flag. Leaves out the scratch buffers zeros and payload
 * (function-scope statics, fully rewritten before every use). */
#include "savestate.h"

void spu_hle_ss(SsIo *io) {
    SS(io, xfer_addr);
    SS(io, xfer_mode);
    SS(io, irq_cb);
    SS(io, reverb_on);
}
