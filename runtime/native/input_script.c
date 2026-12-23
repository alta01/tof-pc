/* Input script player and recorder (R4 Track A, runtime part, no SDL).
 *
 * Script format (text, one line per change, port 0 only):
 *     <video_frame> [TOKEN ...]
 * A line holds from its frame until the next line. Before the first line the pad is connected,
 * digital, no button pressed, sticks centred (the same state a recorder assumes as "previous").
 * TOKEN is one of
 *     SELECT L3 R3 START UP RIGHT DOWN LEFT L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE   a pressed button
 *     ANALOG                      report the analog pad (0x73) instead of the digital one (0x41)
 *     LX=h RX=h LY=h RY=h         stick axes, 1-2 hex digits, 0x80 = centre; needs ANALOG
 *     DISC                        no controller (0xFF); must stand alone
 * (DISC is an addition to the format in input.h so that a session without a pad can be recorded.)
 * Blank lines and lines whose first non-blank character is '#' are skipped. Anything else is
 * refused: an unknown token, a repeated token, a frame that is not greater than the previous one,
 * bad hex, a missing frame number. Refusal prints "input: <path>:<line>: <reason>" on stderr and
 * the open returns -1 (the whole file is checked at open, so a bad line is never half-played).
 * A line may end in CR LF.
 *
 * The recorder wraps whatever input_provider is installed when input_record_open runs and writes a
 * line only when what the game is given changes (compared on the encoded state: sticks only count
 * while ANALOG). Replaying a recording through input_script_open gives the same pad buffers frame
 * for frame. The first line is written at the first frame whose state differs from the default
 * above, so an idle connected pad records nothing and a disconnected one records "<frame> DISC". */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input.h"

#define NBUTTONS 16

static const char *const button_names[NBUTTONS] = {"SELECT", "L3", "R3", "START", "UP", "RIGHT", "DOWN", "LEFT",
                                                   "L2", "R2", "L1", "R1", "TRIANGLE", "CIRCLE", "CROSS", "SQUARE"};

typedef struct Step {
    u32 frame;
    PadInput st;
} Step;

static Step *steps;
static size_t n_steps, cap_steps;

static void state_default(PadInput *p) {
    memset(p, 0, sizeof *p);
    p->connected = 1;
    p->rx = p->ry = p->lx = p->ly = 0x80;
}

/* The part of a provider answer that reaches the pad buffer. */
static void state_normalize(PadInput *p) {
    if (!p->connected) {
        memset(p, 0, sizeof *p);
        return;
    }
    p->connected = 1;
    p->analog = p->analog ? 1 : 0;
    if (!p->analog) p->rx = p->ry = p->lx = p->ly = 0x80;
}

static int state_equal(const PadInput *a, const PadInput *b) {
    return a->buttons == b->buttons && a->rx == b->rx && a->ry == b->ry && a->lx == b->lx && a->ly == b->ly &&
           a->analog == b->analog && a->connected == b->connected;
}

/* ---- parser ---- */
static int bad(const char *path, int line, const char *msg, const char *arg) {
    fprintf(stderr, "input: %s:%d: ", path, line);
    fprintf(stderr, msg, arg);
    fputc('\n', stderr);
    return -1;
}

