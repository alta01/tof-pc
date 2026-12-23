/* sstest cases for module group 1 (plan 002 S2): rt, cpu, libetc, bios, task, assist. Included by sstest.c.
 * Returns 0 if it ran the case, -1 if the name is not one of this group's. tests/test_statefile_g1.py runs them.
 *
 * Outside state is kept identical by hand between the two continuations of a ss_roundtrip case: the other
 * groups' state (the guest clock rt_cycles and the SPU in sound.c, pad state, the CD drive's callbacks) is not
 * saved here, so a case never puts it in its digest, and the guest callbacks a case registers are the same
 * in every scenario. */
#include <setjmp.h>

#include "assist.h"
#include "rtb1.h"

u32 libetc_frames(void); /* gp0.h */

/* ---- shared helpers ---- */
static u64 g1_h; /* digest the guest callbacks and the continuations mix their observations into */
static void g1_mix(u32 a, u32 b, u32 c) {
    u32 v[3] = {a, b, c};
    g1_h = ss_fnv(g1_h, v, sizeof v);
}

/* Call an HLE entry point with a0/a1 set; -> v0. */
static u32 g1_call(void (*f)(Cpu *), u32 a0, u32 a1) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[4] = a0;
    c.r[5] = a1;
    c.r[31] = 0x80102000u;
    f(&c);
    return c.r[2];
}

static void g1_crit(int on) { /* EnterCriticalSection (syscall 1) / ExitCriticalSection (syscall 2) */
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[4] = on ? 1u : 2u;
    rt_syscall(&c, 0x80102000u, 0);
}

/* guest callbacks (addresses are only keys for rt_dispatch) */
#define G1_CB_SYNC 0x80104000u
#define G1_CB_READY 0x80104010u
#define G1_CB_DATA 0x80104020u
#define G1_CB_DS 0x80104030u
#define G1_CB_SP 0x80104040u
#define G1_CB_VS 0x80104050u
#define G1_CB_VS2 0x80104060u
#define G1_CB_EV1 0x80104070u
#define G1_CB_EV2 0x80104080u
#define G1_CB_EV2B 0x80104090u
#define G1_CB_EV3 0x801040A0u
#define G1_CB_SAVE 0x801040B0u
#define G1_ORIG 0x801040C0u
#define G1_ENT 0x80101000u /* task entry */

static u32 g1_seen_sp;
static u32 g1_vs_count;
static void g1_cb_sync(Cpu *c) { g1_mix(1, c->r[4], mem_r8(c->r[5])); }
static void g1_cb_ready(Cpu *c) { g1_mix(2, c->r[4], mem_r8(c->r[5])); }
static void g1_cb_data(Cpu *c) { g1_mix(3, c->r[4], 0); }
static void g1_cb_ds(Cpu *c) { (void)c; g1_mix(4, 0, 0); }
static void g1_cb_sp(Cpu *c) {
    g1_seen_sp = c->r[29];
    g1_mix(5, c->r[29], 0);
}
static void g1_cb_vs(Cpu *c) { (void)c; g1_mix(6, libetc_frames(), ++g1_vs_count); }
static void g1_cb_vs2(Cpu *c) { (void)c; g1_mix(7, libetc_frames(), ++g1_vs_count); }
static void g1_cb_ev1(Cpu *c) { (void)c; g1_mix(10, 0, 0); }
static void g1_cb_ev2(Cpu *c) { (void)c; g1_mix(11, 0, 0); }
static void g1_cb_ev2b(Cpu *c) { (void)c; g1_mix(12, 0, 0); }
static void g1_cb_ev3(Cpu *c) { (void)c; g1_mix(13, 0, 0); }
static void g1_cb_save(Cpu *c) { /* saves RT from inside a guest callback: must abort */
    SsBuf b = {0};
    (void)c;
    ss_save_module("RT  ", &b);
}

/* assist: the original function the hooks wrap; logs what it sees */
#define G1_A_VY 0x4Eu
#define G1_A_FLAGS 0x84u
#define G1_A_HEIGHT 0xA8u
#define G1_A_QUEUE 0x2F8u
#define G1_A_QREAD 0x309u
#define G1_A_QCOUNT 0x30Au
#define G1_A_STATE 0x330u
#define G1_A_MAYJUMP 0x446u
#define G1_P 0x800A8B38u
#define G1_Q 0x800A9044u
static void g1_orig(Cpu *c) {
    u32 a = c->r[4];
    g1_mix(20, c->r[5], mem_r32(a + G1_A_HEIGHT));
    g1_mix(21, mem_r16(a + G1_A_VY), 0);
}

