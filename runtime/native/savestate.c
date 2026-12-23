/* Save states: the module table, the state file writer and loader (rules in savestate.h; the file format, its checks
 * and migration in ssfile.h / ssfile.c). */
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "savestate.h"
#include "actorpal.h"

/* Every module with guest-visible state, in file order, after MAIN (main's Cpu). Bump a section's version when its
 * function changes layout, and add a migration step (table, below) or raise its oldest (ssfile.h). secs[i + 1] is the
 * section of mod_fn[i]. */
/* MEM's body is RT_RAM_SIZE bytes. Compatibility is decided by section version, never the exe (ssfile.h), so an 8 MB
 * build writes and accepts only version 2 and the 2 MB build only version 1: each refuses the other's MEM section. */
#define MEM_ROW_RAM8 {{'M', 'E', 'M', ' '}, 2, 2, 0}
static const SsSecDef secs[] = {
    {{'M', 'A', 'I', 'N'}, 1, 1, (u32)sizeof(Cpu)},
#if RT_RAM_SIZE == 0x200000u
    {{'M', 'E', 'M', ' '}, 1, 1, 0},
#else
    MEM_ROW_RAM8,
#endif
    {{'C', 'P', 'U', ' '}, 1, 1, 0},
    {{'R', 'T', ' ', ' '}, 1, 1, 0},
    {{'E', 'T', 'C', ' '}, 1, 1, 0},
    {{'B', 'I', 'O', 'S'}, 1, 1, 0},
    {{'T', 'A', 'S', 'K'}, 1, 1, 0},
    {{'A', 'S', 'S', 'T'}, 2, 1, 0}, /* 2: actor palettes after the assist (asst_ss) */
    {{'G', 'P', 'U', ' '}, 1, 1, 0},
    {{'G', 'P', '0', ' '}, 1, 1, 0},
    {{'S', 'P', 'U', ' '}, 1, 1, 0},
    {{'S', 'P', 'U', 'H'}, 1, 1, 0},
    {{'S', 'N', 'D', ' '}, 1, 1, 0},
    {{'C', 'D', ' ', ' '}, 1, 1, 0},
    {{'P', 'A', 'D', ' '}, 1, 1, 0},
    {{'C', 'A', 'R', 'D'}, 1, 1, 0},
    {{'I', 'N', 'P', 'S'}, 1, 1, 0},
    {{'C', 'H', 'N', ' '}, 1, 1, 0},
};
/* Section ASST: the assist hooks' state, then the actor palettes' caches (version 2, plan 010 D12). */
void asst_ss(SsIo *io) {
    assist_ss(io);
    actorpal_ss(io);
}
static void (*const mod_fn[])(SsIo *io) = {
    mem_ss, cpu_ss, rt_ss, etc_ss, bios_ss, task_ss, asst_ss, gpu_ss, gp0_ss, spu_core_ss, spu_hle_ss, sound_ss,
    cd_ss, pad_ss, card_ss, input_script_ss, chain_ss,
};
#define NMODS (sizeof mod_fn / sizeof mod_fn[0])
typedef char secs_match_mods[sizeof secs / sizeof secs[0] == NMODS + 1 ? 1 : -1];

/* Section migration steps. ASST 1 -> 2: version 1 had no actor palettes; append actorpal_ss's block for "no rule"
 * (all zero bytes), so a rule registered in this run starts empty, as at boot. */
static int asst_1_2(const uint8_t *in, uint32_t inlen, uint8_t **out, uint32_t *outlen, char *err, size_t errn) {
    size_t add = actorpal_ss_bytes();
    if ((size_t)inlen + add > 0xFFFFFFFFu || !(*out = (uint8_t *)calloc((size_t)inlen + add, 1))) {
        snprintf(err, errn, "out of memory");
        return -1;
    }
    if (inlen) memcpy(*out, in, inlen);
    *outlen = (uint32_t)(inlen + add);
    return 0;
}
static const SsSecMig migs[] = {{{'A', 'S', 'S', 'T'}, 1, asst_1_2}};
static const SsTable table = {secs, NMODS + 1, migs, sizeof migs / sizeof migs[0]};

const SsTable *ss_table(void) { return &table; }

/* A load in progress: where ss_refuse jumps to, where the reason goes and which section is being read. */
struct SsLoadCtx {
    jmp_buf jb;
    char *err;
    size_t errn;
    const char *tag;
};

