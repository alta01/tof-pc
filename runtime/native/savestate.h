/* Save states (plan 002, docs/SAVESTATES.md): the state file format and each module's state function.
 *
 * Every runtime module with guest-visible state has one function
 *     void <mod>_ss(SsIo *io);
 * that passes each saved field through SS / SS_ARR / ss_io in a fixed order. The same function saves
 * (io->load == 0: the field is written) and loads (io->load == 1: the field is overwritten), so save
 * and load cannot drift apart. A field that is not passed is not saved: that is the one way to get a
 * module wrong, and the S2 per-module tests and the S3 equivalence gate are there to catch it.
 *
 * Rules for a state function:
 *   - Save every field that can change what the guest sees, what it is told (callbacks, events, timing)
 *     or what the trace records later. Host-only state (FILE handles, SDL, threads, log flags, perf
 *     counters, scratch buffers dead between calls) is never saved.
 *   - Never save a host pointer. Save an index (or -1) and rebuild the pointer when io->load is set.
 *   - Derived state (something recomputed from saved fields) is rebuilt after the fields are read,
 *     inside `if (io->load) { ... }` at the end of the function.
 *   - A value that must hold at a safe point (for example no callback running) is checked with
 *     ss_expect when saving, so a save at the wrong moment aborts instead of writing a state that
 *     cannot be resumed.
 *   - A loaded value the module later uses as an index, a length, a loop bound or a divisor is checked
 *     with ss_refuse right after it is read and before anything is derived from it, as a plain range
 *     check: ss_refuse(io, field > MAX, "field %u ...", field). A refused load returns -1 from ss_load
 *     with the reason; the module's live state may be partly overwritten by then (the caller reloads
 *     another state or exits), but nothing out of range is ever used.
 *   - Changing what a function saves changes its section's layout: bump its version in savestate.c and add a
 *     migration step or raise its oldest (ssfile.h).
 *
 * File layout: ssfile.h (format 3, written; format 2, migrated in memory when read). The sections are MAIN
 * (main's Cpu) and then one per module in savestate.c order. A file is classified and, when it can load, turned into
 * current-format bytes by ss_prepare (ssfile.c) before any state is touched: a newer format or section version, another
 * disc, an older format than this build reads, or a damaged file is refused there (ss_check). Loading a checked file is
 * refused (ss_load returns -1) if a module reads a different number of bytes than its section holds or a loaded value
 * is out of range (ss_refuse). */
#ifndef TOF_SAVESTATE_H
#define TOF_SAVESTATE_H

#include <stddef.h>

#include "rt.h"
#include "ssfile.h"

/* A growable byte buffer: written by ss_save, read by ss_load. */
typedef struct SsBuf {
    u8 *p;
    size_t n;   /* bytes in use */
    size_t cap;
} SsBuf;

struct SsLoadCtx; /* savestate.c: where a refused load jumps to and the reason goes */

typedef struct SsIo {
    SsBuf *b;
    int load;   /* 0 = save (append to b), 1 = load (read from b at pos) */
    size_t pos; /* read position while loading */
    size_t end; /* end of the current section while loading */
    struct SsLoadCtx *lc; /* set while loading (savestate.c), NULL while saving */
} SsIo;

void ss_io(SsIo *io, void *p, size_t n);
#define SS(io, x) ss_io((io), &(x), sizeof(x))
#define SS_ARR(io, a) ss_io((io), (a), sizeof(a))
/* Saving only: abort with msg if cond is false (the state is not at a resumable point). */
void ss_expect(SsIo *io, int cond, const char *msg);
/* Loading only: if bad, refuse the load. The reason (printf-style, after "section <tag>: ") goes to ss_load's
 * err and ss_load returns -1 (it longjmps out of the module's function). A no-op while saving. */
void ss_refuse(SsIo *io, int bad, const char *fmt, ...);

void ss_buf_free(SsBuf *b);

/* The whole machine. main_cpu is main's Cpu (the guest registers of the main fiber); task Cpus are in the task
 * section. disc is the open disc (compared on load); prov says which executable saved it (informational, shown in
 * refusals; cut to SS_PROV_LEN - 1 bytes); frame is the video frame. Writes format SS_FORMAT. */
void ss_save(SsBuf *out, const SsDisc *disc, const char *prov, u32 frame, const Cpu *main_cpu);
/* 0 if buf is a state file this runtime can load (as it is, or after migration); otherwise -1 and a reason in err.
 * Touches no state. */
int ss_check(const u8 *buf, size_t n, const SsDisc *disc, char *err, size_t errn);
/* Load a state file: ss_prepare (the checks of ss_check, and migration into a current-format copy), then every
 * module's state from that copy, main's Cpu into main_cpu, the frame into *frame. 0 on success; -1 with a reason in err
 * (naming the section) if the file is refused, a module reads a different length than its section holds, or a module
 * refuses a loaded value (ss_refuse). After a refusal by a module the modules' state may be partly overwritten: reload
 * another state or exit. The file's bytes are never changed. */
