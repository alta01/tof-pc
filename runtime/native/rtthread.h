/* The subset of C11 <threads.h> that rt.c and cd.c use, on Win32. The runtime carries its own because the Windows
 * headers that zig cc ships have no <threads.h>; every compiler uses this one, so there is a single implementation.
 * Mutexes are plain (not recursive). Static functions: a file that includes this needs no extra link input. */
#ifndef RTTHREAD_H
#define RTTHREAD_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#include <stdlib.h>

enum { thrd_success = 0, thrd_error = 2 };
enum { mtx_plain = 0 };

typedef SRWLOCK mtx_t;
typedef CONDITION_VARIABLE cnd_t;
typedef HANDLE thrd_t;
typedef int (*thrd_start_t)(void *);

static inline int mtx_init(mtx_t *m, int type) {
    if (type != mtx_plain) return thrd_error;
    InitializeSRWLock(m);
    return thrd_success;
}
static inline void mtx_lock(mtx_t *m) { AcquireSRWLockExclusive(m); }
static inline void mtx_unlock(mtx_t *m) { ReleaseSRWLockExclusive(m); }
static inline void mtx_destroy(mtx_t *m) { (void)m; } /* an SRWLOCK holds no resources */

static inline int cnd_init(cnd_t *c) {
    InitializeConditionVariable(c);
    return thrd_success;
}
static inline void cnd_wait(cnd_t *c, mtx_t *m) { SleepConditionVariableSRW(c, m, INFINITE, 0); }
static inline void cnd_signal(cnd_t *c) { WakeConditionVariable(c); }
static inline void cnd_broadcast(cnd_t *c) { WakeAllConditionVariable(c); }

typedef struct { thrd_start_t fn; void *arg; } RtThreadStart;

static unsigned __stdcall rt_thread_entry(void *p) {
    RtThreadStart s = *(RtThreadStart *)p;
    free(p);
    return (unsigned)s.fn(s.arg);
}

static inline int thrd_create(thrd_t *t, thrd_start_t fn, void *arg) {
    RtThreadStart *s = malloc(sizeof *s);
    uintptr_t h;
    if (!s) return thrd_error;
    s->fn = fn;
    s->arg = arg;
    h = _beginthreadex(NULL, 0, rt_thread_entry, s, 0, NULL); /* the CRT's own start, so stdio works in the thread */
    if (!h) {
        free(s);
        return thrd_error;
    }
    *t = (HANDLE)h;
    return thrd_success;
}

static inline int thrd_join(thrd_t t, int *res) {
    DWORD code = 0;
    if (WaitForSingleObject(t, INFINITE) != WAIT_OBJECT_0) return thrd_error;
    if (res && GetExitCodeThread(t, &code)) *res = (int)code;
    CloseHandle(t);
    return thrd_success;
}

#endif
