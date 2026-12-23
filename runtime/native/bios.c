/* BIOS function tables (jumps to 0xA0 / 0xB0 / 0xC0 with the function number in t1).
 *
 * Only the calls the retail boot path reaches are implemented; every other number aborts with
 * its table and number. Every implemented call is traced as
 *     bios <A|B|C><2-hex number> a0=<hex> a1=<hex>
 * Return values follow psx-spx where I am sure; where I am not, the call returns 0 and says so.
 *
 * Events are a native table (no BIOS memory): OpenEvent hands out 0xF1000000|slot handles. The one
 * event the game registers is the timer-2 sound tick: OpenEvent(0xF2000002, 2, 0x1000, 0x8007E50C)
 * [listing 8007e910..8007e924: a0 = 0xF200<<16|2, a1 = 2, a2 = 0x1000, a3 = 0x8008-0x1af4]. R4
 * fires it through bios_event_fire (sound.c calls it at each timer-2 tick). */
#include "rtb1.h"

#define EV_SLOTS 16u
#define EV_HANDLE_BASE 0xF1000000u

typedef struct BiosEvent {
    u32 cls, spec, mode, func;
    u8 used, enabled, pending; /* pending: an EvMdNOINTR delivery TestEvent has not yet consumed */
} BiosEvent;

static BiosEvent events[EV_SLOTS];
static u32 hook_entry_int;     /* B0:19 HookEntryInt argument (recorded, never used) */
static u32 clear_rcnt[4];      /* C0:0A flags; the initial 0 is an assumption */

#define EV_MD_INTR 0x1000u   /* EvMdINTR: the handler function is called on delivery [recall: BIOS docs] */
#define EV_MD_NOINTR 0x2000u /* EvMdNOINTR: no handler; the delivery is polled with TestEvent [recall: BIOS docs] */

/* Deliver event (cls, spec) to every open, enabled event with that class and spec: EvMdINTR events
 * run their handler as a guest callback (no arguments). A disabled or absent event is NOT
 * delivered and the delivery is not remembered (DeliverEvent ignores an event whose status is not
 * "enabled" [recall]). Returns how many handlers ran. The caller guarantees delivery is allowed
 * (not inside a callback or critical section). Any other mode aborts: nothing here models it. */
u32 bios_event_fire(u32 cls, u32 spec) {
    u32 ran = 0;
    for (u32 i = 0; i < EV_SLOTS; i++) {
        BiosEvent *e = &events[i];
        if (!e->used || !e->enabled || e->cls != cls || e->spec != spec) continue;
        if (e->mode != EV_MD_INTR)
            rt_abort("bios_event_fire: event 0x%08x spec %u has mode 0x%x; only EvMdINTR (0x1000) is modelled",
                     cls, spec, e->mode);
        rt_call_guest(e->func, 0, 0);
        ran++;
    }
    return ran;
}

/* Deliver event (cls, spec) the way the BIOS does for its own work (the memory card calls): an
 * enabled EvMdINTR event runs its handler, an enabled EvMdNOINTR event is marked pending for the
 * next TestEvent, a disabled or absent event drops the delivery. Any other mode aborts. Unlike
 * bios_event_fire this models every mode the game opens card events with; sound.c keeps using
 * bios_event_fire. */
void bios_event_deliver(u32 cls, u32 spec) {
    for (u32 i = 0; i < EV_SLOTS; i++) {
        BiosEvent *e = &events[i];
        if (!(e->used && e->enabled && e->cls == cls && e->spec == spec)) continue;
        if (e->mode == EV_MD_INTR) rt_call_guest(e->func, 0, 0);
        else if (e->mode == EV_MD_NOINTR) e->pending = 1;
        else
            rt_abort("bios_event_deliver: event 0x%08x spec %u has mode 0x%x; only 0x1000 and 0x2000 are modelled",
                     cls, spec, e->mode);
    }
}

static BiosEvent *event_of(Cpu *c, const char *name) {
    u32 h = c->r[4];
    u32 slot = h - EV_HANDLE_BASE;
    if (h < EV_HANDLE_BASE || slot >= EV_SLOTS || !events[slot].used)
        rt_abort("BIOS %s: invalid event handle 0x%08x (ra=0x%08x)", name, h, c->r[31]);
    return &events[slot];
}

