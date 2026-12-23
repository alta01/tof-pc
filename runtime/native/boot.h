/* Shared boot core for the harnesses (r2.exe = boot.c, r3.exe = r3.c): run the game from its
 * entry point, as the hardware would, writing trace.txt, vsync.txt, load_<n>.bin, gpu_census.txt
 * and (at the end) vram.ppm into dump_dir. */
#ifndef TOF_BOOT_H
#define TOF_BOOT_H

#include <stddef.h>

#include "rtx.h"
#include "ssfile.h"

/* Called after every VSync call with mode >= 0 (see rt_vsync_hook): mode = a0, frame = the frame
 * counter after the call, mainloop = main-loop VSync calls so far (this one included). */
typedef void (*BootFrameFn)(u32 ra, s32 mode, u32 frame, unsigned mainloop);

typedef struct BootOpts {
    const char *bin, *dump;
    unsigned frames;      /* stop after this many main-loop VSync calls; 0 = never stop */
    int flush_vsync;      /* fflush vsync.txt after every line (--live: it must survive TerminateProcess) */
    int no_main;          /* stop after `start` (a guard: must not look like a boot) */
    int no_logs;          /* no trace.txt, vsync.txt, GPU census or final vram.ppm (r3 --debug-tools off: a player's normal session) */
    int no_load_dumps;    /* LoadImage writes no load_<n>.bin (handheld play: thousands of small files) */
    BootFrameFn on_frame; /* may be NULL */
    /* Save states (plan 002 S3, docs/SAVESTATES.md). load_state: start from this state file instead of booting.
     * save_at / save_path: at the first frame-advancing VSync with frame >= save_at[i] where a state can be saved,
     * write it to save_path[i] (the game goes on). on_load: called after a load, before the guest runs again, with
     * the loaded frame; may be NULL. */
    const char *load_state;
    unsigned n_save;
    u32 save_at[32]; /* BOOT_MAX_SAVES: boot_core.c keeps one done-bit per request in a u32 */
    const char *save_path[32];
    void (*on_load)(u32 frame);
    /* A load in the running process could not go on and the game went back to where it was (plan 002 S5): called once the
     * undo state is loaded, before the guest runs again. why: the refusal; announced: on_load had already run for the
     * load that failed (its record now needs one for this state); state, len: the undo state's bytes (a whole state
     * file, valid during the call). May be NULL. */
    void (*on_rollback)(u32 frame, const char *why, int announced, const void *state, size_t len);
    u32 unlist_site; /* TEST ONLY: a save treats this listed resume site as unlisted (0 = off) */
    void (*on_disc)(void); /* called once right after the disc image is opened, before the EXE loads; may be NULL */
} BootOpts;
#define BOOT_MAX_SAVES 32

/* Never returns on success: prints the "boot done" line and exits 0 once opts->frames main-loop
 * VSyncs have been issued. Returns the process exit code on failure (2 setup or a refused state file,
 * 4 main returned, 5 --no-main). */
int boot_run(const BootOpts *opts);

/* Write the end-of-run files and exit(0) now (a harness's quit path). */
void boot_finish(void);

/* Save states from a harness (plan 002 S4), only from inside its on_frame (the VSync hook).
 * boot_save_state: write the state to path now. NULL = saved; otherwise why it cannot be saved here (the text is in
 * why, n bytes); nothing is written then.
 * boot_check_state: 0 if path is a state this build can load (*frame = its video frame); otherwise 2 with the reason in
 * err. Nothing changes.
 * boot_state_class: the class of the state at path with this build and the open disc (ssfile.h; a file that cannot be
 * read is SS_DAMAGED) and the reason in why; *frame = its video frame when it can load (SS_LOADABLE or
 * SS_LOADABLE_MIGRATED). Nothing changes. For labels: the class decides, never the wording of the reason.
 * boot_load_prepare: read and check the state at path (0, *frame = its video frame) or refuse it (2, the reason in err;
 * nothing changes). On 0 it keeps the file in memory and takes an undo state of the running game (as boot_take_state).
 * boot_load_state: replace the running game with the prepared state. It unwinds to boot_run (leaving a task's fiber
 * first), as a soft restart does, and loads there: never returns. If the load is refused there or a resumed frame
 * disagrees with the guest, the undo state is loaded instead and on_rollback says why; without an undo state the run
 * ends (exit 2 for a refusal, 3 for a disagreeing frame). Saves requested with save_at > the loaded frame are due again. */
const char *boot_save_state(const char *path, char *why, size_t n);
/* boot_take_state: the same state in memory, for a harness that writes it elsewhere (r3's autosave writes it on
 * another thread: a stalled disk must not stop the game). NULL = taken: *data (malloc'd, the caller frees it) holds
 * *len bytes, a whole state file. Otherwise the reason, as boot_save_state. */
const char *boot_take_state(void **data, size_t *len, char *why, size_t n);
/* boot_take_state_into: the same, into a buffer the caller keeps between takes: *data (NULL at first, malloc'd) of *cap
 * bytes is grown only when a state does not fit, so a repeated take touches no fresh memory (plan 006 P1). On NULL
 * *len bytes hold the state; on a refusal the buffer is kept as it was. The caller frees *data when done. */
const char *boot_take_state_into(void **data, size_t *cap, size_t *len, char *why, size_t n);
int boot_check_state(const char *path, u32 *frame, char *err, size_t n);
SsClass boot_state_class(const char *path, u32 *frame, char *why, size_t n);
int boot_load_prepare(const char *path, u32 *frame, char *err, size_t n);
_Noreturn void boot_load_state(void);

#endif
