/* Runtime core: event queue, polling, callbacks into guest code, BIOS-level traps. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "gp0.h" /* libetc_frames */
#include "rtx.h"
#include "rtb1.h"
#include "rtthread.h"
#include "sound.h"

RtStats rt_stats;
int rt_wide;
u32 rt_stall_limit = 100000000u;
u64 rt_time;
u32 rt_poll_cycles = RT_POLL_CYCLES;

void rt_time_sync(void) {
    if (rt_time < rt_cycles) rt_time = rt_cycles;
}

typedef struct Event {
    u8 kind, intr, status;
} Event;

#define QCAP 256u
static Event q[QCAP];
static u32 q_head, q_count;

static int cb_depth;   /* >0 while a guest callback runs: no nested delivery */
static int crit;       /* inside EnterCriticalSection..ExitCriticalSection */
static u32 idle_polls;
static FILE *trace_fp;
static u32 cb_sp = RT_STACK_BASE + RT_STACK_SIZE - 16;

void (*rt_abort_hook)(const char *msg);

void rt_io_drain(void);

void rt_abort(const char *fmt, ...) {
    va_list ap, ap2;
    fflush(stdout);
    fputs("rt_abort: ", stderr);
    va_start(ap, fmt);
    va_copy(ap2, ap);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
    rt_io_drain(); /* async log writer: the ABORT capture's tail.txt must see every trace line written so far */
    if (rt_abort_hook) {
        char msg[1024];
        vsnprintf(msg, sizeof msg, fmt, ap2);
        rt_abort_hook(msg);
    }
    va_end(ap2);
    exit(3);
}

void rt_event_push(int kind, u32 intr, u32 status) {
    if (q_count == QCAP) rt_abort("event queue overflow (%u pending)", QCAP);
    Event *e = &q[(q_head + q_count++) % QCAP];
    e->kind = (u8)kind;
    e->intr = (u8)intr;
    e->status = (u8)status;
}

int rt_in_callback(void) { return cb_depth > 0; }
int rt_in_critical(void) { return crit; }

int rt_deliver_one(void) {
    if (cb_depth || crit) return 0;
    /* A VSync callback that was due while delivery was not allowed goes first (libetc.c). */
    if (libetc_deliver_pending()) return 1;
    if (sound_deliver_pending()) return 1; /* a timer-2 tick that was due meanwhile (sound.c) */
    if (q_count) {
        Event e = q[q_head];
        q_head = (q_head + 1) % QCAP;
        q_count--;
        rt_stats.events++;
        if (e.kind == EV_DRAWSYNC) gpu_drawsync_deliver();
        else cd_deliver(e.kind, e.intr, e.status);
        return 1;
    }
    return cd_stream_tick();
}

void rt_poll(Cpu *c) {
    (void)c;
    rt_stats.polls++;
    rt_time += rt_poll_cycles; /* guest work takes time, inside callbacks and critical sections too */
    if (cb_depth || crit) return;
    if (rt_deliver_one()) {
        idle_polls = 0;
    } else if (rt_stall_limit && ++idle_polls > rt_stall_limit) {
        rt_abort("stall: %u consecutive polls with nothing to deliver (no pending CD command, "
                 "not reading); the guest is waiting on something the runtime does not provide",
                 idle_polls);
    }
}

u32 rt_call_guest(u32 addr, u32 a0, u32 a1) { return rt_call_guest4(addr, a0, a1, 0, 0); }

/* rt_call_guest with a2 and a3 too (rtx.h); a2 = a3 = 0 is exactly rt_call_guest. */
u32 rt_call_guest4(u32 addr, u32 a0, u32 a1, u32 a2, u32 a3) {
    Cpu cb;
    u32 saved = cb_sp;
    if (cb_sp < RT_STACK_BASE + 0x4100u) rt_abort("callback stack exhausted (nesting too deep)");
    memset(&cb, 0, sizeof cb);
    cb.r[4] = a0;
    cb.r[5] = a1;
    cb.r[6] = a2;
    cb.r[7] = a3;
    cb.r[28] = RT_GP;
    cb.r[29] = cb_sp;
    cb_sp -= 0x4000u;
    cb_depth++;
    rt_dispatch(&cb, addr);
    cb_depth--;
    cb_sp = saved;
    return cb.r[2];
}

void rt_progress(void) { idle_polls = 0; }