void rt_bios(Cpu *c, u32 addr) {
    u32 n = c->r[9] & 0xFFu;
    char table;
    switch (addr & 0xFFu) {
    case 0xA0: table = 'A'; break;
    case 0xB0: table = 'B'; break;
    case 0xC0: table = 'C'; break;
    default: rt_abort("rt_bios called for address 0x%08x, not a BIOS vector", addr); return;
    }
    if (card_bios_call(c, table, n)) goto traced; /* the memory card and file calls (card.c) */
    switch (((u32)table << 8) | n) {
    case 'A' << 8 | 0x44: /* FlushCache: nothing to flush natively. No return value. */
        c->r[2] = 0;
        break;
    case 'A' << 8 | 0x49: /* GPU_cw(cmd): GP0 command word; the GPU HLE does not need it. Return value unknown: 0. */
        c->r[2] = 0;
        break;
    case 'A' << 8 | 0x70: /* _bu_init: memory card BIOS init, no card here. Return value unknown: 0. */
        c->r[2] = 0;
        break;
    case 'A' << 8 | 0x72: /* CdRemove: no drive state to tear down. Return value unknown: 0. */
        c->r[2] = 0;
        break;

    case 'B' << 8 | 0x08: { /* OpenEvent(class, spec, mode, func) -> handle, or -1 when the table is full */
        u32 i;
        for (i = 0; i < EV_SLOTS && events[i].used; i++) {}
        if (i == EV_SLOTS) {
            c->r[2] = 0xFFFFFFFFu;
            break;
        }
        events[i].cls = c->r[4];
        events[i].spec = c->r[5];
        events[i].mode = c->r[6];
        events[i].func = c->r[7];
        events[i].used = 1;
        events[i].enabled = 0;
        events[i].pending = 0;
        c->r[2] = EV_HANDLE_BASE | i;
        break;
    }
    case 'B' << 8 | 0x09: /* CloseEvent(handle) -> 1 */
        event_of(c, "CloseEvent")->used = 0;
        c->r[2] = 1;
        break;
    case 'B' << 8 | 0x0A: /* WaitEvent(handle) -> 1. Does not block: nothing is delivered in R2. */
        event_of(c, "WaitEvent");
        c->r[2] = 1;
        break;
    case 'B' << 8 | 0x0B: { /* TestEvent(handle) -> 1 and the delivery is consumed if one is pending, else 0 */
        BiosEvent *e = event_of(c, "TestEvent");
        c->r[2] = e->pending;
        e->pending = 0;
        break;
    }
    case 'B' << 8 | 0x0C: /* EnableEvent(handle) -> 1 */
        event_of(c, "EnableEvent")->enabled = 1;
        c->r[2] = 1;
        break;
    case 'B' << 8 | 0x0D: { /* DisableEvent(handle) -> 1 */
        /* libspu SpuQuit closes its DMA event and THEN disables it (trace of live session 20261115-162659,
         * leaving the attract demo: B09 f1000000, B0d f1000000). The real BIOS does not check the slot is
         * open, so a closed slot in range is a no-op here; an out-of-range handle still aborts. */
        u32 slot = c->r[4] - EV_HANDLE_BASE;
        if (c->r[4] >= EV_HANDLE_BASE && slot < EV_SLOTS && !events[slot].used)
            rt_trace("bios DisableEvent of closed handle 0x%08x (ra=0x%08x): no-op", c->r[4], c->r[31]);
        else event_of(c, "DisableEvent")->enabled = 0;
        c->r[2] = 1;
        break;
    }
    case 'B' << 8 | 0x19: /* HookEntryInt(addr): record. No return value: 0. */
        hook_entry_int = c->r[4];
        c->r[2] = 0;
        break;
    case 'B' << 8 | 0x20: /* UnDeliverEvent(class, spec): nothing is delivered, so a no-op. Return value unknown: 0. */
        c->r[2] = 0;
        break;
    case 'B' << 8 | 0x4A: /* InitCARD2(pad_enable): no card. Return value unknown: 0. */
    case 'B' << 8 | 0x4B: /* StartCARD2. Return value unknown: 0. */
        c->r[2] = 0;
        break;
    case 'B' << 8 | 0x5B: /* ChangeClearPAD(int). Return value unknown: 0. */
        c->r[2] = 0;
        break;

    case 'C' << 8 | 0x02: /* SysEnqIntRP(priority, struct): there is no BIOS interrupt queue natively. Return value unknown: 0. */
    case 'C' << 8 | 0x03: /* SysDeqIntRP(priority, struct). Return value unknown: 0. */
        c->r[2] = 0;
        break;
    case 'C' << 8 | 0x0A: { /* ChangeClearRCnt(t, flag) -> previous flag */
        u32 t = c->r[4];
        if (t >= 4) rt_abort("BIOS ChangeClearRCnt: counter %u out of range (ra=0x%08x)", t, c->r[31]);
        c->r[2] = clear_rcnt[t];
        clear_rcnt[t] = c->r[5];
        break;
    }
    default:
        rt_abort("BIOS call %c(0x%02x) is not implemented (a0=0x%08x a1=0x%08x ra=0x%08x)", table, n,
                 c->r[4], c->r[5], c->r[31]);
        return;
    }
traced:
    (void)hook_entry_int;
    rt_trace("bios %c%02x a0=%08x a1=%08x", table, n, c->r[4], c->r[5]);
}

/* Save state (savestate.h). Saves: the event table (class, spec, mode, handler, used/enabled/pending), the
 * HookEntryInt argument and the ChangeClearRCnt flags. Nothing is left out: the file has no host-only state.
 * BiosEvent has no pointer member, so the table is saved whole. BiosEvent is 19 bytes padded to 20 and the padding
 * byte IS saved: it is 0 (static storage) and no field store writes it, so saves are deterministic; a load copies
 * whatever the file holds there, and nothing reads it. */
#include "savestate.h"

void bios_ss(SsIo *io) {
    SS_ARR(io, events);
    SS(io, hook_entry_int);
    SS_ARR(io, clear_rcnt);
}