/* task: a task entry that sets its registers from its id (the arg), then yields, forever */
static u32 g1_save_id, g1_save_n; /* the task with this id saves TASK on its iteration g1_save_n (0 = never) */
static SsBuf g1_task_buf;
static void g1_task_entry(Cpu *c) {
    u32 id = c->r[4];
    for (u32 n = 1;; n++) {
        c->r[16] = id * 0x100u + n;
        c->r[2] = 0xA00u + id + n;
        c->r[8] = 0xB00u + n;
        c->hi = (id << 24) | n;
        c->lo = 0x5A000000u | (id << 8) | n;
        c->r[31] = 0x80103000u + id * 16u + n;
        if (id == g1_save_id && n == g1_save_n) ss_save_module("TASK", &g1_task_buf); /* on this fiber: cur is set */
        hle_task_yield(c);
    }
}

static void g1_register(void) {
    static int done;
    if (done) return;
    done = 1;
    rt_register(G1_CB_SYNC, g1_cb_sync);
    rt_register(G1_CB_READY, g1_cb_ready);
    rt_register(G1_CB_DATA, g1_cb_data);
    rt_register(G1_CB_DS, g1_cb_ds);
    rt_register(G1_CB_SP, g1_cb_sp);
    rt_register(G1_CB_VS, g1_cb_vs);
    rt_register(G1_CB_VS2, g1_cb_vs2);
    rt_register(G1_CB_EV1, g1_cb_ev1);
    rt_register(G1_CB_EV2, g1_cb_ev2);
    rt_register(G1_CB_EV2B, g1_cb_ev2b);
    rt_register(G1_CB_EV3, g1_cb_ev3);
    rt_register(G1_CB_SAVE, g1_cb_save);
    rt_register(G1_ORIG, g1_orig);
    rt_register(G1_ENT, g1_task_entry);
}

/* ---- rt.c ---- */
#define G1_GFX_DSCB 0x800A18B4u /* the DrawSync callback word (gpu.c) */
static Cpu g1_poll_cpu;

static void g1_rt_cbs(void) {
    g1_register();
    g1_call(hle_CdSyncCallback, G1_CB_SYNC, 0);
    g1_call(hle_CdReadyCallback, G1_CB_READY, 0);
    g1_call(hle_CdDataCallback, G1_CB_DATA, 0);
    mem_w32(G1_GFX_DSCB, G1_CB_DS);
}

static void g1_start_first(void) { /* the harness's call: returns, started = 1 */
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[31] = 0x80102000u;
    c.r[29] = 0x80180000u;
    rt_stall_limit = 0;
    hle_start(&c);
}

static jmp_buf g1_jb;
static void g1_start_restart(void) { /* the game's call: unwinds to g1_jb, started = 0 */
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[31] = 0x800412F8u; /* the one call site rt.c accepts */
    c.r[29] = 0x80180000u;
    rt_stall_limit = 0; /* the clear loop polls 30687 times with nothing to deliver */
    rt_set_restart_point(&g1_jb);
    if (!setjmp(g1_jb)) hle_start(&c);
    rt_set_restart_point(0);
    rt_soft_restart_reset();
}

static void g1_rt_a(void) {
    g1_rt_cbs();
    g1_start_first(); /* started = 1 */
    rt_stall_limit = 777;
    rt_progress();
    for (int i = 0; i < 3; i++) rt_poll(&g1_poll_cpu); /* idle_polls = 3 */
    rt_event_push(EV_SYNC, 2, 0x12);
    rt_event_push(EV_READY, 1, 0x22);
    rt_event_push(EV_DRAWSYNC, 0, 0);
    rt_time = 0x123456789ull;
    rt_poll_cycles = 96;
}

/* B moves q_head round the ring (250 events pushed and delivered: head 3 -> 253), then queues six events that
 * land on slots 253..255, 0, 1, 2: they overwrite A's three, so a state function that skipped the array would
 * leave B's events where A's belonged. */
static void g1_rt_b(void) { /* from the state after cont: queue empty, q_head = 3 */
    g1_rt_cbs();
    g1_start_restart(); /* started = 0 */
    for (int i = 0; i < 250; i++) rt_event_push(EV_DATA, 0, 0);
    for (int i = 0; i < 250; i++) rt_poll(&g1_poll_cpu);
    rt_stall_limit = 4242;
    rt_progress();
    for (int i = 0; i < 5; i++) rt_poll(&g1_poll_cpu); /* idle_polls = 5 */
    rt_event_push(EV_READY, 1, 0x32);
    rt_event_push(EV_SYNC, 2, 0x42);
    rt_event_push(EV_DATA, 0, 0);
    rt_event_push(EV_DRAWSYNC, 0, 0);
    rt_event_push(EV_SYNC, 3, 0x52);
    rt_event_push(EV_READY, 4, 0x62);
    rt_time = 0xABCDEF0123ull;
    rt_poll_cycles = 200;
}

/* A harness hook for rt_abort that returns to the probe below instead of exiting (the message is kept). */
static jmp_buf g1_hook_jb;
static char g1_hook_msg[200];
static void g1_hook(const char *m) {
    snprintf(g1_hook_msg, sizeof g1_hook_msg, "%s", m);
    longjmp(g1_hook_jb, 1);
}

