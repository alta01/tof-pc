/* Music preview for the quick menu's Music list (qmenu.c; r3.exe only, SDL). Square on a track plays its render, the
 * <id>.mp3 that tools/audio_render.py writes beside tracks.json (the entry's "file"), on an audio stream of its own.
 * Host output only: it never touches the guest, the game's own audio (paused while the menu is open) or tracks.json.
 * The render is decoded from memory with dr_mp3 (third_party/dr_mp3.h, public domain or MIT-0). */
#ifndef TOF_PREVIEW_H
#define TOF_PREVIEW_H

/* r3 --mute: preview_start then refuses ("sound is off"). */
void preview_set_mute(int on);

/* Stop any preview and start the file at path (UTF-8) from its beginning. NULL when it plays; else a short reason for
 * the menu's status line (static text): sound off, not an .mp3, cannot read or decode it, no audio device. */
const char *preview_start(const char *path);

/* Keep the stream fed (about 0.25 s ahead). Call once per menu frame. 1 while it plays; 0 when nothing plays, and once
 * the render has played to its end (the preview then stops itself). */
int preview_pump(void);

/* Stop the preview and free it. Safe when nothing plays. */
void preview_stop(void);

#endif