static int hexval(int ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

/* One line into *out. Returns 0 = step parsed, 1 = skipped (blank/comment), -1 = bad (message
 * printed). prev_frame < 0 means there is no previous line. */
static int parse_line(const char *path, int ln, char *s, long long prev_frame, Step *out) {
    char *tok, *save;
    unsigned long long fr = 0;
    unsigned seen_mask = 0, seen_axes = 0;
    int seen_analog = 0, seen_disc = 0;
    size_t len = strlen(s);
    while (len && (s[len - 1] == '\n' || s[len - 1] == '\r')) s[--len] = 0;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)s[i] < 0x20 && s[i] != '\t') return bad(path, ln, "control character in line%s", "");
    tok = s;
    while (*tok == ' ' || *tok == '\t') tok++;
    if (!*tok || *tok == '#') return 1;
    state_default(&out->st);
    /* frame number: decimal digits only */
    {
        char *e = tok;
        if (*e < '0' || *e > '9') return bad(path, ln, "line must start with a decimal frame number, not '%s'", tok);
        while (*e >= '0' && *e <= '9') {
            fr = fr * 10 + (unsigned)(*e - '0');
            if (fr > 0xFFFFFFFFull) return bad(path, ln, "frame number does not fit 32 bits%s", "");
            e++;
        }
        {
            char num[24];
            size_t n = (size_t)(e - tok) < sizeof num - 1 ? (size_t)(e - tok) : sizeof num - 1;
            memcpy(num, tok, n);
            num[n] = 0;
            if (*e && *e != ' ' && *e != '\t') {
                const char *w = e;
                while (*w && *w != ' ' && *w != '\t') w++;
                n = (size_t)(w - tok) < sizeof num - 1 ? (size_t)(w - tok) : sizeof num - 1;
                memcpy(num, tok, n);
                num[n] = 0;
                return bad(path, ln, "bad frame number '%s'", num);
            }
            if ((long long)fr <= prev_frame)
                return bad(path, ln, "frame %s is not greater than the previous line", num);
        }
        out->frame = (u32)fr;
        tok = e;
    }
    for (tok = strtok_s(tok, " \t", &save); tok; tok = strtok_s(NULL, " \t", &save)) {
        int b;
        for (b = 0; b < NBUTTONS; b++)
            if (!strcmp(tok, button_names[b])) break;
        if (b < NBUTTONS) {
            if (seen_mask & (1u << b)) return bad(path, ln, "button '%s' given twice", tok);
            seen_mask |= 1u << b;
            out->st.buttons |= (u16)(1u << b);
        } else if (!strcmp(tok, "ANALOG")) {
            if (seen_analog) return bad(path, ln, "'%s' given twice", tok);
            seen_analog = 1;
            out->st.analog = 1;
        } else if (!strcmp(tok, "DISC")) {
            if (seen_disc) return bad(path, ln, "'%s' given twice", tok);
            seen_disc = 1;
        } else if ((tok[0] == 'L' || tok[0] == 'R') && (tok[1] == 'X' || tok[1] == 'Y') && tok[2] == '=') {
            int h0 = hexval((unsigned char)tok[3]), h1;
            unsigned v;
            u8 *dst = tok[0] == 'L' ? (tok[1] == 'X' ? &out->st.lx : &out->st.ly)
                                    : (tok[1] == 'X' ? &out->st.rx : &out->st.ry);
            unsigned bit = (tok[0] == 'L' ? 0u : 2u) + (tok[1] == 'X' ? 0u : 1u);
            if (h0 < 0) return bad(path, ln, "bad hex value in '%s'", tok);
            v = (unsigned)h0;
            if (tok[4]) {
                h1 = hexval((unsigned char)tok[4]);
                if (h1 < 0 || tok[5]) return bad(path, ln, "bad hex value in '%s'", tok);
                v = v * 16 + (unsigned)h1;
            }
            if (seen_axes & (1u << bit)) return bad(path, ln, "axis '%s' given twice", tok);
            seen_axes |= 1u << bit;
            *dst = (u8)v;
        } else {
            return bad(path, ln, "unknown token '%s'", tok);
        }
    }
    if (seen_axes && !seen_analog) return bad(path, ln, "stick values need ANALOG on the same line%s", "");
    if (seen_disc) {
        if (seen_mask || seen_analog || seen_axes) return bad(path, ln, "DISC must stand alone%s", "");
        memset(&out->st, 0, sizeof out->st);
    }
    state_normalize(&out->st);
    return 0;
}

static void script_provider(u32 frame, int port, PadInput *in) {
    size_t lo = 0, hi = n_steps;
    if (port != 0) {
        memset(in, 0, sizeof *in);
        return;
    }
    /* last step with step.frame <= frame */
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (steps[mid].frame <= frame) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) state_default(in);
    else *in = steps[lo - 1].st;
}

/* ---- recorder (declared first: input_script_open must see whether it is active) ---- */
static FILE *rec;
static InputProvider rec_inner;
static PadInput rec_prev;
static long long rec_last_frame;
static void rec_provider(u32 frame, int port, PadInput *in);
static char rec_line[512]; /* one recorded line: frame, 16 button names, ANALOG and four axes fit easily */
static size_t rec_n;

/* rt.c: one flushed log line, synchronous or through the writer thread. Declared here, not in rtx.h:
 * headers are part of the decomp cache key. */
void rt_io_line(FILE *f, const char *s, size_t n);
void rt_io_drain(void);

static void rput(const char *fmt, ...) {
    va_list ap;
    int k;
    va_start(ap, fmt);
    k = vsnprintf(rec_line + rec_n, sizeof rec_line - rec_n, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= sizeof rec_line - rec_n) rt_abort("input: recorder: line longer than %u bytes", (unsigned)sizeof rec_line);
    rec_n += (size_t)k;
}