/* Polls with nothing queued until the stall abort: how many it takes is rt_stall_limit minus idle_polls. */
static u64 g1_stall_probe(u64 h) {
    u32 n = 0;
    g1_hook_msg[0] = 0;
    rt_abort_hook = g1_hook;
    if (!setjmp(g1_hook_jb))
        for (; n < 20000; n++) rt_poll(&g1_poll_cpu);
    rt_abort_hook = 0;
    h = ss_fnv(h, &n, 4);
    return ss_fnv(h, g1_hook_msg, strlen(g1_hook_msg));
}

/* A second call of start from a Cpu whose ra is not the restart site: returns if `started` is 0 (it is the
 * harness's first call), aborts if it is 1. Its clear loop polls 30687 times, so the stall check is off. */
static u64 g1_start_probe(u64 h) {
    Cpu c;
    int returned = 0;
    memset(&c, 0, sizeof c);
    c.r[31] = 0x80102000u;
    c.r[29] = 0x80180000u;
    rt_stall_limit = 0;
    g1_hook_msg[0] = 0;
    rt_abort_hook = g1_hook;
    if (!setjmp(g1_hook_jb)) {
        hle_start(&c);
        returned = 1;
    }
    rt_abort_hook = 0;
    h = ss_fnv(h, &returned, 4);
    return ss_fnv(h, g1_hook_msg, strlen(g1_hook_msg));
}

/* Polls deliver what is queued (each event's kind, intr and status reach a callback that logs them) and add
 * rt_poll_cycles to rt_time; a guest callback shows the callback stack pointer; the start probe shows `started`.
 * idle_polls and rt_stall_limit are observed by the rt_idle case (the queue must be empty for that: the first
 * delivery resets idle_polls). */
static u64 g1_rt_cont(void) {
    u64 h = 0;
    g1_h = 0;
    for (int i = 0; i < 8; i++) {
        rt_poll(&g1_poll_cpu);
        h = ss_fnv(h, &rt_time, 8);
    }
    rt_call_guest(G1_CB_SP, 0, 0);
    h = g1_start_probe(h);
    h = ss_fnv(h, &rt_time, 8);
    return ss_fnv(h, &g1_h, 8);
}

static void g1_rtidle_a(void) { /* no events: idle_polls = 3 of 777 */
    g1_rt_cbs();
    g1_start_first(); /* started = 1 */
    rt_stall_limit = 777;
    rt_progress();
    for (int i = 0; i < 3; i++) rt_poll(&g1_poll_cpu);
    rt_time = 0x55555555ull;
    rt_poll_cycles = 70;
}
static void g1_rtidle_b(void) { /* idle_polls = 5 of 4242 */
    g1_rt_cbs();
    g1_start_restart(); /* started = 0 */
    rt_stall_limit = 4242;
    rt_progress();
    for (int i = 0; i < 5; i++) rt_poll(&g1_poll_cpu);
    rt_time = 0x99999999ull;
    rt_poll_cycles = 33;
}
static u64 g1_rtidle_cont(void) {
    u64 h = g1_stall_probe(0);
    h = g1_start_probe(h);
    return ss_fnv(h, &rt_time, 8);
}

/* crit, cb_depth and cb_sp are constant at a safe point (ss_expect, and rt_call_guest restores cb_sp), so no
 * scenario can make them differ. Patch a saved image instead: offsets follow the order in rt_ss. A nonzero crit or
 * cb_depth is refused (ss_refuse right after the field is read, so the live value is already overwritten: 1). */
#define G1_RT_BYTES 812u
#define G1_RT_CB_SP 796u
#define G1_RT_CRIT 804u
#define G1_RT_CB_DEPTH 808u
static void g1_put32(u8 *p, u32 off, u32 v) { memcpy(p + off, &v, 4); }

static void g1_rt_patch(void) {
    SsBuf b = {0};
    u8 *img;
    char err[300] = "";
    int r;
    ss_save_module("RT  ", &b);
    if (b.n != G1_RT_BYTES) rt_abort("rt_patch: the RT section is %zu bytes, expected %u", b.n, G1_RT_BYTES);
    img = (u8 *)malloc(b.n);
    memcpy(img, b.p, b.n);
    g1_put32(img, G1_RT_CB_SP, RT_STACK_BASE + 0xA000u);
    load_module_ok("RT  ", img, b.n);
    g1_register();
    rt_call_guest(G1_CB_SP, 0, 0);
    printf("cb_sp_seen=%08x\n", g1_seen_sp);
    memcpy(img, b.p, b.n);
    g1_put32(img, G1_RT_CRIT, 1);
    r = ss_load_module("RT  ", img, b.n, err, sizeof err);
    printf("crit_load=%d crit_live=%d\ncrit_reason: %s\n", r, rt_in_critical(), err);
    memcpy(img, b.p, b.n);
    g1_put32(img, G1_RT_CB_DEPTH, 1);
    r = ss_load_module("RT  ", img, b.n, err, sizeof err);
    printf("cb_depth_load=%d crit_after=%d in_callback_live=%d\ncb_depth_reason: %s\n", r, rt_in_critical(),
           rt_in_callback(), err);
    load_module_ok("RT  ", b.p, b.n); /* the original image: both back to 0, cb_sp back to the top */
    rt_call_guest(G1_CB_SP, 0, 0);
    printf("restored_crit=%d restored_in_callback=%d restored_cb_sp=%08x\n", rt_in_critical(), rt_in_callback(),
           g1_seen_sp);
    printf("rt_patch=ok bytes=%zu\n", b.n);
    free(img);
    ss_buf_free(&b);
}