/* ---- start (8003fdd8) and the guest soft restart ----
 *
 * start, read from the listing (8003fdd8..8003fe14):
 *   a loop clears the words 0x800A7688..0x800C5604
 *   ra = 0x80040E4C (main); sp = 0x800BA458; s8 = sp; gp = 0x800A75F8; jr ra
 * The recompiled loop polls once per taken back-branch: 30688 stores, 30687 rt_poll calls. hle_start
 * does the same writes and polls in the same order, so the first boot is unchanged (the poll count
 * drives rt_time).
 *
 * Static recompilation turns that `jr ra` into a return. At the first boot that is right: boot_run
 * calls start and then rt_dispatch(main). Later the game calls start again from f_80041284 (its
 * shutdown: ResetGraph, StopRCnt, SpuQuit, PadStopCom, callbacks off, interrupts off, then
 * `jal 8003fdd8` at 800412f0); on hardware that jumps into main with a fresh stack and never comes
 * back. Here such a call unwinds to the harness's restart point (setjmp in boot_run), which re-enters
 * main. Host-only state is reset there (rt_soft_restart_reset: task fibers, the stall counter); state
 * with a hardware counterpart persists, as on hardware a jump to start clears only BSS. The event
 * queue is kept (hardware would still hold a pending interrupt).
 *
 * The callers of f_80041284 are listed in docs/DECOMP-LESSONS.md (2026-11-15: soft restart). */
#define START_CLEAR_FROM 0x800A7684u /* t0 before the loop: the first store is at t0 + 4 */
#define START_CLEAR_LAST 0x800C5604u /* t1: the last word stored */
#define START_MAIN 0x80040E4Cu
#define START_SP 0x800BA458u
#define START_GP 0x800A75F8u
#define START_RESTART_RA 0x800412F8u /* ra of the only `jal 8003fdd8` (800412f0, in f_80041284) */

static int started;            /* start has run since the harness last called it: a call restarts */
static jmp_buf *restart_point; /* the harness's setjmp buffer (rt_set_restart_point) */

void hle_start(Cpu *c) {
    /* caller = f_80041284's saved ra (stored at 0x10 in its 0x18-byte frame), read before
     * the clear because main's stack lies inside BSS; only on a restart (at boot sp + 0x10 is past RAM) */
    u32 ra = c->r[31], caller = started ? mem_r32(c->r[29] + 0x10u) : 0u;
    c->r[8] = START_CLEAR_FROM;
    c->r[9] = START_CLEAR_LAST;
    for (;;) {
        c->r[8] += 4u;
        mem_w32(c->r[8], 0u);
        if (c->r[8] == c->r[9]) break;
        rt_poll(c);
    }
    c->r[31] = START_MAIN;
    c->r[29] = START_SP;
    c->r[30] = c->r[29];
    c->r[28] = START_GP;
    if (!started) { /* the harness's call (first boot, or after a restart): `jr ra` = return */
        started = 1;
        return;
    }
    if (ra != START_RESTART_RA)
        rt_abort("start (8003fdd8) called again from ra=0x%08x: only the call in f_80041284 (ra 0x%08x) has been "
                 "seen, so a soft restart from there is not supported", ra, START_RESTART_RA);
    rt_trace("soft restart ra=%08x frame=%u caller=%08x", ra, libetc_frames(), caller);
    started = 0; /* the harness calls start again after the unwind: that call returns */
    rt_soft_restart();
}

void rt_set_restart_point(jmp_buf *jb) { restart_point = jb; }

/* Unwind to the restart point. longjmp is only defined on the fiber that ran setjmp (main), so a task
 * fiber first switches to main (task_leave_for_restart); main resumes inside hle_task_resume, which
 * calls this again. Inside a guest callback the hardware would be in an interrupt handler: what start
 * does there has not been observed, so refuse rather than guess. */
_Noreturn void rt_soft_restart(void) {
    if (cb_depth)
        rt_abort("soft restart inside a guest callback (depth %d): start was called at interrupt level, "
                 "which has not been observed and is not supported", cb_depth);
    if (!restart_point) rt_abort("soft restart: this harness set no restart point, so main cannot be re-entered");
    if (task_current()) task_leave_for_restart();
    longjmp(*restart_point, 1);
}

void rt_soft_restart_reset(void) {
    task_soft_reset();
    rt_progress();
}

