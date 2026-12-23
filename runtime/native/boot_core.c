/* Shared boot core (boot.h). Moved from the R2 harness boot.c unchanged in behaviour: r2.exe's
 * files and its "boot done" line are byte for byte what they were. */
#include <windows.h>

#include <direct.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boot.h"
#include "exe_load.h"
#include "gp0.h"
#include "savestate.h"

void f_8003fdd8(Cpu *c); /* start (hle_start, rt.c): clears BSS, sets ra = main, sp, gp, then jr ra */
/* rt.c: one flushed log line, synchronous or through the writer thread. Declared here, not in rtx.h:
 * headers are part of the decomp cache key. */
void rt_io_line(FILE *f, const char *s, size_t n);

/* The main loop is 800418d8: start 0x800418d8, size 840 bytes (symbols.csv, Ghidra export).
 * A VSync whose return address lies in [start, start + size) is a main-loop frame. */
#define MAINLOOP_START 0x800418D8u
#define MAINLOOP_SIZE 840u

#define EXE_STACK 0x801FFFF0u /* the EXE header's s_addr */

static const BootOpts *opt;
static unsigned mainloop_calls;
static u32 last_frame;
static FILE *vsync_log;
static char dump_dir[900];
static jmp_buf restart_jb; /* a guest soft restart (hle_start) unwinds to boot_run's setjmp */

void boot_finish(void) {
    char path[1024];
    printf("boot done: frames=%u vsyncs=%u mainloop=%u commands=%u sectors=%u events=%u polls=%u\n", last_frame,
           rt_stats.vsyncs, mainloop_calls, rt_stats.commands, rt_stats.sectors, rt_stats.events,
           rt_stats.polls);
    fflush(stdout);
    snprintf(path, sizeof path, "%s/vram.ppm", dump_dir);
    if (!opt->no_logs && gpu_dump_vram_ppm(path)) fprintf(stderr, "boot: cannot write %s\n", path);
    gp0_census_close();
    rt_trace_close();
    if (vsync_log) fclose(vsync_log);
    cd_close();
    exit(0);
}

/* ---- save states (plan 002 S3; savestate.h, docs/SAVESTATES.md) ---- */

/* Generated (tools/recomp make_resume, recomp_resume.c): the resume entries this build has. */
int rt_resume_frame(u32 site, u32 *fn, s32 *size, s32 *ra_off);
int rt_dispatch_resume(Cpu *c, u32 site);

/* --save-state-unlist (TEST ONLY): treat one listed site as unlisted, so a gate can show the refusal. */
static int resume_frame(u32 site, u32 *fn, s32 *size, s32 *ra_off) {
    return (!opt->unlist_site || site != opt->unlist_site) && rt_resume_frame(site, fn, size, ra_off);
}
static const SsResume resume_api = {resume_frame, rt_dispatch_resume};

static u64 fnv(u64 h, const u8 *p, size_t n) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

/* What a state carries about this run (plan 005 D2, D3): the disc it assumes is open (FNV-1a 64 of the primary volume
 * descriptor, raw sector 16, and the sector count; compared on load) and its provenance, the FNV-1a 64 of this
 * executable (informational: shown in refusals, never compared; " rev <TOF_GIT_REV>" when that string macro is
 * defined). */
static SsDisc state_disc_id;
static char state_prov_id[SS_PROV_LEN];

static void state_ids(void) {
    wchar_t path[1024];
    u8 buf[65536];
    size_t n;
    u64 h = 0xCBF29CE484222325ull, d = 0xCBF29CE484222325ull;
    FILE *f;
    if (state_prov_id[0]) return;
    if (!GetModuleFileNameW(0, path, 1024) || !(f = _wfopen(path, L"rb"))) rt_abort("savestate: cannot read this executable");
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) h = fnv(h, buf, n);
    fclose(f);
    if (cd_read_raw(16, buf)) rt_abort("savestate: cannot read the disc's volume descriptor (sector 16)");
    d = fnv(d, buf, 2352);
    state_disc_id.hash = d;
    state_disc_id.sectors = cd_num_sectors();
#ifdef TOF_GIT_REV
    snprintf(state_prov_id, sizeof state_prov_id, "exe %016llx rev %s", (unsigned long long)h, TOF_GIT_REV);
#else
    snprintf(state_prov_id, sizeof state_prov_id, "exe %016llx", (unsigned long long)h);
#endif
}