/* ---- cpu.c ---- */
static u32 g1_cop(u32 op, u32 rs, u32 reg, u32 v) { /* MTC/MFC/CTC/CFC through rt_cop0 (op 0x10) or rt_cop2 (0x12) */
    Cpu c;
    u32 insn = (op << 26) | (rs << 21) | (1u << 16) | (reg << 11);
    memset(&c, 0, sizeof c);
    c.r[1] = v;
    if (op == 0x10u) rt_cop0(&c, 0x80102000u, insn);
    else rt_cop2(&c, 0x80102000u, insn);
    return c.r[1];
}
static void g1_gte_cmd(u32 insn) {
    Cpu c;
    memset(&c, 0, sizeof c);
    rt_cop2(&c, 0x80102000u, insn);
}
/* r23 and r29 cannot be written, r29/r31 not read; r28 (IRGB) writes IR1..3 as well */
static int g1_d_writable(u32 r) { return r != 23 && r != 29 && r != 31; }
static int g1_d_readable(u32 r) { return r != 23 && r != 28 && r != 29; }

static void g1_cpu_set(u32 dbase, u32 dmul, u32 cbase, u32 cmul, u32 flag, u32 sr, u32 cause) {
    for (u32 r = 0; r < 32; r++)
        if (g1_d_writable(r)) g1_cop(0x12, 4, r, dbase - r * dmul);
    for (u32 r = 0; r < 32; r++) g1_cop(0x12, 6, r, cbase + r * cmul);
    g1_cop(0x12, 6, 31, flag); /* FLAG: only bits 12..30 are writable */
    g1_cop(0x10, 4, 12, sr);
    g1_cop(0x10, 4, 13, cause); /* only bits 8 and 9 */
}
static void g1_cpu_a(void) { g1_cpu_set(0x400u, 3u, 0x20u, 7u, 0x5000u, 0x40000001u, 0x100u); }
static void g1_cpu_b(void) { g1_cpu_set(0x7F0u, 5u, 0x300u, 11u, 0xA000u, 0x20000401u, 0x200u); }

static void g1_cpu_read(u64 *h) {
    u32 v = g1_cop(0x10, 0, 12, 0);
    *h = ss_fnv(*h, &v, 4);
    v = g1_cop(0x10, 0, 13, 0);
    *h = ss_fnv(*h, &v, 4);
    v = cpu_cop0_sr();
    *h = ss_fnv(*h, &v, 4);
    for (u32 r = 0; r < 32; r++) {
        if (g1_d_readable(r)) {
            v = g1_cop(0x12, 0, r, 0);
            *h = ss_fnv(*h, &v, 4);
        }
        v = g1_cop(0x12, 2, r, 0);
        *h = ss_fnv(*h, &v, 4);
    }
}

/* Reads every register back, runs the GTE commands the game uses (they read the registers and write others),
 * reads everything again. Values are small so no command leaves its 44-bit range. */
static u64 g1_cpu_cont(void) {
    static const u32 cmds[] = {0x4AA00428u, 0x4B90003Du, 0x4B78000Cu, 0x4A486012u, 0x4B400006u,
                               0x4B58002Du, 0x4B68002Eu, 0x4A180001u, 0x4A280030u};
    u64 h = 0;
    g1_cpu_read(&h);
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        g1_gte_cmd(cmds[i]);
        g1_cpu_read(&h);
    }
    return h;
}

/* ---- libetc.c ---- */
static void g1_etc_a(void) {
    g1_register();
    g1_crit(1); /* VSync callbacks are owed, not run, inside a critical section */
    g1_call(hle_VSyncCallback, G1_CB_VS, 0);
    for (u32 i = 0; i <= 10; i++) g1_call(hle_InterruptCallback, i, 0x80105000u + i * 16u);
    for (u32 i = 0; i <= 6; i++) g1_call(hle_DMACallback, i, 0x80106000u + i * 16u);
    for (int i = 0; i < 2; i++) g1_call(hle_VSync, 0, 0); /* frames = 2, vsync_pending = 2 */
    g1_call(hle_GetRCnt, 1, 0);
    g1_call(hle_GetRCnt, 1, 0);
    g1_call(hle_GetRCnt, 2, 0);
    g1_crit(0);
}

