/* Snow for the Christmas costumes: see dressfx.h. */
#include "dressfx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gp0.h"
#include "jingle.h"
#include "weather.h"

#define HIT_RA 0x8003b8a0u /* the hit test's call of 800457ac */

/* Actors, their bones and parts. */
#define ACTORS 0x800a8b38u
#define ACTOR_COUNT 16u
#define ACTOR_STRIDE 1292u
#define A_POS 4u
#define A_BONES 0x178u
#define A_PARTS 0x17cu
#define A_MOVE 0x23au
#define A_ID 0x31cu
#define BONE_STRIDE 108u
#define BONE_MATRIX 0x24u
#define PART_STRIDE 44u
#define PART_FLAGS 0x28u
#define PART_HIDDEN 2u
#define STOWED 100.f /* Mint's rings nearer each other hang on her waist (81 at most there, 131 up in her hands) */

/* The camera, world to screen. */
#define CAMERA 0x800bac60u
#define NEAR_Z 256.f
#define FOCAL 512.f
#define CENTRE_X 256.f
#define CENTRE_Y 104.f

#define JUMP_ATTACK 3 /* moves 0..2 are the combo hits */
#define MOVE_BASE 96

#define HEROES 2u
#define POOL 256u
#define BURSTS 2u
#define WIDE 1.85f /* the 512-wide picture's pixels are narrow */

/* Where a hero sheds snow: a point on a bone, shown only while its part is drawn. */
typedef struct {
    u32 part, bone;
    float v[3];
} Tip;

static const struct {
    u32 ntips;
    Tip tip[2];
} heroes[HEROES] = {
    {1u, {{5u, 32u, {-.5f, 37.5f, -198.5f}}}},                        /* Rue's blade tip */
    {2u, {{2u, 24u, {0.f, 0.f, 0.f}}, {4u, 31u, {0.f, 0.f, 0.f}}}}}; /* Mint's ring centres */

/* Sprites: rows of cells, a cell 2 px wide and 1 px high. */
typedef struct {
    u32 w, h;
    const char *row[6];
} Art;

static const Art PUFF = {6u, 6u, {"..xx..", ".xxxx.", "xxxxxx", "xxxxxx", ".xxxx.", "..xx.."}};
static const Art DOT = {1u, 1u, {"x"}};
static const Art DOT2 = {2u, 2u, {"xx", "xx"}};

typedef struct {
    float x, y, vx, vy, g, d, life, k0, k1, a;
    u32 t;
    const Art *art; /* NULL: the slot is free */
} Particle;

typedef struct {
    float x, y, z;
    u32 id;
    int big;
} Burst;

static Particle pool[POOL];
static u32 oldest;
static Burst queue[BURSTS];
static u32 queued;
static struct {
    float x, y;
    int has;
} prev[HEROES];
static u32 seed = 0x2545f491u, step, last_frame;
static int drawn;
static int (*worn)(u32 id);

static void clear(void) {
    memset(pool, 0, sizeof pool);
    memset(prev, 0, sizeof prev);
    oldest = queued = 0;
}

void dressfx_reset(void) {
    clear();
    seed = 0x2545f491u;
    step = 0;
    drawn = 0;
}

void dressfx_install(int (*is_worn)(u32 id)) {
    static int off = -1;
    if (off < 0) {
        const char *e = getenv("TOF_DRESSFX");
        off = e && !strcmp(e, "off");
    }
    worn = is_worn;
    if (!off) {
        gp0_overlay = dressfx_draw;
        gp0_backdrop = weather_backdrop;
    }
}

static float rnd(float a, float b) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return a + (b - a) * (float)((double)seed / 4294967296.0);
}

static Particle *add(float x, float y, const Art *art, float life) {
    Particle *p = &pool[oldest];
    oldest = (oldest + 1u) % POOL;
    memset(p, 0, sizeof *p);
    p->x = x;
    p->y = y;
    p->art = art;
    p->life = life;
    p->d = p->k0 = p->k1 = p->a = 1.f;
    return p;
}

