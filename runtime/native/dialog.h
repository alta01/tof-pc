/* Dialogue conveniences (F-DIALOG): text speed, visual-novel style auto-advance of already-read messages, and
 * Start-to-skip for cutscenes. All opt-in, default off; off = no guest reads that matter and no guest writes, so the
 * game runs exactly as without this file. Engine facts: docs/DIALOGUE.md (mapped 2026-11-29).
 *
 * The game's message engine (8005b318, once per 30 Hz logic tick) drives up to *0x800A7D20 windows of 0xCC bytes at
 * *0x800A7D44. Per window: +0x00 u8 active, +0x01 u8 state (jump table 0x8009564C: 0 idle, 1 open, 2 printing,
 * 3 page scroll, 4 close, 5 ?, 6 waiting for confirm at a page break, 7 waiting for confirm at the message end,
 * 8 choice cursor), +0x11 u8 characters per tick (scripts set 1..2; the game's own "hurry" on a confirm press sets 12
 * and keeps the old value in +0x12), +0x18 s16 pause ticks left ({03 nn} in the text), +0x1b u8 1 = this message
 * may not be hurried (timed with the scene), +0x28 u32 bytes left, +0x2c u32 pointer to the next byte. The text is
 * ASCII + 0x30 with control bytes 0x01 (page break), 0x02 (end), 0x03 nn (pause), 0x0d (newline).
 * Confirm is logical button 0x80 of the game's pad word 0x800A7C86 (Cross with the default button config).
 *
 * Message key: E = +0x2c + +0x28 is the message's end and stays fixed while the message prints and waits. The key
 * is FNV-1a 64 over the bytes [S, E), where S walks back from E-1 to just after the previous 0x02 byte, at most
 * DLG_KEY_MAX bytes. It needs no timing, survives any text speed, and does not depend on where the script's text
 * pool was loaded.
 *
 * Cutscene: player control off (0x800A7CB4 == 0) on a map (0x800A7E10) other than the title (0x000, 0x27E) and the
 * character select (0x113). Start does nothing in the game while control is off (checked 2026-11-29: Start at video
 * frame 4000 of playtest/rue-opening.txt changed no frame), so swallowing it there loses nothing. */
#ifndef TOF_DIALOG_H
#define TOF_DIALOG_H

#include <stddef.h>

#include "input.h"
#include "rt.h"

/* Guest addresses (docs/DIALOGUE.md). */
#define DLG_WIN_COUNT 0x800A7D20u
#define DLG_WIN_BASE 0x800A7D44u
#define DLG_WIN_SIZE 0xCCu
#define DLG_WIN_MAX 8u
#define DLG_CONTROL 0x800A7CB4u
#define DLG_MAP 0x800A7E10u
#define DLG_KEY_MAX 1024u

enum { DLG_ST_IDLE = 0, DLG_ST_PRINT = 2, DLG_ST_PAGE_WAIT = 6, DLG_ST_END_WAIT = 7, DLG_ST_CHOICE = 8 };
enum { DLG_SPEED_NORMAL = 0, DLG_SPEED_FAST = 1, DLG_SPEED_INSTANT = 2 };
enum { DLG_AUTO_OFF = 0, DLG_AUTO_SEEN = 1, DLG_AUTO_FULL = 2 };
#define DLG_FAST_CPT 4u     /* Fast: at least this many characters per tick */
#define DLG_INSTANT_CPT 12u /* Instant: the game's own hurry value (8005b318 prints at most 12 per tick) */
#define DLG_SEEN_DELAY 2u   /* Skip-seen: video frames a seen message waits before the first injected press */
#define DLG_SKIP_CAP 20000u /* cutscene skip gives up after this many video frames (logged) */

/* The options themselves live in AssistOpts (assist.h: text_speed, dialog_auto, auto_delay, cutscene_skip), so the
 * profile ini, --assist-save, assist.json and the launcher carry them like the other options. */

