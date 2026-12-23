/* libetc replacements: callback registration, VSync, root counters.
 *
 * The original wrappers (80086e0c/3c/6c/9c) are one-line trampolines through a table of function
 * pointers at *0x800A17C8 (=0x800A17A8): +0xC reset, +8 interrupt, +4 DMA, +0x14 VSync. Return
 * conventions below are read from those targets' listings. */
#include "actorpal.h"
#include "assist.h"
#include "dialog.h"
#include "gp0.h"
#include "input.h"
#include "rtb1.h"
#include "sound.h"

static u32 frames;

u32 libetc_frames(void) { return frames; }

RtVsyncHook rt_vsync_hook;

/* ---- callbacks ---- */
#define IRQ_SLOTS 16u
#define DMA_SLOTS 8u
static u32 irq_cb[IRQ_SLOTS];  /* InterruptCallback targets: stored, never delivered in R2 */
static u32 dma_cb[DMA_SLOTS];  /* DMACallback targets: stored, never delivered (DMA is synchronous) */
static u32 vsync_cb;
static u32 vsync_pending;      /* frames whose callback could not run yet */
static int reset_done;

/* ResetCallback (80086e0c -> impl 80086fa0): the first call initialises the callback tables and
 * the VSync counter (80087050..: 0x800A1808 = 0) and returns the address of libetc's static
 * state (0x800A0740); every later call does nothing and returns 0 (80086fbc: v0 = 0 when the
 * init flag at 0x800A0740 is already set). */
void hle_ResetCallback(Cpu *c) {
    if (reset_done) {
        c->r[2] = 0;
        return;
    }
    reset_done = 1;
    memset(irq_cb, 0, sizeof irq_cb);
    memset(dma_cb, 0, sizeof dma_cb);
    vsync_cb = 0;
    vsync_pending = 0;
    frames = 0;
    c->r[2] = 0x800A0740u;
}

/* InterruptCallback(irq, func) (80086e3c -> impl 80087248): table[irq] = func, returns the
 * previous entry (80087284: v0 = s4 = old). Hardware has 11 interrupt sources. */
void hle_InterruptCallback(Cpu *c) {
    u32 irq = c->r[4];
    if (irq > 10) rt_abort("InterruptCallback: irq %u out of range (ra=0x%08x)", irq, c->r[31]);
    c->r[2] = irq_cb[irq];
    irq_cb[irq] = c->r[5];
}

/* DMACallback(dma, func) (80086e6c -> impl 80087868): table[dma] = func, returns the previous
 * entry (80087904/8008790c: v0 = a3 = old). Seven DMA channels. */
void hle_DMACallback(Cpu *c) {
    u32 dma = c->r[4];
    if (dma > 6) rt_abort("DMACallback: channel %u out of range (ra=0x%08x)", dma, c->r[31]);
    c->r[2] = dma_cb[dma];
    dma_cb[dma] = c->r[5];
}

/* VSyncCallback(func) (80086e9c -> impl 80087640 with a0=4): stores func, returns the previous
 * (80087650 loads it into v0 and nothing overwrites v0). */
void hle_VSyncCallback(Cpu *c) {
    c->r[2] = vsync_cb;
    vsync_cb = c->r[4];
}

int libetc_deliver_pending(void) {
    if (!vsync_pending) return 0;
    vsync_pending--;
    if (vsync_cb) rt_call_guest(vsync_cb, 0, 0);
    return 1;
}

/* ---- root counters ----
 * SetRCnt/StartRCnt/StopRCnt/ResetRCnt return 1 for counters 0..2 and 0 otherwise, as the
 * originals do (800833ec, 800834c0, 800834f0 always 1, 80083524). Counter 2 is the sound tick:
 * SetRCnt/StartRCnt/StopRCnt program the guest clock's timer (sound.c); the other counters are
 * only virtual (below).
 *
 * GetRCnt has no hardware behind it, so it returns a deterministic virtual 16-bit count: each
 * counter gains 0x100 per VSync frame and 1 per GetRCnt call on it (so a loop waiting on a
 * counter makes progress); ResetRCnt zeroes it. No wall-clock time anywhere. */
#define RC_PER_FRAME 0x100u
static u16 rcnt[3];