int input_script_open(const char *path) {
    FILE *f = fopen(path, "rb");
    char line[512];
    int ln = 0;
    long long prev = -1;
    Step st;
    if (!f) {
        fprintf(stderr, "input: cannot open script %s\n", path);
        return -1;
    }
    free(steps);
    steps = NULL;
    n_steps = cap_steps = 0;
    while (fgets(line, sizeof line, f)) {
        int r;
        ln++;
        if (!strchr(line, '\n') && !feof(f)) {
            fclose(f);
            return bad(path, ln, "line longer than %s characters", "510");
        }
        r = parse_line(path, ln, line, prev, &st);
        if (r < 0) {
            fclose(f);
            free(steps);
            steps = NULL;
            n_steps = cap_steps = 0;
            return -1;
        }
        if (r == 1) continue;
        if (n_steps == cap_steps) {
            cap_steps = cap_steps ? cap_steps * 2 : 64;
            steps = (Step *)realloc(steps, cap_steps * sizeof *steps);
            if (!steps) rt_abort("input: out of memory reading %s", path);
        }
        steps[n_steps++] = st;
        prev = st.frame;
    }
    fclose(f);
    if (input_provider == rec_provider) rec_inner = script_provider;
    else input_provider = script_provider;
    return 0;
}

static void rec_provider(u32 frame, int port, PadInput *in) {
    PadInput cur;
    if (rec_inner) rec_inner(frame, port, in);
    else memset(in, 0, sizeof *in);
    if (port == 1) {
        if (in->connected)
            rt_abort("input: recorder: port 1 is connected at frame %u; the script format is port 0 only", frame);
        return;
    }
    if (port != 0) return;
    cur = *in;
    state_normalize(&cur);
    if ((long long)frame <= rec_last_frame)
        rt_abort("input: recorder: frame %u is not greater than the last one (%lld)", frame, rec_last_frame);
    rec_last_frame = frame;
    if (state_equal(&cur, &rec_prev)) return;
    rec_prev = cur;
    rec_n = 0;
    rput("%u", frame);
    if (!cur.connected) {
        rput(" DISC");
    } else {
        for (int b = 0; b < NBUTTONS; b++)
            if (cur.buttons & (1u << b)) rput(" %s", button_names[b]);
        if (cur.analog) {
            rput(" ANALOG");
            if (cur.rx != 0x80) rput(" RX=%02x", cur.rx);
            if (cur.ry != 0x80) rput(" RY=%02x", cur.ry);
            if (cur.lx != 0x80) rput(" LX=%02x", cur.lx);
            if (cur.ly != 0x80) rput(" LY=%02x", cur.ly);
        }
    }
    rput("\n");
    rt_io_line(rec, rec_line, rec_n); /* one flushed line (rt.c: synchronous, or r3's log writer thread) */
}

int input_record_open(const char *path) {
    if (rec) input_record_close();
    rec = fopen(path, "wb");
    if (!rec) {
        fprintf(stderr, "input: cannot open %s for recording\n", path);
        return -1;
    }
    rec_inner = input_provider;
    input_provider = rec_provider;
    state_default(&rec_prev);
    rec_last_frame = -1;
    return 0;
}

void input_record_segment(const char *text) {
    if (!rec) return;
    rec_n = 0;
    rput("#%s\n", text);
    rt_io_line(rec, rec_line, rec_n);
    state_default(&rec_prev);
    rec_last_frame = -1;
}

void input_record_close(void) {
    if (!rec) return;
    rt_io_drain(); /* queued recorded lines reach the file before it is closed */
    fclose(rec);
    rec = NULL;
    if (input_provider == rec_provider) input_provider = rec_inner;
    rec_inner = NULL;
}

/* Save state (savestate.h). Saves nothing: the player keeps no replay position. script_provider looks the step up
 * by the video frame it is given (binary search over steps), so a replay continues from a state as soon as the frame
 * counter (libetc's section) is restored.
 * Leaves out: steps, n_steps, cap_steps (the script, a host file reloaded by input_script_open) and rec, rec_inner,
 * rec_prev, rec_last_frame, rec_line, rec_n (the recorder, a host log; it is not part of a replay). */
#include "savestate.h"

void input_script_ss(SsIo *io) {
    (void)io;
}