static void g1_etc_b(void) { /* from the state after cont: ResetCallback has run (reset_done = 1, tables zero) */
    g1_register();
    g1_crit(1);
    g1_call(hle_VSyncCallback, G1_CB_VS2, 0);
    for (u32 i = 0; i <= 10; i++) g1_call(hle_InterruptCallback, i, 0x80107000u + i * 32u);
    for (u32 i = 0; i <= 6; i++) g1_call(hle_DMACallback, i, 0x80107800u + i * 32u);
    for (int i = 0; i < 3; i++) g1_call(hle_VSync, 0, 0); /* frames = 3, vsync_pending = 3 */
    g1_call(hle_GetRCnt, 0, 0);
    for (int i = 0; i < 4; i++) g1_call(hle_GetRCnt, 1, 0);
    g1_crit(0);
}

/* Registering a callback returns the previous one (reads the tables back); polls run the VSync callbacks that
 * are owed; GetRCnt and VSync return the counters and the frame count; ResetCallback's return value shows
 * reset_done (and it then clears the tables, so both runs end in the same state). */
static u64 g1_etc_cont(void) {
    u64 h = 0;
    u32 v;
    g1_h = 0;
    g1_vs_count = 0;
    for (u32 i = 0; i <= 10; i++) {
        v = g1_call(hle_InterruptCallback, i, 0x80108000u + i);
        h = ss_fnv(h, &v, 4);
    }
    for (u32 i = 0; i <= 6; i++) {
        v = g1_call(hle_DMACallback, i, 0x80108100u + i);
        h = ss_fnv(h, &v, 4);
    }
    v = g1_call(hle_VSyncCallback, G1_CB_VS, 0);
    h = ss_fnv(h, &v, 4);
    for (int i = 0; i < 6; i++) rt_poll(&g1_poll_cpu); /* delivers vsync_pending callbacks, one per poll */
    for (u32 t = 0; t < 3; t++) {
        v = g1_call(hle_GetRCnt, t, 0);
        h = ss_fnv(h, &v, 4);
    }
    v = g1_call(hle_VSync, 0, 0);
    h = ss_fnv(h, &v, 4);
    v = g1_call(hle_VSync, 0xFFFFFFFFu, 0);
    h = ss_fnv(h, &v, 4);
    v = g1_call(hle_ResetCallback, 0, 0);
    h = ss_fnv(h, &v, 4);
    return ss_fnv(h, &g1_h, 8);
}

/* ---- bios.c ---- */
static u32 g1_bios(u32 table, u32 n, u32 a0, u32 a1, u32 a2, u32 a3) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[4] = a0;
    c.r[5] = a1;
    c.r[6] = a2;
    c.r[7] = a3;
    c.r[9] = n;
    c.r[31] = 0x80102000u;
    rt_bios(&c, table);
    return c.r[2];
}
#define G1_OPEN(cls, spec, mode, fn) g1_bios(0xB0, 0x08, cls, spec, mode, fn)
#define G1_EV_HANDLE(slot) (0xF1000000u | (slot))

static void g1_bios_a(void) {
    g1_register();
    G1_OPEN(0xF0000001u, 0x10, 0x1000, G1_CB_EV1);
    G1_OPEN(0xF2000002u, 2, 0x1000, G1_CB_EV2);
    G1_OPEN(0xF0000011u, 0x20, 0x2000, 0);
    G1_OPEN(0xF0000021u, 0x30, 0x1000, G1_CB_EV3);
    g1_bios(0xB0, 0x09, G1_EV_HANDLE(3), 0, 0, 0); /* CloseEvent: slot 3 keeps its stale fields */
    for (u32 s = 0; s < 3; s++) g1_bios(0xB0, 0x0C, G1_EV_HANDLE(s), 0, 0, 0); /* EnableEvent 0..2 */
    bios_event_deliver(0xF0000011u, 0x20); /* slot 2 (EvMdNOINTR): pending */
    g1_bios(0xB0, 0x19, 0x80109000u, 0, 0, 0); /* HookEntryInt */
    for (u32 t = 0; t < 4; t++) g1_bios(0xC0, 0x0A, t, 1u + t, 0, 0); /* ChangeClearRCnt */
}

static void g1_bios_b(void) { /* from the state after cont: slots 0..3 open */
    g1_register();
    for (u32 s = 0; s < 4; s++) g1_bios(0xB0, 0x09, G1_EV_HANDLE(s), 0, 0, 0);
    G1_OPEN(0xF0000041u, 0x50, 0x2000, 0);        /* slot 0 */
    G1_OPEN(0xF2000002u, 2, 0x1000, G1_CB_EV2B);  /* slot 1, left disabled */
    g1_bios(0xB0, 0x0C, G1_EV_HANDLE(0), 0, 0, 0);
    bios_event_deliver(0xF0000041u, 0x50);
    g1_bios(0xB0, 0x19, 0x8010A000u, 0, 0, 0);
    for (u32 t = 0; t < 4; t++) g1_bios(0xC0, 0x0A, t, 0x10u + t * 5u, 0, 0);
}

/* Firing runs the handlers of the open, enabled events that match (class, spec, mode, func, used and enabled
 * all decide which); TestEvent returns pending and consumes it; OpenEvent hands out the first free slot;
 * ChangeClearRCnt returns the previous flags. hook_entry_int is recorded and never used, so only the byte
 * compare after the load covers it. */
