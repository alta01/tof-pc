/* HLE of the game's two context-switch routines, task_resume (800400f4) and task_yield (800401bc),
 * with native Windows fibers. Static recompilation turns every `jr ra` into a C return, which
 * cannot express "jump into another stack", so each guest task runs on its own host fiber.
 *
 * What the asm does (read from the listing):
 *   task_resume(a0 = ctx): saves the caller's s0..s7, k0, k1, gp, sp, s8, ra at sp-4..sp-0x3c
 *     (14 words, the offsets in main_slot() below), sp at 0x800B9028, a0 at 0x800B902C; loads
 *     v0..t9, k0, k1, gp, sp, s8, ra from ctx (offset 4*regnumber) with at = ctx; `jr ra` into
 *     the task.
 *   task_yield: ctx = *0x800B902C; stores v0..s8 and ra into ctx at 4*regnumber; sp = *0x800B9028;
 *     reloads s0..s7, ra, k0, k1, gp, s8 from main's slots; `jr ra` to just after main's
 *     `jal task_resume`. v0..t9, at, hi, lo are NOT restored, so main sees the task's values.
 *
 * Here: the task runs on a fiber with its own Cpu (loaded from ctx), the main side keeps its Cpu.
 * Both sides are strictly one-level (one save slot in RAM), so anything the asm could not do
 * (nested resume, yield outside a task, a changed task sp, either inside a callback) aborts. */
#include <windows.h>

#include <stdarg.h>

#include "rtx.h"

#define SAVE_SP 0x800B9028u /* where task_resume stores the caller's sp */
#define SAVE_CTX 0x800B902Cu /* where it stores ctx */
#define CTX_RA 0x7Cu
#define CTX_SP 0x74u
#define MAX_TASKS 16
#define FIBER_RESERVE (4u << 20)
#define FIBER_COMMIT (64u << 10)

/* main's callee-saved registers and their slot offsets below main's sp (task_resume 800400f4..28) */
static const struct { int reg; int off; } main_slot[14] = {
    {16, -0x04}, {17, -0x08}, {18, -0x10}, {19, -0x14}, {20, -0x18}, {21, -0x1c}, {22, -0x20},
    {23, -0x24}, {26, -0x28}, {27, -0x2c}, {28, -0x30}, {29, -0x34}, {30, -0x38}, {31, -0x3c}};

/* A guest call chain (S3, plan 002 D2): frame i made a call that returns to ra[i], with its sp at sp[i]. Frame 0 is
 * the innermost (the caller of VSync or task_yield). */
#define CHAIN_MAX 48
typedef struct Chain {
    u32 n;
    u32 ra[CHAIN_MAX];
    u32 sp[CHAIN_MAX];
} Chain;

typedef struct Task {
    u32 ctx;             /* 0 = free slot */
    void *fiber;
    u32 resume_ra;       /* the ra the last yield stored in ctx[0x7c] (entry before the first yield) */
    u32 yield_sp;        /* the sp the last yield stored in ctx[0x74] */
    Cpu tc;              /* the task's registers while it runs */
    Cpu at_yield;        /* snapshot taken at the last yield, copied back into main by resume */
    Chain load_chain;    /* after a load: the frames its new fiber resumes first (chain_ss saves the chains) */
    int load_running;    /* after a load: it was the running task (registers in tc), not parked in task_yield */
    int load_unchecked;  /* after a load: its chain has frames not checked yet (counted in load_open) */
} Task;

static Task tasks[MAX_TASKS];
static void *main_fiber;
static Task *cur;        /* the task whose fiber is running, NULL on main */
static Cpu *main_c;      /* main's Cpu as passed to the last task_resume: read while main is parked there */
static u32 main_regs[32]; /* what resume wrote to main's slots, to detect a clobbered slot */
static u32 main_sp;
static u32 xfer_hi, xfer_lo; /* hi/lo are global registers: whoever switches carries them across */
static int restart_pending;  /* a task ran start (soft restart) and left its fiber for main */
static int load_open;        /* S5: chains of the last load with frames not checked yet (task_load_open) */
static int main_unchecked;   /* main's chain is one of them (as Task.load_unchecked) */

