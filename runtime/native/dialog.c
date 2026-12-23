/* Dialogue conveniences (F-DIALOG): text speed, auto-advance, cutscene skip, seen history. Contract: dialog.h; engine
 * facts: docs/DIALOGUE.md. Needs only rt.h's memory access, input.h's types and the options in assist.h (no SDL, no
 * other runtime file), so native/dialogtest.c builds it alone with assist.c. */
#include "dialog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "assist.h"

#define RAM_LO 0x80000000u
#define RAM_HI (0x80000000u + RT_RAM_SIZE) /* exclusive; 0x80200000 in the 2 MB build */
#define MAP_BOOT 0x000u
#define MAP_TITLE 0x27Eu
#define MAP_SELECT 0x113u

/* Window fields (dialog.h). */
#define W_ACTIVE 0x00u
#define W_STATE 0x01u
#define W_CPT 0x11u
#define W_PAUSE 0x18u
#define W_TIMED 0x1Bu
#define W_LEFT 0x28u
#define W_PTR 0x2Cu

/* ---------------------------------------------------------------- seen history */

#define SEEN_MAGIC "TOFSEEN1"
#define SEEN_HDR 16u
#define PATH_MAX_LEN 1000u

static unsigned long long *seen;
static unsigned seen_n, seen_cap;
static char seen_path[PATH_MAX_LEN + 8]; /* "" = memory only */
static int seen_warned;

static u32 crc32_bytes(const unsigned char *p, size_t n) {
    u32 c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return c ^ 0xFFFFFFFFu;
}

static void put32(unsigned char *p, u32 v) {
    for (int i = 0; i < 4; i++) p[i] = (unsigned char)(v >> (8 * i));
}
static u32 get32(const unsigned char *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void put64(unsigned char *p, unsigned long long v) {
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)(v >> (8 * i));
}
static unsigned long long get64(const unsigned char *p) {
    unsigned long long v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

/* The whole file as it should be now: through "<path>.tmp", then the old file removed and the new one renamed in. The
 * CRT has no replacing rename; a crash between the remove and the rename leaves only the .tmp, which
 * dialog_seen_open picks up. */
static int seen_write(void) {
    char tmp[sizeof seen_path + 8];
    size_t len = SEEN_HDR + (size_t)seen_n * 8u;
    unsigned char *buf;
    FILE *f;
    int bad;
    if (!seen_path[0]) return 0;
    if (!(buf = (unsigned char *)malloc(len))) return -1;
    memcpy(buf, SEEN_MAGIC, 8);
    put32(buf + 8, seen_n);
    for (unsigned i = 0; i < seen_n; i++) put64(buf + SEEN_HDR + 8u * i, seen[i]);
    put32(buf + 12, crc32_bytes(buf + SEEN_HDR, len - SEEN_HDR));
    snprintf(tmp, sizeof tmp, "%s.tmp", seen_path);
    bad = !(f = fopen(tmp, "wb")) || fwrite(buf, 1, len, f) != len;
    if (f && fclose(f)) bad = 1;
    free(buf);
    if (!bad) {
        remove(seen_path);
        bad = rename(tmp, seen_path) != 0;
    }
    if (bad) {
        remove(tmp);
        if (!seen_warned++) fprintf(stderr, "r3: warning: cannot write the seen history %s\n", seen_path);
        return -1;
    }
    return 0;
}

/* 0 = valid (ids loaded), -1 = not a valid history file. */
static int seen_parse(const unsigned char *b, size_t len) {
    u32 n;
    if (len < SEEN_HDR || memcmp(b, SEEN_MAGIC, 8)) return -1;
    n = get32(b + 8);
    if ((size_t)n > (len - SEEN_HDR) / 8u || len != SEEN_HDR + (size_t)n * 8u) return -1;
    if (crc32_bytes(b + SEEN_HDR, len - SEEN_HDR) != get32(b + 12)) return -1;
    for (u32 i = 1; i < n; i++)
        if (get64(b + SEEN_HDR + 8u * i) <= get64(b + SEEN_HDR + 8u * (i - 1))) return -1;
    if (n > seen_cap) {
        unsigned long long *p = (unsigned long long *)realloc(seen, (size_t)n * sizeof *seen);
        if (!p) return -1;
        seen = p;
        seen_cap = n;
    }
    for (u32 i = 0; i < n; i++) seen[i] = get64(b + SEEN_HDR + 8u * i);
    seen_n = n;
    return 0;
}

/* 1 = the file exists (buf/len filled, caller frees), 0 = no such file, -1 = cannot read it. */
static int slurp(const char *path, unsigned char **buf, size_t *len) {
    FILE *f = fopen(path, "rb");
    long sz;
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) || (sz = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) ||
        !(*buf = (unsigned char *)malloc((size_t)sz + 1u)) || fread(*buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *len = (size_t)sz;
    return 1;
}

int dialog_seen_open(const char *path) {
    char tmp[sizeof seen_path + 8], bad[sizeof seen_path + 8];
    unsigned char *buf = NULL;
    size_t len = 0;
    int rc;
    seen_n = 0;
    seen_path[0] = 0;
    seen_warned = 0;
    if (!path) return 0;
    if (strlen(path) > PATH_MAX_LEN) return -1;
    strcpy(seen_path, path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    rc = slurp(path, &buf, &len);
    if (rc == 0) { /* a crash between seen_write's remove and rename: the .tmp is the newest whole file */
        rc = slurp(tmp, &buf, &len);
        if (rc == 1 && !seen_parse(buf, len)) {
            free(buf);
            if (rename(tmp, path)) fprintf(stderr, "r3: warning: cannot rename %s\n", tmp);
            return 0;
        }
        free(buf);
        return 0; /* no history yet (a bad .tmp is a half-written file: ignore it) */
    }
    if (rc == 1 && !seen_parse(buf, len)) {
        free(buf);
        return 0;
    }
    free(buf);
    seen_n = 0;
    snprintf(bad, sizeof bad, "%s.bad", path);
    remove(bad);
    if (rename(path, bad)) fprintf(stderr, "r3: warning: the seen history %s is not valid and cannot be renamed; starting empty\n", path);
    else fprintf(stderr, "r3: warning: the seen history %s is not valid; kept as %s, starting empty\n", path, bad);
    return 0;
}

/* Index of the first id >= key. */
static unsigned seen_find(unsigned long long key) {
    unsigned lo = 0, hi = seen_n;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2u;
        if (seen[mid] < key) lo = mid + 1u;
        else hi = mid;
    }
    return lo;
}

int dialog_seen_has(unsigned long long key) {
    unsigned i = seen_find(key);
    return i < seen_n && seen[i] == key;
}

int dialog_seen_mark(unsigned long long key) {
    unsigned i = seen_find(key);
    if (i < seen_n && seen[i] == key) return 0;
    if (seen_n == seen_cap) {
        unsigned cap = seen_cap ? seen_cap * 2u : 256u;
        unsigned long long *p = (unsigned long long *)realloc(seen, (size_t)cap * sizeof *seen);
        if (!p) return 0;
        seen = p;
        seen_cap = cap;
    }
    memmove(seen + i + 1, seen + i, (size_t)(seen_n - i) * sizeof *seen);
    seen[i] = key;
    seen_n++;
    seen_write();
    return 1;
}

unsigned dialog_seen_count(void) { return seen_n; }

int dialog_seen_clear(void) {
    seen_n = 0;
    seen_warned = 0;
    return seen_write();
}

unsigned long long dialog_hash(const unsigned char *p, size_t n) {
    unsigned long long h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001B3ull;
    }
    return h;
}

