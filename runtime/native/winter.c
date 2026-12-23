/* PROTOTYPE. The winter forest under foot and in the ear: see winter.h. */
#include "winter.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sound.h"
#include "weather.h"

#define CUR_MAP 0x800a7e10u
#define SONG 0x800a7ad0u    /* the last song started; it stays when the song stops */
#define PLAYING 0x800c2e60u /* u8, the sequence player: 1 while a song plays */
#define NIGHTMARE_THEME 6u
#define HERO 0x800a8b38u /* the first actor */
#define A_X 0x04u
#define A_Z 0x0cu
#define A_DELTA 0x44u /* s16 x, y, z: this tick's step */
#define A_FLAGS 0x84u
#define A_FLOOR 0x9cu    /* s16 */
#define A_SURFACE 0x2d6u /* u16, the floor polygon's code */
#define A_STATE 0x330u
#define FLAG_GROUND 0x200u
#define FLAG_SCRIPTED 0x40u
#define ST_HURT 2u

/* ---- textures: the drift layer adds its light to the ground ---- */
#define TEXTURES 0x800ade50u /* 6 bytes each: u16 page, u16 palette, u8 u, u8 v */
#define PACK 0x800a7850u     /* the unpacked texture pack, when it came packed */
#define DRIFT_MARK 0x54465244u /* "DRFT" after the pack's last pixel, then the texture's number */
#define ADDITIVE 0x20u

void assist_snowtex(Cpu *c, AssistOrig orig) {
    u32 pack = c->r[4], n, last, end;
    orig(c);
    if (!pack) return;
    if (mem_r32(pack)) pack = mem_r32(PACK);
    n = mem_r32(pack + 4u);
    if (!n || n > 256u) return;
    last = pack + 8u + 24u * (n - 1u);
    end = pack + mem_r32(last + 12u) + 2u * mem_r16(last + 20u) * mem_r16(last + 22u);
    if (mem_r32(end) != DRIFT_MARK || mem_r32(end + 4u) >= n) return;
    last = TEXTURES + 6u * mem_r32(end + 4u);
    mem_w16(last, (u16)(mem_r16(last) | ADDITIVE));
}

/* ---- ground ---- */
typedef enum { BARE, SNOW, ICE } Ground;

/* Rooms whose water stands at height 0: everything below is its bed, and frozen over. */
static int frozen(u32 map) { return map == 0x32u || map == 0x33u || map == 0x38u; }
/* Not the stump jumps (0x40): no sliding off a stump. */
static int snowy(u32 map) { return (map >= 0x32u && map <= 0x3bu) || map == 0x3du || (map >= 0x42u && map <= 0x4bu && map != 0x44u); }

static struct {
    float x, z;   /* speed carried, units a tick */
    float rx, rz; /* what whole units left over */
    u32 map;
    Ground ground;
} slide;

static float env(const char *name, float d) {
    const char *e = getenv(name);
    return e ? (float)atof(e) : d;
}

/* How much of the way to the asked speed one tick goes. */
static float grip(Ground g, int slowing) {
    static float ice, snow;
    if (ice == 0.f) {
        ice = env("TOF_ICE_GRIP", .055f);
        snow = env("TOF_SNOW_GRIP", .38f);
    }
    return g == ICE ? ice : g == SNOW && slowing ? snow : 1.f;
}

void assist_snowstep(Cpu *c, AssistOrig orig) {
    u32 a = c->r[4], d = c->r[5], map = mem_r32(CUR_MAP), flags = mem_r32(a + A_FLAGS);
    int hero = a == HERO && d == a + A_DELTA;
    u16 dx = 0, dz = 0;
    s32 x0 = 0, z0 = 0, mx = 0, mz = 0;
    if (hero) {
        float tx, tz, k;
        dx = mem_r16(d);
        dz = mem_r16(d + 4u);
        tx = (float)(s16)dx;
        tz = (float)(s16)dz;
        if (map != slide.map || (flags & FLAG_SCRIPTED) || mem_r32(a + A_STATE) == ST_HURT) {
            memset(&slide, 0, sizeof slide);
            slide.map = map;
            k = 1.f;
        } else {
            k = grip(slide.ground, tx * tx + tz * tz < slide.x * slide.x + slide.z * slide.z);
        }
        slide.x += (tx - slide.x) * k;
        slide.z += (tz - slide.z) * k;
        if (k < 1.f && tx == 0.f && tz == 0.f && slide.x * slide.x + slide.z * slide.z < 4.f) slide.x = slide.z = slide.rx = slide.rz = 0.f;
        mx = (s32)lroundf(slide.x + slide.rx);
        mz = (s32)lroundf(slide.z + slide.rz);
        slide.rx = k < 1.f ? slide.x + slide.rx - (float)mx : 0.f;
        slide.rz = k < 1.f ? slide.z + slide.rz - (float)mz : 0.f;
        mem_w16(d, (u16)mx);
        mem_w16(d + 4u, (u16)mz);
        x0 = (s32)mem_r32(a + A_X);
        z0 = (s32)mem_r32(a + A_Z);
    }
    orig(c);
    if (hero) {
        s32 gx = (s32)mem_r32(a + A_X) - x0, gz = (s32)mem_r32(a + A_Z) - z0;
        mem_w16(d, dx);
        mem_w16(d + 4u, dz);
        if (labs(gx - mx) > 1) slide.x = (float)gx; /* a wall took that part of the speed */
        if (labs(gz - mz) > 1) slide.z = (float)gz;
    }
    if (frozen(map) && (s16)mem_r16(a + A_FLOOR) > 0) {
        mem_w16(a + A_FLOOR, 0);
        mem_w16(a + A_SURFACE, 0);
        if (hero && (flags & FLAG_GROUND)) slide.ground = ICE;
    } else if (hero && (flags & FLAG_GROUND)) {
        slide.ground = snowy(map) ? SNOW : BARE;
    }
}

