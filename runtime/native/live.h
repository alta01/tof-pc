/* Live play with crash capture (r3.exe only; Windows). Opt-in: nothing here runs unless r3 gets
 * --live DIR (see the r3.c header). live.c is the only file that includes <windows.h>.
 *
 * events.txt contract (one line per event, appended and flushed at once):
 *   EVENT kind=<ABORT|EXCEPTION|HANG|MARK|LOAD> frame=<video frame> mainloop=<n> rva=<0x hex|-> code=<0x hex|-> reason="<text>"
 * Per event except LOAD the directory DIR/<kind lowercase>_<frame>/ gets frame.ppm, vram.bin, ram.bin, tail.txt. */
#ifndef TOF_LIVE_H
#define TOF_LIVE_H

enum { LIVE_FAULT_NONE = 0, LIVE_FAULT_ABORT, LIVE_FAULT_CRASH, LIVE_FAULT_HANG, LIVE_FAULT_MARK, LIVE_FAULT_HANGLOCK, LIVE_FAULT_HANGHEAP,
       LIVE_FAULT_MARKQUIT };

/* Install the abort hook, the unhandled-exception filter and the watchdog thread. dump_dir is r3's
 * dump directory (its trace.txt supplies tail.txt). Call from the main thread, before boot_run. */
int live_init(const char *live_dir, const char *dump_dir, unsigned hang_secs, int fault_kind, unsigned fault_frame);

/* From r3's on_frame, every call: heartbeat, --fault-at, a pending F12 mark. */
void live_frame(unsigned frame, unsigned mainloop);

/* r3's resume prompt (launcher.c): the game is paused on purpose while it waits for a press, so reset the HANG
 * deadline. Only the heartbeat; no --fault-at, no mark. */
void live_keepalive(void);

/* r3's quick menu (qmenu.c): the guest is paused on purpose, so the HANG watchdog stands down while on != 0 and its
 * deadline restarts when it ends. Heartbeat only; no --fault-at, no mark. */
void live_pause(int on);

/* The quick menu's "Mark this moment": the same MARK event as F12, written now (the guest is paused, so the dump is
 * this exact moment) instead of at the next live_frame. */
void live_mark_now(void);

/* r3: an in-process load started a new segment (the menu's Load, --load-state-at, a rollback that on_load had already
 * recorded): a LOAD line with no dumps, so a MARK is matched to its segment. No-op without --live. */
void live_note_load(const char *segment);

/* present.c: F12 went down. Honoured at the next live_frame, or by live_quit if the user quits first. */
void live_mark_request(void);

/* r3: the user is quitting (Esc / window closed). Writes a pending F12 mark before the exit. */
void live_quit(void);

/* r3, after live_frame: --fault-at markquit asked for a quit with the mark still pending (test only). */
int live_quit_requested(void);

/* Test-only (--fault-at): non-inlined so the fault address resolves in the link map. */
void live_fault_crash(void);
void live_fault_hang(void);
void live_fault_hanglock(void); /* spins holding stdout's and stderr's stream locks */
void live_fault_hangheap(void); /* spins holding the process heap lock */

#endif