unsigned long long dialog_key_at(u32 end) {
    unsigned char buf[DLG_KEY_MAX];
    u32 s;
    if (end <= RAM_LO || end > RAM_HI) return 0;
    /* S starts at E-1 (so the message is never empty) and walks back while the byte before it is not 0x02 */
    s = end - 1u;
    while (s > RAM_LO && end - s < DLG_KEY_MAX && mem_r8(s - 1u) != 0x02u) s--;
    for (u32 a = s; a < end; a++) buf[a - s] = mem_r8(a);
    return dialog_hash(buf, end - s);
}

/* ---------------------------------------------------------------- per frame */

typedef struct Win {
    u8 state;       /* state at the last dialog_vsync (0 when inactive) */
    u32 end;        /* E of the cached key (0 = none) */
    unsigned long long key;
    u32 since;      /* video frame the current state began */
} Win;

static Win win[DLG_WIN_MAX];
static int live;
static int prompt;
static int skipping;
static u32 skip_from;
static int skip_stop;  /* Start pressed during the skip (from the input wrapper) */
static int auto_want;  /* 1 = the input wrapper pulses Cross from auto_start on */
static u32 auto_start;
static int start_prev; /* Start held at the last port 0 input */
static int start_eat;  /* a swallowed Start is still held: keep removing it until the release */

void dialog_reset(void) {
    memset(win, 0, sizeof win);
    prompt = 0;
    skipping = 0;
    skip_stop = 0;
    auto_want = 0;
    start_eat = 0;
}

static int map_is_menu(u32 map) { return map == MAP_BOOT || map == MAP_TITLE || map == MAP_SELECT; }

int dialog_in_cutscene(void) { return mem_r32(DLG_CONTROL) == 0u && !map_is_menu(mem_r32(DLG_MAP)); }

void dialog_set_live(int on) { live = on != 0; }
int dialog_live(void) { return live; }

int dialog_take_prompt(void) {
    int p = prompt;
    prompt = 0;
    return p;
}

int dialog_skipping(void) { return skipping; }

void dialog_skip_begin(u32 frame) {
    if (skipping) return;
    skipping = 1;
    skip_from = frame;
    skip_stop = 0;
    fprintf(stderr, "r3: cutscene skip from frame %u\n", (unsigned)frame);
}

static void skip_end(u32 frame, const char *why) {
    skipping = 0;
    skip_stop = 0;
    fprintf(stderr, "r3: cutscene skip ended at frame %u (%s)\n", (unsigned)frame, why);
}