/* Rue: soft powder. */
static void burst_powder(float x, float y, int big) {
    int n = big ? 2 : 1;
    float s = big ? 1.35f : 1.f;
    for (int i = 0; i < 9 * n; i++) {
        float t = (float)i / (float)(9 * n) * 6.283f + rnd(-.25f, .25f), v = rnd(2.f, 4.6f) * s;
        Particle *p = add(x, y, &PUFF, rnd(12.f, 20.f));
        p->vx = cosf(t) * v;
        p->vy = sinf(t) * v;
        p->d = .82f;
        p->k0 = .8f;
        p->k1 = 2.6f * s;
        p->a = .34f;
    }
    for (int i = 0; i < 12 * n; i++) {
        float t = (float)i / (float)(12 * n) * 6.283f + rnd(-.25f, .25f), v = rnd(2.f, 5.f) * s;
        float life = rnd(14.f, 26.f);
        Particle *p = add(x, y, rnd(0.f, 1.f) < .5f ? &DOT : &DOT2, life);
        p->vx = cosf(t) * v;
        p->vy = sinf(t) * v;
        p->g = .16f;
        p->d = .92f;
    }
}

/* Mint: a snowball splat. */
static void burst_splat(float x, float y, int big) {
    int n = big ? 2 : 1;
    float s = big ? 1.35f : 1.f;
    Particle *p = add(x, y, &PUFF, 5.f);
    p->k0 = 2.f * s;
    p->k1 = 3.4f * s;
    p->a = .9f;
    for (int i = 0; i < 13 * n; i++) {
        float vx = rnd(-5.f, 5.f) * s, vy = rnd(-5.5f, .6f) * s;
        p = add(x, y, &PUFF, rnd(15.f, 25.f));
        p->vx = vx;
        p->vy = vy;
        p->g = .38f;
        p->d = .95f;
        p->k0 = rnd(.6f, 1.4f);
        p->k1 = .5f;
        p->a = .95f;
    }
}

/* World point to the picture -> 0 when too near or behind the camera. */
static int project(const float w[3], float *sx, float *sy) {
    float p[3];
    for (u32 i = 0; i < 3; i++) {
        p[i] = (float)(s32)mem_r32(CAMERA + 20u + 4u * i);
        for (u32 k = 0; k < 3; k++) p[i] += (float)(s16)mem_r16(CAMERA + 2u * (3u * i + k)) * w[k] / 4096.f;
    }
    if (p[2] < NEAR_Z) return 0;
    *sx = CENTRE_X + FOCAL * p[0] / p[2];
    *sy = CENTRE_Y + FOCAL * p[1] / p[2];
    return 1;
}

/* The first actor of hero id that has a model, 0 none. */
static u32 actor_of(u32 id) {
    for (u32 i = 0; i < ACTOR_COUNT; i++) {
        u32 a = ACTORS + ACTOR_STRIDE * i;
        if (mem_r32(a + A_ID) == id && mem_r32(a + A_BONES) && mem_r32(a + A_PARTS)) return a;
    }
    return 0;
}

static int tip_on_screen(u32 actor, const Tip *tip, float *sx, float *sy) {
    u32 m = mem_r32(actor + A_BONES) + BONE_STRIDE * tip->bone + BONE_MATRIX;
    float w[3];
    if (mem_r16(mem_r32(actor + A_PARTS) + PART_STRIDE * tip->part + PART_FLAGS) & PART_HIDDEN) return 0;
    for (u32 i = 0; i < 3; i++) {
        w[i] = (float)(s32)mem_r32(actor + A_POS + 4u * i) + (float)(s32)mem_r32(m + 20u + 4u * i);
        for (u32 k = 0; k < 3; k++) w[i] += (float)(s16)mem_r16(m + 2u * (3u * i + k)) * tip->v[k] / 4096.f;
    }
    return project(w, sx, sy);
}

/* Rue: loose flakes, more while the blade moves. */
static void shed_flakes(float x, float y) {
    float moved = 0.f;
    if (prev[0].has) {
        float dist = hypotf(x - prev[0].x, y - prev[0].y);
        if (dist < 160.f) moved = dist / 1.5f;
    }
    if (step % 3u == 0u || moved > 8.f) {
        float ox = rnd(-2.f, 2.f), vx = rnd(-.3f, .3f), life = rnd(20.f, 32.f);
        Particle *p = add(x + ox, y, rnd(0.f, 1.f) < .5f ? &DOT : &DOT2, life);
        p->vx = vx;
        p->g = .03f;
        p->d = .98f;
        p->a = .95f;
    }
}

/* Mint: fine dust. */
static void shed_dust(float x, float y) {
    for (int k = 0; k < 2; k++) {
        float ox = rnd(-6.f, 6.f) * WIDE, oy = rnd(0.f, 4.f), vx = rnd(-.2f, .2f), vy = rnd(.2f, .7f);
        float life = rnd(16.f, 28.f);
        Particle *p = add(x + ox, y + oy, rnd(0.f, 3.f) < 1.f ? &DOT : &DOT2, life);
        p->vx = vx;
        p->vy = vy;
    }
}

