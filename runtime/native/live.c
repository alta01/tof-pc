/* Live play with crash capture (live.h). Windows-only; the single file that includes <windows.h>.
 *
 * Every event goes through live_event: one flushed line in DIR/events.txt, then the dump files in
 * DIR/<kind>_<frame>/ (frame.ppm, vram.bin, ram.bin, tail.txt). The events.txt line is written first,
 * so it survives a failing dump.
 *
 * The whole event path is Win32 only (CreateFileA/WriteFile/ReadFile, hand-rolled formatting, static
 * buffers; no stdio, no malloc, no CRT locks). The HANG watchdog and the EXCEPTION filter run while
 * the main thread may be suspended or crashed inside the CRT or the heap, holding a lock they would
 * otherwise wait for forever. ABORT and MARK use the same path for simplicity. frame.ppm is built here
 * from gpu_vram (the same pixels as present_capture) because present_capture can call rt_abort, which
 * would exit through the CRT; a display mode it would refuse simply gets no frame.ppm.
 * An event is written once: one raised while another is being written is dropped. */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gp0.h"
#include "live.h"
#include "rt.h"

#define TAIL_LINES 40
#define TAIL_WINDOW (256u * 1024u)
#define FIRST_DEADLINE_MIN_SECS 60u
#define REAPER_SECS 10u

static char live_dir[900];
static char trace_path[1000];
static unsigned hang_secs = 10;
static int fault_kind;
static unsigned fault_frame;
static int fault_fired;

static volatile unsigned cur_frame, cur_mainloop;
static volatile ULONGLONG last_tick;       /* GetTickCount64 at the last live_frame */
static volatile LONG ticked;               /* a live_frame has happened (the boot is over) */
static volatile LONG paused;               /* the quick menu is open: the watchdog stands down (live_pause) */
static volatile LONG stopping;             /* process is exiting normally: the watchdog stands down */
static volatile LONG mark_pending;
static volatile LONG quit_pending;         /* --fault-at markquit: r3 quits as if Esc came with the F12 */
static volatile LONG in_event;
static HANDLE main_thread;
static volatile LONG exit_code_pending;    /* exit code of the HANG/EXCEPTION being written (0 = none) */
static volatile ULONGLONG event_started;   /* GetTickCount64 when that event began */
static volatile ULONG_PTR fault_addr;      /* EXCEPTION only: the faulting address (module.txt) */
static volatile LONG fault_set;            /* ... and whether it was recorded */

/* ---- tiny formatter (no CRT) ---- */
typedef struct { char *p; size_t n, cap; } Buf;

static void b_c(Buf *b, char c) { if (b->n + 1 < b->cap) b->p[b->n++] = c; }
static void b_s(Buf *b, const char *s) { while (*s) b_c(b, *s++); }
static void b_u(Buf *b, unsigned long long v, int hex) {
    char t[24];
    int i = 0;
    unsigned base = hex ? 16u : 10u;
    do { unsigned d = (unsigned)(v % base); t[i++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= base; } while (v);
    if (hex) b_s(b, "0x");
    while (i) b_c(b, t[--i]);
}
static void b_end(Buf *b) { b->p[b->n] = 0; }

/* ---- Win32 file output ---- */
static void make_dir(const char *p) { CreateDirectoryA(p, NULL); }

static void write_file(const char *path, const void *data, size_t n, const void *data2, size_t n2) {
    HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    const char *parts[2];
    size_t lens[2];
    if (h == INVALID_HANDLE_VALUE) return;
    parts[0] = (const char *)data; lens[0] = n;
    parts[1] = (const char *)data2; lens[1] = n2;
    for (int i = 0; i < 2; i++)
        while (lens[i]) {
            DWORD chunk = lens[i] > 0x100000u ? 0x100000u : (DWORD)lens[i], got = 0;
            if (!WriteFile(h, parts[i], chunk, &got, NULL) || !got) break;
            parts[i] += got;
            lens[i] -= got;
        }
    FlushFileBuffers(h);
    CloseHandle(h);
}

static void append_line(const char *path, const char *line, size_t n) {
    DWORD got;
    HANDLE h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, line, (DWORD)n, &got, NULL); /* FILE_APPEND_DATA only: every write lands at the end */
    FlushFileBuffers(h);
    CloseHandle(h);
}

