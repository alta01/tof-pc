/* Guest memory and the hardware register window. Only the SPU registers are emulated (R4, spu.h);
 * every other hardware access aborts. */
#include "savestate.h"
#include "spu.h"

u8 rt_ram[RT_RAM_SIZE];
u8 rt_scratch[RT_SCRATCH_SIZE];
u8 rt_stack[RT_STACK_SIZE];

/* SPU registers are 16 bits wide. A 32-bit access is two halfword accesses, low half first (an
 * assumption; libspu's setters use sh). 8-bit and odd accesses are refused. */
static int spu_window(u32 phys, int size) {
    return phys - SPU_REG_BASE < SPU_REG_SIZE && size != 1 && !(phys & 1u);
}

u32 rt_io_read(u32 phys, int size) {
    if (spu_window(phys, size)) {
        u32 off = phys - SPU_REG_BASE;
        if (size == 2) return spu_reg_read(off);
        return spu_reg_read(off) | (u32)spu_reg_read(off + 2) << 16;
    }
    rt_abort("I/O read of %d byte(s) at phys 0x%08x: hardware registers are not emulated, "
             "an un-HLE'd library function was reached", size, phys);
    return 0;
}

void rt_io_write(u32 phys, u32 value, int size) {
    if (spu_window(phys, size)) {
        u32 off = phys - SPU_REG_BASE;
        spu_reg_write(off, (u16)value);
        if (size == 4) spu_reg_write(off + 2, (u16)(value >> 16));
        return;
    }
    rt_abort("I/O write of %d byte(s) at phys 0x%08x (value 0x%08x): hardware registers are not "
             "emulated, an un-HLE'd library function was reached", size, phys, value);
}

/* Save state: guest RAM, the scratchpad and the runtime's callback stack. The callback stack is dead at a
 * safe point (no callback runs), but it is saved anyway: 64 KB buys not having to prove that. */
void mem_ss(SsIo *io) {
    SS_ARR(io, rt_ram);
    SS_ARR(io, rt_scratch);
    SS_ARR(io, rt_stack);
}
