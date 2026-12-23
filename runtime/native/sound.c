/* Guest clock, timer-2 sound tick and audio sinks (R4 Track C).
 *
 * The guest clock (rt_cycles, CPU cycles at 33868800 Hz) advances only in sound_frame(), once per
 * advanced video frame, by CYCLES_PER_FRAME (sound.h). Nothing here reads wall time.
 *
 * Timer 2 (the game's sound sequencer tick). SetRCnt(2, target, mode) [listing 800833ec]: when
 * mode bit 0 is clear the counter mode is 0x248 = ZRET (bit 3) | REPT (bit 6) | PSCL (bit 9, clock
 * sysclock/8), else 0x48 (no prescale); mode bit 0x1000 adds CMP (bit 4, IRQ at target). With ZRET
 * the counter counts 0..target inclusive [page timers.txt "ZRET ... up to (including) the selected
 * target value"], so one tick every (target + 1) * div CPU cycles; the game's 0x44E8 / mode 0x1000
 * gives 0x44E9 * 8 = 141128. Ticks are counted from the StartRCnt cycle: tick k (k >= 1) is due at
 * start + k * period.
 *
 * Each tick is delivered as BIOS event class 0xF2000002, spec 2 (bios_event_fire). If delivery is
 * not allowed (inside a guest callback or between EnterCriticalSection and ExitCriticalSection)
 * the tick is counted pending and runs later from sound_deliver_pending, one handler call per
 * tick: pending ticks are never merged or dropped. (Real hardware latches an interrupt in one
 * I_STAT bit, so two ticks lost to a long critical section would merge; the contract asks for
 * exact counts instead.) Whether the event is enabled is checked when the handler would run: a
 * disabled event gets no call and the tick is not remembered.
 *
 * Samples: SPU sample n is the one at cycle 768 * n. Before a tick's handler runs, spu_render has
 * produced exactly floor(tick_cycle / 768) samples since cycle 0, so register writes made by the
 * handler land at the right sample; at the end of the frame rendering continues to
 * floor(frame_end / 768). Samples go to the WAV file (if open) and to sound_audio_sink (if set). */
#include <stdio.h>

#include "rtb1.h"
#include "sound.h"
#include "spu.h"

#define TICK_CLASS 0xF2000002u
#define TICK_SPEC 2u
#define RENDER_CHUNK 2048u

u64 rt_cycles;
SoundSink sound_audio_sink;
void (*sound_mix)(s16 *lr, u32 n);

static struct {
    int configured; /* SetRCnt(2) seen */
    int irq;        /* mode bit 0x1000: IRQ at target */
    u32 period;     /* CPU cycles between ticks */
    int running;
    u64 next;       /* cycle of the next tick */
} t2;
static u32 pending;       /* ticks that were due while delivery was not allowed */
static u64 samples_done;  /* samples handed out so far (= floor of the last render target) */

/* ---- WAV ---- */
static FILE *wav;
static u32 wav_bytes;

static void put32(u8 *p, u32 v) {
    p[0] = (u8)v, p[1] = (u8)(v >> 8), p[2] = (u8)(v >> 16), p[3] = (u8)(v >> 24);
}

static void wav_header(u8 *h, u32 data_bytes) {
    memcpy(h, "RIFF", 4);
    put32(h + 4, 36u + data_bytes);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16u);
    h[20] = 1, h[21] = 0; /* PCM */
    h[22] = 2, h[23] = 0; /* stereo */
    put32(h + 24, SPU_RATE);
    put32(h + 28, SPU_RATE * 4u); /* bytes per second */
    h[32] = 4, h[33] = 0;         /* block align */
    h[34] = 16, h[35] = 0;        /* bits */
    memcpy(h + 36, "data", 4);
    put32(h + 40, data_bytes);
}

int sound_wav_open(const char *path) {
    u8 h[44];
    if (wav) sound_wav_close();
    wav = fopen(path, "wb");
    if (!wav) return -1;
    wav_bytes = 0;
    wav_header(h, 0);
    if (fwrite(h, 1, 44, wav) != 44) {
        fclose(wav);
        wav = 0;
        return -1;
    }
    return 0;
}

void sound_wav_close(void) {
    u8 h[44];
    if (!wav) return;
    wav_header(h, wav_bytes);
    if (fseek(wav, 0, SEEK_SET) || fwrite(h, 1, 44, wav) != 44) rt_abort("sound: cannot patch the WAV header");
    fclose(wav);
    wav = 0;
}

