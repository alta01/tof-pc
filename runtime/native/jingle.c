/* Combo bells for the Christmas costumes: see jingle.h. */
#include "jingle.h"

#include <math.h>
#include <string.h>

#include "gp0.h" /* libetc_frames */
#include "sound.h"
#include "spu.h"

#define LEN 57330u /* 1.3 s */
#define SOUNDS 8u  /* Rue's four moves, then Mint's */
#define MOVES 4u
#define VOICES 8u
#define HEROES 2u
#define RUE 0u

#define EFFECTS_OFF 0x800a7adcu /* the game's "no effect sounds" byte (tested by 80045634) */
#define MINT_DELAY 1475u        /* samples from the hit to her bell */
#define RUE_DELAY 453u          /* samples from the key-on of his hit sound to where it is heard */
#define ARMED_SPAN 1475u        /* samples after the hit in which his hit sound can be keyed on */

/* ---- synthesis ------------------------------------------------------------------------------ */
#define TAU 6.283185307179586

/* A partial of a bell: frequency ratio, level, decay factor. */
typedef struct {
    double ratio, level, decay;
} Mode;

/* A small closed bell (the first two are a split pair and beat), and a sleigh bell of a strap. */
static const Mode small_modes[] = {{1, 1, 1},       {1.009, .7, .9}, {1.53, .55, .7},
                                   {2.17, .42, .5}, {2.71, .3, .38}, {3.36, .2, .28}};
static const Mode sleigh_modes[] = {{1, .50, 1},    {1.035, .35, .9}, {2.01, .72, .95}, {2.10, .45, .85},
                                    {2.52, .50, .8}, {3.47, .62, .75}, {3.97, 1, .8},    {4.21, .8, .7}};

typedef struct {
    const Mode *mode;
    u32 modes;
    double detune, max_hz, life, attack, click_tau; /* life: decay times rendered; attack: samples of the rise */
} Kind;

static const Kind SMALL = {small_modes, 6u, .004, 17000, 7, 20, .004};
static const Kind SLEIGH = {sleigh_modes, 8u, .012, 16500, 6, 12, .003};

static u64 rng;

static double uni(double a, double b) {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return a + (b - a) * (double)((rng * 0x2545f4914f6cdd1dull) >> 11) * (1.0 / 9007199254740992.0);
}

static u32 end_of(u32 s, double seconds) {
    u32 e = s + (u32)(seconds * SPU_RATE);
    return e < LEN ? e : LEN;
}

/* A burst of high-passed noise: the pellet's click. */
static void noise(double *out, double at, double tau, double amp) {
    u32 s = (u32)(at * SPU_RATE), end = end_of(s, tau * 7);
    double last = 0, y = 0, g = amp, k = exp(-1 / (tau * SPU_RATE));
    for (u32 i = s; i < end; i++) {
        double x = uni(-1, 1);
        y = .9 * (y + x - last);
        last = x;
        out[i] += g * y;
        g *= k;
    }
}

/* One blow on one bell at `at` seconds: f0 Hz, decay seconds. Each partial is a sine and a decay by recurrence. */
static void strike(double *out, const Kind *kind, double at, double f0, double decay, double amp, double click) {
    u32 s = (u32)(at * SPU_RATE);
    for (u32 m = 0; m < kind->modes; m++) {
        double f = f0 * kind->mode[m].ratio * (1 + uni(-kind->detune, kind->detune)), tau = decay * kind->mode[m].decay;
        if (f > kind->max_hz) continue;
        double w = TAU * f / SPU_RATE, c = 2 * cos(w), ph = uni(0, TAU), y1 = sin(ph - w), y2 = sin(ph - 2 * w);
        double g = amp * kind->mode[m].level, k = exp(-1 / (tau * SPU_RATE)), rise = 1 / kind->attack;
        u32 end = end_of(s, tau * kind->life);
        for (u32 i = s; i < end; i++) {
            double y = c * y1 - y2, up = (i - s) * rise;
            y2 = y1;
            y1 = y;
            out[i] += g * (up < 1 ? up : 1) * y;
            g *= k;
        }
    }
    noise(out, at, kind->click_tau, amp * click);
}

