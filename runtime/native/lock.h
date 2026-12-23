/* The machine lock: r3.exe runs only on the PC that built it. */
#ifndef TOF_LOCK_H
#define TOF_LOCK_H

#define LOCK_EXIT 77 /* the exit code for another PC; nothing else in r3 exits with it */

/* Returns on the PC machine_lock.h was made for. Otherwise, also when the PC's ID cannot be read, it prints one sentence
 * to stderr and ends the process with LOCK_EXIT. */
void lock_check(void);

#endif