static const SsDisc *state_disc(void) {
    state_ids();
    return &state_disc_id;
}

static const char *state_prov(void) {
    state_ids();
    return state_prov_id;
}

/* The video frame in a state's header (either format; the file passed ss_check). */
static u32 state_frame(const u8 *buf, size_t len) {
    SsHeader h;
    char err[200];
    if (ss_header(buf, len, &h, err, sizeof err)) rt_abort("savestate: a checked state has no header: %s", err);
    return h.frame;
}

static long vsync_tell(void) {
    if (!vsync_log) return 0; /* --debug-tools off */
    fflush(vsync_log);
    return ftell(vsync_log);
}

/* Write the state to path if the guest is at a save point. NULL = written; otherwise the reason (often in why) and
 * nothing at path changes: the file is written beside it and renamed over it only when complete. */
static const char *save_to(Cpu *c, const char *path, u32 frame, unsigned refused, char *why, size_t n) {
    char tmp[1100];
    SsBuf b = {0};
    FILE *f;
    int bad;
    const char *r = task_save_point(c, why, n); /* per save: chain_ss forgets the chains it wrote */
    if (r) return r;
    ss_save(&b, state_disc(), state_prov(), frame, task_main_cpu(c));
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    /* flushed to the disk before the rename: a power cut must not leave a renamed but empty slot */
    bad = !(f = fopen(tmp, "wb")) || fwrite(b.p, 1, b.n, f) != b.n || fflush(f) || _commit(_fileno(f));
    if (f && fclose(f)) bad = 1;
    ss_buf_free(&b);
    if (bad || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        remove(tmp);
        snprintf(why, n, "cannot write %s", path);
        return why;
    }
    rt_trace("savestate save %s frame=%u", path, frame);
    fprintf(stderr, "boot: state saved %s frame=%u vsync=%ld refused=%u fiber=%08x tasks=%d\n", path, frame,
            vsync_tell(), refused, task_current(), task_count());
    return NULL;
}

/* --save-state-at: at a frame-advancing VSync, save every request that is due, if the guest is at a save point.
 * A refusal is printed once per request; the request stays pending until a VSync where saving is possible. A load
 * makes every request past the loaded frame due again (load_state). */
static unsigned save_done, save_refused[BOOT_MAX_SAVES];

static void save_due(Cpu *c, s32 mode, u32 frame) {
    char why[256];
    if (mode == 1) return; /* VSync(1) reads the h-count: no frame advances, not a save point (D1) */
    for (unsigned i = 0; i < opt->n_save; i++) {
        const char *r;
        if (save_done & (1u << i) || frame < opt->save_at[i]) continue;
        if ((r = save_to(c, opt->save_path[i], frame, save_refused[i], why, sizeof why))) {
            if (!save_refused[i]++) fprintf(stderr, "boot: cannot save %s at frame %u yet: %s\n", opt->save_path[i], frame, r);
            continue;
        }
        save_done |= 1u << i;
    }
}

/* The VSync being hooked (on_vsync), for boot_save_state; NULL outside the hook. */
static Cpu *hook_c;
static s32 hook_mode;

const char *boot_save_state(const char *path, char *why, size_t n) {
    if (!hook_c || hook_mode == 1) {
        snprintf(why, n, "not at a frame-advancing VSync");
        return why;
    }
    return save_to(hook_c, path, last_frame, 0, why, n);
}

const char *boot_take_state_into(void **data, size_t *cap, size_t *len, char *why, size_t n);

const char *boot_take_state(void **data, size_t *len, char *why, size_t n) {
    void *buf = NULL;
    size_t cap = 0;
    const char *r = boot_take_state_into(&buf, &cap, len, why, n);
    if (!r) *data = buf;
    return r;
}

const char *boot_take_state_into(void **data, size_t *cap, size_t *len, char *why, size_t n) {
    SsBuf b = {(u8 *)*data, 0, *data ? *cap : 0};
    const char *r;
    if (!hook_c || hook_mode == 1) {
        snprintf(why, n, "not at a frame-advancing VSync");
        return why;
    }
    if ((r = task_save_point(hook_c, why, n))) return r;
    ss_save(&b, state_disc(), state_prov(), last_frame, task_main_cpu(hook_c)); /* reallocs only past b.cap */
    rt_trace("savestate take frame=%u", last_frame);
    *data = b.p;
    *cap = b.cap;
    *len = b.n;
    return NULL;
}

