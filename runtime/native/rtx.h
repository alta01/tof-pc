/* Runtime-internal declarations shared by native/*.c (not part of the recompiler contract). */
#ifndef TOF_RTX_H
#define TOF_RTX_H

#include <setjmp.h>

#include "rt.h"

/* ---- disc (cd.c) ---- */
#define CD_RAW 2352u
int cd_open(const char *path);                       /* 0 ok, -1 failure */
void cd_close(void);
u32 cd_num_sectors(void);
int cd_read_raw(u32 lba, u8 *buf);                   /* buf: 2352 bytes; 0 ok */
u32 rt_call_guest4(u32 addr, u32 a0, u32 a1, u32 a2, u32 a3); /* rt_call_guest with a2, a3 (rt.c) */
int cd_read_form1(u32 lba, u32 count, u8 *out);      /* 2048 bytes/sector from raw[24..]; 0 ok */
void cd_reset(void);                                 /* drop callbacks, queue and stream state */
void cd_relayout_map(u32 (*map)(u32));               /* stream LBAs move to map(lba) (override_relayout) */

/* One queued event. kind selects the receiver: EV_SYNC/EV_READY/EV_DATA go to cd_deliver, EV_DRAWSYNC
 * to gpu_drawsync_deliver (rt.c routes them). */
enum { EV_SYNC = 0, EV_READY = 1, EV_DRAWSYNC = 2, EV_DATA = 3 /* CdDataCallback: sector data transfer done */ };
void cd_deliver(int kind, u32 intr, u32 status);     /* called by rt.c with a popped event */
int cd_stream_tick(void);                            /* deliver the next streamed sector; 1 if one was */

/* ---- events, stats and trace (rt.c) ---- */
void rt_event_push(int kind, u32 intr, u32 status);
int rt_deliver_one(void);                            /* what rt_poll does; 1 if an event was delivered */
int rt_in_callback(void);
void rt_progress(void);                              /* the guest advanced (e.g. a frame): reset the stall count */

typedef struct RtStats {
    u32 commands, sectors, polls, events, vsyncs;
} RtStats;
extern RtStats rt_stats;
extern u32 rt_stall_limit;                           /* consecutive idle polls before abort; 0 = off */

/* Device time for CD sector pacing, in CPU cycles (33868800 Hz). The guest clock rt_cycles (sound.h)
 * moves only per video frame, so guest work between frames would take no time and a drive would
 * deliver as fast as the game polls. rt_time adds that work: every rt_poll stands for one loop
 * iteration and adds rt_poll_cycles; after each video frame rt_time_sync() raises rt_time to at least
 * rt_cycles, so VSync still waits for the vertical blank. rt_time never runs backwards. Polls never
 * move rt_cycles, so the timer-2 sound ticks and audio are unchanged.
 * AMBIGUOUS: the cost of a loop iteration is not on any page and varies widely (a tight wait loop is
 * ~10 cycles, a decompression loop more). Chosen: 64. Measured sensitivity is in docs/learn (R5c). */
#define RT_CPU_HZ 33868800u
#define RT_POLL_CYCLES 64u
extern u64 rt_time;
extern u32 rt_poll_cycles;                           /* RT_POLL_CYCLES; a test may raise it */
void rt_time_sync(void);                             /* libetc.c, after each frame's sound_frame */

/* One ordered trace shared by every device, so a harness can tell which CD read preceded which
 * GPU upload. No-op until rt_trace_open succeeds. Lines are "<device> <event> <args...>":
 *   cd read <lba>                       one per sector the CD HLE hands to the game
 *   gpu <Function> <args...>            one per libgpu HLE call (gpu.c defines the args)
 *   spu|pad|card <Function> <args...>   one per call of those HLEs */
int rt_trace_open(const char *path);                 /* 0 ok */
void rt_trace(const char *fmt, ...);
void rt_trace_close(void);

/* ---- CPU coprocessors (cpu.c) ---- */
/* rt_cop0 / rt_cop2 (declared in rt.h) live in cpu.c. */
u32 cpu_cop0_sr(void);                               /* current COP0 Status register */
/* Raw GTE + COP0 state, 66 words: gte data 0-31, gte control 0-31, SR, Cause (verifier GTE tail). */
void gte_state_get(u32 out[66]);
void gte_state_set(const u32 in[66]);

/* ---- VSync / frame hook (libetc.c) ---- */
/* Called by hle_VSync after every call with mode >= 0, once the frames have advanced:
 * ra = the guest return address (c->r[31]), mode = a0, frame = frame counter after the call.
 * NULL (the default) = no hook. The boot harness uses it to log and to stop after N frames. */
typedef void (*RtVsyncHook)(Cpu *c, u32 ra, s32 mode, u32 frame);
extern RtVsyncHook rt_vsync_hook;

/* ---- GPU (gpu.c) ---- */
#define GPU_VRAM_W 1024u
#define GPU_VRAM_H 512u
extern u16 gpu_vram[GPU_VRAM_W * GPU_VRAM_H];
void gpu_set_dump_dir(const char *dir);              /* LoadImage payloads go to <dir>/load_<n>.bin */
int gpu_dump_vram_ppm(const char *path);             /* 15-bit VRAM -> 24-bit binary PPM; 0 ok */
void gpu_drawsync_deliver(void);                     /* rt.c calls this for an EV_DRAWSYNC event */

