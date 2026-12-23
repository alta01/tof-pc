/* Small runtime-internal hooks between rt.c and libetc.c / bios.c (kept out of rtx.h, which is the
 * R2 contract). */
#ifndef TOF_RTB1_H
#define TOF_RTB1_H

#include "rtx.h"

/* rt.c: 1 between EnterCriticalSection and ExitCriticalSection. */
int rt_in_critical(void);

/* libetc.c: deliver one VSync callback that was due while delivery was not allowed (inside a
 * callback or a critical section). Returns 1 if one was delivered. rt.c calls it from
 * rt_deliver_one, only when delivery is allowed. */
int libetc_deliver_pending(void);

/* bios.c: deliver BIOS event (class, spec) to every open, enabled event with that pair; EvMdINTR
 * events run their handler. Returns the number of handlers that ran (0 if the event is absent or
 * disabled: such a delivery is dropped). Only call when delivery is allowed. */
u32 bios_event_fire(u32 cls, u32 spec);

/* bios.c: deliver BIOS event (class, spec) for a BIOS-internal service (the memory card): enabled
 * EvMdINTR events run their handler, enabled EvMdNOINTR (0x2000) events become pending for TestEvent,
 * disabled or absent events drop the delivery. */
void bios_event_deliver(u32 cls, u32 spec);

/* card.c: BIOS memory card and file calls. table is 'A' or 'B', n the function number from t1.
 * Returns 1 if the call is a card call (handled, result in c->r[2]), else 0. */
int card_bios_call(Cpu *c, int table, u32 n);

#endif