static void load_from_ctx(Cpu *c, u32 ctx) {
    for (int i = 2; i < 32; i++) c->r[i] = mem_r32(ctx + 4u * (u32)i);
    c->r[0] = 0;
    c->r[1] = ctx;
    c->hi = xfer_hi;
    c->lo = xfer_lo;
}

static void CALLBACK fiber_body(void *p) {
    Task *t = (Task *)p;
    load_from_ctx(&t->tc, t->ctx);
    /* First iteration enters at ctx[0x7c], like the asm's `jr ra`; if the task's top function
     * returns, ra says where the hardware would have gone next. */
    for (;;) rt_dispatch(&t->tc, t->tc.r[31]);
}

static void resume_tail(Cpu *c, Task *t);

static Task *find(u32 ctx) {
    for (int i = 0; i < MAX_TASKS; i++)
        if (tasks[i].ctx == ctx) return &tasks[i];
    return 0;
}

static void new_fiber(Task *t, u32 ctx, u32 ra) {
    t->ctx = ctx;
    t->fiber = CreateFiberEx(FIBER_COMMIT, FIBER_RESERVE, 0, fiber_body, t);
    if (!t->fiber) rt_abort("task_resume: CreateFiberEx failed for ctx 0x%08x (error %lu)", ctx, GetLastError());
    t->resume_ra = ra;
    t->yield_sp = 0;
    rt_trace("task new %08x entry=%08x", ctx, ra);
}

void hle_task_resume(Cpu *c) {
    u32 ctx = c->r[4], sp = c->r[29], ra = mem_r32(ctx + CTX_RA);
    Task *t;
    if (cur) rt_abort("task_resume(0x%08x) called from inside task 0x%08x (ra=0x%08x): one level only, the asm has a single save slot", ctx, cur->ctx, c->r[31]);
    if (rt_in_callback()) rt_abort("task_resume(0x%08x) called inside a guest callback (ra=0x%08x)", ctx, c->r[31]);
    if (!main_fiber) {
        main_fiber = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(0);
        if (!main_fiber) rt_abort("task_resume: ConvertThreadToFiber failed (error %lu)", GetLastError());
    }
    /* the RAM the asm writes */
    for (int i = 0; i < 14; i++) {
        mem_w32(sp + (u32)main_slot[i].off, c->r[main_slot[i].reg]);
        main_regs[main_slot[i].reg] = c->r[main_slot[i].reg];
    }
    main_sp = sp;
    mem_w32(SAVE_SP, sp);
    mem_w32(SAVE_CTX, ctx);

    t = find(ctx);
    if (t && t->fiber && t->resume_ra != ra) {
        /* the game re-armed the task: drop the old fiber (it is suspended inside a yield) */
        rt_trace("task rearm %08x old_ra=%08x new_ra=%08x", ctx, t->resume_ra, ra);
        DeleteFiber(t->fiber);
        t->fiber = 0;
        if (t->load_unchecked) { /* a loaded chain the game dropped before it ran: nothing left to check there */
            t->load_unchecked = 0;
            if (load_open > 0) load_open--;
        }
    }
    if (!t) {
        for (int i = 0; i < MAX_TASKS && !t; i++)
            if (!tasks[i].ctx) t = &tasks[i];
        if (!t) rt_abort("task_resume: task table full (%d tasks) at ctx 0x%08x", MAX_TASKS, ctx);
    }
    if (!t->fiber) new_fiber(t, ctx, ra);
    rt_trace("task resume %08x ra=%08x", ctx, ra);
    xfer_hi = c->hi;
    xfer_lo = c->lo;
    cur = t;
    main_c = c;
    SwitchToFiber(t->fiber);
    resume_tail(c, t);
}

/* The rest of hle_task_resume once main runs again: the task yielded, or left its fiber for a soft restart. Also
 * the end of a load whose state was saved while main was parked in task_resume (task_load_run). */
static void resume_tail(Cpu *c, Task *t) {
    if (restart_pending) {
        /* the task called start (task_leave_for_restart): main, the fiber that ran the restart
         * point's setjmp, unwinds to it from here */
        restart_pending = 0;
        rt_soft_restart();
    }
    /* the task yielded (cur was cleared by hle_task_yield): take what the asm leaves in the
     * registers it does not restore */
    for (int i = 1; i <= 15; i++) c->r[i] = t->at_yield.r[i];
    c->r[24] = t->at_yield.r[24];
    c->r[25] = t->at_yield.r[25];
    c->hi = xfer_hi;
    c->lo = xfer_lo;
}