static void wav_write(const s16 *lr, u32 n) {
    u8 buf[RENDER_CHUNK * 4u];
    if (!wav) return;
    if ((u64)wav_bytes + (u64)n * 4u > 0xFFFFFFFFu - 36u) rt_abort("sound: WAV data exceeds 4 GB");
    for (u32 i = 0; i < n * 2u; i++) {
        buf[2 * i] = (u8)(u16)lr[i];
        buf[2 * i + 1] = (u8)((u16)lr[i] >> 8);
    }
    if (fwrite(buf, 4, n, wav) != n) rt_abort("sound: WAV write failed");
    wav_bytes += n * 4u;
}

/* ---- rendering ---- */
static void render_to(u64 target) {
    static s16 buf[RENDER_CHUNK * 2u];
    while (samples_done < target) {
        u64 left = target - samples_done;
        u32 n = left > RENDER_CHUNK ? RENDER_CHUNK : (u32)left;
        spu_render(buf, n);
        samples_done += n;
        if (sound_mix) sound_mix(buf, n);
        wav_write(buf, n);
        if (sound_audio_sink) sound_audio_sink(buf, n);
    }
}

/* ---- timer 2 ---- */
void sound_timer2_set(u32 target, u32 mode) {
    /* 800833ec: mode bit 0 clear -> counter mode 0x248 (sysclock/8), set -> 0x48 (sysclock). */
    u32 div = (mode & 1u) ? 1u : 8u;
    if (target > 0xFFFFu) rt_abort("sound: SetRCnt(2) target 0x%x does not fit 16 bits", target);
    t2.configured = 1;
    t2.irq = (mode & 0x1000u) != 0;
    t2.period = (target + 1u) * div;
    if (t2.running) t2.next = rt_cycles + t2.period; /* a mode write resets the counter [page timers.txt] */
}

void sound_timer2_run(int on) {
    if (!on) {
        t2.running = 0;
        return;
    }
    if (!t2.configured) rt_abort("sound: StartRCnt(2) before SetRCnt(2)");
    if (t2.running) return; /* StartRCnt only unmasks the IRQ [listing 800834c0]: the phase is kept */
    t2.running = 1;
    t2.next = rt_cycles + t2.period;
}

static int fire(void) {
    return bios_event_fire(TICK_CLASS, TICK_SPEC) != 0;
}

void sound_frame(void) {
    u64 frame_end = rt_cycles + CYCLES_PER_FRAME;
    while (t2.running && t2.irq && t2.next <= frame_end) {
        u64 t = t2.next;
        t2.next += t2.period;
        render_to(t / SPU_CYCLES_PER_SAMPLE);
        rt_cycles = t;
        if (rt_in_callback() || rt_in_critical()) pending++;
        else fire();
    }
    render_to(frame_end / SPU_CYCLES_PER_SAMPLE);
    rt_cycles = frame_end;
}

int sound_deliver_pending(void) {
    while (pending) {
        pending--;
        if (fire()) return 1;
    }
    return 0;
}

/* Save state (savestate.h). Saves the guest clock (rt_cycles), the timer-2 state t2 field by field (the struct has
 * padding), the pending tick count and samples_done. Leaves out sound_audio_sink and sound_mix
 * (host hooks), wav / wav_bytes (host file) and the render buffer buf (dead between calls). */
#include "savestate.h"

void sound_ss(SsIo *io) {
    SS(io, rt_cycles);
    SS(io, t2.configured);
    SS(io, t2.irq);
    SS(io, t2.period);
    SS(io, t2.running);
    ss_refuse(io, t2.running && t2.period == 0, "timer 2 runs with period 0 (sound_frame would never finish)");
    SS(io, t2.next);
    /* sound_frame leaves next past rt_cycles, and a mode write or StartRCnt sets it to rt_cycles + period: an older
     * next would make the next frame deliver every tick since then */
    ss_refuse(io, t2.running && t2.irq && t2.next < rt_cycles, "timer 2 next tick %llu is before the clock %llu",
              (unsigned long long)t2.next, (unsigned long long)rt_cycles);
    SS(io, pending);
    /* sound_deliver_pending runs a guest callback for each: more than one frame can add would freeze the game */
    ss_refuse(io, pending > CYCLES_PER_FRAME, "%u timer 2 ticks pending is above %u", pending, CYCLES_PER_FRAME);
    SS(io, samples_done);
    /* render_to brings samples_done to rt_cycles / SPU_CYCLES_PER_SAMPLE before every change of rt_cycles: any other
     * value would render (or skip) that many samples at once */
    ss_refuse(io, samples_done != rt_cycles / SPU_CYCLES_PER_SAMPLE, "samples_done %llu, the clock says %llu",
              (unsigned long long)samples_done, (unsigned long long)(rt_cycles / SPU_CYCLES_PER_SAMPLE));
}
