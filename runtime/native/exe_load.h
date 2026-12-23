/* Shared PS-X EXE loader for the harnesses (r1, r2). */
#ifndef TOF_EXE_LOAD_H
#define TOF_EXE_LOAD_H

#include "rtx.h"

#define EXE_LBA 35u
#define EXE_BYTES 622592u

/* Read the PS-X EXE at EXE_LBA through the CD layer (cd_open must have succeeded) and copy its
 * text segment into rt_ram. Aborts on any inconsistency. */
void exe_load(void);

#endif
