/* R4 contract: the guest clock, the timer-2 sound tick and the audio sinks (sound.c, Track C).
 *
 * Clock (CPU cycles, 33868800 Hz). Each advanced video frame is CYCLES_PER_FRAME:
 *     263 lines * 3413 video cycles at 53.693175 MHz = 263*3413*33868800/53693175 = 566203.78
 * (out/ref/graphicsprocessingunitgpu.txt "GPU Timings"; NTSC non-interlaced). Rounded to 566204;
 * the 59.817 Hz this gives vs the page's 59.826 Hz table is an open item (R5 settles it).
 * Timer 2: SetRCnt(2, 0x44E8, 0x1000) programs sysclock/8 with reset-after-target (listing
 * 800833ec -> mode 0x248); the counter counts 0..target inclusive (out/ref/timers.txt), so the
 * period is (0x44E8 + 1) * 8 = 141128 cycles (239.986 Hz). SPU samples are 768 cycles each. */
#ifndef TOF_SOUND_H
#define TOF_SOUND_H

#include "rtx.h"

#define CYCLES_PER_FRAME 566204u

extern u64 rt_cycles; /* guest cycles so far */

/* libetc.c: called once per advanced video frame (after pad_vsync, before the VSync callback).
 * Advances rt_cycles by CYCLES_PER_FRAME; delivers every timer-2 tick that falls inside the frame
 * (deferred if delivery is not allowed now); renders SPU samples up to each tick and to the frame
 * end, handing them to the sinks. */
void sound_frame(void);

/* rt.c: deliver one deferred tick; 1 if one ran (called only when delivery is allowed). */
int sound_deliver_pending(void);

/* libetc.c: timer-2 programming from the SetRCnt/StartRCnt/StopRCnt HLEs. */
void sound_timer2_set(u32 target, u32 mode);
void sound_timer2_run(int on);

/* Sinks. sound_wav_open writes 44100 Hz s16 stereo PCM, header patched at close. The audio sink
 * (audio_sdl.c, r3 only) receives the same samples. */
int sound_wav_open(const char *path);
void sound_wav_close(void);
typedef void (*SoundSink)(const s16 *lr, u32 n);
extern SoundSink sound_audio_sink;

/* Host sounds (jingle.c): when set, adds into the samples just rendered, before the WAV and the sink get them. The SPU
 * and its log never see it. */
extern void (*sound_mix)(s16 *lr, u32 n);

/* audio_sdl.c (r3.exe only): SDL3 audio stream at 44100 Hz s16 stereo; sets sound_audio_sink. */
int audio_sdl_open(void);
void audio_sdl_close(void);
void audio_sdl_pause(int on); /* quick menu: 1 pauses the stream, 0 clears its queue and resumes; no stream = nothing */

#endif
