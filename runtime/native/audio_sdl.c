/* SDL3 audio output (R4 Track C, r3.exe only): one playback stream, 44100 Hz s16 stereo.
 *
 * sound.c hands over every rendered chunk through sound_audio_sink. The guest never waits on audio
 * and never sees wall time, so the queue is bounded by dropping: when the stream already holds
 * more than MAX_QUEUED_BYTES (0.5 s), the incoming chunk is dropped (drop-newest; SDL3 streams
 * cannot discard their oldest data without clearing everything). The drop count is printed at
 * close. In normal running r3's pacing (CYCLES_PER_FRAME / 33868800 s per frame) keeps the queue
 * at about one frame, so nothing is dropped. */
#include <SDL3/SDL.h>
#include <stdio.h>

#include "sound.h"

#define MAX_QUEUED_BYTES (44100 * 4 / 2)

static SDL_AudioStream *stream;
static u64 dropped_samples;

static void sink(const s16 *lr, u32 n) {
    if (!stream) return;
    if (SDL_GetAudioStreamQueued(stream) > MAX_QUEUED_BYTES) {
        dropped_samples += n;
        return;
    }
    SDL_PutAudioStreamData(stream, lr, (int)(n * 4u));
}

int audio_sdl_open(void) {
    SDL_AudioSpec spec;
    if (stream) return 0;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        fprintf(stderr, "audio: SDL_InitSubSystem failed: %s\n", SDL_GetError());
        return -1;
    }
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = 44100;
    stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, 0, 0);
    if (!stream) {
        fprintf(stderr, "audio: cannot open playback stream: %s\n", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }
    SDL_ResumeAudioStreamDevice(stream);
    sound_audio_sink = sink;
    return 0;
}

/* The quick menu (qmenu.c) pauses the guest, so the stream is paused too and its queue is dropped on resume (what was
 * queued at the pause is a fraction of a second old). Output only: nothing here touches the guest. */
void audio_sdl_pause(int on) {
    if (!stream) return;
    if (on) SDL_PauseAudioStreamDevice(stream);
    else {
        SDL_ClearAudioStream(stream);
        SDL_ResumeAudioStreamDevice(stream);
    }
}

void audio_sdl_close(void) {
    if (!stream) return;
    sound_audio_sink = 0;
    SDL_DestroyAudioStream(stream);
    stream = 0;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    if (dropped_samples) fprintf(stderr, "audio: dropped %llu samples (queue was full)\n", (unsigned long long)dropped_samples);
}