/* rt.c's log writer (r3 windowed or --live: trace.txt, vsync.txt and --record lines are written by a
 * thread). Declared here, not in rtx.h: headers are part of the decomp cache key. */
extern volatile long rt_io_pending; /* bytes queued but not yet flushed; read racily, a plain aligned load */
void rt_io_drain(void);

#define IO_WAIT_MS 2000u

/* EXCEPTION / HANG: the faulted or suspended thread is the main one; the writer thread is still running.
 * Give it up to IO_WAIT_MS to flush what is queued so tail.txt ends at the last line traced, then go on
 * regardless (Sleep and a volatile read only: no CRT, no lock). Nothing is queued in synchronous mode,
 * and after ABORT (rt_abort drains first) or MARK (take_mark drains), so this returns at once. */
static void wait_io(void) {
    ULONGLONG t0 = GetTickCount64();
    while (rt_io_pending && GetTickCount64() - t0 < IO_WAIT_MS) Sleep(10);
}

static char tail_buf[TAIL_WINDOW + 1];

/* Last TAIL_LINES lines of trace.txt (flushed per line by rt_trace, or by rt.c's writer thread), read from the end. */
static void write_tail(const char *path) {
    HANDLE h = CreateFileA(trace_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER size, pos;
    DWORD want, got = 0;
    char *p, *end;
    int lines = 0;
    if (h == INVALID_HANDLE_VALUE) return;
    if (!GetFileSizeEx(h, &size)) { CloseHandle(h); return; }
    want = size.QuadPart > TAIL_WINDOW ? TAIL_WINDOW : (DWORD)size.QuadPart;
    pos.QuadPart = size.QuadPart - want;
    if (SetFilePointerEx(h, pos, NULL, FILE_BEGIN)) ReadFile(h, tail_buf, want, &got, NULL);
    CloseHandle(h);
    end = tail_buf + got;
    if (got && end[-1] == '\n') end--; /* the final newline ends a line, it does not start another */
    for (p = end; p > tail_buf; p--)
        if (p[-1] == '\n' && ++lines == TAIL_LINES) break;
    *end = '\n'; /* buffer has room: it is TAIL_WINDOW + 1 */
    write_file(path, p, (size_t)(end - p) + 1, NULL, 0);
}

static u8 ppm_buf[GPU_VRAM_W * GPU_VRAM_H * 3u];

/* The displayed rectangle as a binary PPM, as present_dump_ppm writes it. Nothing for a display mode
 * present_capture would refuse (off, 24-bit, interlaced, outside VRAM). */
static void write_ppm(const char *path) {
    char hdr[40];
    Buf hb = {hdr, 0, sizeof hdr};
    s32 dw = gpu_display.w, dh = gpu_display.h;
    u8 *o = ppm_buf;
    if (!gpu_display.enabled || gpu_display.rgb24 || gpu_display.interlace) return;
    if (dw < 1 || dw > (s32)GPU_VRAM_W || dh < 1 || dh > (s32)GPU_VRAM_H) return;
    for (s32 j = 0; j < dh; j++) {
        u32 vy = (u32)(gpu_display.y + j) & (GPU_VRAM_H - 1u);
        for (s32 i = 0; i < dw; i++) {
            u32 vx = (u32)(gpu_display.x + i) & (GPU_VRAM_W - 1u);
            u16 v = gpu_vram[vy * GPU_VRAM_W + vx];
            u32 r = v & 31u, g = (v >> 5) & 31u, b = (v >> 10) & 31u; /* bit 15 is dropped */
            *o++ = (u8)((r << 3) | (r >> 2));
            *o++ = (u8)((g << 3) | (g >> 2));
            *o++ = (u8)((b << 3) | (b >> 2));
        }
    }
    b_s(&hb, "P6\n");
    b_u(&hb, (unsigned)dw, 0);
    b_c(&hb, ' ');
    b_u(&hb, (unsigned)dh, 0);
    b_s(&hb, "\n255\n");
    write_file(path, hdr, hb.n, ppm_buf, (size_t)dw * (size_t)dh * 3u);
}

/* module.txt of an EXCEPTION dump: one line, the full path of the module that contains the fault address, or "-".
 * Win32 calls and static buffers only, like the rest of this path. */
static WCHAR mod_w[2 * MAX_PATH];
static char mod_u[8 * MAX_PATH];

static void write_module(const char *path) {
    HMODULE m = NULL;
    int n = 0;
    if (fault_addr &&
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)fault_addr, &m) && m) {
        DWORD wl = GetModuleFileNameW(m, mod_w, (DWORD)(sizeof mod_w / sizeof mod_w[0]));
        if (wl && wl < sizeof mod_w / sizeof mod_w[0])
            n = WideCharToMultiByte(CP_UTF8, 0, mod_w, (int)wl, mod_u, (int)sizeof mod_u - 2, NULL, NULL);
    }
    if (n <= 0) {
        mod_u[0] = '-';
        n = 1;
    }
    mod_u[n++] = '\n';
    write_file(path, mod_u, (size_t)n, NULL, 0);
}

