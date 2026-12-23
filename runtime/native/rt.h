/* Contract between the recompiler (tools/recomp, generates out/recomp/*.c) and the native
 * runtime (native/*.c). Both sides include this header; neither changes it without the other.
 *
 * Generated code
 *   - Every game function at address A becomes  void f_<a>(Cpu *c);  with A in 8 lowercase hex
 *     digits, e.g. f_8004975c. Arguments are in c->r[4..7] and on the guest stack at sp+0x10,
 *     the result in c->r[2] (and r[3]), exactly as on the PS1.
 *   - A function listed in native/hle.csv (address,name) gets a one-line body
 *         void f_<a>(Cpu *c) { hle_<name>(c); }
 *     and the runtime implements hle_<name>. That is how PsyQ library calls are replaced.
 *   - A function listed in native/assist.csv (address,name; only when the recompile is given that file, as
 *     tools/recomp/ensure.py does) keeps its implementation (translated body or decomp replacement adapter)
 *     under the name o_<a>, and f_<a> becomes
 *         void f_<a>(Cpu *c) { if (g_assist.on) assist_<name>(c, o_<a>); else o_<a>(c); }
 *     funcs.h then includes native/assist.h (g_assist, AssistOrig) and declares o_<a> and assist_<name>; the
 *     runtime (native/assist.c) implements assist_<name>, which calls orig exactly once. An HLE address, a
 *     multi-entry region member or an address that is not a function start is refused by the recompiler.
 *   - out/recomp/dispatch.c defines rt_dispatch: calls the function starting at addr, or calls
 *     rt_abort if there is none. Used for jalr, for jr through a register that is not a switch
 *     table of the current function, and by the runtime to run game callbacks.
 *   - Every backward branch calls rt_poll(c) before jumping.
 *   - BIOS calls: PsyQ stubs jump to 0xA0/0xB0/0xC0 (any segment) with the function number in
 *     t1. rt_dispatch sends a miss on exactly those three addresses (after & 0x1FFFFFFF) to
 *     rt_bios(c, addr); any other miss still aborts.
 *
 * Memory map (addr & 0x1FFFFFFF, so KUSEG/KSEG0/KSEG1 alias):
 *   0x00000000-0x007FFFFF  main RAM: RT_RAM_SIZE bytes (2 MB, mirrored four times, as retail; or 8 MB, one
 *                          window with no mirror, as the dev kit, when built with -DRT_RAM_SIZE=0x800000u)
 *   0x1F800000-0x1F8003FF  1 KB scratchpad
 *   0x1FA00000-0x1FA0FFFF  64 KB runtime-only stack for callbacks (no PS1 equivalent; never
 *                          touched by game code, so callbacks cannot clobber game memory)
 *   anything else          rt_io_read / rt_io_write (hardware registers, BIOS ROM, cache control)
 */
#ifndef TOF_RT_H
#define TOF_RT_H

#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef uint64_t u64;
typedef int64_t s64;

typedef struct Cpu {
    u32 r[32]; /* r[0] is always 0: generated code never writes it */
    u32 hi, lo;
} Cpu;

#ifndef RT_RAM_SIZE
#define RT_RAM_SIZE 0x200000u
#endif
/* rt_ptr masks with RT_RAM_SIZE - 1: a power of two from 2 MB (retail) to 8 MB (dev kit). */
typedef char rt_ram_size_ok[(RT_RAM_SIZE >= 0x200000u && RT_RAM_SIZE <= 0x800000u && (RT_RAM_SIZE & (RT_RAM_SIZE - 1u)) == 0u) ? 1 : -1];
#define RT_SCRATCH_BASE 0x1F800000u
#define RT_SCRATCH_SIZE 0x400u
#define RT_STACK_BASE 0x1FA00000u
#define RT_STACK_SIZE 0x10000u
#define RT_GP 0x800A75F8u

extern u8 rt_ram[RT_RAM_SIZE];
extern u8 rt_scratch[RT_SCRATCH_SIZE];
extern u8 rt_stack[RT_STACK_SIZE];

/* Runtime (native/) */
u32 rt_io_read(u32 phys, int size);
void rt_io_write(u32 phys, u32 value, int size);
void rt_poll(Cpu *c);
void rt_abort(const char *fmt, ...);
/* Optional: rt_abort calls it with the formatted message after printing it and before exit(3)
 * (r3 --live installs one; NULL otherwise). */
