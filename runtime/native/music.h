/* Music override: play one BGM song the way the game's own BGM native does (event-script native n0c9), from outside
 * the script. The entry point for a quick-menu music picker and for local audio extraction (tools/audio_render.py).
 * See music.c for the steps and the listing addresses, and docs/AUDIO.md for the whole audio map. */
#ifndef TOF_MUSIC_H
#define TOF_MUSIC_H

#include "rt.h"

/* Queue a song for the next video-frame boundary (pad_vsync). A song is two archive files: its sample bank (ADPCM,
 * streamed into SPU RAM) and its BGMPACK (instrument table + sequence, copied into the game's music buffer). id is
 * the song id the game keeps at 0x800A7AD0 (the music-list entry's first field; the map loader compares it on an
 * area change). Returns 1 when queued, 0 when refused (sizes out of range). A later request replaces a pending one.
 * The song plays until the game's next music trigger (n0c9) or an area change whose first song id differs. */
int music_request(u32 bank_lba, u32 bank_size, u32 pack_lba, u32 pack_size, u32 id);

/* Called by pad_vsync once per advanced video frame. Applies a pending request (or TOF_MUSIC_PLAY, read once). A request
 * that cannot run (disc read fails, the file is not a BGMPACK, no music buffer, game heap full) is logged to stderr and
 * dropped with the guest unchanged; it never aborts. Only a malformed TOF_MUSIC_PLAY value (diagnostic path) aborts. */
void music_apply(u32 frame);

/* TOF_SFX_PLAY (extraction only): stop the BGM, optionally load an effect bank into a slot, then play effects one per
 * gap. Called by pad_vsync after music_apply. See music.c. */
void sfx_apply(u32 frame);

#endif