void hle_task_yield(Cpu *c) {
    Task *t = cur;
    u32 ctx;
    if (!t) rt_abort("task_yield outside a task (ra=0x%08x)", c->r[31]);
    if (rt_in_callback()) rt_abort("task_yield inside a guest callback (task 0x%08x, ra=0x%08x)", t->ctx, c->r[31]);
    if (c != &t->tc) rt_abort("task_yield: Cpu %p is not the running task's Cpu (task 0x%08x, ra=0x%08x)", (void *)c, t->ctx, c->r[31]);
    ctx = mem_r32(SAVE_CTX);
    if (ctx != t->ctx) rt_abort("task_yield: *0x800B902C = 0x%08x but the running task is 0x%08x (ra=0x%08x)", ctx, t->ctx, c->r[31]);
    /* the asm reloads main's registers from its slots: they must still hold what resume wrote,
     * else main's natively-kept registers would differ from the hardware's */
    if (mem_r32(SAVE_SP) != main_sp) rt_abort("task_yield: 0x800B9028 = 0x%08x, resume wrote 0x%08x (task 0x%08x)", mem_r32(SAVE_SP), main_sp, ctx);
    for (int i = 0; i < 14; i++) {
        u32 v = mem_r32(main_sp + (u32)main_slot[i].off);
        if (v != main_regs[main_slot[i].reg])
            rt_abort("task_yield: main's saved r%d at 0x%08x is 0x%08x, resume wrote 0x%08x (task 0x%08x)",
                     main_slot[i].reg, main_sp + (u32)main_slot[i].off, v, main_regs[main_slot[i].reg], ctx);
    }
    for (int i = 2; i < 32; i++) mem_w32(ctx + 4u * (u32)i, c->r[i]);
    t->resume_ra = c->r[31];
    t->yield_sp = c->r[29];
    t->at_yield = *c;
    t->at_yield.r[1] = ctx; /* at = ctx on the asm path */
    xfer_hi = c->hi;
    xfer_lo = c->lo;
    rt_trace("task yield %08x ra=%08x", ctx, c->r[31]);
    cur = 0;
    SwitchToFiber(main_fiber);
    /* resumed: the game may have edited ctx, so reload; the guest sp must be what we saved,
     * because this host stack's C frames belong to it */
    load_from_ctx(c, ctx);
    if (c->r[29] != t->yield_sp)
        rt_abort("task_yield: ctx 0x%08x sp is 0x%08x at resume but 0x%08x at yield; the fiber's host stack no longer matches the guest stack",
                 ctx, c->r[29], t->yield_sp);
}

/* ---- S0 diagnostic (docs/plans/002-save-states.md): the guest call chains at each VSync ----
 *
 * TOF_CHAINLOG=<frames.tsv>;<out file> makes libetc's hle_VSync call task_chainlog once per call, before
 * rt_vsync_hook. Read-only: it reads guest RAM and the task table, never writes guest state. frames.tsv has
 * one "<hex start> <frame size> <ra offset>" line per function, sorted (out/s0/frames.py). Each chain is
 * unwound from a return site (ra) and the sp of the frame that made the call: the caller is the function
 * holding ra - 8, its saved ra is at sp + offset, its caller's sp is sp + size. One line per VSync:
 *   F <frame> mode=<a0> cur=<running task ctx or 0> cb=<in callback> crit=<in critical section> tasks=<n>
 *     M <ra> <ra> ... [end-tag]           the chain on the fiber that called VSync
 *     P <ctx> <ra> <ra> ... [end-tag]     main (ctx 0) or a parked task, when VSync ran elsewhere
 * End tags: =main (reached main, 80040e4c, which never returns), ?nofunc, ?nora (no ra slot in the
 * prologue table), ?depth. Any defect in the variable or the table aborts (fail closed). */
#include <stdio.h>
#include <stdlib.h>
#include "rtb1.h" /* rt_in_critical */
#include "gp0.h"  /* libetc_frames */

#define CL_MAIN 0x80040E4Cu
typedef struct { u32 a; s32 size, off; } ClRow;
static ClRow *cl_tab;
static int cl_n, cl_state; /* 0 = not read yet, 1 = on, -1 = off */
static FILE *cl_f;

