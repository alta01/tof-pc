/* The music track list for the quick-menu music picker (qmenu.c), read from out/audio/tracks.json and nothing else.
 *
 * tracks.json ("tof-audio 0", docs/AUDIO.md#track-list-tracksjson) is the single source of the track list for Scene
 * Studio and for this picker; tools/audio_tracks.py is the only code that writes it. This reader takes from each
 * "music" entry its n, its name (null: the label is "Music <n>"), its file (the render the menu's Square preview plays;
 * a bare audio file name beside tracks.json, else the file is refused) and the five music_request values in its
 * "recomp" object, and skips everything else (other fields, the "sfx" list). A music entry with no recomp values is left out
 * (counted in TrackList.skipped), not fatal; one with only some of them is a broken file. A file that breaks the format is refused whole,
 * with the reason: the picker then lists nothing rather than a partial or guessed list. Pure C, no SDL, no guest
 * state, so a test driver (trackstest.c) links it alone. */
#ifndef TOF_TRACKS_H
#define TOF_TRACKS_H

#define TRACKS_FORMAT "tof-audio 0"
#define TRACKS_MAX 1024          /* music entries; more is refused */
#define TRACKS_MAX_BYTES (64u << 20)

typedef struct Track {
    int n;                       /* the entry's n (1..), unique; the list is sorted by it */
    char id[33];                 /* the entry's id, for logs */
    char label[64];              /* the name, or "Music <n>" when name is null; non-ASCII shown as '?' */
    int named;                   /* 1: label is the entry's name; 0: it is "Music <n>" */
    char file[65];               /* the render's bare file name beside tracks.json, or "" (not rendered) */
    unsigned song_id, bank_lba, bank_size, pack_lba, pack_size; /* recomp: music_request's arguments */
} Track;

typedef struct TrackList {
    Track *t;
    int count;
    int skipped;                 /* music entries left out because their "recomp" has no music_request values */
} TrackList;

/* Read path into *out (replacing what it held). NULL on success, else the reason (static text; *out is then empty). */
const char *tracks_load(const char *path, TrackList *out);
void tracks_free(TrackList *l);

#endif