/* ---- per-line flushed logs: synchronous by default, optionally through one writer thread ----
 *
 * rt_io_line(f, s, n) writes one complete line to f and flushes it. Synchronous by default: fwrite +
 * fflush on the caller's thread (r1/r2, test drivers, plain headless r3; tests/test_cpu.py needs trace
 * lines on disk before an immediate _exit). After rt_io_async(1) (r3 windowed or --live) the line is
 * copied into a bounded ring and a writer thread does the fwrite + fflush, so a slow disk no longer
 * stalls the main thread. Lines are never dropped or reordered: a full ring blocks the producer until
 * the writer frees space. The bytes on disk are the same in both modes (same FILE, same text mode).
 * rt_io_pending counts bytes queued but not yet flushed (live.c polls it before writing tail.txt);
 * rt_io_drain blocks until it is 0. These are declared where used, not in rtx.h: headers are part of
 * the decomp cache key. */
#define IO_RING (8u << 20)
typedef struct { FILE *f; size_t n, plen; } IoHdr; /* followed by n bytes; may wrap around the ring end. f == NULL: a
                                                     * whole-file job (rt_io_file): plen bytes of NUL-terminated path,
                                                     * then n - plen bytes of file contents */

static char io_ring[IO_RING];
static size_t io_head, io_tail, io_used; /* io_used: bytes of headers + lines not yet flushed */
static int io_async, io_running, io_stop;
static mtx_t io_mtx;
static cnd_t io_work, io_space; /* work: queue became non-empty or stop; space: the writer freed bytes */
static thrd_t io_thr;
static char io_file_err[600]; /* first whole-file job the writer could not write (guarded by io_mtx) */
volatile long rt_io_pending;

static void ring_put(size_t off, const void *src, size_t n) {
    size_t first = IO_RING - off < n ? IO_RING - off : n;
    memcpy(io_ring + off, src, first);
    memcpy(io_ring, (const char *)src + first, n - first);
}

static void ring_get(void *dst, size_t off, size_t n) {
    size_t first = IO_RING - off < n ? IO_RING - off : n;
    memcpy(dst, io_ring + off, first);
    memcpy((char *)dst + first, io_ring, n - first);
}

/* Writer thread: remember the first whole-file job that failed (reported on the main thread). */
static void io_note_err(const char *what) {
    mtx_lock(&io_mtx);
    if (!io_file_err[0]) snprintf(io_file_err, sizeof io_file_err, "%s", what);
    mtx_unlock(&io_mtx);
}

static int io_writer(void *arg) {
    (void)arg;
    mtx_lock(&io_mtx);
    for (;;) {
        FILE *touched[8];
        int nt = 0;
        size_t batch, off, done = 0;
        while (!io_used && !io_stop) cnd_wait(&io_work, &io_mtx);
        if (!io_used) break; /* stop requested and everything written */
        batch = io_used;
        off = io_tail;
        mtx_unlock(&io_mtx); /* the producer only appends past io_tail + io_used: this batch stays put */
        while (done < batch) {
            IoHdr h;
            size_t first;
            int t;
            ring_get(&h, off, sizeof h);
            off = (off + sizeof h) % IO_RING;
            if (!h.f) { /* whole-file job: create, write, close (no FILE is shared with the main thread) */
                char *job = malloc(h.n);
                if (job) {
                    FILE *out;
                    ring_get(job, off, h.n);
                    out = fopen(job, "wb");
                    if (!out || fwrite(job + h.plen, 1, h.n - h.plen, out) != h.n - h.plen) io_note_err(job);
                    if (out) fclose(out);
                    free(job);
                } else io_note_err("(out of memory)");
                off = (off + h.n) % IO_RING;
                done += sizeof h + h.n;
                continue;
            }
            first = IO_RING - off < h.n ? IO_RING - off : h.n;
            fwrite(io_ring + off, 1, first, h.f);
            if (h.n > first) fwrite(io_ring, 1, h.n - first, h.f);
            off = (off + h.n) % IO_RING;
            done += sizeof h + h.n;
            for (t = 0; t < nt && touched[t] != h.f; t++) {}
            if (t == nt) {
                if (nt == (int)(sizeof touched / sizeof touched[0])) {
                    for (t = 0; t < nt; t++) fflush(touched[t]);
                    nt = 0;
                }
                touched[nt++] = h.f;
            }
        }
        for (int t = 0; t < nt; t++) fflush(touched[t]);
        mtx_lock(&io_mtx);
        io_tail = off;
        io_used -= done;
        rt_io_pending = (long)io_used;
        cnd_broadcast(&io_space);
    }
    mtx_unlock(&io_mtx);
    return 0;
}

void rt_io_drain(void) {
    if (!io_running) return;
    mtx_lock(&io_mtx);
    while (io_used) cnd_wait(&io_space, &io_mtx);
    mtx_unlock(&io_mtx);
}

