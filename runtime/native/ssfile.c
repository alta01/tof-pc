/* Save-state file format, version checks and migration (ssfile.h; plan 005 D2-D7).
 *
 * Portable C: the C standard library only, no runtime header, so this file builds with cl and gcc and is tested
 * without the runtime. Integers are read and written byte by byte as little-endian, whatever the host.
 *
 * ss_prepare works in three steps, each on its own copy, so a refused file never touches anything (plan 005 I1):
 *   1. the header (ss_header): format, header size, provenance or the format-2 build string, then the disc;
 *   2. a format-3 copy: a format-2 file gets a format-3 header and its sections byte for byte (CRCs unchanged);
 *   3. walk: the strict check of every section of that copy in file order (tag, version, length, CRC; trailing bytes
 *      last), writing the output copy as it goes. A section older than this build's has its CRC checked, then its
 *      migration steps run and it gets a new CRC; walk then checks the migrated copy again, so what ss_prepare returns
 *      always passes the full current check (plan 005 I3). */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ssfile.h"

static const char MAGIC[8] = {'T', 'O', 'F', 'S', 'T', 'A', 'T', 'E'};

/* The reason (printf-style) into why, and return the class k. */
#define FAIL(k, ...)                                                                                                   \
    do {                                                                                                               \
        if (why && whyn) snprintf(why, whyn, __VA_ARGS__);                                                             \
        return (k);                                                                                                    \
    } while (0)

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

const char *ss_class_name(SsClass c) {
    switch (c) {
    case SS_LOADABLE: return "loadable";
    case SS_LOADABLE_MIGRATED: return "loadable_migrated";
    case SS_NEWER: return "newer";
    case SS_OTHER_DISC: return "other_disc";
    case SS_TOO_OLD: return "too_old";
    case SS_DAMAGED: return "damaged";
    }
    return "unknown";
}

/* CRC-32 as zlib computes it (reflected polynomial 0xEDB88320, init and final XOR 0xFFFFFFFF). Slice-by-8: eight bytes
 * per step through eight tables, read byte by byte (any host byte order); the same result as the byte-table loop at a
 * few times its speed (an autosave checksums ~3.8 MB on the main thread, plan 006 P1). */
#include "ssfile_crc.h"