static void highpass(double *a, double fc) {
    double k = 1 / (1 + TAU * fc / SPU_RATE);
    for (int pass = 0; pass < 2; pass++) {
        double y = 0, last = 0;
        for (u32 i = 0; i < LEN; i++) {
            double x = a[i];
            y = k * (y + x - last);
            last = x;
            a[i] = y;
        }
    }
}

static double peak_of(const double *a) {
    double m = 0;
    for (u32 i = 0; i < LEN; i++)
        if (fabs(a[i]) > m) m = fabs(a[i]);
    return m;
}

/* Rue: a strap of n bells thrown by one blow (two strike at once, the rest within `spread`), their pellets rattling
 * out `bounces` times, with a warm note of a brass bell faint underneath. */
static const struct {
    double peak, f0;
    u32 n;
    double spread, decay;
    u32 bounces;
    double note;
} straps[MOVES] = {{.36, 2370, 6, .012, .12, 3, 1760},
                   {.42, 2820, 7, .012, .12, 3, 2217},
                   {.50, 1780, 9, .018, .20, 5, 1175},
                   {.52, 2370, 14, .024, .18, 5, 1568}};

static void strap(double *out, double *warm, u32 i) {
    double amp = 1 / sqrt((double)straps[i].n), decay = straps[i].decay;
    for (u32 b = 0; b < straps[i].n; b++) {
        double f = straps[i].f0 * uni(.95, 1.05), t = b < 2 ? 0 : uni(0, straps[i].spread), a = amp;
        strike(out, &SLEIGH, t, f, decay, amp, .35);
        for (u32 k = 0; k < straps[i].bounces; k++) {
            t += uni(.022, .060);
            a *= .6;
            strike(out, &SLEIGH, t, f * uni(.99, 1.01), decay * .8, a, .35);
        }
    }
    strike(warm, &SMALL, 0, straps[i].note, decay * 1.6, 1, .3);
    if (i >= 2) strike(warm, &SMALL, 0, 587, .22, .9, .6);
    double q = (i >= 2 ? .45 : .30) * peak_of(out) / peak_of(warm);
    for (u32 k = 0; k < LEN; k++) out[k] += q * warm[k];
}

/* Mint: one small bell, its pellet striking once more. */
static void jingle(double *out, double f, double ring, double amp) {
    strike(out, &SMALL, .004, f, ring, amp, .5);
    strike(out, &SMALL, .052, f * 1.007, ring * .67, amp * .38, .5);
}

static void mint(double *out, u32 i) {
    static const double bunch[7] = {3650, 3900, 4150, 4300, 4620, 4900, 5250};
    if (i == 0u) jingle(out, 3625, .13, 1);
    else if (i == 1u) jingle(out, 4565, .13, 1);
    else if (i == 2u) {
        jingle(out, 5430, .20, 1);
        jingle(out, 5820, .18, .8);
        strike(out, &SMALL, .004, 1812, .13, .8, .6);
        strike(out, &SMALL, .024, 7250, .12, .35, .3);
    } else {
        for (u32 b = 0; b < 7u; b++) { /* a bunch hit together: each rings once, then its pellet bounces */
            double t = .002 + uni(0, .024), a = 1;
            strike(out, &SMALL, t, bunch[b] * uni(.97, 1.03), .13 * uni(.8, 1.2), 1, .5);
            for (int k = 0; k < 2; k++) {
                t += uni(.028, .06);
                a *= .5;
                strike(out, &SMALL, t, bunch[b] * uni(.97, 1.03), .13 * .7, a, .5);
            }
        }
    }
}

static s16 sounds[SOUNDS][LEN];

