/* Quick menu (Q0; r3.exe only, windowed live play). Holding L3+R3 (both stick clicks) for QMENU_OPEN_FRAMES video frames
 * (~1 s) on the live pad, or Tab on the keyboard, opens an in-window menu that pauses the game. r3.c watches the combo
 * (pad_quit_watch) and calls qmenu_run from on_frame, at the video-frame boundary; qmenu_run returns only when the menu
 * is closed. See qmenu.c for the contract and docs/ENHANCEMENTS.md "Quick menu (Q0)". */
#ifndef TOF_QMENU_H
#define TOF_QMENU_H

#define QMENU_OPEN_FRAMES 60u /* L3+R3 held this long (video frames, 60 per second) opens the menu */

#include <stddef.h>

enum { QMENU_RESUME = 0, QMENU_QUIT = 1, QMENU_LOAD = 2, QMENU_LAUNCHER = 3 };

#define QMENU_SLOTS 4 /* save-state slots per character (plan 002 S4) */
#define QMENU_AUTO QMENU_SLOTS /* the Load list's row after the slots: the harness's autosave. Never in the Save list */

/* Save-state slots, supplied by the harness (r3.c). The menu only draws and asks; r3 owns the files.
 * describe: the row text for slot k (0-based) into buf (n bytes), e.g. "11-21 14:03  0:42:10", "empty" or "other
 *   build"; returns 1 if the slot holds a state this build can load, 2 if it is empty, 0 if it holds one it cannot.
 * save: save the paused moment into slot k. NULL = saved; otherwise a short reason for the status line.
 * thumb: the thumbnail file of slot k (binary PPM), or NULL.
 * has_auto: the harness keeps an autosave: describe and thumb are then also asked for QMENU_AUTO, and a load may name it. */
typedef struct QmenuSlots {
    int (*describe)(int slot, char *buf, size_t n);
    const char *(*save)(int slot);
    const char *(*thumb)(int slot);
    int has_auto;
} QmenuSlots;

/* Enables the "Return to launcher" row (r3 --launcher-return FILE: the session was started from the launcher picker).
 * Without it the row is shown dimmed. Choosing it takes two presses ("Are you sure? Unsaved progress will be lost.") and
 * qmenu_run then returns QMENU_LAUNCHER: r3 writes FILE and quits, and the caller reopens the launcher. */
void qmenu_set_launcher_return(int on);
/* r3 --debug-tools on|off (a player's build). -1 (the default): a development run, every row. 0: Warp to map and Mark are
 * not in the menu. 1: they are. */
void qmenu_set_debug_tools(int on);
int qmenu_debug_tools(void);

/* Runs the menu until Resume (QMENU_RESUME), a quit (QMENU_QUIT: "Quit game", window closed, or L1+R1+L2 held 3 s;
 * the caller then goes through user_quit) or a load (QMENU_LOAD: *load_slot = the slot or QMENU_AUTO; the caller loads it). frame is
 * the guest video frame (log lines only). live != 0 enables the "Mark this moment" row (--live). slots == NULL leaves
 * the Save/Load rows disabled. The guest is not stepped while this runs; it reads the pad through input_sdl_state,
 * never input_provider, so nothing it sees is recorded. On Resume and on a load it waits for the buttons to be
 * released first. */
int qmenu_run(unsigned frame, int live, const QmenuSlots *slots, int *load_slot);

/* A message for the player (a refused load's reason), shown in the status line the next time qmenu_run opens (r3 opens it
 * at once for this). TEST ONLY: TOF_QMENU_AUTO's action is not repeated in a menu opened with a notice; it resumes. */
void qmenu_notice(const char *msg);

/* TEST ONLY: TOF_QMENU_AUTO=<frame>:<ms>. qmenu_auto_due is 1 once, the first time the guest video frame reaches <frame>
 * (r3 then opens the menu). Any menu, however opened, closes itself after <ms> ms of wall-clock time.
 * TOF_QMENU_AUTO_ACTION=mark|quit|save:K|load:K|load:auto picks that row instead of Resume (K = slot 1..4; save then resumes;
 * neither asks for the second press), music:<n> plays the track with that n; TOF_QMENU_AUTO_HOLD_MS=N makes Cross read as held for N ms after it
 * (release-wait test). */
int qmenu_auto_due(unsigned frame);

/* The Music list's track file (r3 --tracks FILE). Not set, or NULL: <exe dir>\..\audio\tracks.json, the file
 * tools/audio_scan.py tracks writes (out\native\r3.exe -> out\audio\tracks.json). The list reads that file and nothing
 * else (tracks.h). */
void qmenu_set_tracks(const char *path);

/* Start pressed during a cutscene (dialog.h: cutscene_skip on): a two-row prompt, title "Cutscene", rows "Resume" and
 * "Skip cutscene", over the paused game. r3 calls it at a video-frame boundary after dialog_take_prompt(). Pauses exactly
 * like qmenu_run (live_pause, audio_sdl_pause, overlay, Esc capture), reads the pad through input_sdl_state only (nothing
 * is recorded) and returns 0 = resume, 1 = skip, -1 = quit (window closed or L1+R1+L2 held 3 s; the caller goes through
 * user_quit). Cross or Enter confirms; Circle, START or Esc is Resume. Before returning 0 or 1 it waits for the buttons to
 * be released, so the confirming press never reaches the game.
 * TEST ONLY: TOF_SKIP_PROMPT_AUTO=skip|resume answers at once (the pause is still opened and closed around one frame). */
int qmenu_skip_prompt(unsigned frame);

#endif