static u64 g1_bios_cont(void) {
    u64 h = 0;
    u32 v;
    g1_h = 0;
    v = bios_event_fire(0xF0000001u, 0x10);
    h = ss_fnv(h, &v, 4);
    v = bios_event_fire(0xF2000002u, 2);
    h = ss_fnv(h, &v, 4);
    v = bios_event_fire(0xF0000021u, 0x30);
    h = ss_fnv(h, &v, 4);
    bios_event_deliver(0xF0000011u, 0x20);
    bios_event_deliver(0xF0000041u, 0x50);
    for (u32 s = 0; s < 3; s++) {
        v = g1_bios(0xB0, 0x0B, G1_EV_HANDLE(s), 0, 0, 0); /* TestEvent; slot 3 is closed in A and would abort */
        h = ss_fnv(h, &v, 4);
    }
    v = G1_OPEN(0xF0000031u, 0x40, 0x1000, G1_CB_EV3);
    h = ss_fnv(h, &v, 4);
    for (u32 t = 0; t < 4; t++) {
        v = g1_bios(0xC0, 0x0A, t, 0x77u + t, 0, 0);
        h = ss_fnv(h, &v, 4);
    }
    return ss_fnv(h, &g1_h, 8);
}

/* ---- assist.c ---- */
static void g1_assist_on(void) {
    g_assist.on = 1;
    g_assist.coyote_ticks = 4;
    g_assist.buffer_ticks = 5;
    g_assist.atelier_skip = 0;
}
static void g1_actor(u32 a, u32 state, u32 flags) {
    mem_w32(a + G1_A_STATE, state);
    mem_w32(a + G1_A_FLAGS, flags);
    mem_w16(a + G1_A_MAYJUMP, 0);
}
static void g1_jump(u32 a, u32 a1) { /* assist_jumpqueue(actor, edges) */
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[4] = a;
    c.r[5] = a1;
    assist_jumpqueue(&c, g1_orig);
}
static void g1_disp(u32 a) { /* assist_dispatch(actor) */
    Cpu c;
    memset(&c, 0, sizeof c);
    c.r[4] = a;
    assist_dispatch(&c, g1_orig);
}

/* A: player P with a buffered press (jq_pending = 10), on the ground then in the air for two calls
 * (ds_since = 2), ds_frame 100, vs_frame 102. B: another actor Q, no buffered press, ds_since = NEVER,
 * ds_frame 50, vs_frame 500. Each field alone decides something cont observes (see its comment). */
static void g1_assist_a(void) {
    g1_register();
    g1_assist_on();
    assist_reset();
    g1_actor(G1_P, 1, 0x200);
    assist_vsync(100);
    g1_jump(G1_P, 0x40);       /* jumping, press dropped by the game: arms the buffer */
    g1_disp(G1_P);             /* jumping: ds_since = NEVER, ds_actor = P, ds_frame = 100 */
    g1_actor(G1_P, 0, 0x200);
    g1_disp(G1_P);             /* grounded: ds_since = 0 */
    g1_actor(G1_P, 0, 0);
    g1_disp(G1_P);
    g1_disp(G1_P);             /* airborne twice: ds_since = 2 */
    assist_vsync(102);
}
static void g1_assist_b(void) {
    g1_register();
    g1_assist_on();
    g1_actor(G1_Q, 0, 0);
    assist_vsync(50);
    g1_jump(G1_Q, 0x40);       /* not jumping: jq_actor = Q, jq_pending = 0 */
    g1_disp(G1_Q);             /* ds_actor = Q, ds_since = NEVER, ds_frame = 50 */
    assist_vsync(500);
}

/* P is airborne with a jump queued, 100 units up: the dispatcher shows the original height 0 (and keeps vy)
 * only while ds_since + 1 <= coyote_ticks, the actor is the player (jq_actor or ds_actor), ds_actor matches and
 * vs_frame - ds_frame <= 4. Then 9 calls while jumping use up all but one of the buffered calls (jq_pending), and
 * the first call with the actor on the ground delivers the press (a1 gains 0x40) exactly if one was left. */
static u64 g1_assist_cont(void) {
    g1_assist_on();
    g1_h = 0;
    g1_actor(G1_P, 0, 0);
    mem_w32(G1_P + G1_A_HEIGHT, 100u);
    mem_w16(G1_P + G1_A_VY, 7u);
    mem_w8(G1_P + G1_A_QCOUNT, 1u);
    mem_w8(G1_P + G1_A_QREAD, 0u);
    mem_w8(G1_P + G1_A_QUEUE, 1u);
    g1_disp(G1_P);
    g1_mix(22, 0, 0);
    g1_actor(G1_P, 1, 0);
    for (int i = 0; i < 9; i++) g1_jump(G1_P, 0);
    g1_actor(G1_P, 0, 0);
    g1_jump(G1_P, 0);
    g1_jump(G1_P, 0);
    return ss_fnv(0, &g1_h, 8);
}