static void cl_open(void) {
    const char *env = getenv("TOF_CHAINLOG");
    char tabp[1024], *semi;
    FILE *t;
    unsigned a;
    long size, off;
    int cap = 0;
    cl_state = -1;
    if (!env || !*env) return;
    if (strlen(env) >= sizeof tabp || !(semi = strchr(strcpy(tabp, env), ';')))
        rt_abort("task: TOF_CHAINLOG needs '<frames.tsv>;<out file>', got '%s'", env);
    *semi = 0;
    if (!(t = fopen(tabp, "r"))) rt_abort("task: TOF_CHAINLOG table %s cannot be opened", tabp);
    while (fscanf(t, "%x %ld %ld", &a, &size, &off) == 3) {
        if (cl_n == cap && !(cl_tab = (ClRow *)realloc(cl_tab, sizeof(ClRow) * (size_t)(cap = cap ? cap * 2 : 4096))))
            rt_abort("task: TOF_CHAINLOG out of memory");
        if (cl_n && a <= cl_tab[cl_n - 1].a) rt_abort("task: TOF_CHAINLOG table not sorted at %08x", a);
        cl_tab[cl_n].a = a;
        cl_tab[cl_n].size = (s32)size;
        cl_tab[cl_n++].off = (s32)off;
    }
    if (!feof(t) || !cl_n) rt_abort("task: TOF_CHAINLOG table %s: bad line after %d rows", tabp, cl_n);
    fclose(t);
    if (!(cl_f = fopen(semi + 1, "w"))) rt_abort("task: TOF_CHAINLOG output %s cannot be opened", semi + 1);
    cl_state = 1;
}

static const ClRow *cl_find(u32 pc) { /* the function holding pc: the largest start <= pc */
    int lo = 0, hi = cl_n - 1, k = -1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (cl_tab[m].a <= pc) k = m, lo = m + 1;
        else hi = m - 1;
    }
    return k < 0 ? 0 : &cl_tab[k];
}

static void cl_chain(u32 ra, u32 sp) {
    for (int depth = 0;; depth++) {
        const ClRow *r;
        if (depth == 48) { fputs(" ?depth", cl_f); return; }
        fprintf(cl_f, " %08x", ra);
        r = cl_find(ra - 8u);
        if (!r) { fputs(" ?nofunc", cl_f); return; }
        if (r->a == CL_MAIN) { fputs(" =main", cl_f); return; }
        if (r->off < 0) { fprintf(cl_f, " ?nora(%08x)", r->a); return; }
        ra = mem_r32(sp + (u32)r->off);
        sp += (u32)r->size;
    }
}

void task_chainlog(Cpu *c, s32 mode) {
    if (!cl_state) cl_open();
    if (cl_state < 0) return;
    fprintf(cl_f, "F %u mode=%d cur=%08x cb=%d crit=%d tasks=%d\n  M", libetc_frames(), mode, cur ? cur->ctx : 0u,
            rt_in_callback(), rt_in_critical(), task_count());
    cl_chain(c->r[31], c->r[29]);
    fputc('\n', cl_f);
    if (cur) { /* VSync on a task fiber: main is parked inside task_resume */
        fputs("  P 00000000", cl_f);
        cl_chain(main_regs[31], main_sp);
        fputc('\n', cl_f);
    }
    for (int i = 0; i < MAX_TASKS; i++)
        if (tasks[i].ctx && tasks[i].fiber && &tasks[i] != cur && tasks[i].yield_sp) {
            fprintf(cl_f, "  P %08x", tasks[i].ctx);
            cl_chain(tasks[i].resume_ra, tasks[i].yield_sp);
            fputc('\n', cl_f);
        }
    fflush(cl_f);
}

/* ---- soft restart (rt.c: hle_start, rt_soft_restart) ---- */

u32 task_current(void) { return cur ? cur->ctx : 0u; }

int task_count(void) {
    int n = 0;
    for (int i = 0; i < MAX_TASKS; i++)
        if (tasks[i].ctx) n++;
    return n;
}

/* On a task fiber: the task called start. Go back to main without a yield (the asm never returns
 * from start either); main continues in hle_task_resume, sees restart_pending and unwinds. This
 * fiber is deleted by task_soft_reset and never runs again. */