/* ---- HLE entry points (names match native/hle.csv) ---- */
/* libcd (cd.c) */
void hle_CdInit(Cpu *c);
void hle_CdSetDebug(Cpu *c);
void hle_CdControlF(Cpu *c);
void hle_CdControl(Cpu *c);
void hle_CdReadyCallback(Cpu *c);
void hle_CdSyncCallback(Cpu *c);
void hle_CdDataCallback(Cpu *c);
void hle_CdGetSector(Cpu *c);
void hle_CdDataSync(Cpu *c);
/* libetc and root counters (libetc.c) */
void hle_VSync(Cpu *c);
void hle_ResetCallback(Cpu *c);
void hle_InterruptCallback(Cpu *c);
void hle_DMACallback(Cpu *c);
void hle_VSyncCallback(Cpu *c);
void hle_SetRCnt(Cpu *c);
void hle_GetRCnt(Cpu *c);
void hle_StartRCnt(Cpu *c);
void hle_StopRCnt(Cpu *c);
void hle_ResetRCnt(Cpu *c);
/* libgte (cpu.c) */
void hle_patch_gte(Cpu *c);
/* libgpu (gpu.c) */
void hle_ResetGraph(Cpu *c);
void hle_SetGraphDebug(Cpu *c);
void hle_DrawSyncCallback(Cpu *c);
void hle_SetDispMask(Cpu *c);
void hle_DrawSync(Cpu *c);
void hle_ClearImage(Cpu *c);
void hle_LoadImage(Cpu *c);
void hle_StoreImage(Cpu *c);
void hle_MoveImage(Cpu *c);
void hle_DrawPrim(Cpu *c);
void hle_DrawOTag(Cpu *c);
void hle_PutDrawEnv(Cpu *c);
void hle_DrawOTagEnv(Cpu *c);
void hle_PutDispEnv(Cpu *c);
void hle_ClearOTagR(Cpu *c);
/* libspu (spu.c) */
void hle_SpuInit(Cpu *c);
void hle_SpuStart(Cpu *c);
void hle_SpuSetReverb(Cpu *c);
void hle_SpuSetReverbModeParam(Cpu *c);
void hle_SpuClearReverbWorkArea(Cpu *c);
void hle_SpuSetIRQ(Cpu *c);
void hle_SpuSetIRQCallback(Cpu *c);
void hle_SpuWrite(Cpu *c);
void hle_SpuRead(Cpu *c);
void hle_SpuSetTransferStartAddr(Cpu *c);
void hle_SpuSetTransferMode(Cpu *c);
void hle_SpuIsTransferCompleted(Cpu *c);
void hle_SpuSetCommonAttr(Cpu *c);
/* libpad (pad.c) */
void hle_PadInitDirect(Cpu *c);
void hle_PadStartCom(Cpu *c);
void hle_PadStopCom(Cpu *c);
void hle_PadGetState(Cpu *c);
void hle_PadInfoMode(Cpu *c);
void hle_PadSetActAlign(Cpu *c);
void hle_PadSetMainMode(Cpu *c);
void hle_PadSetAct(Cpu *c);
/* libcard (card.c) */
void hle_InitCARD(Cpu *c);
void hle_StartCARD(Cpu *c);
void hle_firstfile(Cpu *c);                          /* 8008355c: the libapi firstfile wrapper */
/* Attach a 128 KB raw card image to port slot (0 or 1). A missing file is an unformatted card created
 * on the first write; a file that is not exactly 131072 bytes aborts. Returns 0, or -1 for a bad
 * slot or path. Never called = no card in either slot (the default). */
int card_attach(int slot, const char *path);

/* ---- cooperative task switch (task.c) ---- */
/* task_resume (800400f4) and task_yield (800401bc) run each guest task on a native fiber; see
 * task.c. task_create (8003ffe4) stays recompiled and calls task_resume. */
void hle_task_resume(Cpu *c);
void hle_task_yield(Cpu *c);
/* For the soft restart (rt.c): the ctx of the task whose fiber is running, 0 on main; leave the
 * running task's fiber for main, which then unwinds (never returns); delete every task fiber and
 * forget every task (on main only); and how many tasks the table holds. */
u32 task_current(void);
_Noreturn void task_leave_for_restart(void);
void task_soft_reset(void);
int task_count(void);

/* ---- start (8003fdd8) and the guest soft restart (rt.c) ---- */
/* hle_start does what start does: clears BSS 0x800A7688..0x800C5604 and sets ra = main, sp, s8,
 * gp. Its first call returns (boot_run then enters main with rt_dispatch). Any later call is the
 * game's soft restart (f_80041284 calls start, which on hardware `jr ra`s into main): it unwinds
 * with rt_soft_restart to the restart point, where the harness calls rt_soft_restart_reset, zeroes
 * its Cpu, calls start again (that call returns) and re-enters main. */
void hle_start(Cpu *c);
void rt_set_restart_point(jmp_buf *jb);              /* the boot loop's setjmp buffer; NULL = none */
_Noreturn void rt_soft_restart(void);
void rt_soft_restart_reset(void);                    /* reset host-only state after the unwind */

#endif