/* ---- task.c ---- */
#define G1_CTX_A 0x80100000u
#define G1_CTX_B 0x80100100u
#define G1_STK_A 0x80110000u
#define G1_STK_B 0x80112000u
#define G1_STK_WORDS 0x400u
#define G1_SLOT 284u /* ctx, resume_ra, yield_sp, tc (136), at_yield (136) */
#define G1_CPU 136u

static Cpu g1_m; /* main's registers */
static void g1_init_main(void) {
    memset(&g1_m, 0, sizeof g1_m);
    for (int i = 16; i < 24; i++) g1_m.r[i] = 0x5000u + (u32)i;
    g1_m.r[26] = 0x6600u;
    g1_m.r[27] = 0x6601u;
    g1_m.r[28] = RT_GP;
    g1_m.r[29] = 0x801FFF00u;
    g1_m.r[30] = 0x7700u;
    g1_m.r[31] = 0x80102000u;
}
static void g1_task_create(u32 ctx, u32 arg, u32 stack) { /* what 8003ffe4 builds, then task_resume */
    for (u32 o = 0; o < 0x80; o += 4) mem_w32(ctx + o, 0);
    mem_w32(ctx + 0x80, stack);
    mem_w32(ctx + 0x70, RT_GP);
    mem_w32(ctx + 0x7c, G1_ENT);
    mem_w32(ctx + 0x10, arg);
    mem_w32(ctx + 0x74, stack + G1_STK_WORDS * 4u);
    mem_w32(ctx + 0x78, stack + G1_STK_WORDS * 4u);
    g1_m.r[4] = ctx;
    hle_task_resume(&g1_m);
}
static void g1_task_resume(u32 ctx) {
    g1_m.r[4] = ctx;
    hle_task_resume(&g1_m);
}
static u32 g1_rd(const SsBuf *b, u32 off) {
    u32 v;
    memcpy(&v, b->p + off, 4);
    return v;
}
#define G1_PRINT(k, v) printf("%s=0x%08x\n", (k), (u32)(v))

/* Print the saved TASK section as hand-derivable values (the checks are in tests/test_statefile_g1.py). */
static void g1_task_dump(const SsBuf *b) {
    char key[40];
    G1_PRINT("bytes", b->n);
    for (u32 s = 0; s < 3; s++) {
        u32 o = s * G1_SLOT;
        snprintf(key, sizeof key, "slot%u_ctx", s);
        G1_PRINT(key, g1_rd(b, o));
        snprintf(key, sizeof key, "slot%u_resume_ra", s);
        G1_PRINT(key, g1_rd(b, o + 4));
        snprintf(key, sizeof key, "slot%u_yield_sp", s);
        G1_PRINT(key, g1_rd(b, o + 8));
        snprintf(key, sizeof key, "slot%u_tc_s0", s);
        G1_PRINT(key, g1_rd(b, o + 12 + 4 * 16));
        snprintf(key, sizeof key, "slot%u_tc_v0", s);
        G1_PRINT(key, g1_rd(b, o + 12 + 4 * 2));
        snprintf(key, sizeof key, "slot%u_tc_hi", s);
        G1_PRINT(key, g1_rd(b, o + 12 + 128));
        snprintf(key, sizeof key, "slot%u_at_s0", s);
        G1_PRINT(key, g1_rd(b, o + 12 + G1_CPU + 4 * 16));
        snprintf(key, sizeof key, "slot%u_at_at", s);
        G1_PRINT(key, g1_rd(b, o + 12 + G1_CPU + 4));
        snprintf(key, sizeof key, "slot%u_at_t0", s);
        G1_PRINT(key, g1_rd(b, o + 12 + G1_CPU + 4 * 8));
        snprintf(key, sizeof key, "slot%u_at_lo", s);
        G1_PRINT(key, g1_rd(b, o + 12 + G1_CPU + 132));
    }
    G1_PRINT("running", g1_rd(b, 16 * G1_SLOT));
    G1_PRINT("main_s0", g1_rd(b, 16 * G1_SLOT + 4 + 4 * 16));
    G1_PRINT("main_s7", g1_rd(b, 16 * G1_SLOT + 4 + 4 * 23));
    G1_PRINT("main_k0", g1_rd(b, 16 * G1_SLOT + 4 + 4 * 26));
    G1_PRINT("main_gp", g1_rd(b, 16 * G1_SLOT + 4 + 4 * 28));
    G1_PRINT("main_sp_reg", g1_rd(b, 16 * G1_SLOT + 4 + 4 * 29));
    G1_PRINT("main_ra", g1_rd(b, 16 * G1_SLOT + 4 + 4 * 31));
    G1_PRINT("main_sp", g1_rd(b, 16 * G1_SLOT + 4 + 128));
    G1_PRINT("xfer_hi", g1_rd(b, 16 * G1_SLOT + 4 + 128 + 4));
    G1_PRINT("xfer_lo", g1_rd(b, 16 * G1_SLOT + 4 + 128 + 8));
}

