/* File overrides (plan 010 item 4): see override.h.
 *
 * The archive TOC is 5000 u32 entries at LBA 24..33 (tof/archive.py ENTRIES_LBA, ENTRIES_BYTES 20000): bits 0..22 the
 * LBA, bit 23 an empty entry, the top byte the pad (size = sectors * 2048 - pad * 8, sectors from the next entry's
 * LBA). The last non-zero word is the end sentinel (empty). The game copies the table into RAM once at boot
 * (0x80095a7c, one word per file index; 80071540 reads it).
 *
 * Layout: overrides sorted by file index, k = 0..n-1. File k keeps its physical LBA p_k and gets s_k >= its disc
 * sector count d_k sectors; before_k is the sum of (s_j - d_j) for j < k and after_k = before_k + (s_k - d_k). Its
 * virtual LBA is p_k + before_k; a virtual sector past its served sectors reads physical (virtual - after_k).
 *
 * Recipes (`tofovr 1`, written by tools/override.py; the same grammar is checked there):
 *   tofovr 1
 *   # comment, blank lines ignored, lines end with \n (no \r)
 *   file <index> size <size> crc <8 lowercase hex> out <outlen>
 *   copy <out> <from> <len>       game bytes from the user's disc file (from + len <= size)
 *   put <out> <hex>               our bytes, lowercase hex, 1..64 bytes
 *   palette 0x<map> <entity> hue <deg>   before the first file line: an actor palette rule (actorpal.h), map in
 *                                 lowercase hex, entity and hue (0..359) decimal; registered with the files
 * Each file block's copies and puts cover [0, outlen) in order, exactly once. Numbers are decimal. */
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actorpal.h"
#include "override.h"
#include "rtx.h"

#define SECTOR 2048u
#define TOC_LBA 24u        /* the entry table (tof/archive.py ENTRIES_LBA) */
#define TOC_SECTORS 10u    /* LBA 24..33: 20000 bytes of entries, the rest of LBA 33 served as the disc has it */
#define TOC_ENTRIES 5000u
#define LBA_MASK 0x7fffffu
#define EMPTY 0x800000u
#define FIRST_FILE 16u     /* files below this are never served: the relayout reads them to tell a loaded table */
#define MAX_OVR 64u
#define MAX_RECIPE (4u << 20)
#define MAX_OUT (4u << 20)
#define GUEST_TOC 0x80095a7cu /* the guest's RAM copy of the table, entry 0 */

typedef struct {
    u32 file, len, sectors; /* sectors: asked (0 = fewest), then the served count */
    u32 lba, disc_sectors;  /* physical place on the disc */
    u32 before, after;      /* the layout shift before and after this file */
    u8 *data;               /* sectors * SECTOR bytes, zero past len */
    char who[96];
} Ovr;

static Ovr ovr[MAX_OVR];
static u32 n_ovr;
static int active;
static u8 disc_toc[TOC_SECTORS * SECTOR]; /* the disc's own table */
static int have_disc;                     /* 1 read, -1 the read failed */
static u32 sentinel;                      /* index of the end sentinel */
static u8 toc_out[TOC_SECTORS * SECTOR];  /* the served table */

static u32 rd32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

static void wr32(u8 *p, u32 v) {
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
    p[2] = (u8)(v >> 16);
    p[3] = (u8)(v >> 24);
}

static u32 word(const u8 *toc, u32 i) { return rd32(toc + 4u * i); }