/* The whole file in *buf (malloc'd, as on disk). 0, or 2 with the reason in err. */
static int read_file(const char *path, u8 **buf, size_t *len, char *err, size_t n) {
    long sz;
    FILE *f = fopen(path, "rb");
    *buf = NULL;
    if (!f || fseek(f, 0, SEEK_END) || (sz = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) || !(*buf = (u8 *)malloc((size_t)sz)) ||
        fread(*buf, 1, (size_t)sz, f) != (size_t)sz) {
        snprintf(err, n, "cannot read the file");
        if (f) fclose(f);
        free(*buf);
        *buf = NULL;
        return 2;
    }
    fclose(f);
    *len = (size_t)sz;
    return 0;
}

SsClass boot_state_class(const char *path, u32 *frame, char *why, size_t n) {
    u8 *buf;
    size_t len;
    SsClass k;
    if (read_file(path, &buf, &len, why, n)) return SS_DAMAGED;
    k = ss_classify(buf, len, state_disc(), why, n);
    if (k == SS_LOADABLE || k == SS_LOADABLE_MIGRATED) *frame = state_frame(buf, len);
    free(buf);
    return k;
}

/* The whole file in *buf (malloc'd, as on disk), checked against this build (it loads as it is or after migration).
 * 0 = loadable; 2 = refused (reason in err). */
static int read_state(const char *path, u8 **buf, size_t *len, char *err, size_t n) {
    if (read_file(path, buf, len, err, n)) return 2;
    if (ss_check(*buf, *len, state_disc(), err, n)) {
        free(*buf);
        *buf = NULL;
        return 2;
    }
    return 0;
}

int boot_check_state(const char *path, u32 *frame, char *err, size_t n) {
    u8 *buf;
    size_t len;
    if (read_state(path, &buf, &len, err, n)) return 2;
    *frame = state_frame(buf, len);
    free(buf);
    return 0;
}

/* ---- loads and their rollback (plan 002 S5) ----
 *
 * The state to load (pend_*) is read and checked once, before anything is unwound: boot_load_prepare for a load in the
 * running process, boot_run for --load-state. A load in the running process first takes an undo state, the running game
 * in memory as an autosave takes it, with the card images beside it (they are not in states, and the loaded game may
 * write the card before it is checked through); where no undo state can be taken the load is refused at once, before
 * anything changes. If the load is then refused (ss_load: a module's check; task_load_check: chains
 * this build cannot resume) or a resumed frame disagrees with the guest (task.c's load-fail hook), the undo state is
 * loaded instead, through the same unwind and load, and the harness is told why (on_rollback): the game goes on where
 * it was, and the card images are written back. Without an undo state (--load-state) a refusal ends the run as before (2), and a
 * disagreeing frame aborts (3). An undo state that fails in turn is a bug: it aborts, so there is never a loop.
 * The undo state stays armed until every chain of the load has been checked (task_load_open() == 0), the game soft
 * restarts, or another load is prepared. */
void task_set_load_fail(void (*fn)(const char *why)); /* task.c (not in rtx.h: headers are part of the decomp key) */
const char *task_load_check(char *why, size_t n);
int task_load_open(void);

static u8 *pend_buf;            /* the checked state boot_run loads once the unwind reaches its setjmp */
static size_t pend_len;
static char pend_name[1024];
static void *undo_buf;          /* armed: the running game before the load in progress (NULL = none) */
static size_t undo_len;
static u8 *undo_cards;          /* the card images when undo_buf was taken (card.c writes them through; not in states) */
static int undo_loading;        /* the load in progress is the undo state */
static int load_announced;      /* on_load ran for the load in progress (a rollback then must say so) */
static char rollback_why[320];  /* why the load was rolled back (survives the unwind) */
static unsigned undo_save_done, undo_save_refused[BOOT_MAX_SAVES]; /* --save-state-at bookkeeping when the undo was taken */

static void undo_drop(void) {
    free(undo_buf);
    undo_buf = NULL;
    undo_len = 0;
    undo_loading = 0;
    free(undo_cards);
    undo_cards = NULL;
}

static void pend_set(u8 *buf, size_t len, const char *name) {
    free(pend_buf);
    pend_buf = buf;
    pend_len = len;
    snprintf(pend_name, sizeof pend_name, "%s", name);
}