/* Drain, stop and join the writer; later lines are written synchronously. Idempotent. */
static void io_shutdown(void) {
    if (!io_running) return;
    io_async = 0;
    mtx_lock(&io_mtx);
    io_stop = 1;
    cnd_signal(&io_work);
    mtx_unlock(&io_mtx);
    thrd_join(io_thr, NULL); /* the writer leaves only with the queue empty */
    io_running = 0;
    if (io_file_err[0]) fprintf(stderr, "rt: error: the log writer could not write %s\n", io_file_err);
}

/* on: start the writer thread (once; an atexit drains and joins it). Call before the logs get lines. If
 * the thread cannot start, output stays synchronous. off: drain and stop it. */
void rt_io_async(int on) {
    static int registered;
    if (!on) {
        io_shutdown();
        return;
    }
    if (io_running) return;
    if (mtx_init(&io_mtx, mtx_plain) != thrd_success || cnd_init(&io_work) != thrd_success ||
        cnd_init(&io_space) != thrd_success) {
        fprintf(stderr, "rt: warning: cannot set up the log writer thread; logs stay synchronous\n");
        return;
    }
    io_stop = 0;
    if (thrd_create(&io_thr, io_writer, NULL) != thrd_success) {
        fprintf(stderr, "rt: warning: cannot start the log writer thread; logs stay synchronous\n");
        return;
    }
    io_running = 1;
    io_async = 1;
    if (!registered) {
        registered = 1;
        atexit(io_shutdown);
    }
}

void rt_io_line(FILE *f, const char *s, size_t n) {
    size_t need = sizeof(IoHdr) + n;
    IoHdr h;
    if (!io_async) {
        fwrite(s, 1, n, f);
        fflush(f);
        return;
    }
    mtx_lock(&io_mtx);
    if (need > IO_RING) { /* larger than the ring: wait for the writer to finish everything, then write here */
        while (io_used) cnd_wait(&io_space, &io_mtx);
        fwrite(s, 1, n, f);
        fflush(f);
        mtx_unlock(&io_mtx);
        return;
    }
    while (IO_RING - io_used < need) cnd_wait(&io_space, &io_mtx); /* back-pressure: never drop a line */
    h.f = f;
    h.n = n;
    h.plen = 0;
    ring_put(io_head, &h, sizeof h);
    io_head = (io_head + sizeof h) % IO_RING;
    ring_put(io_head, s, n);
    io_head = (io_head + n) % IO_RING;
    io_used += need;
    rt_io_pending = (long)io_used;
    cnd_signal(&io_work);
    mtx_unlock(&io_mtx);
}

/* rt_io_file(path, data, n): create path holding exactly the n bytes at data (a diagnostic dump such as LoadImage's
 * load_<n>.bin). Synchronous by default. With the writer thread on, the bytes are copied into the ring and the writer
 * creates the file, so file creation on a busy disk (NTFS metadata, antivirus scans) no longer blocks the main thread
 * (measured 2026-12-03: 0.4-2.6 s guest stalls on rows with LoadImage dumps and no disc reads). A failed write aborts:
 * at once when synchronous, at the next rt_io_file call or at rt_io_file_check when it was the writer's. */
void rt_io_file_check(void) {
    char err[sizeof io_file_err];
    if (!io_running) return;
    mtx_lock(&io_mtx);
    memcpy(err, io_file_err, sizeof err);
    mtx_unlock(&io_mtx);
    if (err[0]) rt_abort("rt: cannot write %s", err);
}

void rt_io_file(const char *path, const void *data, size_t n) {
    size_t plen = strlen(path) + 1, need = sizeof(IoHdr) + plen + n;
    IoHdr h;
    if (!io_async || need > IO_RING) {
        FILE *f;
        if (io_async) rt_io_drain(); /* too large for the ring: keep file order with the queued jobs */
        f = fopen(path, "wb");
        if (!f || fwrite(data, 1, n, f) != n) rt_abort("rt: cannot write %s", path);
        fclose(f);
        return;
    }
    rt_io_file_check();
    mtx_lock(&io_mtx);
    while (IO_RING - io_used < need) cnd_wait(&io_space, &io_mtx);
    h.f = NULL;
    h.n = plen + n;
    h.plen = plen;
    ring_put(io_head, &h, sizeof h);
    io_head = (io_head + sizeof h) % IO_RING;
    ring_put(io_head, path, plen);
    io_head = (io_head + plen) % IO_RING;
    ring_put(io_head, data, n);
    io_head = (io_head + n) % IO_RING;
    io_used += need;
    rt_io_pending = (long)io_used;
    cnd_signal(&io_work);
    mtx_unlock(&io_mtx);
}