static void write_dumps(const char *kind, unsigned frame) {
    char dir[1000], path[1100];
    Buf d = {dir, 0, sizeof dir};
    b_s(&d, live_dir);
    b_c(&d, '/');
    for (const char *k = kind; *k; k++) b_c(&d, (char)((*k >= 'A' && *k <= 'Z') ? *k + 32 : *k));
    b_c(&d, '_');
    b_u(&d, frame, 0);
    b_end(&d);
    make_dir(dir);
#define PATH(name) do { Buf pb = {path, 0, sizeof path}; b_s(&pb, dir); b_c(&pb, '/'); b_s(&pb, name); b_end(&pb); } while (0)
    if (fault_set) { /* an EXCEPTION: small and first, so it survives a dump that blocks */
        PATH("module.txt");
        write_module(path);
    }
    PATH("ram.bin");
    write_file(path, rt_ram, RT_RAM_SIZE, NULL, 0);
    PATH("vram.bin");
    write_file(path, gpu_vram, sizeof(u16) * GPU_VRAM_W * GPU_VRAM_H, NULL, 0);
    PATH("tail.txt");
    wait_io();
    write_tail(path);
    PATH("frame.ppm");
    write_ppm(path);
#undef PATH
}

/* has_rva / has_code false print "-"; dumps 0 writes only the events.txt line. Returns 0 if the event was dropped
 * (re-entry). */
static int event_line(const char *kind, int has_rva, unsigned long long rva, int has_code, unsigned long code,
                      const char *reason, int dumps) {
    char path[1000], line[1024];
    Buf pb = {path, 0, sizeof path}, l = {line, 0, sizeof line};
    unsigned frame = cur_frame;
    if (InterlockedExchange(&in_event, 1)) return 0;
    b_s(&l, "EVENT kind=");
    b_s(&l, kind);
    b_s(&l, " frame=");
    b_u(&l, frame, 0);
    b_s(&l, " mainloop=");
    b_u(&l, cur_mainloop, 0);
    b_s(&l, " rva=");
    if (has_rva) b_u(&l, rva, 1); else b_c(&l, '-');
    b_s(&l, " code=");
    if (has_code) b_u(&l, code, 1); else b_c(&l, '-');
    b_s(&l, " reason=\"");
    for (const char *r = reason; *r && l.n < sizeof line - 4; r++) {
        unsigned char ch = (unsigned char)*r;
        if (ch == '"') { b_c(&l, '\\'); b_c(&l, '"'); }
        else b_c(&l, ch < 0x20 ? ' ' : (char)ch);
    }
    b_s(&l, "\"\n");
    b_s(&pb, live_dir);
    b_s(&pb, "/events.txt");
    b_end(&pb);
    append_line(path, line, l.n); /* first: it survives whatever goes wrong below */
    if (dumps) write_dumps(kind, frame);
    InterlockedExchange(&in_event, 0);
    return 1;
}