int boot_load_prepare(const char *path, u32 *frame, char *err, size_t n) {
    char why[256];
    u8 *buf;
    size_t len;
    const char *r;
    if (strlen(path) >= sizeof pend_name) {
        snprintf(err, n, "path too long");
        return 2;
    }
    if (read_state(path, &buf, &len, err, n)) return 2;
    *frame = state_frame(buf, len);
    undo_drop();
    /* Nothing has changed yet. Without an undo state a refusal after the unwind would end the game, so the load is
     * refused here instead (a task not parked, an unlisted return site: the next frame may allow it). */
    if ((r = boot_take_state(&undo_buf, &undo_len, why, sizeof why)) ||
        !(undo_cards = (u8 *)malloc(card_images_size()))) {
        snprintf(err, n, "try again in a moment (no undo point here: %s)", r ? r : "out of memory");
        free(buf);
        undo_drop();
        return 2;
    }
    card_images_take(undo_cards);
    pend_set(buf, len, path);
    load_announced = 0;
    undo_save_done = save_done;
    memcpy(undo_save_refused, save_refused, sizeof save_refused);
    return 0;
}

_Noreturn void boot_load_state(void) {
    if (!pend_buf) rt_abort("boot_load_state: no state prepared (boot_load_prepare first)");
    rt_soft_restart(); /* leaves a task's fiber first; longjmps to boot_run */
}

/* The load in progress cannot go on: load the undo state instead (never returns), or return if there is none. */
static void rollback(const char *why) {
    if (undo_loading)
        rt_abort("savestate: the undo state taken before a load could not be loaded back (%s); this is a bug, the "
                 "state was taken from the running game a moment ago", why);
    if (!undo_buf) return;
    snprintf(rollback_why, sizeof rollback_why, "%s", why);
    fprintf(stderr, "boot: going back to the game as it was before the load\n");
    if (undo_cards) { /* the loaded game may have written the card: the player's card goes back too */
        card_images_restore(undo_cards);
        free(undo_cards);
        undo_cards = NULL;
    }
    pend_set((u8 *)undo_buf, undo_len, "undo");
    undo_buf = NULL;
    undo_len = 0;
    undo_loading = 1;
    rt_soft_restart(); /* from a task's fiber too: back to boot_run, which loads pend_buf */
}

/* task.c's load-fail hook: a resumed frame disagrees with the state (any fiber, guest code may have run). */
static void load_fail(const char *why) {
    if (undo_buf) fprintf(stderr, "boot: state %s does not resume: %s\n", pend_name, why);
    rollback(why);
    rt_abort("%s", why);
}

/* After the unwind (boot_load_state, a rollback) or for --load-state, on main with no fiber running: load pend_buf.
 * Returns 2 if it is refused and there is no undo state; otherwise never returns. */
static int load_state(Cpu *c) {
    char err[320], name[sizeof pend_name];
    u8 *buf = pend_buf;
    size_t n = pend_len;
    u32 frame;
    int undo = undo_loading;
    pend_buf = NULL;
    strcpy(name, pend_name);
    task_soft_reset();
    memset(c, 0, sizeof *c);
    const char *why = ss_load(buf, n, state_disc(), c, &frame, err, sizeof err) ? err : task_load_check(err, sizeof err);
    if (why) {
        free(buf);
        fprintf(stderr, "boot: state %s refused: %s\n", name, why);
        rollback(why);
        return 2;
    }
    last_frame = frame;
    hook_c = NULL;
    if (undo) { /* back to before the load: the save requests as they were then */
        save_done = undo_save_done;
        memcpy(save_refused, undo_save_refused, sizeof save_refused);
    } else
        for (unsigned i = 0; i < opt->n_save; i++)
            if (opt->save_at[i] > frame) {
                save_done &= ~(1u << i);
                save_refused[i] = 0;
            }
    rt_trace("savestate load %s frame=%u", name, frame);
    fprintf(stderr, "boot: state loaded %s frame=%u vsync=%ld\n", name, frame, vsync_tell());
    if (undo) {
        if (opt->on_rollback) opt->on_rollback(frame, rollback_why, load_announced, buf, n);
    } else {
        load_announced = 1;
        if (opt->on_load) opt->on_load(frame);
    }
    free(buf);
    task_set_load_fail(load_fail);
    task_load_run(c);
}