static void synth(u32 n, u64 seed, s16 *to) {
    static const double mint_peak[MOVES] = {.22, .24, .31, .33}, mint_cut[MOVES] = {1500, 1500, 900, 1500};
    static double out[LEN], warm[LEN];
    u32 i = n % MOVES;
    memset(out, 0, sizeof out);
    memset(warm, 0, sizeof warm);
    rng = seed * 0x9e3779b97f4a7c15ull;
    if (n < MOVES) {
        strap(out, warm, i);
        highpass(out, i >= 2 ? 250 : 700);
    } else {
        mint(out, i);
        highpass(out, mint_cut[i]);
    }
    double k = (n < MOVES ? straps[i].peak : mint_peak[i]) * 32767 / peak_of(out);
    for (u32 s = 0; s < LEN; s++) to[s] = (s16)lround(out[s] * k);
}

/* ---- playing -------------------------------------------------------------------------------- */
static struct {
    const s16 *data; /* NULL: never used */
    u64 start;       /* the sample (spu_samples) its first one lands on */
} voice[VOICES];
static u32 oldest;
static struct {
    u64 until; /* hit sound keyed before this sample belongs to the last hit */
    u32 sound;
    int rung;
} armed;
static u32 hit_frame[HEROES]; /* video frame of the last bell + 1, 0 none */
static int built;

static void play(u32 sound, u64 start) {
    voice[oldest].data = sounds[sound];
    voice[oldest].start = start;
    oldest = (oldest + 1u) % VOICES;
}

/* sound_mix: lr holds the samples just rendered, up to spu_samples. */
static void mix(s16 *lr, u32 n) {
    u64 first = spu_samples - n;
    for (u32 i = 0; i < n; i++) {
        s32 add = 0;
        for (u32 v = 0; v < VOICES; v++) {
            u64 t = first + i - voice[v].start;
            if (voice[v].data && first + i >= voice[v].start && t < LEN) add += voice[v].data[t];
        }
        if (!add) continue;
        for (u32 c = 0; c < 2u; c++) {
            s32 x = lr[2u * i + c] + add;
            lr[2u * i + c] = (s16)(x < -32768 ? -32768 : x > 32767 ? 32767 : x);
        }
    }
}

/* spu_key_hook: Rue's own hit sound is these two voices; neither sends to the reverb. */
static void keyed(u32 v, u16 pitch, u16 adsr1, u16 adsr2) {
    if (spu_samples >= armed.until || adsr1 != 0x28ffu) return;
    if (!(pitch == 0x0556u && adsr2 == 0x5fc7u) && !(pitch == 0x2258u && adsr2 == 0xcc07u)) return;
    spu_soften(v);
    if (!armed.rung) play(armed.sound, spu_samples + RUE_DELAY);
    armed.rung = 1;
}

void jingle_init(void) {
    static const u64 seed[SOUNDS] = {6, 13, 31, 8, 33, 37, 1, 21}; /* each near the approved sound in every band */
    if (built) return;
    for (u32 n = 0; n < SOUNDS; n++) synth(n, seed[n], sounds[n]);
    sound_mix = mix;
    spu_key_hook = keyed;
    built = 1;
}

void jingle_hit(u32 id, s32 move) {
    if (!built || id >= HEROES || mem_r8(EFFECTS_OFF)) return;
    u32 frame = libetc_frames() + 1u;
    if (hit_frame[id] == frame) return;
    hit_frame[id] = frame;
    u32 sound = id * MOVES + (move >= 0 && move < (s32)MOVES ? (u32)move : 0u);
    if (id == RUE) {
        armed.sound = sound;
        armed.until = spu_samples + ARMED_SPAN;
        armed.rung = 0;
    } else {
        play(sound, spu_samples + MINT_DELAY);
    }
}

void jingle_reset(void) {
    memset(voice, 0, sizeof voice);
    memset(&armed, 0, sizeof armed);
    memset(hit_frame, 0, sizeof hit_frame);
    oldest = 0;
    spu_soften_clear();
}