static int live_event(const char *kind, int has_rva, unsigned long long rva, int has_code, unsigned long code,
                      const char *reason) {
    return event_line(kind, has_rva, rva, has_code, code, reason, 1);
}

/* An in-process load (the quick menu's Load, --load-state-at, a rollback to the undo state): a LOAD line with no dumps,
 * so the events after it are known to belong to the loaded run (tools.live takes a MARK from after the last one). */
void live_note_load(const char *segment) {
    if (live_dir[0]) event_line("LOAD", 0, 0, 0, 0, segment, 0);
}

/* ---- ABORT ---- */
static void abort_hook(const char *msg) { live_event("ABORT", 0, 0, 0, 0, msg); }

/* ---- EXCEPTION (exit 7) ---- */
static LONG WINAPI exception_filter(EXCEPTION_POINTERS *ep) {
    static volatile LONG once;
    if (!InterlockedExchange(&once, 1)) {
        unsigned long long rva = (unsigned long long)(ULONG_PTR)ep->ExceptionRecord->ExceptionAddress -
                                 (unsigned long long)(ULONG_PTR)GetModuleHandleA(NULL);
        event_started = GetTickCount64();
        exit_code_pending = 7;
        fault_addr = (ULONG_PTR)ep->ExceptionRecord->ExceptionAddress;
        fault_set = 1;
        /* No input_record_close: it is stdio. The recorder flushes after every change already (through
         * rt.c's writer thread when async: write_dumps waits for it before tail.txt). */
        live_event("EXCEPTION", 1, rva, 1, ep->ExceptionRecord->ExceptionCode, "exception");
    }
    TerminateProcess(GetCurrentProcess(), 7);
    return EXCEPTION_EXECUTE_HANDLER;
}

/* ---- HANG (exit 8) ---- */
static DWORD WINAPI watchdog(LPVOID arg) {
    ULONGLONG limit_ms, first_ms;
    (void)arg;
    limit_ms = (ULONGLONG)hang_secs * 1000u;
    /* Until the first on_frame the boot may legitimately be slow (disc image reads, cold caches):
     * the first deadline is the larger of --hang-secs and 60 s, counted from live_init. */
    first_ms = limit_ms > FIRST_DEADLINE_MIN_SECS * 1000u ? limit_ms : FIRST_DEADLINE_MIN_SECS * 1000u;
    for (;;) {
        ULONGLONG idle;
        Sleep(250);
        if (stopping) return 0;
        if (paused) continue; /* guest paused on purpose; live_pause(0) restarts the deadline */
        idle = GetTickCount64() - last_tick;
        if (idle >= (ticked ? limit_ms : first_ms)) {
            CONTEXT ctx;
            char why[64];
            Buf w = {why, 0, sizeof why};
            unsigned long long rva = 0;
            int have = 0;
            if (SuspendThread(main_thread) == (DWORD)-1) continue;
            memset(&ctx, 0, sizeof ctx);
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(main_thread, &ctx)) {
                rva = (unsigned long long)ctx.Rip - (unsigned long long)(ULONG_PTR)GetModuleHandleA(NULL);
                have = 1;
            }
            b_s(&w, "no vsync for ");
            b_u(&w, idle / 1000u, 0);
            b_s(&w, " s");
            b_end(&w);
            event_started = GetTickCount64();
            exit_code_pending = 8;
            live_event("HANG", have, rva, 0, 0, why);
            TerminateProcess(GetCurrentProcess(), 8);
            return 0;
        }
    }
}

/* Last resort for the two terminal paths: Win32 file calls can allocate from the process heap, so if
 * the main thread was suspended holding that lock the dump could still block. This thread uses only
 * Sleep and TerminateProcess, so the process ends with the right exit code whatever happens. The
 * events.txt line is written before anything that can block. */
static DWORD WINAPI reaper(LPVOID arg) {
    (void)arg;
    for (;;) {
        LONG code;
        Sleep(250);
        code = exit_code_pending;
        if (code && GetTickCount64() - event_started > REAPER_SECS * 1000u) TerminateProcess(GetCurrentProcess(), (UINT)code);
    }
}