static void on_vsync(Cpu *c, u32 ra, s32 mode, u32 frame) {
    last_frame = frame;
    hook_c = c;
    hook_mode = mode;
    if (!vsync_log) {
        /* --debug-tools off: no log */
    } else if (opt->flush_vsync) { /* --live: whole lines survive TerminateProcess (written by rt.c's log writer when async) */
        char line[48];
        int n = snprintf(line, sizeof line, "%u %08x %d\n", frame, ra, mode);
        rt_io_line(vsync_log, line, (size_t)n);
    } else fprintf(vsync_log, "%u %08x %d\n", frame, ra, mode);
    if (ra - MAINLOOP_START < MAINLOOP_SIZE) mainloop_calls++;
    if ((undo_buf || undo_loading) && !task_load_open()) undo_drop(); /* the load is checked through: no rollback now */
    if (opt->n_save) save_due(c, mode, frame);
    if (opt->on_frame) opt->on_frame(ra, mode, frame, mainloop_calls);
    hook_c = NULL;
    if (opt->frames && ra - MAINLOOP_START < MAINLOOP_SIZE && mainloop_calls >= opt->frames) boot_finish();
}

int boot_run(const BootOpts *o) {
    Cpu c;
    char path[1024];
    opt = o;
    if (cd_open(o->bin)) {
        fprintf(stderr, "cannot open disc image %s\n", o->bin);
        return 2;
    }
    if (o->on_disc) o->on_disc();
    snprintf(dump_dir, sizeof dump_dir, "%s", o->dump);
    _mkdir(dump_dir);

    exe_load();
    /* Assumption: the BIOS leaves scratchpad zero when it starts the EXE. rt_scratch is static
     * storage (zero already); cleared explicitly so the assumption is visible. */
    memset(rt_scratch, 0, sizeof rt_scratch);

    snprintf(path, sizeof path, "%s/trace.txt", dump_dir);
    if (!o->no_logs && rt_trace_open(path)) {
        fprintf(stderr, "cannot open %s\n", path);
        return 2;
    }
    snprintf(path, sizeof path, "%s/vsync.txt", dump_dir);
    if (!o->no_logs && !(vsync_log = fopen(path, "w"))) {
        fprintf(stderr, "cannot open %s\n", path);
        return 2;
    }
    snprintf(path, sizeof path, "%s/gpu_census.txt", dump_dir);
    if (!o->no_logs) gp0_census_open(path);
    gpu_set_dump_dir(o->no_load_dumps ? NULL : dump_dir);
    rt_vsync_hook = on_vsync;
    task_set_resume(&resume_api);

    memset(&c, 0, sizeof c);
    c.r[29] = EXE_STACK;
    if (!o->load_state) f_8003fdd8(&c); /* returns where start does `jr ra` with ra = main */
    if (o->no_main) {
        fprintf(stderr, "boot: stopped before main (--no-main)\n");
        rt_trace_close();
        if (vsync_log) fclose(vsync_log);
        return 5;
    }
    /* The game's soft restart (f_80041284 calls start, whose `jr ra` enters main on hardware)
     * longjmps here from main's fiber (rt.c rt_soft_restart). Reset host-only state, then start
     * with fresh registers as at boot (this call returns) and enter main again. Every restart comes
     * back to this frame, so the C stack does not grow. Frame and vsync counters are not reset:
     * input scripts and handoffs index by frame across a restart. A load during the run (boot_load_state) unwinds
     * here the same way. */
    rt_set_restart_point(&restart_jb);
    if (setjmp(restart_jb)) {
        rt_soft_restart_reset();
        if (pend_buf) return load_state(&c); /* boot_load_state or a rollback: the same load as --load-state */
        undo_drop(); /* the game's own soft restart: a load before it can no longer be rolled back */
        memset(&c, 0, sizeof c);
        c.r[29] = EXE_STACK;
        f_8003fdd8(&c);
    } else if (o->load_state) { /* a state file instead of the boot: returns only if refused (no undo state) */
        char err[256];
        u8 *buf;
        size_t len;
        if (strlen(o->load_state) >= sizeof pend_name || read_state(o->load_state, &buf, &len, err, sizeof err)) {
            fprintf(stderr, "boot: state %s refused: %s\n", o->load_state,
                    strlen(o->load_state) >= sizeof pend_name ? "path too long" : err);
            return 2;
        }
        pend_set(buf, len, o->load_state);
        return load_state(&c);
    }
    rt_dispatch(&c, c.r[31]); /* enter main exactly as the hardware would */
    fprintf(stderr, "boot: main returned\n");
    return 4;
}