/* Mint carries both rings on her waist in town and in houses, where their dust would pile up on her coat. Their parts
 * are not hidden then. */
static int stowed(u32 actor) {
    u32 bones = mem_r32(actor + A_BONES) + BONE_MATRIX + 20u;
    u32 one = bones + BONE_STRIDE * heroes[1].tip[0].bone, other = bones + BONE_STRIDE * heroes[1].tip[1].bone;
    float d2 = 0.f;
    for (u32 k = 0; k < 3; k++) {
        float d = (float)((s32)mem_r32(one + 4u * k) - (s32)mem_r32(other + 4u * k));
        d2 += d * d;
    }
    return d2 < STOWED * STOWED;
}

static void shed(void) {
    for (u32 id = 0; id < HEROES; id++) {
        u32 actor = worn(id) ? actor_of(id) : 0;
        float x, y;
        int seen = 0;
        if (actor && id == 1u && stowed(actor)) actor = 0;
        for (u32 i = 0; actor && i < heroes[id].ntips; i++) {
            if (!tip_on_screen(actor, &heroes[id].tip[i], &x, &y)) continue;
            seen = 1;
            if (id == 0u) shed_flakes(x, y);
            else shed_dust(x, y);
        }
        prev[id].has = id == 0u && seen;
        if (prev[id].has) {
            prev[id].x = x;
            prev[id].y = y;
        }
    }
}

static void sprite(const Art *art, float x, float y, float a, float k) {
    s32 w = (s32)floorf((float)art->w * k + .5f), h = (s32)floorf((float)art->h * k + .5f);
    u32 v = (u32)(255.f * (a < 1.f ? a : 1.f) + .5f), rgb = v * 0x010101u;
    s32 ox, oy;
    if (a <= 0.f || !v) return;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    ox = (s32)floorf(x - (float)w + .5f);
    oy = (s32)floorf(y - (float)h / 2.f + .5f);
    for (s32 j = 0; j < h; j++) {
        u32 row = (u32)((float)j / k);
        s32 from = -1;
        for (s32 i = 0; i <= w; i++) {
            u32 col = (u32)((float)i / k);
            int set = i < w && row < art->h && col < art->w && art->row[row][col] == 'x';
            if (set && from < 0) from = i;
            if (!set && from >= 0) {
                gp0_overlay_rect(ox + 2 * from, oy + j, 2 * (i - from), 1, rgb);
                from = -1;
            }
        }
    }
}

static void run(void) {
    for (u32 i = 0; i < POOL; i++) {
        Particle *p = &pool[i];
        float u;
        if (!p->art) continue;
        u = (float)p->t / p->life;
        if (u >= 1.f) {
            p->art = 0;
            continue;
        }
        sprite(p->art, p->x, p->y, p->a * (u < .5f ? 1.f : 2.f - 2.f * u), p->k0 + (p->k1 - p->k0) * u);
        p->vx *= p->d;
        p->vy = p->vy * p->d + p->g;
        p->x += p->vx * WIDE;
        p->y += p->vy;
        p->t++;
    }
}

void dressfx_draw(void) {
    u32 frame = libetc_frames();
    if (drawn && frame - last_frame > 8u) clear(); /* a map change or a menu; also a counter that went back */
    drawn = 1;
    last_frame = frame;
    for (u32 i = 0; i < queued; i++) {
        float w[3] = {queue[i].x, queue[i].y, queue[i].z}, x, y;
        if (!project(w, &x, &y)) continue;
        if (queue[i].id == 0u) burst_powder(x, y, queue[i].big);
        else burst_splat(x, y, queue[i].big);
    }
    queued = 0;
    weather_draw();
    shed();
    run();
    step++;
}

void assist_dresshit(Cpu *c, AssistOrig orig) {
    if (c->r[31] == HIT_RA && worn) {
        u32 actor = c->r[4], id = mem_r32(actor + A_ID), at = c->r[29] + 0x20u;
        if (id < HEROES && worn(id)) {
            s32 move = (s16)mem_r16(actor + A_MOVE) - MOVE_BASE;
            jingle_hit(id, move);
            if (queued < BURSTS) {
                Burst *b = &queue[queued++];
                b->x = (float)(s16)mem_r16(at);
                b->y = (float)(s16)mem_r16(at + 2u);
                b->z = (float)(s16)mem_r16(at + 4u);
                b->id = id;
                b->big = move == JUMP_ATTACK;
            }
        }
    }
    orig(c);
}