/* ---- wind: noise through three resonances that wander, louder in the gusts ---- */
#define RATE 44100.f
#define BLOCK 64u
typedef struct {
    float low, band;
} Svf;
static struct {
    Svf f[3][2];
    float open, cave, t, rumble[2], out[2], tail[2][8192];
    u32 at;
    u32 seed;
    float drip, dripf, dripa; /* phase, step, level */
} wind = {.seed = 0x1234567u};
static void (*under)(s16 *lr, u32 n);
static u32 heard; /* the weather's last tick: silence when it stops */

static float noise(void) {
    wind.seed = wind.seed * 1664525u + 1013904223u;
    return (float)(s32)wind.seed / 2147483648.f;
}

static float band(Svf *s, float in, float f, float q) {
    float high;
    s->low += f * s->band;
    high = in - s->low - q * s->band;
    s->band += f * high;
    return s->band;
}

/* How much open-air wind a room gets. The Nightmare fight has its theme alone: the wind is back when the script stops it. */
static float open_wind(u32 map) {
    if (map >= 0x39u && map <= 0x3bu) return 1.f; /* the peak */
    if (map == 0x3cu) return .3f;                 /* the descent */
    if (map == 0x42u || map == 0x43u || map == 0x46u || map == 0x47u || map == 0x4bu) /* the tower */
        return mem_r8(PLAYING) && mem_r32(SONG) == NIGHTMARE_THEME ? 0.f : .95f;
    return 0.f;
}

static void howl(s16 *lr, u32 n) {
    u32 map = mem_r32(CUR_MAP);
    int cave = map == 0x3fu || map == 0x41u;
    static float level = -1.f;
    float open = open_wind(map);
    if (under) under(lr, n);
    if (level < 0.f) level = env("TOF_WIND", 1.f);
    if (++heard > 240u) open = 0.f, cave = 0; /* no picture for a while: a menu or a movie */
    for (u32 i = 0; i < n; i += BLOCK) {
        u32 m = n - i < BLOCK ? n - i : BLOCK;
        float dt = (float)m / RATE, g, f[3], amp[3];
        wind.t += dt;
        wind.open += (open - wind.open) * dt * 1.6f;
        wind.cave += ((cave ? 1.f : 0.f) - wind.cave) * dt * 1.6f;
        if (wind.open < .002f && wind.cave < .002f) continue;
        g = .5f + .5f * weather_gust(wind.t); /* 0 lull .. 1 gust */
        f[0] = 190.f + 90.f * g;
        f[1] = 350.f + 300.f * g + 40.f * sinf(wind.t * 1.9f);
        f[2] = 800.f + 380.f * g + 70.f * sinf(wind.t * 2.7f + 1.f);
        amp[0] = .55f + .45f * g;
        amp[1] = .10f + .62f * g * g;
        amp[2] = .015f + .16f * g * g * g;
        if (cave && wind.dripa < .001f && noise() > .9955f) {
            wind.dripa = .5f + .3f * noise();
            wind.dripf = 6.2832f * (1250.f + 500.f * noise()) / RATE;
            wind.drip = 0.f;
        }
        for (u32 s = 0; s < m; s++) {
            float drop = 0.f;
            if (wind.dripa > .001f) {
                drop = sinf(wind.drip) * wind.dripa;
                wind.drip += wind.dripf;
                wind.dripf *= 1.00006f;
                wind.dripa *= .9986f;
            }
            for (u32 ch = 0; ch < 2; ch++) {
                float x = noise(), y = 0.f, muffled, wet, *tail = wind.tail[ch];
                s32 v;
                for (u32 b = 0; b < 3; b++) y += amp[b] * band(&wind.f[b][ch], x * .11f, 6.2832f * f[b] / RATE, b == 0 ? .5f : b == 1 ? .085f : .05f);
                wind.out[ch] += (y - wind.out[ch]) * .035f; /* from inside the cave: only the low part comes in */
                muffled = wind.out[ch] * 1.5f;
                wet = tail[(wind.at - (ch ? 7001u : 7919u)) & 8191u] * .55f; /* and it rings */
                tail[wind.at & 8191u] = (muffled * .5f + drop * .04f + wet) * wind.cave;
                v = lr[2u * (i + s) + ch] + (s32)(level * 26000.f * (y * wind.open + (muffled * .7f + drop * .03f + wet * .7f) * wind.cave));
                lr[2u * (i + s) + ch] = (s16)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
            }
            wind.at++;
        }
    }
}

void winter_tick(void) {
    heard = 0;
    if (sound_mix == howl) return;
    under = sound_mix;
    sound_mix = howl;
}