_Noreturn void task_leave_for_restart(void) {
    Task *t = cur;
    if (!t) rt_abort("task_leave_for_restart on main");
    rt_trace("task leave %08x for a soft restart", t->ctx);
    restart_pending = 1;
    cur = 0;
    SwitchToFiber(main_fiber);
    rt_abort("task 0x%08x ran again after it left its fiber for a soft restart", t->ctx);
}

/* On main, after the unwind: on hardware a jump to start abandons every task's stack and context
 * (BSS holds the save slots), so delete every fiber (none is running: we are on main) and forget
 * every task. main stays a fiber. */
void task_soft_reset(void) {
    int n = 0;
    if (cur != 0) rt_abort("task_soft_reset on the fiber of task 0x%08x", cur->ctx);
    if (main_fiber && GetCurrentFiber() != main_fiber) rt_abort("task_soft_reset: not on the main fiber");
    for (int i = 0; i < MAX_TASKS; i++)
        if (tasks[i].fiber) {
            DeleteFiber(tasks[i].fiber);
            n++;
        }
    memset(tasks, 0, sizeof tasks);
    memset(main_regs, 0, sizeof main_regs);
    main_sp = 0;
    main_c = 0;
    xfer_hi = xfer_lo = 0;
    restart_pending = 0;
    load_open = main_unchecked = 0;
    rt_trace("task reset: %d fibers deleted", n);
}

/* Save state (savestate.h), plan 002 D4. Fibers cannot be saved. Saves, per slot of tasks[]: ctx, resume_ra,
 * yield_sp and the two Cpus (tc, at_yield); and main's side of the switch: which slot is running (-1 = main),
 * main_regs, main_sp, xfer_hi, xfer_lo. Leaves out the fiber pointers and main_fiber (host objects).
 * A load must come after task_soft_reset(), which deletes every fiber: it fills the table with every fiber NULL,
 * sets cur NULL (the load runs on main) and remembers which slot was running for task_loaded_running(); S3
 * then creates a fresh fiber per loaded task and resumes the chain.
 * Saving needs restart_pending == 0: a task that has left its fiber for a soft restart has no resumable state. */
#include "savestate.h"

static int loaded_running = -1;

int task_loaded_running(void) { return loaded_running; }

void task_ss(SsIo *io) {
    int running = -1;
    ss_expect(io, !restart_pending, "a task has called start and main has not yet unwound to the restart point");
    if (io->load) {
        for (int i = 0; i < MAX_TASKS; i++)
            if (tasks[i].fiber)
                rt_abort("task_ss: load needs task_soft_reset() first (task 0x%08x still has a fiber)", tasks[i].ctx);
    } else if (cur) {
        running = (int)(cur - tasks);
    }
    for (int i = 0; i < MAX_TASKS; i++) {
        SS(io, tasks[i].ctx);
        SS(io, tasks[i].resume_ra);
        SS(io, tasks[i].yield_sp);
        SS(io, tasks[i].tc);
        SS(io, tasks[i].at_yield);
    }
    SS(io, running);
    SS_ARR(io, main_regs);
    SS(io, main_sp);
    SS(io, xfer_hi);
    SS(io, xfer_lo);
    if (io->load) {
        cur = 0;
        loaded_running = running;
    }
}

/* ---- S3: the save point, the recorded chains and the load (plan 002 D1, D2, D4; savestate.h) ----
 *
 * At a frame-advancing VSync the host stack holds only translated guest frames (plus the parked HLE of
 * task_resume / task_yield, whose remaining work is known), so a state is the machine plus, per fiber, the chain of
 * guest frames to resume. task_save_point unwinds each chain from guest RAM: from a return site and the sp of the
 * frame that made the call, the frame's function and size come from the resume table (rt_resume_frame: the
 * prologue's stack adjustment -N and the place off(sp) where it stores ra); its caller's return site is at sp + off and its caller's sp
 * is sp + N. main's chain ends at main (which never returns); a task's chain ends at a value that is not a
 * call-return site (its entry's synthetic return). Every other value must be a listed site (D7).
 * The load resumes exactly those frames, innermost first, checking before each one that the guest returns to the
 * recorded site with the recorded sp. */
#define MAIN_FN 0x80040E4Cu /* main: entered once by the harness, never returns */