/* Ordered trace: one text file, one line per call, flushed per line so a crash keeps everything
 * written so far (with rt_io_async: once the writer thread has written it). The caller gives the line
 * without a newline; one is appended. */
int rt_trace_open(const char *path) {
    rt_trace_close();
    trace_fp = fopen(path, "w");
    return trace_fp ? 0 : -1;
}

/* Async rt_trace: format into a buffer (heap only for a line over 2 KB), same bytes as the sync path. */
static void trace_queue(const char *fmt, va_list ap) {
    char buf[2048], *p = buf;
    va_list ap2;
    int k;
    size_t n = strlen(fmt), len;
    va_copy(ap2, ap);
    k = vsnprintf(buf, sizeof buf, fmt, ap);
    if (k < 0) k = 0;
    if ((size_t)k + 1 >= sizeof buf) {
        p = (char *)malloc((size_t)k + 2);
        if (!p) rt_abort("rt_trace: out of memory for a %d-byte line", k);
        vsnprintf(p, (size_t)k + 1, fmt, ap2);
    }
    va_end(ap2);
    len = (size_t)k;
    if (!n || fmt[n - 1] != 0x0A) p[len++] = 0x0A; /* newline */
    rt_io_line(trace_fp, p, len);
    if (p != buf) free(p);
}

void rt_trace(const char *fmt, ...) {
    va_list ap;
    size_t n;
    if (!trace_fp) return;
    va_start(ap, fmt);
    if (io_async) {
        trace_queue(fmt, ap);
        va_end(ap);
        return;
    }
    vfprintf(trace_fp, fmt, ap);
    va_end(ap);
    n = strlen(fmt);
    if (!n || fmt[n - 1] != 0x0A) fputc(0x0A, trace_fp); /* newline */
    fflush(trace_fp);
}

void rt_trace_close(void) {
    rt_io_drain(); /* every queued line, of every log, is on disk before a log is closed */
    if (trace_fp) fclose(trace_fp);
    trace_fp = 0;
}

void rt_break(Cpu *c, u32 pc, u32 insn) {
    (void)c;
    rt_abort("break instruction 0x%08x at pc 0x%08x (code 0x%x)", insn, pc, (insn >> 6) & 0xFFFFFu);
}

void rt_syscall(Cpu *c, u32 pc, u32 insn) {
    (void)insn;
    switch (c->r[4]) {
    case 1: /* EnterCriticalSection: v0 = 1 (interrupts were enabled) */
        crit = 1;
        c->r[2] = 1;
        break;
    case 2: /* ExitCriticalSection */
        crit = 0;
        break;
    default:
        rt_abort("syscall a0=%u at pc 0x%08x is not implemented", c->r[4], pc);
    }
}

/* Save state (savestate.h). Saves: device time rt_time, the poll cost and stall limit (they set when events fall
 * due and when a stall aborts), the pending event queue (q, q_head, q_count), the stall counter idle_polls, the
 * callback stack pointer cb_sp, `started` (decides whether the next start call is a restart), and crit and
 * cb_depth (checked to be 0 at a safe point, saved anyway). A load refuses a queue head or count out of range (they
 * index q) and a nonzero crit or cb_depth (no save has them).
 * Leaves out, as host-only: rt_stats (counters printed by harnesses and perf rows; nothing in the guest, the
 * trace text or the runtime's decisions reads them), trace_fp, the log-writer ring and thread (io_*, registered),
 * and restart_point (a host pointer to the harness's jmp_buf). */
#include "savestate.h"

void rt_ss(SsIo *io) {
    ss_expect(io, cb_depth == 0, "a guest callback is running (rt_call_guest is on the stack)");
    ss_expect(io, crit == 0, "the guest is inside EnterCriticalSection");
    SS(io, rt_time);
    SS(io, rt_poll_cycles);
    SS(io, rt_stall_limit);
    SS(io, q_head);
    ss_refuse(io, q_head >= QCAP, "event queue head %u is not below %u", q_head, QCAP);
    SS(io, q_count);
    ss_refuse(io, q_count > QCAP, "event queue count %u is above %u", q_count, QCAP);
    SS_ARR(io, q);
    SS(io, idle_polls);
    SS(io, cb_sp);
    SS(io, started);
    SS(io, crit);
    ss_refuse(io, crit != 0, "crit %d: no state is saved inside EnterCriticalSection", crit);
    SS(io, cb_depth);
    ss_refuse(io, cb_depth != 0, "cb_depth %d: no state is saved inside a guest callback", cb_depth);
}
