#include "exe_load.h"

void exe_load(void) {
    static u8 exe[EXE_BYTES];
    if (cd_read_form1(EXE_LBA, EXE_BYTES / 2048, exe)) rt_abort("cannot read the EXE at LBA %u", EXE_LBA);
    if (memcmp(exe, "PS-X EXE", 8)) rt_abort("LBA %u is not a PS-X EXE", EXE_LBA);
    u32 t_addr, t_size;
    memcpy(&t_addr, exe + 0x18, 4);
    memcpy(&t_size, exe + 0x1C, 4);
    u32 phys = t_addr & 0x1FFFFFFFu;
    if (t_size > EXE_BYTES - 0x800u || phys + t_size > RT_RAM_SIZE) rt_abort("EXE header out of range");
    memcpy(rt_ram + phys, exe + 0x800, t_size);
}