extern void (*rt_abort_hook)(const char *msg);
/* Instructions the recompiler does not translate inline: pc is the instruction's address. */
void rt_cop0(Cpu *c, u32 pc, u32 insn);
void rt_cop2(Cpu *c, u32 pc, u32 insn); /* GTE: cop2, mfc2/cfc2/mtc2/ctc2, lwc2/swc2 */
void rt_syscall(Cpu *c, u32 pc, u32 insn);
void rt_break(Cpu *c, u32 pc, u32 insn);
/* Run a game function as a callback on the runtime stack with fresh registers (gp = RT_GP),
 * preserving the interrupted context. Returns the callee's v0. */
u32 rt_call_guest(u32 addr, u32 a0, u32 a1);
/* BIOS call through vector addr (0xA0/0xB0/0xC0), function number in c->r[9]; result in c->r[2].
 * Unimplemented numbers abort with the vector and number. */
void rt_bios(Cpu *c, u32 addr);

/* Generated (out/recomp/dispatch.c) */
void rt_dispatch(Cpu *c, u32 addr);

/* Memory access. Unaligned word/halfword accesses are not checked here: on the PS1 they raise
 * an address error, and the recompiler only emits them for aligned lw/lh/sw/sh. */
static inline u8 *rt_ptr(u32 addr) {
    u32 p = addr & 0x1FFFFFFFu;
    if (p < 0x00800000u) return rt_ram + (p & (RT_RAM_SIZE - 1));
    if (p - RT_SCRATCH_BASE < RT_SCRATCH_SIZE) return rt_scratch + (p - RT_SCRATCH_BASE);
    if (p - RT_STACK_BASE < RT_STACK_SIZE) return rt_stack + (p - RT_STACK_BASE);
    return 0;
}
static inline u32 mem_r32(u32 a) { u8 *p = rt_ptr(a); u32 v; if (!p) return rt_io_read(a & 0x1FFFFFFFu, 4); memcpy(&v, p, 4); return v; }
static inline u16 mem_r16(u32 a) { u8 *p = rt_ptr(a); u16 v; if (!p) return (u16)rt_io_read(a & 0x1FFFFFFFu, 2); memcpy(&v, p, 2); return v; }
static inline u8 mem_r8(u32 a) { u8 *p = rt_ptr(a); if (!p) return (u8)rt_io_read(a & 0x1FFFFFFFu, 1); return *p; }
static inline void mem_w32(u32 a, u32 v) { u8 *p = rt_ptr(a); if (!p) { rt_io_write(a & 0x1FFFFFFFu, v, 4); return; } memcpy(p, &v, 4); }
static inline void mem_w16(u32 a, u16 v) { u8 *p = rt_ptr(a); if (!p) { rt_io_write(a & 0x1FFFFFFFu, v, 2); return; } memcpy(p, &v, 2); }
static inline void mem_w8(u32 a, u8 v) { u8 *p = rt_ptr(a); if (!p) { rt_io_write(a & 0x1FFFFFFFu, v, 1); return; } *p = v; }

/* ---- instrumentation (opt-in; generated only with tools.recomp instrument=True) -------------
 * RT_ENTRY(addr, c)    first statement of every translated function (and each region member
 *                      wrapper); RT_COVER(func, block) at each basic block, blocks dense from 0
 *                      per function. Without RT_INSTRUMENT both vanish. The capture build
 *                      (native/build.ps1 -Capture) defines RT_INSTRUMENT and links native/capture.c. */
#ifdef RT_INSTRUMENT
void rt_entry_hook(u32 addr, Cpu *c);
void rt_cover_hook(u32 func, u32 block);
#define RT_ENTRY(a, c) rt_entry_hook((a), (c))
#define RT_COVER(f, b) rt_cover_hook((f), (b))
#else
#define RT_ENTRY(a, c) ((void)0)
#define RT_COVER(f, b) ((void)0)
#endif
/* ---- end instrumentation ---------------------------------------------------------------- */

/* 16:9 (--widescreen): the GTE squeezes projected x by 3/4 around OFX, so the game's own screen-edge tests let more of
 * the scene through, and the presenter stretches the picture back. Guest-visible: set it before the game boots. */
extern int rt_wide;
#endif