static void live_atexit(void) { stopping = 1; }

int live_init(const char *dir, const char *dump_dir, unsigned hang, int kind, unsigned frame) {
    snprintf(live_dir, sizeof live_dir, "%s", dir);
    snprintf(trace_path, sizeof trace_path, "%s/trace.txt", dump_dir);
    hang_secs = hang ? hang : 1;
    fault_kind = kind;
    fault_frame = frame;
    make_dir(live_dir);
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &main_thread, 0, FALSE,
                         DUPLICATE_SAME_ACCESS))
        return -1;
    last_tick = GetTickCount64();
    rt_abort_hook = abort_hook;
    SetUnhandledExceptionFilter(exception_filter);
    atexit(live_atexit); /* registered last in r3's main: runs first at exit, before slow cleanup */
    if (!CreateThread(NULL, 0, reaper, NULL, 0, NULL)) return -1;
    if (!CreateThread(NULL, 0, watchdog, NULL, 0, NULL)) return -1;
    return 0;
}

/* ---- per-frame work ---- */
void live_keepalive(void) { last_tick = GetTickCount64(); }

void live_mark_request(void) { mark_pending = 1; }

void live_pause(int on) {
    last_tick = GetTickCount64(); /* both ends: opening and closing count as a heartbeat */
    InterlockedExchange(&paused, on ? 1 : 0);
}

static void take_mark(void) {
    if (mark_pending) {
        mark_pending = 0;
        rt_io_drain(); /* the main thread: wait for the log writer so tail.txt ends at the last line traced */
        live_event("MARK", 0, 0, 0, 0, "F12");
        last_tick = GetTickCount64(); /* the dumps are not a hang */
    }
}

void live_mark_now(void) {
    mark_pending = 1;
    take_mark();
}

/* The user quits (Esc / window closed). An F12 in the same event drain has not reached live_frame yet:
 * write it now, or the mark is lost (seen 2026-11-12, session 20261112-114540: F12 then close, no MARK). */
void live_quit(void) { take_mark(); }

int live_quit_requested(void) { return quit_pending; }

__declspec(noinline) void live_fault_crash(void) {
    volatile int *volatile p = (volatile int *)0;
    *p = 1;
}

__declspec(noinline) void live_fault_hang(void) {
    static volatile unsigned spin;
    for (;;) spin++;
}

/* Spins holding stdout's and stderr's stream locks, as a main thread stuck inside printf would: a
 * watchdog that used stdio would never return. */
__declspec(noinline) void live_fault_hanglock(void) {
    static volatile unsigned spin;
    _lock_file(stdout);
    _lock_file(stderr);
    for (;;) spin++;
}

/* Spins holding the process heap lock (malloc, and some Win32 calls, wait on it). The capture may
 * block on it; the reaper must still end the process with exit 8 after the events.txt line. */
__declspec(noinline) void live_fault_hangheap(void) {
    static volatile unsigned spin;
    HeapLock(GetProcessHeap());
    for (;;) spin++;
}

void live_frame(unsigned frame, unsigned mainloop) {
    cur_frame = frame;
    cur_mainloop = mainloop;
    last_tick = GetTickCount64();
    ticked = 1;
    if (fault_kind && !fault_fired && frame >= fault_frame) {
        fault_fired = 1;
        switch (fault_kind) {
        case LIVE_FAULT_ABORT: rt_abort("fault-at abort"); break;
        case LIVE_FAULT_CRASH: live_fault_crash(); break;
        case LIVE_FAULT_HANG: live_fault_hang(); break;
        case LIVE_FAULT_HANGLOCK: live_fault_hanglock(); break;
        case LIVE_FAULT_HANGHEAP: live_fault_hangheap(); break;
        case LIVE_FAULT_MARK: mark_pending = 1; break;
        case LIVE_FAULT_MARKQUIT: mark_pending = 1; quit_pending = 1; return; /* the mark stays pending */
        }
    }
    take_mark();
}
