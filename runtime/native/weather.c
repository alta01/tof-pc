/* Snowfall and meltwater for the winter forest: see weather.h. */
#include "weather.h"

#include <math.h>
#include <string.h>

#include "gp0.h"
#include "gpucmd.h"
#include "rtx.h" /* gpu_vram */
#include "winter.h"

#define CUR_MAP 0x800a7e10u
#define CAMERA 0x800bac60u /* rotation s16[9] at +0, translation s32[3] at +20 */
#define FOCAL 512.f
#define CENTRE_X 256.f
#define CENTRE_Y 104.f
#define NEAR_Z 200.f
#define FLAKES 420u
#define BOX 3600.f /* flakes live in a box of this side that wraps around the view */

/* What falls on a map. wind: units per tick along x, gust: how much it swells, fall: units per tick. */
typedef struct {
    u32 map, flakes;
    float fall, wind, gust;
} Sky;

static const Sky skies[] = {
    {0x32u, 34u, 9.f, 1.f, 1.f},   {0x33u, 34u, 9.f, 1.f, 1.f},    /* under the canopy: a few flakes sift through */
    {0x34u, 90u, 11.f, 2.f, 2.f},  {0x35u, 90u, 11.f, 2.f, 2.f},   {0x36u, 90u, 11.f, 2.f, 2.f}, /* the clearing */
    {0x45u, 90u, 11.f, 2.f, 2.f},  {0x47u, 90u, 11.f, 2.f, 2.f},   {0x4au, 90u, 11.f, 2.f, 2.f},
    {0x38u, 44u, 9.f, 1.f, 1.f},   {0x39u, 420u, 14.f, 10.f, 6.f}, {0x3au, 420u, 14.f, 10.f, 6.f}, /* the peak */
    {0x3du, 80u, 11.f, 2.f, 2.f},  {0x42u, 300u, 15.f, 20.f, 14.f}, {0x43u, 300u, 15.f, 20.f, 14.f}, /* the tower */
    {0x46u, 320u, 15.f, 24.f, 18.f}, {0x3bu, 420u, 14.f, 10.f, 6.f}, {0x37u, 90u, 11.f, 2.f, 2.f},
    {0x48u, 90u, 11.f, 2.f, 2.f},  {0x49u, 90u, 11.f, 2.f, 2.f},  {0x40u, 60u, 10.f, 1.f, 1.f}, {0x4bu, 300u, 15.f, 20.f, 14.f},
};

static float at[FLAKES][3];
static float drift[3];
static u32 tick, seeded;

/* -1.5 .. 1.5, over seconds: the snow and the sound of the wind swell together. */
static float swell(float s) { return sinf(s * .63f) + .5f * sinf(s * 1.71f); }
float weather_gust(float s) { return swell(s) / 1.5f; }

static float wrap(float v) { return v - BOX * floorf(v / BOX); }

static void seed_flakes(void) {
    u32 s = 0x9e3779b9u;
    for (u32 i = 0; i < FLAKES; i++)
        for (u32 k = 0; k < 3; k++) {
            s ^= s << 13; s ^= s >> 17; s ^= s << 5;
            at[i][k] = (float)((double)s / 4294967296.0) * BOX;
        }
    seeded = 1;
}

/* The descent's meltwater: six palette entries take turns, so the painted streaks run down the wall. */
#define MELT_MAP 0x3cu
#define MELT_X 10u
#define MELT_Y 481u
static void melt(void) {
    u16 *row = &gpu_vram[MELT_Y * GPU_VRAM_W + MELT_X], last;
    if (mem_r32(CUR_MAP) != MELT_MAP || tick % 3u) return;
    last = row[5];
    memmove(row + 1, row, 5 * sizeof *row);
    row[0] = last;
    if (gpucmd_active) gpucmd_rec_upload((s32)MELT_X, (s32)MELT_Y, 6, 1, row);
}

void weather_draw(void) {
    const Sky *sky = 0;
    float r[9], t[3], cam[3], mid[3], q[3], gust;
    u32 map = mem_r32(CUR_MAP);
    if (!seeded) seed_flakes();
    tick++;
    winter_tick();
    melt();
    for (u32 i = 0; i < sizeof skies / sizeof skies[0]; i++)
        if (skies[i].map == map) sky = &skies[i];
    if (!sky) return;
    for (u32 i = 0; i < 9; i++) r[i] = (float)(s16)mem_r16(CAMERA + 2u * i) / 4096.f;
    for (u32 i = 0; i < 3; i++) t[i] = (float)(s32)mem_r32(CAMERA + 20u + 4u * i);
    /* The rows are orthogonal but scaled (the zoom), so the inverse divides by each row's squared length. The box is
     * a fixed size on screen: its side is measured in view units and brought back to world units with the zoom. */
    for (u32 i = 0; i < 3; i++) q[i] = r[3 * i] * r[3 * i] + r[3 * i + 1] * r[3 * i + 1] + r[3 * i + 2] * r[3 * i + 2];
    if (q[0] < 1e-6f || q[1] < 1e-6f || q[2] < 1e-6f) return;
    for (u32 i = 0; i < 3; i++) {
        cam[i] = -(r[i] * t[0] / q[0] + r[3 + i] * t[1] / q[1] + r[6 + i] * t[2] / q[2]);
        mid[i] = cam[i] + r[6 + i] / sqrtf(q[2]) * BOX * .5f;
    }
    gust = sky->wind + sky->gust * swell((float)tick / 30.f);
    drift[0] = wrap(drift[0] + gust);
    drift[1] = wrap(drift[1] + sky->fall);
    drift[2] = wrap(drift[2] + gust * .3f);
    for (u32 i = 0; i < sky->flakes; i++) {
        float w[3], p[3], sx, sy, sway = 26.f * sinf((float)tick * .05f + (float)i * 1.7f), k = .75f + .5f * (float)(i % 7u) / 6.f;
        s32 px, streak;
        u32 v;
        for (u32 a = 0; a < 3; a++) {
            float base = at[i][a] + (a == 1 ? drift[1] : drift[a]);
            w[a] = mid[a] + wrap(base - mid[a]) - BOX * .5f;
        }
        w[0] += sway * k;
        for (u32 a = 0; a < 3; a++) p[a] = r[3 * a] * w[0] + r[3 * a + 1] * w[1] + r[3 * a + 2] * w[2] + t[a];
        if (p[2] < NEAR_Z) continue;
        sx = CENTRE_X + FOCAL * p[0] / p[2];
        sy = CENTRE_Y + FOCAL * p[1] / p[2];
        px = p[2] < 1100.f ? 3 : p[2] < 2500.f ? 2 : 1;
        v = p[2] < 1100.f ? 220u : p[2] < 2500.f ? 190u : 140u;
        streak = (s32)(fabsf(gust) * 200.f / p[2]);
        if (streak > 5) streak = 5;
        gp0_overlay_rect((s32)sx, (s32)sy, 2 * px + 2 * streak, px, v * 0x010101u);
    }
}

/* The backdrop gradients (full-width gouraud quads: the tower's and the peak's sky): blue turns to overcast. */
u32 weather_backdrop(u32 bgr) {
    u32 map = mem_r32(CUR_MAP), r = bgr & 255u, g = bgr >> 8 & 255u, b = bgr >> 16 & 255u, l;
    if (map < 0x32u || map > 0x4bu) return bgr;
    l = (r * 3u + g * 5u + b * 2u) / 10u;
    if (l < 16u) return bgr; /* black stays black */
    l = 112u + l * 88u / 255u;
    return (l - 6u) | l << 8 | (l + 12u) << 16;
}