void hle_SetRCnt(Cpu *c) {
    u32 t = c->r[4] & 0xFFFFu;
    rt_trace("libetc SetRCnt t=%u target=%04x mode=%04x", t, c->r[5] & 0xFFFFu, c->r[6]);
    if (t == 2) sound_timer2_set(c->r[5] & 0xFFFFu, c->r[6]);
    c->r[2] = t < 3;
}

void hle_GetRCnt(Cpu *c) {
    u32 t = c->r[4] & 0xFFFFu;
    if (t >= 3) {
        c->r[2] = 0;
        return;
    }
    c->r[2] = rcnt[t]++;
}

void hle_StartRCnt(Cpu *c) {
    u32 t = c->r[4] & 0xFFFFu;
    rt_trace("libetc StartRCnt t=%u", t);
    if (t == 2) sound_timer2_run(1);
    c->r[2] = t < 3;
}

void hle_StopRCnt(Cpu *c) {
    rt_trace("libetc StopRCnt t=%u", c->r[4] & 0xFFFFu);
    if ((c->r[4] & 0xFFFFu) == 2) sound_timer2_run(0);
    c->r[2] = 1;
}

void hle_ResetRCnt(Cpu *c) {
    u32 t = c->r[4] & 0xFFFFu;
    if (t < 3) rcnt[t] = 0;
    rt_trace("libetc ResetRCnt t=%u", t);
    c->r[2] = t < 3;
}

/* VSync(mode): mode<0 frame counter; 1 horizontal-retrace count (fixed 0 here); 0 or >1 advance
 * max(mode,1) frames and return the frame counter. For each advanced frame: the frame counter
 * increments, the VSync callback runs once (a0 = a1 = 0) -- or, if delivery is not allowed right
 * now (inside a callback or a critical section), is marked pending and runs at the next
 * allowed rt_poll -- then the runtime polls (CD events etc.). The frame advances the guest clock
 * (sound_frame) and raises the CD device clock to it (rt_time_sync). Every call with mode >= 0 ends by
 * calling rt_vsync_hook. */
void task_chainlog(Cpu *c, s32 mode); /* declared here, not in rtx.h: headers are part of the decomp cache key */

void hle_VSync(Cpu *c) {
    s32 mode = (s32)c->r[4];
    if (mode < 0) {
        c->r[2] = frames;
        return;
    }
    if (mode == 1) {
        c->r[2] = 0;
    } else {
        s32 n = mode > 1 ? mode : 1;
        for (s32 i = 0; i < n; i++) {
            frames++;
            for (u32 t = 0; t < 3; t++) rcnt[t] = (u16)(rcnt[t] + RC_PER_FRAME);
            pad_vsync(frames);
            assist_vsync(frames);
            actorpal_vsync(frames); /* mod actor palettes: returns at once with no rule */
            dialog_vsync(frames); /* F-DIALOG: returns at once with every dialogue option off */
            sound_frame();
            rt_time_sync();
            if (vsync_cb) {
                if (rt_in_callback() || rt_in_critical()) vsync_pending++;
                else rt_call_guest(vsync_cb, 0, 0);
            }
            rt_progress();
            rt_poll(c);
        }
        rt_stats.vsyncs++;
        c->r[2] = frames;
    }
    task_chainlog(c, mode); /* S0 diagnostic, off unless TOF_CHAINLOG is set (task.c) */
    if (rt_vsync_hook) {
        u32 saved = c->r[2];
        rt_vsync_hook(c, c->r[31], mode, frames);
        c->r[2] = saved;
    }
}

/* Save state (savestate.h). Saves: the frame counter, the IRQ/DMA/VSync callback targets (guest addresses),
 * the VSync callbacks owed (vsync_pending), whether ResetCallback has run, and the virtual root counters.
 * Leaves out rt_vsync_hook: a function pointer the harness sets, not machine state. */
#include "savestate.h"

void etc_ss(SsIo *io) {
    SS(io, frames);
    SS_ARR(io, irq_cb);
    SS_ARR(io, dma_cb);
    SS(io, vsync_cb);
    SS(io, vsync_pending);
    SS(io, reset_done);
    SS_ARR(io, rcnt);
}
