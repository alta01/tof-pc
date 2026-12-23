/* tracks.json reader for the quick-menu music picker. Contract: tracks.h. A small strict JSON reader (RFC 8259 values:
 * objects, arrays, strings with escapes, numbers, true/false/null) that keeps only what the picker uses. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tracks.h"

typedef struct P {
    const char *s, *e; /* cursor, end */
    char why[160];
} P;

static int fail(P *p, const char *msg) {
    if (!p->why[0]) snprintf(p->why, sizeof p->why, "%s", msg);
    return 0;
}

static void ws(P *p) {
    while (p->s < p->e && (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r')) p->s++;
}

static int lit(P *p, const char *w) {
    size_t n = strlen(w);
    if ((size_t)(p->e - p->s) < n || memcmp(p->s, w, n)) return 0;
    p->s += n;
    return 1;
}

/* A string into buf (at most cap-1 bytes kept; longer text is still consumed). Non-ASCII becomes '?' (the menu font is
 * ASCII). *len = characters decoded. */
static int str(P *p, char *buf, size_t cap, size_t *len) {
    size_t k = 0, nch = 0;
    ws(p);
    if (p->s >= p->e || *p->s != '"') return fail(p, "a string was expected");
    p->s++;
    for (;;) {
        unsigned c;
        if (p->s >= p->e) return fail(p, "a string is not closed");
        c = (unsigned char)*p->s++;
        if (c == '"') break;
        if (c < 0x20) return fail(p, "a control character inside a string");
        if (c == '\\') {
            if (p->s >= p->e) return fail(p, "a string is not closed");
            c = (unsigned char)*p->s++;
            switch (c) {
            case '"': case '\\': case '/': break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u': {
                unsigned v = 0;
                for (int i = 0; i < 4; i++) {
                    int h = p->s < p->e ? *p->s++ : 0;
                    if (h >= '0' && h <= '9') v = v * 16 + (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') v = v * 16 + (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v = v * 16 + (unsigned)(h - 'A' + 10);
                    else return fail(p, "a bad \\u escape");
                }
                c = v;
                break;
            }
            default: return fail(p, "a bad escape in a string");
            }
        } else if (c >= 0x80) { /* a UTF-8 sequence: one character, its continuation bytes skipped */
            while (p->s < p->e && ((unsigned char)*p->s & 0xC0) == 0x80) p->s++;
        }
        if (c >= 0xDC00 && c <= 0xDFFF) continue; /* the low half of a surrogate pair: its high half counted already */
        nch++;
        if (k + 1 < cap) buf[k++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    if (cap) buf[k] = 0;
    if (len) *len = nch;
    return 1;
}

static int skip(P *p, int depth);

/* A number; *v its value. */
static int num(P *p, double *v) {
    const char *q;
    char tmp[64];
    size_t n;
    ws(p);
    q = p->s;
    if (q < p->e && *q == '-') q++;
    if (q >= p->e || *q < '0' || *q > '9') return fail(p, "a number was expected");
    if (*q == '0' && q + 1 < p->e && q[1] >= '0' && q[1] <= '9') return fail(p, "a number has a leading zero");
    while (q < p->e && *q && strchr("0123456789+-.eE", *q)) q++; /* *q first: strchr matches the terminating NUL */
    n = (size_t)(q - p->s);
    if (n >= sizeof tmp) return fail(p, "a number is too long");
    memcpy(tmp, p->s, n);
    tmp[n] = 0;
    {
        char *end;
        *v = strtod(tmp, &end);
        if (*end) return fail(p, "a malformed number");
    }
    p->s = q;
    return 1;
}

static int skip(P *p, int depth) {
    ws(p);
    if (depth > 64) return fail(p, "nested too deep");
    if (p->s >= p->e) return fail(p, "a value was expected");
    if (*p->s == '"') return str(p, NULL, 0, NULL);
    if (*p->s == '{' || *p->s == '[') {
        char close = *p->s == '{' ? '}' : ']';
        int obj = *p->s == '{';
        p->s++;
        ws(p);
        if (p->s < p->e && *p->s == close) {
            p->s++;
            return 1;
        }
        for (;;) {
            if (obj) {
                if (!str(p, NULL, 0, NULL)) return 0;
                ws(p);
                if (p->s >= p->e || *p->s++ != ':') return fail(p, "':' was expected");
            }
            if (!skip(p, depth + 1)) return 0;
            ws(p);
            if (p->s < p->e && *p->s == ',') {
                p->s++;
                continue;
            }
            if (p->s < p->e && *p->s == close) {
                p->s++;
                return 1;
            }
            return fail(p, obj ? "',' or '}' was expected" : "',' or ']' was expected");
        }
    }
    if (lit(p, "true") || lit(p, "false") || lit(p, "null")) return 1;
    {
        double d;
        return num(p, &d);
    }
}

/* Calls each(p, key, ctx) for every key of an object, the cursor on the key's value; each must consume the value. */
typedef int (*KeyFn)(P *p, const char *key, void *ctx);
static int object(P *p, KeyFn each, void *ctx) {
    char key[64];
    ws(p);
    if (p->s >= p->e || *p->s != '{') return fail(p, "an object was expected");
    p->s++;
    ws(p);
    if (p->s < p->e && *p->s == '}') {
        p->s++;
        return 1;
    }
    for (;;) {
        if (!str(p, key, sizeof key, NULL)) return 0;
        ws(p);
        if (p->s >= p->e || *p->s++ != ':') return fail(p, "':' was expected");
        if (!each(p, key, ctx)) return 0;
        ws(p);
        if (p->s < p->e && *p->s == ',') {
            p->s++;
            continue;
        }
        if (p->s < p->e && *p->s == '}') {
            p->s++;
            return 1;
        }
        return fail(p, "',' or '}' was expected");
    }
}

/* A whole number in [lo, hi]. */
static int whole(P *p, double lo, double hi, unsigned *out, const char *what) {
    double d;
    if (!num(p, &d)) return 0;
    if (d != floor(d) || d < lo || d > hi) {
        char m[96];
        snprintf(m, sizeof m, "%s is not a whole number in range", what);
        return fail(p, m);
    }
    *out = (unsigned)d;
    return 1;
}

enum { HAVE_SONG = 1, HAVE_BLBA = 2, HAVE_BSIZE = 4, HAVE_PLBA = 8, HAVE_PSIZE = 16, HAVE_ALL = 31 };
typedef struct Entry {
    Track t;
    int have_n, have_id, recomp, name_null;
} Entry;

static int recomp_key(P *p, const char *key, void *ctx) {
    Entry *e = (Entry *)ctx;
    static const char *const names[] = {"song_id", "bank_lba", "bank_size", "pack_lba", "pack_size"};
    unsigned *dst[] = {&e->t.song_id, &e->t.bank_lba, &e->t.bank_size, &e->t.pack_lba, &e->t.pack_size};
    for (int i = 0; i < 5; i++)
        if (!strcmp(key, names[i])) {
            if (!whole(p, 0, 4294967295.0, dst[i], names[i])) return 0;
            e->recomp |= 1 << i;
            return 1;
        }
    return skip(p, 1);
}

/* The render's file name (tools/audio_render.py): a bare name beside tracks.json, as tools/audio_tracks.py checks it:
 * 1-64 of A-Z a-z 0-9 _ . - ending in .wav, .ogg, .mp3 or .flac. Anything else (a path, a folder) refuses the file. */
static int file_name(P *p, char *buf, size_t cap) {
    static const char *const ext[] = {".wav", ".ogg", ".mp3", ".flac"};
    size_t len, k;
    int ok = 0;
    if (!str(p, buf, cap, &len)) return 0;
    if (len >= 1 && len <= 64 && strlen(buf) == len) {
        ok = 1;
        for (k = 0; k < len; k++)
            if (!((buf[k] >= 'A' && buf[k] <= 'Z') || (buf[k] >= 'a' && buf[k] <= 'z') || (buf[k] >= '0' && buf[k] <= '9') ||
                  buf[k] == '_' || buf[k] == '.' || buf[k] == '-'))
                ok = 0;
        if (ok) {
            ok = 0;
            for (k = 0; k < 4; k++) {
                size_t n = strlen(ext[k]);
                if (len > n) {
                    const char *t = buf + len - n;
                    size_t i = 0;
                    while (i < n && (t[i] | 0x20) == ext[k][i]) i++; /* case-insensitive: the extensions are lower case */
                    if (i == n) ok = 1;
                }
            }
        }
    }
    if (!ok) {
        buf[0] = 0;
        return fail(p, "a file is not a bare .wav/.ogg/.mp3/.flac name");
    }
    return 1;
}

static int music_key(P *p, const char *key, void *ctx) {
    Entry *e = (Entry *)ctx;
    if (!strcmp(key, "n")) {
        unsigned n;
        if (!whole(p, 1, 1e9, &n, "n")) return 0;
        e->t.n = (int)n;
        e->have_n = 1;
        return 1;
    }
    if (!strcmp(key, "id")) {
        size_t len;
        if (!str(p, e->t.id, sizeof e->t.id, &len)) return 0;
        if (len < 1 || len > 32) return fail(p, "an id is not 1-32 characters");
        e->have_id = 1;
        return 1;
    }
    if (!strcmp(key, "name")) {
        size_t len;
        ws(p);
        if (lit(p, "null")) {
            e->name_null = 1;
            e->t.label[0] = 0;
            return 1;
        }
        if (!str(p, e->t.label, sizeof e->t.label, &len)) return 0;
        if (len < 1 || len > 60) return fail(p, "a name is not null or 1-60 characters");
        e->name_null = 0;
        return 1;
    }
    if (!strcmp(key, "file")) return file_name(p, e->t.file, sizeof e->t.file);
    if (!strcmp(key, "recomp")) return object(p, recomp_key, e);
    return skip(p, 1); /* group, seconds, loop, source: not the picker's */
}

typedef struct Doc {
    int format_ok, have_music;
    Entry *ents;
    int count, seen, skipped; /* count: listed; seen: all entries read; skipped: entries without a recomp object */
} Doc;

static int music_array(P *p, Doc *d) {
    ws(p);
    if (p->s >= p->e || *p->s != '[') return fail(p, "\"music\" is not a list");
    p->s++;
    ws(p);
    if (p->s < p->e && *p->s == ']') {
        p->s++;
        return 1;
    }
    for (;;) {
        Entry *e;
        char m[96];
        if (d->seen >= TRACKS_MAX) return fail(p, "more than TRACKS_MAX music entries");
        e = &d->ents[d->count];
        memset(e, 0, sizeof *e);
        e->name_null = 1;
        d->seen++;
        if (!object(p, music_key, e)) return 0;
        if (!e->have_n || !e->have_id) {
            snprintf(m, sizeof m, "music entry %d has no n or no id", d->count + 1);
            return fail(p, m);
        }
        if (!e->recomp) { /* no music_request values at all (a song that cannot be started): left out, not fatal */
            d->skipped++;
            goto next;
        }
        if (e->recomp != HAVE_ALL) {
            snprintf(m, sizeof m, "music %s: recomp lacks a music_request value", e->t.id);
            return fail(p, m);
        }
        e->t.named = !e->name_null;
        if (e->name_null) snprintf(e->t.label, sizeof e->t.label, "Music %d", e->t.n);
        d->count++;
    next:
        ws(p);
        if (p->s < p->e && *p->s == ',') {
            p->s++;
            continue;
        }
        if (p->s < p->e && *p->s == ']') {
            p->s++;
            return 1;
        }
        return fail(p, "',' or ']' was expected");
    }
}

static int top_key(P *p, const char *key, void *ctx) {
    Doc *d = (Doc *)ctx;
    if (!strcmp(key, "format")) {
        char f[32];
        size_t len;
        if (!str(p, f, sizeof f, &len)) return 0;
        d->format_ok = len == strlen(TRACKS_FORMAT) && !strcmp(f, TRACKS_FORMAT);
        if (!d->format_ok) return fail(p, "format is not \"" TRACKS_FORMAT "\"");
        return 1;
    }
    if (!strcmp(key, "music")) {
        d->have_music = 1;
        return music_array(p, d);
    }
    return skip(p, 1); /* tool, sfx */
}

static int by_n(const void *a, const void *b) { return ((const Track *)a)->n - ((const Track *)b)->n; }

void tracks_free(TrackList *l) {
    free(l->t);
    l->t = NULL;
    l->count = 0;
    l->skipped = 0;
}

const char *tracks_load(const char *path, TrackList *out) {
    static char why[400];
    FILE *f;
    long size;
    char *buf = NULL;
    Doc d = {0};
    P p = {0};
    tracks_free(out);
    why[0] = 0;
    if (!path || !(f = fopen(path, "rb"))) {
        snprintf(why, sizeof why, "no track list at %s (run tools/audio_scan.py tracks)", path ? path : "(none)");
        return why;
    }
    if (fseek(f, 0, SEEK_END) || (size = ftell(f)) < 0 || (unsigned long)size > TRACKS_MAX_BYTES || fseek(f, 0, SEEK_SET) ||
        !(buf = (char *)malloc((size_t)size + 1)) || fread(buf, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(buf);
        snprintf(why, sizeof why, "%s: cannot read it (or larger than %u bytes)", path, TRACKS_MAX_BYTES);
        return why;
    }
    fclose(f);
    if (!(d.ents = (Entry *)malloc(sizeof(Entry) * TRACKS_MAX))) {
        free(buf);
        return "out of memory";
    }
    p.s = buf;
    p.e = buf + size;
    if (p.e - p.s >= 3 && !memcmp(p.s, "\xEF\xBB\xBF", 3)) p.s += 3; /* a UTF-8 byte-order mark */
    if (object(&p, top_key, &d)) {
        ws(&p);
        if (p.s != p.e) fail(&p, "text after the document");
        else if (!d.format_ok) fail(&p, "no \"format\"");
        else if (!d.have_music) fail(&p, "no \"music\" list");
    }
    if (!p.why[0]) {
        for (int i = 0; i < d.count && !p.why[0]; i++)
            for (int j = 0; j < i; j++)
                if (d.ents[i].t.n == d.ents[j].t.n) {
                    snprintf(p.why, sizeof p.why, "two music entries have n %d", d.ents[i].t.n);
                    break;
                }
    }
    if (!p.why[0] && d.count && !(out->t = (Track *)malloc(sizeof(Track) * (size_t)d.count))) fail(&p, "out of memory");
    if (p.why[0]) {
        snprintf(why, sizeof why, "%s: %s (byte %ld)", path, p.why, (long)(p.s - buf));
        free(d.ents);
        free(buf);
        return why;
    }
    for (int i = 0; i < d.count; i++) out->t[i] = d.ents[i].t;
    out->count = d.count;
    out->skipped = d.skipped;
    qsort(out->t, (size_t)out->count, sizeof(Track), by_n);
    free(d.ents);
    free(buf);
    return NULL;
}