int ss_load(const u8 *buf, size_t n, const SsDisc *disc, Cpu *main_cpu, u32 *frame, char *err, size_t errn);
/* ss_probe with this runtime's section table: the class of a file (ssfile.h) and the reason in why. Touches no state. */
SsClass ss_classify(const u8 *buf, size_t n, const SsDisc *disc, char *why, size_t whyn);
/* This runtime's section table: MAIN (sizeof(Cpu) bytes), then the modules in file order. */
const SsTable *ss_table(void);

/* One module's section alone, for the per-module tests: save into out, or load what such a call saved.
 * tag is the module's 4-character tag in savestate.c. Aborts on an unknown tag; a load returns 0, or -1 with a
 * reason in err as ss_load does (wrong length, refused value). */
void ss_save_module(const char *tag, SsBuf *out);
int ss_load_module(const char *tag, const u8 *buf, size_t n, char *err, size_t errn);

/* The shape of this build's state, for tests/test_sslayout.py (tools/savestate/layout.py): saves the current machine
 * state once and calls emit for every section in table order: first with n == SS_LAYOUT_START (the section begins),
 * then once per ss_io call with its byte count (MAIN: one call, sizeof(Cpu)). tag is NUL-terminated. Writes no file. */
#define SS_LAYOUT_START ((size_t)-1)
void ss_layout(void (*emit)(void *ctx, const char *tag, u32 version, u32 oldest, size_t n), void *ctx);

/* The module state functions (each in its module's .c file), in section order. */
void mem_ss(SsIo *io);            /* mem.c: RAM, scratchpad, callback stack */
void cpu_ss(SsIo *io);            /* cpu.c: COP0, GTE */
void rt_ss(SsIo *io);             /* rt.c: device time, event queue, callback/critical state */
void etc_ss(SsIo *io);            /* libetc.c: frames, VSync/IRQ/DMA callbacks, root counters */
void bios_ss(SsIo *io);           /* bios.c: BIOS events, root-counter flags */
void task_ss(SsIo *io);           /* task.c: the task table and main's side of the switch */
void assist_ss(SsIo *io);         /* assist.c: the assists' running state (not the options) */
void asst_ss(SsIo *io);           /* savestate.c: section ASST = assist_ss, then actorpal_ss (version 2) */
void gpu_ss(SsIo *io);            /* gpu.c: VRAM and the libgpu HLE's state */
void gp0_ss(SsIo *io);            /* gp0.c: GPU state, display, the GP0 stream */
void spu_core_ss(SsIo *io);       /* spu_core.c: SPU RAM, registers, voices, FIFO; calls spu_reverb_ss */
void spu_reverb_ss(SsIo *io);     /* spu_reverb.c: the reverb unit (part of the SPU section) */
void spu_hle_ss(SsIo *io);        /* spu.c: libspu HLE state */
void sound_ss(SsIo *io);          /* sound.c: guest clock, timer 2, pending ticks, samples */
void cd_ss(SsIo *io);             /* cd.c: drive and stream state, callbacks */
void pad_ss(SsIo *io);            /* pad.c: pad buffers */
void card_ss(SsIo *io);           /* card.c: card protocol state (never the card image) */
size_t card_images_size(void);    /* card.c: both card images, kept beside a load's undo state (boot_core.c) */
void card_images_take(u8 *out);
void card_images_restore(const u8 *in); /* writes back (and flushes) only an attached image that differs */
void input_script_ss(SsIo *io);   /* input_script.c: nothing (the player is stateless) */
void chain_ss(SsIo *io);          /* task.c: the guest call chains recorded by task_save_point (S3) */

/* task.c: for the S3 load path. After task_ss loads, every task has no fiber and the load runs on main; this is
 * the slot index (into the task table) that was the running task when the state was saved, -1 if main was. */
int task_loaded_running(void);

/* ---- S3: the save point and the load (task.c; plan 002 D1, D2, D4) ----
 *
 * The resume entries live in the generated code (tools/recomp make_resume: rt_resume_frame, rt_dispatch_resume),
 * which test drivers do not link, so a harness hands them over here. Without them every save is refused. */
typedef struct SsResume {
    int (*frame)(u32 site, u32 *fn, s32 *size, s32 *ra_off); /* 0 = site not listed */
    int (*resume)(Cpu *c, u32 site);                          /* run the frame from site to its return; 0 = not listed */
} SsResume;
void task_set_resume(const SsResume *r);

/* Inside the VSync hook, on the fiber that called VSync (c: that fiber's Cpu). NULL if a state can be saved here,
 * and then the chains of main and every task are recorded for chain_ss; otherwise the reason (in why, or a constant
 * string), and nothing is recorded. A save is only possible at a frame-advancing VSync (the caller checks the mode). */
const char *task_save_point(Cpu *c, char *why, size_t n);
/* main's Cpu: c itself on main, the Cpu main parked in task_resume when c is a task's. */
Cpu *task_main_cpu(Cpu *c);
/* After task_soft_reset() and ss_load(), on the main fiber, with main_cpu loaded: give every task a new fiber that
 * resumes its recorded chain, switch to the task that was running (if one was), then resume main's chain. Never
 * returns: main never returns, and a soft restart longjmps out. A frame whose return address or sp is not what the
 * state recorded aborts. */
_Noreturn void task_load_run(Cpu *main_cpu);

#endif