static const SsResume *res_api;
static struct {
    u32 valid; /* 1 between a successful task_save_point and the save that writes them, or after a load */
    Chain main;
    Chain task[MAX_TASKS];
} chains;

void task_set_resume(const SsResume *r) { res_api = r; }

Cpu *task_main_cpu(Cpu *c) { return cur ? main_c : c; }

/* The word at a, if a is aligned guest RAM or scratchpad (never an I/O register: reading one has effects). */
static int ram_word(u32 a, u32 *v) {
    u8 *p = (a & 3u) ? 0 : rt_ptr(a);
    if (!p) return 0;
    memcpy(v, p, 4);
    return 1;
}

/* 1 if the instruction before ra's delay slot is a call that links ra: jal, jalr, bltzal, bgezal. */
static int is_call_return(u32 ra) {
    u32 w, rt;
    if (!ram_word(ra - 8u, &w)) return 0;
    rt = (w >> 16) & 31u;
    return (w >> 26) == 3u || ((w >> 26) == 0u && (w & 63u) == 9u) || ((w >> 26) == 1u && (rt == 16u || rt == 17u));
}

/* Unwind one fiber's chain from (ra, sp) into ch; ctx 0 = main's. NULL on success, else the reason in why. */
static const char *unwind(u32 ctx, u32 ra, u32 sp, Chain *ch, char *why, size_t n) {
    char who[32];
    if (ctx) snprintf(who, sizeof who, "task %08x", ctx);
    else snprintf(who, sizeof who, "main");
    ch->n = 0;
    for (;;) {
        u32 fn;
        s32 size, off;
        if (!res_api->frame(ra, &fn, &size, &off)) {
            int call = is_call_return(ra);
            /* the task entry's synthetic return: the fiber enters the entry with ra = entry (ctx[0x7c] is r31), so the
             * bottom frame is the entry's own and its saved ra is that function's address */
            if (ctx && ch->n && !call) {
                if (res_api->frame(ch->ra[ch->n - 1], &fn, &size, &off) && ra == fn) return NULL;
                snprintf(why, n, "the chain of %s ends at %08x (sp %08x), which is neither a call-return site nor the "
                         "entry of its bottom frame's function", who, ra, sp);
                return why;
            }
            if (call)
                snprintf(why, n, "return site %08x (sp %08x) on the chain of %s has no resume entry: add it to "
                         "native/resume_sites.csv", ra, sp, who);
            else
                snprintf(why, n, "%08x (sp %08x, frame %u) on the chain of %s is not a call-return site", ra, sp, ch->n, who);
            return why;
        }
        if (ch->n == CHAIN_MAX) {
            snprintf(why, n, "the chain of %s is deeper than %d frames", who, CHAIN_MAX);
            return why;
        }
        ch->ra[ch->n] = ra;
        ch->sp[ch->n++] = sp;
        if (fn == MAIN_FN) {
            if (!ctx) return NULL;
            snprintf(why, n, "the chain of %s reaches main", who);
            return why;
        }
        if (size <= 0 || off < 0 || !ram_word(sp + (u32)off, &ra)) {
            snprintf(why, n, "function %08x (site %08x, sp %08x) on the chain of %s keeps ra in no stack slot", fn,
                     ch->ra[ch->n - 1], sp, who);
            return why;
        }
        sp += (u32)size;
    }
}

const char *task_save_point(Cpu *c, char *why, size_t n) {
    const char *r;
    Cpu *m = task_main_cpu(c);
    chains.valid = 0;
    if (!res_api) return "this harness has no resume entries";
    if (rt_in_callback()) return "a guest callback is running";
    if (rt_in_critical()) return "the guest is inside a critical section";
    if (restart_pending) return "a soft restart is unwinding";
    if (cur && c != &cur->tc) return "VSync's Cpu is not the running task's";
    if (!m) return "main's Cpu is not known";
    if ((r = unwind(0, m->r[31], m->r[29], &chains.main, why, n))) return r;
    for (int i = 0; i < MAX_TASKS; i++) {
        Task *t = &tasks[i];
        chains.task[i].n = 0;
        if (!t->ctx) continue;
        if (t == cur) r = unwind(t->ctx, c->r[31], c->r[29], &chains.task[i], why, n);
        else if (!t->fiber || !t->yield_sp) {
            snprintf(why, n, "task %08x is not parked in task_yield", t->ctx);
            r = why;
        } else r = unwind(t->ctx, t->resume_ra, t->yield_sp, &chains.task[i], why, n);
        if (r) return r;
    }
    chains.valid = 1;
    return NULL;
}