static void put(SsBuf *b, const void *src, size_t n) {
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 1u << 20;
        while (cap < b->n + n) cap *= 2;
        u8 *p = (u8 *)realloc(b->p, cap);
        if (!p) rt_abort("savestate: out of memory (%zu bytes)", cap);
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, src, n);
    b->n += n;
}

static void put32(SsBuf *b, u32 v) { put(b, &v, 4); }

void ss_refuse(SsIo *io, int bad, const char *fmt, ...) {
    struct SsLoadCtx *lc = io->lc;
    va_list ap;
    int t = 4, w;
    if (!io->load || !bad) return;
    if (!lc) rt_abort("savestate: a module refused a load outside ss_load / ss_load_module");
    while (t > 0 && lc->tag[t - 1] == ' ') t--;
    w = snprintf(lc->err, lc->errn, "section %.*s: ", t, lc->tag);
    if (w >= 0 && (size_t)w < lc->errn) {
        va_start(ap, fmt);
        vsnprintf(lc->err + w, lc->errn - (size_t)w, fmt, ap);
        va_end(ap);
    }
    longjmp(lc->jb, 1);
}

/* ss_layout's recorder (NULL otherwise): told the size of every ss_io call while a layout is being taken. */
static void (*layout_rec)(void *ctx, size_t n);
static void *layout_ctx;

void ss_io(SsIo *io, void *p, size_t n) {
    if (!io->load) {
        if (layout_rec) layout_rec(layout_ctx, n);
        put(io->b, p, n);
        return;
    }
    if (n > io->end - io->pos)
        ss_refuse(io, 1, "the module reads %zu bytes at offset %zu, past its section end %zu", n, io->pos, io->end);
    memcpy(p, io->b->p + io->pos, n);
    io->pos += n;
}

void ss_expect(SsIo *io, int cond, const char *msg) {
    if (!io->load && !cond) rt_abort("savestate: cannot save here: %s", msg);
}

void ss_buf_free(SsBuf *b) {
    free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}

static int find_mod(const char *tag) {
    for (size_t i = 0; i < NMODS; i++)
        if (!memcmp(secs[i + 1].tag, tag, 4)) return (int)i;
    return -1;
}

/* Append module i as a section: header with a length and CRC patched after the function has written. */
static void save_section(SsBuf *out, size_t i) {
    put(out, secs[i + 1].tag, 4);
    put32(out, secs[i + 1].version);
    size_t len_at = out->n;
    put32(out, 0);
    put32(out, 0);
    SsIo io = {out, 0, 0, 0, NULL};
    mod_fn[i](&io);
    size_t len = out->n - len_at - 8;
    if (len > 0xFFFFFFFFu) rt_abort("savestate: section %.4s is %zu bytes", secs[i + 1].tag, len);
    u32 l = (u32)len, crc = ss_crc32(out->p + len_at + 8, len);
    memcpy(out->p + len_at, &l, 4);
    memcpy(out->p + len_at + 4, &crc, 4);
}

/* Run module i's function in load mode over the section body at off (len bytes). A refusal longjmps to lc. */
static void load_section(const u8 *buf, size_t n, size_t i, size_t off, u32 len, struct SsLoadCtx *lc) {
    SsBuf b = {(u8 *)buf, n, n};
    SsIo io = {&b, 1, off, off + len, lc};
    lc->tag = secs[i + 1].tag;
    mod_fn[i](&io);
    if (io.pos != io.end) ss_refuse(&io, 1, "the module read %zu of its %u bytes", io.pos - off, len);
}

void ss_save(SsBuf *out, const SsDisc *disc, const char *prov, u32 frame, const Cpu *main_cpu) {
    u8 hdr[SS_HDR_BYTES];
    ss_write_header(hdr, disc, prov, frame, (u32)NMODS + 1u);
    out->n = 0;
    put(out, hdr, sizeof hdr);
    put(out, "MAIN", 4);   /* main's registers first: the Cpu struct as is (u32 only, no padding) */
    put32(out, secs[0].version);
    put32(out, (u32)sizeof(Cpu));
    put32(out, ss_crc32((const u8 *)main_cpu, sizeof(Cpu)));
    put(out, main_cpu, sizeof(Cpu));
    for (size_t i = 0; i < NMODS; i++) save_section(out, i);
}