uint32_t ss_crc32(const uint8_t *p, size_t n) {
    const uint32_t (*t)[256] = crc_tables;
    uint32_t c = 0xFFFFFFFFu;
    for (; n >= 8; p += 8, n -= 8) {
        uint32_t lo = c ^ ((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
        uint32_t hi = (uint32_t)p[4] | (uint32_t)p[5] << 8 | (uint32_t)p[6] << 16 | (uint32_t)p[7] << 24;
        c = t[7][lo & 0xFFu] ^ t[6][(lo >> 8) & 0xFFu] ^ t[5][(lo >> 16) & 0xFFu] ^ t[4][lo >> 24] ^ t[3][hi & 0xFFu] ^
            t[2][(hi >> 8) & 0xFFu] ^ t[1][(hi >> 16) & 0xFFu] ^ t[0][hi >> 24];
    }
    for (; n; p++, n--) c = t[0][(c ^ *p) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ---- the header ---- */

static int is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

/* n lowercase hex digits at s into *v; -> the characters used, 0 if they are not all hex. */
static size_t hex_field(const char *s, size_t n, uint64_t *v) {
    *v = 0;
    for (size_t i = 0; i < n; i++) {
        if (!is_hex(s[i])) return 0;
        *v = *v << 4 | (uint64_t)(s[i] <= '9' ? s[i] - '0' : s[i] - 'a' + 10);
    }
    return n;
}

/* The format-2 build string, exactly "exe <16 lowercase hex> disc <16 lowercase hex> <decimal>" as boot_core.c's
 * snprintf("exe %016llx disc %016llx %u") wrote it: no sign, no leading zero, no overflow, nothing after. 0 or -1. */
static int parse_build2(const char *s, uint64_t *exe, uint64_t *disc, uint32_t *sectors) {
    size_t i = 0;
    uint64_t v = 0;
    if (strncmp(s, "exe ", 4)) return -1;
    i = 4;
    if (!hex_field(s + i, 16, exe)) return -1;
    i += 16;
    if (strncmp(s + i, " disc ", 6)) return -1;
    i += 6;
    if (!hex_field(s + i, 16, disc)) return -1;
    i += 16;
    if (s[i++] != ' ') return -1;
    if (s[i] < '0' || s[i] > '9' || (s[i] == '0' && s[i + 1] >= '0' && s[i + 1] <= '9')) return -1;
    while (s[i] >= '0' && s[i] <= '9') {
        v = v * 10u + (uint64_t)(s[i++] - '0');
        if (v > 0xFFFFFFFFu) return -1;
    }
    if (s[i] != '\0') return -1;
    *sectors = (uint32_t)v;
    return 0;
}

int ss_header(const uint8_t *buf, size_t n, SsHeader *h, char *why, size_t whyn) {
    uint32_t format, hb;
    if (n < 16) FAIL(-1, "%zu bytes, too short to be a save state", n);
    if (memcmp(buf, MAGIC, 8)) FAIL(-1, "not a save state");
    format = rd32(buf + 8);
    hb = rd32(buf + 12);
    memset(h, 0, sizeof *h);
    h->format = format;
    if (format < SS_FORMAT_OLDEST)
        FAIL(-1, "format version %u is an older format this build no longer reads (it reads %u-%u)", format,
             SS_FORMAT_OLDEST, SS_FORMAT);
    if (format == 2) {
        char build[SS_PROV_LEN];
        uint64_t exe;
        if (hb != SS_HDR2_BYTES) FAIL(-1, "header of %u bytes, expected %u", hb, SS_HDR2_BYTES);
        if (n < SS_HDR2_BYTES) FAIL(-1, "%zu bytes, too short to be a save state", n);
        memcpy(build, buf + 16, SS_PROV_LEN);
        if (!memchr(build, 0, SS_PROV_LEN)) FAIL(-1, "build id is not terminated");
        if (parse_build2(build, &exe, &h->disc_hash, &h->disc_sectors))
            FAIL(-1, "format-2 build id \"%s\" does not name a disc", build);
        h->frame = rd32(buf + 16 + SS_PROV_LEN);
        h->sections = rd32(buf + 16 + SS_PROV_LEN + 4);
        snprintf(h->provenance, sizeof h->provenance, "exe %016llx (format 2)", (unsigned long long)exe);
        return 0;
    }
    /* format 3, or a newer one read through the fields it keeps at offsets 0-99 */
    if (format == SS_FORMAT ? hb != SS_HDR_BYTES : hb < SS_HDR_BYTES)
        FAIL(-1, "header of %u bytes, expected %u", hb, SS_HDR_BYTES);
    if (n < SS_HDR_BYTES) FAIL(-1, "%zu bytes, too short to be a save state", n);
    if (!memchr(buf + 36, 0, SS_PROV_LEN)) FAIL(-1, "provenance is not terminated");
    h->disc_hash = rd64(buf + 16);
    h->disc_sectors = rd32(buf + 24);
    h->frame = rd32(buf + 28);
    h->sections = rd32(buf + 32);
    memcpy(h->provenance, buf + 36, SS_PROV_LEN);
    return 0;
}

void ss_write_header(uint8_t out[SS_HDR_BYTES], const SsDisc *disc, const char *prov, uint32_t frame, uint32_t sections) {
    size_t pl = strlen(prov);
    memset(out, 0, SS_HDR_BYTES);
    memcpy(out, MAGIC, 8);
    wr32(out + 8, SS_FORMAT);
    wr32(out + 12, SS_HDR_BYTES);
    wr64(out + 16, disc->hash);
    wr32(out + 24, disc->sectors);
    wr32(out + 28, frame);
    wr32(out + 32, sections);
    memcpy(out + 36, prov, pl < SS_PROV_LEN - 1 ? pl : SS_PROV_LEN - 1);
}

/* ---- the sections ---- */

static const SsSecMig *find_step(const SsTable *t, const char *tag, uint32_t from) {
    for (size_t i = 0; i < t->nmig; i++)
        if (!memcmp(t->mig[i].tag, tag, 4) && t->mig[i].from == from) return &t->mig[i];
    return NULL;
}

/* A growable output image. */
typedef struct Out {
    uint8_t *p;
    size_t n, cap;
} Out;

static int out_put(Out *o, const void *src, size_t n) {
    if (o->cap - o->n < n) {
        size_t cap = o->cap ? o->cap : 1u << 16;
        uint8_t *g;
        while (cap - o->n < n) cap *= 2;
        if (!(g = (uint8_t *)realloc(o->p, cap))) return -1;
        o->p = g;
        o->cap = cap;
    }
    memcpy(o->p + o->n, src, n);
    o->n += n;
    return 0;
}

/* The strict check of every section of a format-3 image buf (n bytes, its header checked already; prov names who made
 * it), in file order, each section in turn: tag, newer version, too old / no step, cut short, checksum, then its
 * migration steps and fixed_len. Bytes after the last section are checked last. The first failure decides the class.
 * When it loads and o is not NULL, o receives the image with every section at its current version (o->n must be 0):
 * the header as it is, sections at their version byte for byte, migrated sections with their new version, length and
 * CRC. *migrated: 1 if any section was older. */
static SsClass walk(const uint8_t *buf, size_t n, const SsTable *t, const char *prov, Out *o, int *migrated, char *why,
                    size_t whyn) {
    size_t off = SS_HDR_BYTES;
    *migrated = 0;
    if (rd32(buf + 32) != t->nsec) FAIL(SS_DAMAGED, "%u sections, this build has %u", rd32(buf + 32), (unsigned)t->nsec);
    if (o && out_put(o, buf, SS_HDR_BYTES)) FAIL(SS_DAMAGED, "out of memory");
    for (size_t i = 0; i < t->nsec; i++) {
        const SsSecDef *d = &t->sec[i];
        const uint8_t *s = buf + off;
        uint32_t ver, len;
        if (n - off < SS_SEC_HDR) FAIL(SS_DAMAGED, "file ends before section %.4s", d->tag);
        if (memcmp(s, d->tag, 4)) FAIL(SS_DAMAGED, "section %zu is %.4s, expected %.4s", i, (const char *)s, d->tag);
        ver = rd32(s + 4);
        len = rd32(s + 8);
        if (ver > d->version)
            FAIL(SS_NEWER, "section %.4s version %u is newer than this build's %u (saved by a newer version, made by %s)",
                 d->tag, ver, d->version, prov);
        if (ver < d->oldest)
            FAIL(SS_TOO_OLD, "section %.4s version %u is older than this build reads (it reads %u-%u)", d->tag, ver,
                 d->oldest, d->version);
        for (uint32_t v = ver; v < d->version; v++)
            if (!find_step(t, d->tag, v))
                FAIL(SS_TOO_OLD, "section %.4s version %u has no migration to version %u", d->tag, v, v + 1u);
        if (n - off - SS_SEC_HDR < len) FAIL(SS_DAMAGED, "section %.4s is cut short", d->tag);
        if (ss_crc32(s + SS_SEC_HDR, len) != rd32(s + 12))
            FAIL(SS_DAMAGED, "section %.4s is damaged (its checksum does not match)", d->tag);
        if (ver == d->version) {
            if (d->fixed_len && len != d->fixed_len)
                FAIL(SS_DAMAGED, "section %.4s is %u bytes, expected %u", d->tag, len, d->fixed_len);
            if (o && out_put(o, s, SS_SEC_HDR + (size_t)len)) FAIL(SS_DAMAGED, "out of memory");
        } else { /* the steps from ver to d->version, each on its own copy */
            uint8_t *body = (uint8_t *)malloc(len ? len : 1u), hdr[SS_SEC_HDR];
            uint32_t blen = len;
            int bad;
            if (!body) FAIL(SS_DAMAGED, "out of memory");
            memcpy(body, s + SS_SEC_HDR, len);
            for (uint32_t v = ver; v < d->version; v++) {
                char err[160] = "";
                uint8_t *nb = NULL;
                uint32_t nl = 0;
                if (find_step(t, d->tag, v)->fn(body, blen, &nb, &nl, err, sizeof err)) {
                    free(body);
                    free(nb);
                    FAIL(SS_DAMAGED, "section %.4s: migration from version %u failed: %s", d->tag, v, err);
                }
                free(body);
                body = nb;
                blen = nl;
            }
            if (d->fixed_len && blen != d->fixed_len) {
                free(body);
                FAIL(SS_DAMAGED, "section %.4s is %u bytes after migration, expected %u", d->tag, blen, d->fixed_len);
            }
            memcpy(hdr, d->tag, 4);
            wr32(hdr + 4, d->version);
            wr32(hdr + 8, blen);
            wr32(hdr + 12, ss_crc32(body, blen));
            bad = o && (out_put(o, hdr, SS_SEC_HDR) || out_put(o, body, blen));
            free(body);
            if (bad) FAIL(SS_DAMAGED, "out of memory");
            *migrated = 1;
        }
        off += SS_SEC_HDR + len;
    }
    if (off != n) FAIL(SS_DAMAGED, "%zu bytes after the last section", n - off);
    return *migrated ? SS_LOADABLE_MIGRATED : SS_LOADABLE;
}

SsClass ss_prepare(const uint8_t *buf, size_t n, const SsTable *t, const SsDisc *disc, uint8_t **out, size_t *outn,
                   char *why, size_t whyn) {
    SsHeader h;
    SsClass k;
    Out o = {NULL, 0, 0};
    const uint8_t *img = buf;
    uint8_t *conv = NULL;
    size_t cn = n;
    uint32_t format;
    int migrated;
    *out = NULL;
    *outn = 0;
    if (n < 16) FAIL(SS_DAMAGED, "%zu bytes, too short to be a save state", n);
    if (memcmp(buf, MAGIC, 8)) FAIL(SS_DAMAGED, "not a save state");
    format = rd32(buf + 8);
    if (format > SS_FORMAT)
        FAIL(SS_NEWER, "saved by a newer version (format %u; this build reads %u-%u; made by %s)", format,
             SS_FORMAT_OLDEST, SS_FORMAT, ss_header(buf, n, &h, NULL, 0) ? "unknown" : h.provenance);
    if (format < SS_FORMAT_OLDEST)
        FAIL(SS_TOO_OLD, "format version %u is an older format this build no longer reads (it reads %u-%u)", format,
             SS_FORMAT_OLDEST, SS_FORMAT);
    if (ss_header(buf, n, &h, why, whyn)) return SS_DAMAGED;
    if (h.disc_hash != disc->hash || h.disc_sectors != disc->sectors)
        FAIL(SS_OTHER_DISC, "saved with another disc (disc %016llx %u, this is %016llx %u)",
             (unsigned long long)h.disc_hash, h.disc_sectors, (unsigned long long)disc->hash, disc->sectors);
    if (format == 2) { /* format 2 -> 3: the header from the parsed one, every section byte for byte */
        SsDisc fd = {h.disc_hash, h.disc_sectors};
        cn = n - SS_HDR2_BYTES + SS_HDR_BYTES;
        if (!(conv = (uint8_t *)malloc(cn))) FAIL(SS_DAMAGED, "out of memory");
        ss_write_header(conv, &fd, h.provenance, h.frame, h.sections);
        memcpy(conv + SS_HDR_BYTES, buf + SS_HDR2_BYTES, n - SS_HDR2_BYTES);
        img = conv;
    }
    k = walk(img, cn, t, h.provenance, &o, &migrated, why, whyn);
    free(conv);
    if (k != SS_LOADABLE && k != SS_LOADABLE_MIGRATED) {
        free(o.p);
        return k;
    }
    if (migrated) { /* the migrated copy passes the full current check: new CRCs, fixed lengths, every version current */
        char again[200];
        if (walk(o.p, o.n, t, h.provenance, NULL, &migrated, again, sizeof again) != SS_LOADABLE) {
            free(o.p);
            FAIL(SS_DAMAGED, "after migration: %s", again);
        }
    }
    *out = o.p;
    *outn = o.n;
    return format == SS_FORMAT && k == SS_LOADABLE ? SS_LOADABLE : SS_LOADABLE_MIGRATED;
}

SsClass ss_probe(const uint8_t *buf, size_t n, const SsTable *t, const SsDisc *disc, char *why, size_t whyn) {
    uint8_t *out;
    size_t outn;
    SsClass k = ss_prepare(buf, n, t, disc, &out, &outn, why, whyn);
    free(out);
    return k;
}
