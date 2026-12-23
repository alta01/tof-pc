/* Music preview (quick menu Music list). Contract: preview.h.
 *
 * The quick menu pauses the guest, and with it the game's music: the BGM driver is guest code (timer-2 handler
 * 8007e50c, docs/AUDIO.md) and the SPU is only mixed as the guest runs, so the game cannot play a song while the menu
 * is open without running the game. A preview therefore plays the track's render instead: tools/audio_render.py made it
 * by playing the same song through r3 and encoding the output, so it is the same music. It plays on a logical audio
 * device of its own (as gameui.c's menu sounds do), never on audio_sdl.c's game stream, which stays paused; when the
 * menu closes the game's music goes on from where it was paused. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO /* the file is read with SDL_LoadFile (UTF-8 paths on Windows) and decoded from memory */
#include "third_party/dr_mp3.h"

#include "preview.h"

#define AHEAD_MS 250u        /* audio queued ahead of the device */
#define CHUNK_FRAMES 4096u   /* frames decoded per read */
#define MAX_FILE (64u << 20) /* a 180 s render is a few MB */

static int muted;
static SDL_AudioStream *stream;
static drmp3 mp3;
static int decoding;  /* mp3 is initialised */
static void *data;    /* the file, kept for drmp3 (it decodes from this memory) */
static int at_end;    /* every frame has been decoded and queued */
static unsigned ahead_bytes;
static int audio_up;  /* SDL's audio subsystem is initialised (once; r3 quits SDL at exit) */

void preview_set_mute(int on) { muted = on != 0; }

void preview_stop(void) {
    if (stream) SDL_DestroyAudioStream(stream); /* also closes its logical device */
    stream = NULL;
    if (decoding) drmp3_uninit(&mp3);
    decoding = 0;
    SDL_free(data);
    data = NULL;
    at_end = 0;
}

static int is_mp3(const char *path) {
    size_t n = strlen(path);
    return n > 4 && path[n - 4] == '.' && (path[n - 3] | 0x20) == 'm' && (path[n - 2] | 0x20) == 'p' && path[n - 1] == '3';
}

const char *preview_start(const char *path) {
    size_t size = 0;
    SDL_AudioSpec spec;
    preview_stop();
    if (muted) return "Sound is off (--mute).";
    if (!path || !is_mp3(path)) return "Only .mp3 renders can be previewed.";
    if (!(data = SDL_LoadFile(path, &size)) || size > MAX_FILE) {
        fprintf(stderr, "r3: preview: cannot read %s: %s\n", path, data ? "too large" : SDL_GetError());
        preview_stop();
        return "Cannot read this track's render.";
    }
    if (!drmp3_init_memory(&mp3, data, size, NULL)) {
        fprintf(stderr, "r3: preview: %s is not an MP3 dr_mp3 can decode\n", path);
        preview_stop();
        return "Cannot decode this track's render.";
    }
    decoding = 1;
    if (!mp3.sampleRate || mp3.channels < 1 || mp3.channels > 2) {
        fprintf(stderr, "r3: preview: %s: %u Hz, %u channels: not supported\n", path, mp3.sampleRate, mp3.channels);
        preview_stop();
        return "Cannot decode this track's render.";
    }
    spec.format = SDL_AUDIO_S16;
    spec.channels = (int)mp3.channels;
    spec.freq = (int)mp3.sampleRate;
    if ((!audio_up && !(audio_up = SDL_InitSubSystem(SDL_INIT_AUDIO))) ||
        !(stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL))) {
        fprintf(stderr, "r3: preview: no audio output: %s\n", SDL_GetError());
        preview_stop();
        return "No audio output for the preview.";
    }
    ahead_bytes = (unsigned)((unsigned long long)mp3.sampleRate * mp3.channels * 2u * AHEAD_MS / 1000u);
    preview_pump(); /* queue the start before the device runs */
    SDL_ResumeAudioStreamDevice(stream);
    fprintf(stderr, "r3: preview: playing %s (%u Hz, %u ch)\n", path, mp3.sampleRate, mp3.channels);
    return NULL;
}

int preview_pump(void) {
    static drmp3_int16 buf[CHUNK_FRAMES * 2];
    if (!stream) return 0;
    while (!at_end && SDL_GetAudioStreamQueued(stream) < (int)ahead_bytes) {
        drmp3_uint64 got = drmp3_read_pcm_frames_s16(&mp3, CHUNK_FRAMES, buf);
        if (!got) {
            at_end = 1;
            SDL_FlushAudioStream(stream);
            break;
        }
        SDL_PutAudioStreamData(stream, buf, (int)(got * mp3.channels * sizeof buf[0]));
    }
    if (at_end && SDL_GetAudioStreamQueued(stream) <= 0) { /* played to its end */
        preview_stop();
        return 0;
    }
    return 1;
}
