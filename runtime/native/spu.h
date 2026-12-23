/* R4 contract: the SPU register model (spu_core.c, Track B1) and its reverb unit (spu_reverb.c,
 * Track B2). The game's recompiled libspu writes the registers through _spu_RXX = 0x1F801C00
 * (EXE data at 0x800A6E88); mem.c routes 0x1F801C00-0x1F801FFF here as 16-bit accesses.
 * Register meanings: out/ref/soundprocessingunitspu.txt (psx-spx). spu.c (libspu HLE, Track C)
 * moves DMA payloads in with spu_dma_write. Rendering is pulled by sound.c, never by the SPU. */
#ifndef TOF_SPU_H
#define TOF_SPU_H

#include "rtx.h"

#define SPU_RAM_SIZE 0x80000u
#define SPU_REG_BASE 0x1F801C00u
#define SPU_REG_SIZE 0x400u
#define SPU_RATE 44100u
#define SPU_CYCLES_PER_SAMPLE 768u /* 33868800 / 44100 */

extern u8 spu_ram[SPU_RAM_SIZE];

/* Power-on register state. Every voice off, ENDX 0, SPUCNT 0. */
void spu_reset(void);

/* off = byte offset from SPU_REG_BASE (0..0x3FE, even). Unknown or refused registers abort by name. */
u16 spu_reg_read(u32 off);
void spu_reg_write(u32 off, u16 v);

/* A manual or DMA transfer into SPU RAM at byte address addr (wraps are refused). */
void spu_dma_write(u32 addr, const u8 *src, u32 len);

/* Render n stereo samples (lr[2*i] = left, lr[2*i+1] = right) at 44100 Hz, advancing every voice. */
void spu_render(s16 *lr, u32 n);

/* Host only, for jingle.c: none of it is a register, guest-visible or in a save state. spu_key_hook, when set, is told
 * of every voice keyed on. spu_soften turns a voice's part of the dry mix down above 900 Hz until the voice is keyed on
 * again or spu_soften_clear; its reverb send, OUTX and envelope stay as they are. */
extern void (*spu_key_hook)(u32 voice, u16 pitch, u16 adsr1, u16 adsr2);
void spu_soften(u32 voice);
void spu_soften_clear(void);

/* Oracle log: every register write and DMA upload, tagged with the sample index it lands before.
 * Format (text, one line each):  W <sample> <off hex> <value hex>  |  D <sample> <addr hex> <len> <file>
 * with the DMA payload in <dir>/dma_<n>.bin. 0 ok. */
int spu_log_open(const char *dir);
void spu_log_close(void);
extern u64 spu_samples; /* samples rendered so far (the log's clock) */

/* Reverb unit (spu_reverb.c). Called by spu_render at every 44100 Hz sample with the voices'
 * reverb-send mix; it runs the psx-spx algorithm at 22050 Hz internally, reads/writes the work
 * area in spu_ram from mBASE (regs[0x1A2/2] * 8) to the end, and returns the wet output.
 * regs = the whole register file as halfwords (regs[off/2]). in/out are 16-bit range values. */
void spu_reverb_step(const u16 *regs, s32 in_l, s32 in_r, s32 *out_l, s32 *out_r);
void spu_reverb_reset(void);

#endif