void dialog_vsync(u32 frame) {
    int speed = g_assist.text_speed, choice = 0, any = 0;
    u32 n, base, map, start = 0;
    /* Off-identical: with every option off and no skip running, nothing is read or written. Seen marking runs whenever
     * any dialogue option is on (decision 8: kept simple; history then builds with any of them, also Normal speed). */
    if (speed == DLG_SPEED_NORMAL && g_assist.dialog_auto == DLG_AUTO_OFF && !g_assist.cutscene_skip && !skipping) {
        auto_want = 0; /* host state only: an option turned off at run time stops the presses at once */
        return;
    }
    if (skipping) speed = DLG_SPEED_INSTANT;
    n = mem_r32(DLG_WIN_COUNT);
    base = mem_r32(DLG_WIN_BASE);
    if (n > DLG_WIN_MAX) n = DLG_WIN_MAX;
    if (base < RAM_LO || base >= RAM_HI || base + n * DLG_WIN_SIZE > RAM_HI) n = 0;
    map = mem_r32(DLG_MAP);
    for (u32 i = 0; i < DLG_WIN_MAX; i++) {
        Win *w = &win[i];
        u32 wa = base + i * DLG_WIN_SIZE;
        u8 st = i < n && mem_r8(wa + W_ACTIVE) ? mem_r8(wa + W_STATE) : 0;
        int waits, eligible = 0;
        u32 delay = 0;
        if (st != w->state) {
            /* leaving the end wait: the message was read (whoever pressed); not during a skip (not read) */
            if (w->state == DLG_ST_END_WAIT && w->key && !skipping) dialog_seen_mark(w->key);
            w->state = st;
            w->since = frame;
        }
        if (st == DLG_ST_CHOICE) choice = 1;
        if (st == DLG_ST_PRINT || st == DLG_ST_PAGE_WAIT || st == DLG_ST_END_WAIT) {
            u32 e = mem_r32(wa + W_PTR) + mem_r32(wa + W_LEFT);
            if (e != w->end) {
                w->end = e;
                w->key = dialog_key_at(e);
            }
        } else if (st == DLG_ST_IDLE) { /* other states (open, scroll, close) keep the key; idle forgets it */
            w->end = 0;
            w->key = 0;
        }
        /* text speed: state 2, not timed with the scene, only ever faster */
        if (st == DLG_ST_PRINT && speed != DLG_SPEED_NORMAL && !mem_r8(wa + W_TIMED)) {
            u8 target = speed == DLG_SPEED_INSTANT ? (u8)DLG_INSTANT_CPT : (u8)DLG_FAST_CPT;
            if (mem_r8(wa + W_CPT) < target) mem_w8(wa + W_CPT, target);
            if (speed == DLG_SPEED_INSTANT && mem_r16(wa + W_PAUSE)) mem_w16(wa + W_PAUSE, 0);
        }
        /* auto-advance candidates */
        waits = st == DLG_ST_PAGE_WAIT || st == DLG_ST_END_WAIT;
        if (skipping) eligible = waits;
        else if (w->key && dialog_seen_has(w->key) && g_assist.dialog_auto != DLG_AUTO_OFF && (waits || st == DLG_ST_PRINT)) {
            eligible = 1;
            delay = DLG_SEEN_DELAY;
        } else if (waits && g_assist.dialog_auto == DLG_AUTO_FULL) {
            eligible = 1;
            delay = (u32)g_assist.auto_delay;
        }
        if (eligible) {
            u32 at = w->since + delay;
            if (!any || at < start) start = at;
            any = 1;
        }
    }
    /* never in a choice, never on the title or select screens (Cross there picks things) */
    auto_want = any && !choice && !map_is_menu(map);
    auto_start = start;
    if (skipping) {
        const char *why = NULL;
        if (mem_r32(DLG_CONTROL)) why = "control";
        else if (choice) why = "choice";
        else if (map_is_menu(map)) why = "title";
        else if (skip_stop) why = "start";
        else if (frame - skip_from >= DLG_SKIP_CAP) why = "cap";
        if (why) {
            skip_end(frame, why);
            auto_want = 0;
        }
    }
}

/* ---------------------------------------------------------------- input */

static InputProvider dlg_inner;

static void dialog_provider(u32 frame, int port, PadInput *in) {
    int start, edge;
    dlg_inner(frame, port, in);
    if (port != 0 || !live || !in->connected) return;
    start = (in->buttons & PAD_START) != 0;
    edge = start && !start_prev;
    start_prev = start;
    if (!start) start_eat = 0;
    if (skipping) {
        if (edge) skip_stop = 1; /* dialog_vsync ends the skip */
        if (start) start_eat = 1;
    } else if (edge && g_assist.cutscene_skip && dialog_in_cutscene()) {
        prompt = 1;
        start_eat = 1;
    }
    if (start_eat) in->buttons &= (u16)~PAD_START;
    if (auto_want && frame >= auto_start && ((frame - auto_start) & 3u) < 2u) in->buttons |= PAD_CROSS;
}

void dialog_input_wrap(void) {
    if (!input_provider || input_provider == dialog_provider) return; /* no pad: nothing to add to */
    dlg_inner = input_provider;
    input_provider = dialog_provider;
}