SsClass ss_classify(const u8 *buf, size_t n, const SsDisc *disc, char *why, size_t whyn) {
    return ss_probe(buf, n, &table, disc, why, whyn);
}

int ss_check(const u8 *buf, size_t n, const SsDisc *disc, char *err, size_t errn) {
    SsClass k = ss_probe(buf, n, &table, disc, err, errn);
    return k == SS_LOADABLE || k == SS_LOADABLE_MIGRATED ? 0 : -1;
}

int ss_load(const u8 *buf, size_t n, const SsDisc *disc, Cpu *main_cpu, u32 *frame, char *err, size_t errn) {
    struct SsLoadCtx lc;
    SsHeader h;
    u8 *cur;
    size_t cn;
    SsClass k = ss_prepare(buf, n, &table, disc, &cur, &cn, err, errn);
    if (k != SS_LOADABLE && k != SS_LOADABLE_MIGRATED) return -1;
    if (ss_header(cur, cn, &h, err, errn)) rt_abort("savestate: a prepared state has no header: %s", err);
    lc.err = err;
    lc.errn = errn;
    lc.tag = "MAIN";
    if (setjmp(lc.jb)) { /* a module refused (ss_refuse): err holds the reason */
        free(cur);
        return -1;
    }
    *frame = h.frame;
    size_t off = SS_HDR_BYTES; /* the prepared copy: format SS_FORMAT, every section current and checked */
    memcpy(main_cpu, cur + off + SS_SEC_HDR, sizeof(Cpu));
    off += SS_SEC_HDR + sizeof(Cpu);
    for (size_t i = 0; i < NMODS; i++) {
        u32 len;
        memcpy(&len, cur + off + 8, 4);
        load_section(cur, cn, i, off + SS_SEC_HDR, len, &lc);
        off += SS_SEC_HDR + len;
    }
    free(cur);
    return 0;
}

/* The shape of every section in the current state: see savestate.h. */
struct LayoutCtx {
    void (*emit)(void *ctx, const char *tag, u32 version, u32 oldest, size_t n);
    void *ctx;
    const SsSecDef *d;
    char tag[5];
};

static void layout_one(void *p, size_t n) {
    struct LayoutCtx *l = (struct LayoutCtx *)p;
    l->emit(l->ctx, l->tag, l->d->version, l->d->oldest, n);
}

void ss_layout(void (*emit)(void *ctx, const char *tag, u32 version, u32 oldest, size_t n), void *ctx) {
    struct LayoutCtx l;
    l.emit = emit;
    l.ctx = ctx;
    l.d = &secs[0];
    memcpy(l.tag, secs[0].tag, 4);
    l.tag[4] = 0;
    emit(ctx, l.tag, secs[0].version, secs[0].oldest, SS_LAYOUT_START);
    emit(ctx, l.tag, secs[0].version, secs[0].oldest, sizeof(Cpu));
    layout_rec = layout_one;
    layout_ctx = &l;
    for (size_t i = 0; i < NMODS; i++) {
        SsBuf b = {0};
        SsIo io = {&b, 0, 0, 0, NULL};
        l.d = &secs[i + 1];
        memcpy(l.tag, l.d->tag, 4);
        emit(ctx, l.tag, l.d->version, l.d->oldest, SS_LAYOUT_START);
        mod_fn[i](&io);
        ss_buf_free(&b);
    }
    layout_rec = NULL;
    layout_ctx = NULL;
}

void ss_save_module(const char *tag, SsBuf *out) {
    int i = find_mod(tag);
    if (i < 0) rt_abort("savestate: no module %.4s", tag);
    out->n = 0;
    SsIo io = {out, 0, 0, 0, NULL};
    mod_fn[i](&io);
}

int ss_load_module(const char *tag, const u8 *buf, size_t n, char *err, size_t errn) {
    struct SsLoadCtx lc;
    int i = find_mod(tag);
    if (i < 0) rt_abort("savestate: no module %.4s", tag);
    lc.err = err;
    lc.errn = errn;
    lc.tag = secs[i + 1].tag;
    if (setjmp(lc.jb)) return -1;
    load_section(buf, n, (size_t)i, 0, (u32)n, &lc);
    return 0;
}