/* zlib/IEEE CRC-32 (reflected polynomial 0xEDB88320), bitwise. */
static u32 crc32(const u8 *p, u32 n) {
    u32 c = 0xffffffffu;
    for (u32 i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* Read the disc's table once and find its sentinel. 0 ok. */
static int load_disc(void) {
    if (!have_disc) {
        have_disc = -1;
        if (!cd_read_form1(TOC_LBA, TOC_SECTORS, disc_toc)) {
            u32 last = 0;
            for (u32 i = 0; i < TOC_ENTRIES; i++)
                if (word(disc_toc, i)) last = i;
            if (last > FIRST_FILE && (word(disc_toc, last) & EMPTY)) {
                sentinel = last;
                have_disc = 1;
            }
        }
    }
    return have_disc == 1 ? 0 : -1;
}

/* The disc's place and size of file i. NULL on success, else the reason. */
static const char *disc_file(u32 i, u32 *lba, u32 *sectors, u32 *size) {
    u32 w;
    if (load_disc()) return "cannot read the archive TOC";
    if (i < FIRST_FILE || i >= sentinel) return "file index out of range";
    w = word(disc_toc, i);
    if (w & EMPTY) return "file is an empty TOC entry";
    *lba = w & LBA_MASK;
    *sectors = (word(disc_toc, i + 1) & LBA_MASK) - *lba;
    *size = *sectors * SECTOR - (w >> 24) * 8u;
    if (!*sectors || *size > *sectors * SECTOR) return "file has a bad TOC size";
    return NULL;
}

static Ovr *find(u32 file) {
    for (u32 k = 0; k < n_ovr; k++)
        if (ovr[k].file == file) return &ovr[k];
    return NULL;
}

int override_add(u32 file, const u8 *bytes, u32 len, u32 sectors, const char *who) {
    Ovr *o = find(file);
    if (o) {
        fprintf(stderr, "r3: warning: override %s: file %u already served by %s\n", who, file, o->who);
        return -1;
    }
    if (n_ovr == MAX_OVR || !len || len > MAX_OUT || (sectors && sectors * SECTOR < len)) {
        fprintf(stderr, "r3: warning: override %s: file %u not served (bad length or too many files)\n", who, file);
        return -1;
    }
    o = &ovr[n_ovr];
    memset(o, 0, sizeof *o);
    o->file = file;
    o->len = len;
    o->sectors = sectors;
    o->data = malloc(len);
    if (!o->data) return -1;
    memcpy(o->data, bytes, len);
    snprintf(o->who, sizeof o->who, "%s", who);
    n_ovr++;
    return 0;
}

/* ---------------------------------------------------------------- recipes */

/* Strict decimal: digits only, fits in 32 bits. */
static int dec(const char *s, u32 *v) {
    unsigned long long x = 0;
    if (!*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        x = x * 10u + (unsigned)(*s - '0');
        if (x > 0xffffffffu) return -1;
    }
    *v = (u32)x;
    return 0;
}

static int hexval(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

/* Split a line in place on single spaces -> token count (at most max). */
static int split(char *s, char **tok, int max) {
    int n = 0;
    while (n < max) {
        tok[n++] = s;
        s = strchr(s, ' ');
        if (!s) return n;
        *s++ = 0;
    }
    return max + 1;
}

typedef struct {
    u32 file, size, crc, out, at; /* at: bytes covered so far */
    u32 lba, sectors;
    u8 *orig, *buf;
} Block;

typedef struct {
    u32 block, out, from, len;
} Copy;

typedef struct {
    Block blk[MAX_OVR];
    u32 nblk;
    Copy *copies; /* applied once each block's original is read and checked */
    u32 ncopies, cap;
    u32 pal[MAX_OVR][3]; /* palette rules: map, entity, hue */
    u32 npal;
} Recipe;

static void free_recipe(Recipe *r) {
    for (u32 i = 0; i < r->nblk; i++) {
        free(r->blk[i].orig);
        free(r->blk[i].buf);
    }
    free(r->copies);
    memset(r, 0, sizeof *r);
}

/* Close block b: everything covered. NULL ok. */
static const char *close_block(const Block *b) {
    return b && b->at != b->out ? "a file block does not cover its output" : NULL;
}

/* Parse text (cut into lines in place) into r: puts are written into each block's buffer, copies recorded. */
static const char *parse(char *text, Recipe *r, u32 *bad_line) {
    char *line = text, *next, *tok[10];
    int magic = 0;
    Block *b = NULL;
    for (u32 ln = 1; line && *line; ln++, line = next) {
        int nt;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        *bad_line = ln;
        if (strchr(line, '\r')) return "carriage return";
        if (!*line || line[0] == '#') continue;
        if (!magic) {
            if (strcmp(line, "tofovr 1")) return "bad magic, expected 'tofovr 1'";
            magic = 1;
            continue;
        }
        nt = split(line, tok, 9);
        if (!strcmp(tok[0], "file")) {
            const char *why = close_block(b);
            u32 crc = 0;
            if (why) return why;
            if (nt != 8 || strcmp(tok[2], "size") || strcmp(tok[4], "crc") || strcmp(tok[6], "out"))
                return "malformed file line";
            if (r->nblk == MAX_OVR) return "too many files";
            b = &r->blk[r->nblk++];
            if (dec(tok[1], &b->file) || dec(tok[3], &b->size) || dec(tok[7], &b->out) || !b->out ||
                b->out > MAX_OUT)
                return "bad number in a file line";
            if (strlen(tok[5]) != 8) return "crc is not 8 lowercase hex digits";
            for (int i = 0; i < 8; i++) {
                int h = hexval(tok[5][i]);
                if (h < 0) return "crc is not 8 lowercase hex digits";
                crc = crc << 4 | (u32)h;
            }
            b->crc = crc;
            for (u32 k = 0; k + 1 < r->nblk; k++)
                if (r->blk[k].file == b->file) return "duplicate file";
            b->buf = calloc(1, b->out);
            if (!b->buf) return "out of memory";
            continue;
        }
        if (!strcmp(tok[0], "palette")) {
            u32 map = 0, ent, hue;
            const char *m = tok[1];
            if (b) return "palette line after a file line";
            if (nt != 5 || strcmp(tok[3], "hue") || strncmp(m, "0x", 2) || !m[2] || strlen(m) > 10)
                return "malformed palette line";
            for (m += 2; *m; m++) {
                int h = hexval(*m);
                if (h < 0) return "malformed palette line";
                map = map << 4 | (u32)h;
            }
            if (dec(tok[2], &ent) || dec(tok[4], &hue) || hue > 359u) return "malformed palette line";
            if (r->npal == MAX_OVR) return "too many palette lines";
            r->pal[r->npal][0] = map;
            r->pal[r->npal][1] = ent;
            r->pal[r->npal++][2] = hue;
            continue;
        }
        if (!b) return "copy or put before any file line";
        if (!strcmp(tok[0], "copy")) {
            u32 out, from, len;
            if (nt != 4 || dec(tok[1], &out) || dec(tok[2], &from) || dec(tok[3], &len)) return "malformed copy line";
            if (!len) return "empty copy";
            if ((unsigned long long)from + len > b->size) return "copy runs past the original's size";
            if (out != b->at) return out < b->at ? "overlap" : "gap";
            if ((unsigned long long)out + len > b->out) return "output runs past outlen";
            if (r->ncopies == r->cap) {
                Copy *grown = realloc(r->copies, sizeof *grown * (r->cap ? 2 * r->cap : 64));
                if (!grown) return "out of memory";
                r->copies = grown;
                r->cap = r->cap ? 2 * r->cap : 64;
            }
            r->copies[r->ncopies++] = (Copy){(u32)(b - r->blk), out, from, len};
            b->at += len;
            continue;
        }
        if (!strcmp(tok[0], "put")) {
            u32 out, n = (u32)strlen(nt == 3 ? tok[2] : "");
            if (nt != 3 || dec(tok[1], &out)) return "malformed put line";
            if (!n || n % 2) return "put data is not lowercase even-length hex";
            if (n / 2 > 64) return "put of more than 64 bytes";
            if (out != b->at) return out < b->at ? "overlap" : "gap";
            if ((unsigned long long)out + n / 2 > b->out) return "output runs past outlen";
            for (u32 i = 0; i < n / 2; i++) {
                int hi = hexval(tok[2][2 * i]), lo = hexval(tok[2][2 * i + 1]);
                if (hi < 0 || lo < 0) return "put data is not lowercase even-length hex";
                b->buf[out + i] = (u8)(hi << 4 | lo);
            }
            b->at += n / 2;
            continue;
        }
        return "unknown directive";
    }
    if (!magic) return "bad magic, expected 'tofovr 1'";
    return close_block(b);
}

/* Read the file into a NUL-terminated buffer -> it (free it), or NULL with *err set. */
static char *read_text(const char *path, const char **err) {
    FILE *f = fopen(path, "rb");
    char *text;
    size_t n;
    *err = NULL;
    if (!f) {
        *err = "cannot open the file";
        return NULL;
    }
    text = malloc(MAX_RECIPE + 1);
    n = text ? fread(text, 1, MAX_RECIPE + 1, f) : 0;
    fclose(f);
    if (!text) *err = "out of memory";
    else if (n > MAX_RECIPE) *err = "recipe is larger than 4 MB";
    else if (text[n] = 0, strlen(text) != n) *err = "recipe holds a NUL byte";
    if (*err) {
        free(text);
        return NULL;
    }
    return text;
}

static const char *load_recipe(const char *path, Recipe *r, char *why, size_t whyn) {
    const char *err;
    u32 line = 0;
    char *text = read_text(path, &err);
    if (!text) return err;
    err = parse(text, r, &line);
    free(text);
    if (err) {
        snprintf(why, whyn, "line %u: %s", line, err);
        return why;
    }
    for (u32 k = 0; k < r->nblk; k++) {
        Block *b = &r->blk[k];
        const Ovr *owner = find(b->file);
        u32 size;
        const char *e = disc_file(b->file, &b->lba, &b->sectors, &size);
        if (!e && size != b->size) e = "the disc's file has another size";
        if (!e && owner) {
            snprintf(why, whyn, "file %u: already served by %s", b->file, owner->who);
            return why;
        }
        if (!e && !(b->orig = malloc((size_t)b->sectors * SECTOR))) e = "out of memory";
        if (!e && cd_read_form1(b->lba, b->sectors, b->orig)) e = "cannot read the disc's file";
        if (!e && crc32(b->orig, b->size) != b->crc) e = "CRC mismatch: not the expected disc";
        if (e) {
            snprintf(why, whyn, "file %u: %s", b->file, e);
            return why;
        }
    }
    for (u32 i = 0; i < r->ncopies; i++) {
        const Copy *c = &r->copies[i];
        memcpy(r->blk[c->block].buf + c->out, r->blk[c->block].orig + c->from, c->len);
    }
    return NULL;
}

int override_recipe(const char *path) {
    static Recipe r;
    char why[256];
    const char *err = load_recipe(path, &r, why, sizeof why);
    if (err) fprintf(stderr, "r3: warning: override %s unavailable (%s)\n", path, err);
    else {
        for (u32 k = 0; k < r.nblk; k++) override_add(r.blk[k].file, r.blk[k].buf, r.blk[k].out, 0, path);
        for (u32 k = 0; k < r.npal; k++) actorpal_add(r.pal[k][0], r.pal[k][1], r.pal[k][2]);
    }
    free_recipe(&r);
    return err ? -1 : 0;
}

int override_read(const char *path, u32 file, u8 **disc, u32 *disc_len, u8 **out, u32 *out_len) {
    static Recipe r;
    char why[256];
    const char *err = load_recipe(path, &r, why, sizeof why);
    if (!err && (r.nblk != 1 || r.npal || r.blk[0].file != file)) err = "the recipe is for another file";
    if (err) fprintf(stderr, "r3: warning: override %s unavailable (%s)\n", path, err);
    else {
        Block *b = &r.blk[0];
        *disc = b->orig;
        *disc_len = b->size;
        *out = b->buf;
        *out_len = b->out;
        b->orig = b->buf = NULL; /* the caller's now */
    }
    free_recipe(&r);
    return err ? -1 : 0;
}

/* ---------------------------------------------------------------- layout */

static int by_file(const void *a, const void *b) {
    u32 x = ((const Ovr *)a)->file, y = ((const Ovr *)b)->file;
    return x < y ? -1 : x > y;
}

static void drop_all(void) {
    for (u32 k = 0; k < n_ovr; k++) free(ovr[k].data);
    n_ovr = 0;
    active = 0;
}

/* TEST ONLY: TOF_OVERRIDE_DUMP=DIR writes file_<n>.bin (the served bytes) and toc.bin (the served LBA 24..33) into
 * DIR (keep it under ignored out/: disc-derived bytes). */
static void dump(const char *dir) {
    char path[1024];
    FILE *f;
    _mkdir(dir);
    for (u32 k = 0; k <= n_ovr; k++) {
        const u8 *p = k < n_ovr ? ovr[k].data : toc_out;
        u32 n = k < n_ovr ? ovr[k].len : (u32)sizeof toc_out;
        if (k < n_ovr) snprintf(path, sizeof path, "%s/file_%u.bin", dir, ovr[k].file);
        else snprintf(path, sizeof path, "%s/toc.bin", dir);
        if (!(f = fopen(path, "wb")) || fwrite(p, 1, n, f) != n || fclose(f))
            fprintf(stderr, "r3: warning: override dump: cannot write %s\n", path);
    }
}

static const char *build_layout(void) {
    u32 shift = 0;
    if (load_disc()) return "cannot read the archive TOC";
    qsort(ovr, n_ovr, sizeof ovr[0], by_file);
    memcpy(toc_out, disc_toc, sizeof toc_out);
    for (u32 k = 0; k < n_ovr; k++) {
        Ovr *o = &ovr[k];
        u32 size, need = (o->len + SECTOR - 1) / SECTOR, rounded, pad;
        u8 *data;
        const char *why = disc_file(o->file, &o->lba, &o->disc_sectors, &size);
        if (why) return why;
        if (!o->sectors) o->sectors = need > o->disc_sectors ? need : o->disc_sectors;
        if (o->sectors < o->disc_sectors || o->sectors < need) return "a served file is smaller than its sectors";
        data = calloc(o->sectors, SECTOR);
        if (!data) return "out of memory";
        memcpy(data, o->data, o->len);
        free(o->data);
        o->data = data;
        o->before = shift;
        shift += o->sectors - o->disc_sectors;
        o->after = shift;
        rounded = (o->len + 7) & ~7u;
        if (o->sectors * SECTOR - rounded > 0xffu * 8u) rounded = o->sectors * SECTOR - 0xffu * 8u; /* zero tail */
        pad = (o->sectors * SECTOR - rounded) / 8;
        wr32(toc_out + 4u * o->file, pad << 24 | (o->lba + o->before));
    }
    /* every other entry after the first served file, up to and including the sentinel, moves up by the shift of the
     * served files before it (bits 0..22) */
    for (u32 i = ovr[0].file + 1, k = 0; i <= sentinel; i++) {
        while (k + 1 < n_ovr && ovr[k + 1].file < i) k++;
        if (find(i)) continue;
        wr32(toc_out + 4u * i, word(disc_toc, i) + ovr[k].after);
    }
    if ((word(disc_toc, sentinel) & LBA_MASK) + shift > cd_num_sectors())
        return "the moved files do not fit before the end of the disc";
    return NULL;
}

void override_commit(void) {
    const char *why, *dir;
    char list[512] = "";
    size_t at = 0;
    if (!n_ovr) return;
    if ((why = build_layout())) {
        fprintf(stderr, "r3: warning: override layout unavailable (%s)\n", why);
        drop_all();
        return;
    }
    active = 1;
    for (u32 k = 0; k < n_ovr && at < sizeof list; k++)
        at += (size_t)snprintf(list + at, sizeof list - at, "%s%u %s %u->%u sectors", k ? "; " : "", ovr[k].file,
                               ovr[k].who, ovr[k].disc_sectors, ovr[k].sectors);
    fprintf(stderr, "r3: override layout: %u file(s), +%u sector(s) (%s)\n", n_ovr, ovr[n_ovr - 1].after, list);
    if ((dir = getenv("TOF_OVERRIDE_DUMP"))) dump(dir);
}

int override_active(void) { return active; }

/* The served file whose virtual sectors hold lba, or NULL. */
static const Ovr *served_at(u32 lba) {
    for (u32 k = 0; k < n_ovr; k++)
        if (lba - (ovr[k].lba + ovr[k].before) < ovr[k].sectors) return &ovr[k];
    return NULL;
}

int override_sector(u32 lba, u8 *user2048) {
    const Ovr *o;
    if (!active) return 0;
    if (lba - TOC_LBA < TOC_SECTORS) memcpy(user2048, toc_out + (size_t)(lba - TOC_LBA) * SECTOR, SECTOR);
    else if ((o = served_at(lba))) memcpy(user2048, o->data + (size_t)(lba - (o->lba + o->before)) * SECTOR, SECTOR);
    else return 0;
    return 1;
}

u32 override_map(u32 lba) {
    if (!active) return lba;
    for (u32 k = n_ovr; k-- > 0;) {
        const Ovr *o = &ovr[k];
        if (lba >= o->lba + o->before + o->sectors) return lba - o->after;
        if (lba >= o->lba + o->before) return lba - o->before; /* a served sector: cd.c reads it for its header only */
    }
    return lba;
}

/* ---------------------------------------------------------------- save states */

static u32 old_tab[TOC_ENTRIES];       /* the guest's table as loaded */
static const u8 *new_tab;              /* the table served now */

/* An LBA of the loaded state's layout -> the same sector in the layout served now: the file holding it (the last
 * entry at or below it) keeps its offset. */
static u32 remap(u32 lba) {
    u32 i = sentinel;
    while (i > 0 && (old_tab[i] & LBA_MASK) > lba) i--;
    return (word(new_tab, i) & LBA_MASK) + (lba - (old_tab[i] & LBA_MASK));
}

void override_relayout(void) {
    static int warned;
    u32 prev = 0, from = 0, same = 1;
    if (load_disc()) {
        if (!warned++) fprintf(stderr, "r3: warning: override layout: cannot read the archive TOC sectors\n");
        return;
    }
    new_tab = active ? toc_out : disc_toc;
    for (u32 i = 0; i < FIRST_FILE; i++) /* never served: if they differ, the table is not loaded yet (early boot) */
        if (mem_r32(GUEST_TOC + 4u * i) != word(disc_toc, i)) return;
    for (u32 i = 0; i <= sentinel; i++) {
        u32 g = mem_r32(GUEST_TOC + 4u * i), d = word(disc_toc, i), shift = (g & LBA_MASK) - (d & LBA_MASK);
        old_tab[i] = g;
        /* any layout of the disc's files: same empty bits, LBAs moved up by a shift that never decreases */
        if ((g & EMPTY) != (d & EMPTY) || (g & LBA_MASK) < (d & LBA_MASK) || shift < prev) {
            fprintf(stderr, "r3: warning: override layout: guest file table not recognised\n");
            return;
        }
        prev = shift;
        if (g != d) from = 1;
        if (g != word(new_tab, i)) same = 0;
    }
    if (same) return; /* already the served layout */
    for (u32 i = 0; i <= sentinel; i++)
        if (old_tab[i] != word(new_tab, i)) mem_w32(GUEST_TOC + 4u * i, word(new_tab, i));
    fprintf(stderr, "r3: override layout: guest file table rewritten (layout %u -> %d)\n", from, active ? 1 : 0);
    /* a stream in flight at save time holds LBAs of the old layout */
    cd_relayout_map(remap);
}