/* Saves the chains task_save_point recorded (valid 0 if it was not called: such a state is refused at load), then
 * forgets them, so the next save needs a new save point. */
void chain_ss(SsIo *io) {
    SS(io, chains);
    if (!io->load) chains.valid = 0;
}

/* ---- S5: a load that cannot go on (plan 002; boot_core.c rolls back to the state taken before it) ----
 *
 * task_load_check runs after ss_load and before task_load_run resumes anything: a state whose chains this build cannot
 * resume is refused while nothing has run. A frame whose return address or sp then disagrees with the guest, found
 * while the chains run, goes to the harness's load-fail hook (task_set_load_fail; boot_core.c loads the undo state, which
 * never returns) instead of aborting. load_open counts the chains (main's and each loaded task's) whose frames have not
 * all been checked yet; task_load_open() == 0 means the load has been checked through. */
static void (*load_fail_fn)(const char *why);

static void chain_checked(int *unchecked) {
    if (*unchecked && load_open > 0) load_open--;
    *unchecked = 0;
}

void task_set_load_fail(void (*fn)(const char *why)) { load_fail_fn = fn; }
int task_load_open(void) { return load_open; }

static _Noreturn void load_failed(const char *fmt, ...) {
    char why[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    if (load_fail_fn) load_fail_fn(why); /* does not return when it rolls back */
    rt_abort("%s", why);
    abort();
}

const char *task_load_check(char *why, size_t n) {
    u32 fn;
    s32 size, off;
    int r = loaded_running;
    if (!res_api) return "this harness has no resume entries";
    if (chains.valid > 1) {
        snprintf(why, n, "the chains' valid flag is %u", chains.valid);
        return why;
    }
    if (chains.valid != 1) return "the state has no recorded chains (saved without task_save_point)";
    /* the running slot is an index: one that names no used slot would make the load run a task that is not there */
    if (r < -1 || r >= MAX_TASKS || (r >= 0 && !tasks[r].ctx)) {
        snprintf(why, n, "the running task is slot %d, which is not a used slot of %d", r, MAX_TASKS);
        return why;
    }
    /* find() resumes the first slot with a ctx: a second one would never run, its chain never checked (the undo state
     * would stay armed until a soft restart) */
    for (int t = 0; t < MAX_TASKS; t++)
        for (int u = t + 1; u < MAX_TASKS; u++)
            if (tasks[t].ctx && tasks[t].ctx == tasks[u].ctx) {
                snprintf(why, n, "task slots %d and %d have the same context %08x", t, u, tasks[t].ctx);
                return why;
            }
    for (int t = -1; t < MAX_TASKS; t++) {
        const Chain *ch = t < 0 ? &chains.main : &chains.task[t];
        char who[40] = "main's chain";
        if (t >= 0) snprintf(who, sizeof who, "the chain of task slot %d", t);
        if (ch->n > CHAIN_MAX) {
            snprintf(why, n, "%s has %u frames, at most %d fit", who, ch->n, CHAIN_MAX);
            return why;
        }
        if (t >= 0 && !tasks[t].ctx) {
            if (ch->n) {
                snprintf(why, n, "%s has %u frames but the slot is free", who, ch->n);
                return why;
            }
            continue;
        }
        if (!ch->n) { /* unwind records at least one frame for main and for every used task */
            snprintf(why, n, "%s is empty", who);
            return why;
        }
        /* the chain as unwind built it, from the loaded RAM: each frame's caller is at the ra and sp its frame saved;
         * main's ends at main, a task's at its entry's synthetic return (unwind) */
        for (u32 i = 0; i < ch->n; i++) {
            u32 next;
            if (!res_api->frame(ch->ra[i], &fn, &size, &off)) {
                snprintf(why, n, "frame %u of %s is at %08x, which is not a listed resume site", i, who, ch->ra[i]);
                return why;
            }
            if ((fn == MAIN_FN) != (t < 0 && i + 1 == ch->n)) {
                snprintf(why, n, "frame %u of %s is in function %08x: only the last frame of main's chain is in main",
                         i, who, fn);
                return why;
            }
            if (fn == MAIN_FN) break;
            if (size <= 0 || off < 0 || !ram_word(ch->sp[i] + (u32)off, &next)) {
                snprintf(why, n, "frame %u of %s (site %08x, sp %08x) has no readable saved ra", i, who, ch->ra[i],
                         ch->sp[i]);
                return why;
            }
            if (i + 1 < ch->n ? next != ch->ra[i + 1] || ch->sp[i] + (u32)size != ch->sp[i + 1] : next != fn) {
                snprintf(why, n, "frame %u of %s (site %08x, sp %08x) saved ra %08x, which does not lead to %s", i, who,
                         ch->ra[i], ch->sp[i], next, i + 1 < ch->n ? "the next recorded frame" : "its entry");
                return why;
            }
        }
    }
    return NULL;
}

/* Run a recorded chain on c: each frame from its return site until it returns into the next one. The chain counts as
 * checked once its last frame's check passed (that frame may never return: main's). */
static void run_chain(Cpu *c, const Chain *ch, const char *who, u32 ctx, int *unchecked) {
    for (u32 i = 0; i < ch->n; i++) {
        if (c->r[31] != ch->ra[i] || c->r[29] != ch->sp[i])
            load_failed("savestate load: %s %08x, frame %u: the guest returns to %08x with sp %08x, the state recorded "
                        "%08x with sp %08x", who, ctx, i, c->r[31], c->r[29], ch->ra[i], ch->sp[i]);
        if (i + 1 == ch->n) chain_checked(unchecked);
        if (!res_api->resume(c, ch->ra[i]))
            load_failed("savestate load: %s %08x, frame %u: site %08x has no resume entry", who, ctx, i, ch->ra[i]);
    }
    if (!ch->n) chain_checked(unchecked);
}

/* A loaded task's fiber. A parked task first does what hle_task_yield does when it is resumed (reload from ctx, check
 * sp); the task that was running has its registers from the state. Then its frames, then the normal loop. */
static void CALLBACK loaded_fiber_body(void *p) {
    Task *t = (Task *)p;
    if (!t->load_running) {
        load_from_ctx(&t->tc, t->ctx);
        if (t->tc.r[29] != t->yield_sp)
            load_failed("task_yield: ctx 0x%08x sp is 0x%08x at resume but 0x%08x at yield; the fiber's host stack no "
                        "longer matches the guest stack", t->ctx, t->tc.r[29], t->yield_sp);
    }
    run_chain(&t->tc, &t->load_chain, "task", t->ctx, &t->load_unchecked);
    for (;;) rt_dispatch(&t->tc, t->tc.r[31]);
}

_Noreturn void task_load_run(Cpu *m) {
    Chain mc;
    int running = loaded_running;
    if (!res_api) rt_abort("savestate load: this harness has no resume entries");
    if (!chains.valid) rt_abort("savestate load: the state has no recorded chains (saved without task_save_point)");
    if (cur != NULL) rt_abort("savestate load: not on the main fiber");
    if (!main_fiber) {
        main_fiber = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(0);
        if (!main_fiber) rt_abort("savestate load: ConvertThreadToFiber failed (error %lu)", GetLastError());
    }
    mc = chains.main;
    for (int i = 0; i < MAX_TASKS; i++) {
        Task *t = &tasks[i];
        if (!t->ctx) continue;
        t->load_chain = chains.task[i];
        t->load_running = i == running;
        t->load_unchecked = 1;
        load_open++;
        t->fiber = CreateFiberEx(FIBER_COMMIT, FIBER_RESERVE, 0, loaded_fiber_body, t);
        if (!t->fiber) rt_abort("savestate load: CreateFiberEx failed for ctx 0x%08x (error %lu)", t->ctx, GetLastError());
    }
    chains.valid = 0;
    main_unchecked = 1;
    load_open++;
    main_c = m;
    if (running >= 0) { /* main was parked in task_resume: finish that call as it would have */
        Task *t = &tasks[running];
        cur = t;
        SwitchToFiber(t->fiber);
        resume_tail(m, t);
    }
    loaded_running = -1;
    run_chain(m, &mc, "main", 0, &main_unchecked);
    rt_abort("savestate load: main's chain returned (main never returns)");
}