/* Build two parked tasks (and, if save_id is set, a TASK save from inside that task), then: soft reset, load,
 * save again. Prints the first save decoded, the task count and running slot after the load, and how the
 * second save differs from the first (nothing, except `running` after a save made inside a task: a load runs on
 * main, so a save right after it records -1). */
static void g1_task_case(u32 save_id, u32 save_n, int use_inner) {
    SsBuf first = {0}, second = {0};
    size_t diffs = 0, first_diff = 0;
    g1_register();
    g1_init_main();
    g1_save_id = save_id;
    g1_save_n = save_n;
    g1_task_create(G1_CTX_A, 0x11u, G1_STK_A);
    g1_task_create(G1_CTX_B, 0x22u, G1_STK_B);
    g1_task_resume(G1_CTX_A);
    g1_task_resume(G1_CTX_B);
    printf("count_before=%d current_after_yield=%08x\n", task_count(), task_current());
    if (use_inner) {
        first = g1_task_buf; /* saved on B's fiber at its second iteration */
        memset(&g1_task_buf, 0, sizeof g1_task_buf);
    } else {
        ss_save_module("TASK", &first);
    }
    g1_task_dump(&first);
    task_soft_reset();
    printf("count_reset=%d\n", task_count());
    load_module_ok("TASK", first.p, first.n);
    printf("count_loaded=%d loaded_running=%d current=%08x\n", task_count(), task_loaded_running(), task_current());
    ss_save_module("TASK", &second);
    if (second.n != first.n) rt_abort("task: the second save is %zu bytes, the first %zu", second.n, first.n);
    for (size_t i = 0; i < first.n; i++)
        if (first.p[i] != second.p[i]) {
            if (!diffs) first_diff = i;
            diffs++;
        }
    printf("resave_diff_bytes=%zu resave_first_diff=%zu\n", diffs, first_diff);
    printf("%s=ok total=%zu\n", use_inner ? "task_running" : "task_main", first.n);
    ss_buf_free(&first);
    ss_buf_free(&second);
}

static int g1_case(const char *name) {
    if (!strcmp(name, "rt")) {
        ss_roundtrip("rt", "RT  ", g1_rt_a, g1_rt_b, g1_rt_cont);
        return 0;
    }
    if (!strcmp(name, "rt_idle")) {
        ss_roundtrip("rt_idle", "RT  ", g1_rtidle_a, g1_rtidle_b, g1_rtidle_cont);
        return 0;
    }
    if (!strcmp(name, "rt_patch")) {
        g1_rt_patch();
        return 0;
    }
    if (!strcmp(name, "rt_crit_abort")) {
        SsBuf b = {0};
        g1_crit(1);
        ss_save_module("RT  ", &b);
        return 0;
    }
    if (!strcmp(name, "rt_cb_abort")) {
        g1_register();
        rt_call_guest(G1_CB_SAVE, 0, 0);
        return 0;
    }
    if (!strcmp(name, "cpu")) {
        ss_roundtrip("cpu", "CPU ", g1_cpu_a, g1_cpu_b, g1_cpu_cont);
        return 0;
    }
    if (!strcmp(name, "etc")) {
        ss_roundtrip("etc", "ETC ", g1_etc_a, g1_etc_b, g1_etc_cont);
        return 0;
    }
    if (!strcmp(name, "bios")) {
        ss_roundtrip("bios", "BIOS", g1_bios_a, g1_bios_b, g1_bios_cont);
        return 0;
    }
    if (!strcmp(name, "assist")) {
        ss_roundtrip("assist", "ASST", g1_assist_a, g1_assist_b, g1_assist_cont);
        return 0;
    }
    if (!strcmp(name, "assist_opts")) { /* g_assist is the player's setting: a load leaves it alone */
        SsBuf b = {0};
        g1_assist_on();
        ss_save_module("ASST", &b);
        g_assist.on = 0;
        g_assist.coyote_ticks = 9;
        g_assist.buffer_ticks = 11;
        g_assist.atelier_skip = 1;
        load_module_ok("ASST", b.p, b.n);
        printf("opts on=%d coyote=%d buffer=%d skip=%d bytes=%zu\n", g_assist.on, g_assist.coyote_ticks,
               g_assist.buffer_ticks, g_assist.atelier_skip, b.n);
        printf("assist_opts=ok\n");
        ss_buf_free(&b);
        return 0;
    }
    if (!strcmp(name, "task_main")) {
        g1_task_case(0, 0, 0);
        return 0;
    }
    if (!strcmp(name, "task_running")) {
        g1_task_case(0x22u, 2u, 1);
        return 0;
    }
    if (!strcmp(name, "task_load_live")) { /* a load while a fiber exists must refuse */
        SsBuf b = {0};
        g1_register();
        g1_init_main();
        g1_task_create(G1_CTX_A, 0x11u, G1_STK_A);
        ss_save_module("TASK", &b);
        load_module_ok("TASK", b.p, b.n);
        return 0;
    }
    return -1;
}