/* ---- seen history (host file, never in a save state or on the memory card) ----
 * File: "TOFSEEN1" (8 bytes), u32 count, u32 CRC-32 (zlib polynomial) of the ids, then count u64 ids ascending,
 * all little-endian. A file that is short, has another magic, a bad CRC or ids out of order is renamed to
 * "<path>.bad" (replacing an older .bad) with one warning line, and the history starts empty. Every newly marked
 * message rewrites the file through "<path>.tmp" and a rename, so a crash never leaves half a file.
 * path NULL = history in memory only (nothing written). */
int dialog_seen_open(const char *path); /* 0 ok (also a missing file = empty); -1 only on a path too long */
int dialog_seen_has(unsigned long long key);
int dialog_seen_mark(unsigned long long key); /* 1 newly added (file rewritten), 0 already there */
unsigned dialog_seen_count(void);
int dialog_seen_clear(void); /* empties the history and the file; 0 ok, -1 file error */
/* FNV-1a 64 of n bytes (exposed for tests/test_dialog.py through dialogtest.c). */
unsigned long long dialog_hash(const unsigned char *p, size_t n);
/* The key of the message whose end is E (reads guest RAM). 0 = no valid message (E outside RAM). */
unsigned long long dialog_key_at(u32 end);

/* ---- per frame (libetc.c hle_VSync, after pad_vsync and assist_vsync) ----
 * Reads the windows. Applies the text speed (writes +0x11, and +0x18 = 0 for Instant) only to a window in state 2
 * whose +0x1b is 0, and only when the speed option is not Normal or a cutscene skip is running. Marks a message seen
 * when its window leaves state 7 while no cutscene skip is running. Ends a cutscene skip (see below). With every
 * option off and no skip running it returns at once without reading guest RAM. */
void dialog_vsync(u32 frame);

/* ---- input (a provider wrapper, installed by r3 below the recorder, so recordings hold every injected press) ----
 * dialog_input_wrap() wraps the current input_provider. For port 0, after the inner provider:
 *   - while dialog_live() is 0 nothing changes (replays of recorded input must not get presses twice);
 *   - auto: while some window waits (state 6 or 7, or state 2 for a seen message in Skip-seen) and no window is in
 *     state 8, PAD_CROSS is held for 2 video frames then released for 2, repeating, starting DLG_SEEN_DELAY frames
 *     after the wait began for a seen message (Skip-seen and Full), auto_delay frames for an unseen one (Full only),
 *     at once for any message during a cutscene skip. Never on the boot, title or select maps (Cross picks things
 *     there; added in dialog.c). A press the player is making is never removed;
 *   - Start: with cutscene_skip on, a Start press (edge) during a cutscene is removed from the input and raises
 *     dialog_take_prompt(); during a skip Start is removed and ends the skip. */
void dialog_input_wrap(void);
/* 1 = injection and the Start prompt are allowed: r3 sets it for live SDL input, and at the --handoff-at frame for a
 * resume. TEST ONLY: TOF_DIALOG_SCRIPTED=1 allows it under --input (the gates). */
void dialog_set_live(int on);
int dialog_live(void);
/* 1 once per Start press caught during a cutscene: r3 opens the skip prompt at the next frame boundary. */
int dialog_take_prompt(void);
/* 1 = a cutscene is running now (the predicate above). */
int dialog_in_cutscene(void);

/* ---- cutscene skip (r3 runs the guest unpaced and unpresented while dialog_skipping() is 1) ----
 * dialog_skip_begin: starts at video frame `frame`; logs "r3: cutscene skip from frame N". The skip ends at the first
 * frame where control is back, a window is in state 8, the map is the title or select, Start is pressed, or after
 * DLG_SKIP_CAP frames; dialog_vsync logs "r3: cutscene skip ended at frame N (<reason>)". */
void dialog_skip_begin(u32 frame);
int dialog_skipping(void);

/* A save state was loaded or the guest restarted: forget per-window keys, wait timers and any skip in progress. */
void dialog_reset(void);

#endif
