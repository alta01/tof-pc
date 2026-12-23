/* Model swaps: see models.h. The hooks and the retargeting moved here from maya.c (2026-11-30) when Rue's costume
 * became the second mod to dress a character in another model. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gp0.h" /* libetc_frames */
#include "models.h"

#define MAX_ROWS 8u
#define CACHE 0x800a85c8u /* the character cache: 7 slots of 32 bytes {id, bundle data, index, refs, ...} */
#define CACHE_SLOTS 7u
#define BUNDLE_MAGIC 0x12345678u
#define BONE_REC 108u
#define ACTORS 0x800a8b38u /* the actor table, ACTOR_SIZE bytes each; slot 0 the hero */
#define ACTOR_SIZE 0x50cu
#define POSED_END (ACTORS + 16u * ACTOR_SIZE) /* 8002e7f0 walks the first 16 slots */

static const struct {
    const ModelSwap *rows;
    const u32 *n;
} mods[] = {{maya_swaps, &maya_nswaps}, {costume_swaps, &costume_nswaps}};

static u8 applied_logged[MAX_ROWS], set_logged[MAX_ROWS], req_logged[MAX_ROWS][256];
static int swapped; /* a row has swapped an acquire: its actors may still wear the model after the option is off */

static int bake_id(void);

int models_on(void) { return g_assist.maya || g_assist.rue_costume || swapped || bake_id() >= 0; }

/* The k-th row across the mods (in table order), or 0 past the last. */
static const ModelSwap *row_at(u32 k) {
    for (size_t m = 0; m < sizeof mods / sizeof mods[0]; m++) {
        if (k < *mods[m].n) return &mods[m].rows[k];
        k -= *mods[m].n;
    }
    return 0;
}

/* The row whose model this actor wears (see models.h; active or not), or 0; *k gets its index. */
static const ModelSwap *worn_row(u32 actor, u32 *k) {
    u32 slot = mem_r32(actor + 0x184u), off = slot - CACHE, id = mem_r32(actor + 0x31cu) & 0xffffu;
    if (off >= CACHE_SLOTS * 32u || off % 32u) return 0;
    const ModelSwap *r;
    for (u32 i = 0; (r = row_at(i)); i++) {
        if (r->id == id && r->worn == mem_r32(slot)) {
            *k = i;
            return r;
        }
    }
    return 0;
}

/* 800232a0(a0 = character id): the character-cache acquire. Release (8002317c) works on the slot pointer and the
 * slot's stored id, and 80023120 is called only from here, so swapping the id at this entry keeps the cache, its
 * refcounts and the disc load (8001c3d0: archive section 7, file 2 * id + 1 for ids below 50) consistent. The actor
 * keeps its own id (80024254 stores it at +0x31c before the call and the returned slot at +0x184).
 * Byte 6 of a character bundle's header is the number of animation-set slots the actor gets (actor +0x220, 28 bytes
 * each). A worn bundle with fewer slots than the asked-for character's (Maya 29 for Mint's 107, hatless Rue 20 for
 * Rue's 70) is read past its array when the map registers sets for that character, so the returned bundle (slot +4,
 * relocated: magic at +0x20) gets the row's count before the actor allocates its array. */
void assist_modelchar(Cpu *c, AssistOrig orig) {
    const ModelSwap *hit = 0, *r;
    u32 k = 0;
    for (u32 i = 0; (r = row_at(i)); i++) {
        if (r->id == c->r[4] && r->active()) {
            hit = r;
            k = i;
            break;
        }
    }
    if (hit) {
        c->r[4] = hit->worn;
        swapped = 1;
    }
    orig(c);
    if (!hit || !hit->sets) return;
    u32 data = mem_r32(c->r[2] + 4u);
    int ok = mem_r32(data + 0x20u) == BUNDLE_MAGIC;
    if (ok && mem_r8(data + 6u) < hit->sets) mem_w8(data + 6u, hit->sets); /* a cache hit is already raised */
    ok = ok && mem_r8(data + 6u) == hit->sets;
    if (hit->applied && k < MAX_ROWS && !applied_logged[k]) {
        applied_logged[k] = 1;
        fprintf(stderr, "r3: %s at frame %u%s\n", hit->applied, libetc_frames(),
                ok ? "" : " (warning: set count not patched)");
    }
}

/* 8001db6c: closes the gaps between the loaded character bundles by sliding each one up against the one above it. It
 * never looks at what lies in a gap, because with the game's own bundle sizes only free memory does. A mod's bundle has
 * another size, so a block allocated in between can be alive there: with Costume B the title's demo reel had the next
 * scene's texture pack (0x800a7858) in a gap, the slide wrote over it, and its upload aborted on a garbage size (session
 * 20261221-204127, frame 5354). Then the gaps stay open until the next call. Bundle entries: 32 pointers at 0x800a84b0,
 * entry +0xc = the bundle's block. Heap blocks: the word at -8 is the next block's address, bits 21..24 of the word at
 * -4 are the owner, 0 for a free block. */
#define BUNDLES 0x800a84b0u
#define NBUNDLES 32u

/* The first live block between the bundle at `low` and the next one above it, `high`; 0 if there is none. */
static u32 live_between(u32 low, u32 high) {
    u32 at = low, next = mem_r32(at - 8u);
    while (next > at && next < high) {
        at = next;
        if (mem_r32(at - 4u) >> 21 & 15u) return at;
        next = mem_r32(at - 8u);
    }
    return 0;
}

void assist_bundleclose(Cpu *c, AssistOrig orig) {
    static int logged;
    u32 at[NBUNDLES], n = 0;
    for (u32 i = 0; i < NBUNDLES; i++) {
        u32 data = mem_r32(mem_r32(BUNDLES + 4u * i) + 0xcu), k = n;
        if (!data) continue;
        for (; k && at[k - 1u] > data; k--) at[k] = at[k - 1u];
        at[k] = data;
        n++;
    }
    for (u32 i = 1; i < n; i++) {
        u32 live = live_between(at[i - 1u], at[i]);
        if (!live) continue;
        if (!logged++)
            fprintf(stderr, "r3: bundles left in place at frame %u: block %#x is in use between them\n", libetc_frames(),
                    live);
        return;
    }
    orig(c);
}

/* -> where a write aimed at `target` should go on this actor: the mapped bone's same field, or `self` (the record's
 * own value word, so the write stays inside the object). The builder resolves each (bone, channel) to actor +0x178 +
 * bone * 108 + field (8002d900: rotation x/y/z +0x5c/+0x5e/+0x60, translation +0x44/+0x46/+0x48, scale
 * +0x64/+0x66/+0x68). Rotations are retargeted on every mapped bone; translations and scales only on the root and
 * hips (0, 1), which place the actor in the scene, and on the row's `moved` bones. Elsewhere they carry the other
 * skeleton's bone lengths (Mint's shin is 432 from the knee in her rest pose, Maya's 514; hatless Rue's spine is 99
 * longer) and would stretch it. A `moved` bone has the same rest translation and scale as its mapped bone, under the
 * mapped parent, so its writes fit both skeletons; muting them left props that animations move, such as Rue's axe,
 * wherever the worn model's own pose had them (Rue's axe in his hips outside combat, playtest 2026-12-16). */
static u32 retarget(u32 target, u32 self, u32 base, const s8 *map, u32 nbones, u64 moved) {
    u32 off = target - base, bone = off / BONE_REC, field = off % BONE_REC;
    int rot = field == 0x5cu || field == 0x5eu || field == 0x60u;
    int known = rot || field == 0x44u || field == 0x46u || field == 0x48u || field == 0x64u || field == 0x66u ||
                field == 0x68u;
    if (off >= nbones * BONE_REC || !known || map[bone] < 0) return self;
    if (!rot && bone > 1u && !(bone < 64u && (moved >> bone & 1u))) return self;
    return base + (u32)map[bone] * BONE_REC + field;
}

/* One built object {header, records, streams}: header +4 nconst, +6 ntracks, +8 nrestore. The 8-byte records
 * {target, value s16, flag} hold the constants and then the restore entries (8002dcfc sizes them nconst + nrestore);
 * the 20-byte streams have their target at +8 and value at +14. The players (8002d854, 8002e254, 8002e554) write
 * value -> *target. The object itself is kept: cutscenes time their steps by its length (header +0, 8002ee70), and a
 * substitute animation of another length stalled them. Adds to *mapped / *muted per write. */
static void retarget_object(u32 obj, u32 base, const s8 *map, u32 nbones, u64 moved, int *mapped, int *muted) {
    u32 hdr = mem_r32(obj), recs = mem_r32(obj + 4u), streams = mem_r32(obj + 8u);
    s32 nrec = (s16)mem_r16(hdr + 4u) + (s16)mem_r16(hdr + 8u), ns = (s16)mem_r16(hdr + 6u);
    for (s32 i = 0; i < nrec + ns; i++) {
        u32 at = i < nrec ? recs + 8u * (u32)i : streams + 20u * (u32)(i - nrec) + 8u;
        u32 self = i < nrec ? at + 4u : at + 6u, to = retarget(mem_r32(at), self, base, map, nbones, moved);
        mem_w32(at, to);
        if (to == self) *muted += 1;
        else *mapped += 1;
    }
}

/* 8002dcfc(a0 = actor, a1 = set record: +6 the set's slot, +7 its animation count): builds a set's objects into the
 * actor's slot (actor +0x220 + 28 * slot; slot +4 the objects, 12 bytes each). It returns at once if the slot is
 * taken, so an empty slot before the call means the objects are new, and each is retargeted exactly once. Slot 0 is
 * the worn character's own bundle, already right for the model. */
void assist_modelset(Cpu *c, AssistOrig orig) {
    u32 actor = c->r[4], set = c->r[5], k = 0;
    const ModelSwap *r = worn_row(actor, &k);
    u32 slot_idx = mem_r8(set + 6u), slots = mem_r32(actor + 0x220u), slot = slots + 28u * slot_idx;
    int fresh = r && r->map && slot_idx != 0u && slots - 0x80000000u < RT_RAM_SIZE && mem_r32(slot) == 0u;
    orig(c);
    if (!fresh || mem_r32(slot) == 0u) return;
    u32 base = mem_r32(actor + 0x178u), objs = mem_r32(slot + 4u), n = mem_r8(set + 7u);
    int mapped = 0, muted = 0;
    for (u32 i = 0; i < n; i++) {
        u32 obj = objs + 12u * i;
        if (mem_r32(obj) != 0u) retarget_object(obj, base, r->map, r->nbones, r->moved, &mapped, &muted);
    }
    if (k < MAX_ROWS && !set_logged[k]) {
        set_logged[k] = 1;
        fprintf(stderr, "r3: %s retargeted map set %u on actor %#x at frame %u (%d writes mapped, %d muted)\n", r->tag,
                slot_idx, r->id, libetc_frames(), mapped, muted);
    }
}

static void note_request(u32 actor, u32 asked, u32 played);

/* Set 0 (the character's own animations): the set record's header byte +4 counts map entries (ids 0x00..0x7f), +5
 * map2 entries (ids 0x80..0xff); a map byte 0xff is "no animation". 8002d5d4 drops (stores 0 at +0x232) a request
 * past the count or mapped to 0xff, and scripts then wait for an animation that never starts (Mint's 0x83, frame
 * 22674 of maya-opening.txt: the magic scene stalls). Returns whether the actor's set 0 has the id. */
static int set0_has(u32 actor, u32 anim) {
    u32 rec = mem_r32(actor + 0x220u), hdr, map, k = anim & 0x7fu;
    if (rec - 0x80000000u >= RT_RAM_SIZE) return 1; /* no sets yet: leave the request alone */
    hdr = mem_r32(rec);
    map = mem_r32(rec + ((anim & 0x80u) ? 0xcu : 0x8u));
    return k < mem_r8(hdr + ((anim & 0x80u) ? 5u : 4u)) && mem_r8(map + k) != 0xffu;
}

/* 8002d5d4(a0 = actor, a1 = animation id): the request. For an actor wearing a row's model, a set-0 id the worn bundle
 * lacks becomes the row's paired id; ids it has, and map sets (>= 0x100), are untouched. The asked and played ids are
 * kept per actor slot for the hitboxes (asked_id). */
void assist_modelreq(Cpu *c, AssistOrig orig) {
    u32 anim = c->r[5], k = 0;
    const ModelSwap *r = anim < 0x100u ? worn_row(c->r[4], &k) : 0;
    if (r && !set0_has(c->r[4], anim)) {
        for (u32 i = 0; i < r->nremap; i++) {
            if (r->remap[i][0] != anim) continue;
            c->r[5] = r->remap[i][1];
            if (k < MAX_ROWS && !req_logged[k][anim]) {
                req_logged[k][anim] = 1;
                fprintf(stderr, "r3: %s remapped animation %#x -> %#x at frame %u\n", r->tag, anim, c->r[5],
                        libetc_frames());
            }
            break;
        }
        /* No stand-in: 8002d5d4 drops the request and nothing plays (an attack the worn bundle lacks). Logged once
         * per id so a costume run names the ids a row still has to remap. */
        if (c->r[5] == anim && k < MAX_ROWS && !req_logged[k][anim]) {
            req_logged[k][anim] = 1;
            fprintf(stderr, "r3: %s has no stand-in for animation %#x (request dropped) at frame %u\n", r->tag, anim,
                    libetc_frames());
        }
    }
    if (r) note_request(c->r[4], anim, c->r[5]);
    orig(c);
}

static void set_bone(u32 rec, const s16 *rot, const s16 *tr) {
    for (u32 i = 0; i < 3u; i++) {
        mem_w16(rec + 0x5cu + 2u * i, (u16)rot[i]);
        mem_w16(rec + 0x44u + 2u * i, (u16)tr[i]);
    }
}

/* The stow row of an actor 8002e7f0 poses this frame (+0x90 bits 2 and 3), or 0. */
static const ModelStow *posed_stow(u32 actor) {
    u32 k = 0;
    if ((mem_r32(actor + 0x90u) & 0xcu) != 0xcu) return 0;
    const ModelSwap *r = worn_row(actor, &k);
    return r ? r->stow : 0;
}

static int weapon_drawn(u32 actor) { return (mem_r32(actor + 0x84u) & 0x20000000u) != 0u; }

/* 8002e7f0: for each posed actor it evaluates the animation (8002e554), then hangs the weapon by bone numbers
 * fixed per character id. For Rue (id 0): actor +0x84 bit 29 set, bone 31's parent (record word 0) = 30,
 * the grip; clear, its parent = 37, a mount on the hips, with rotation and translation zeroed. On another skeleton
 * those numbers are other bones (hatless Rue's grip and belt), which left the axe floating beside him (playtest
 * 2026-12-21). The rest pose goes in before the call, so an animation that moves the weapon still wins. */
void assist_modelstow(Cpu *c, AssistOrig orig) {
    static const s16 zero[3];
    for (u32 actor = ACTORS; actor < POSED_END; actor += ACTOR_SIZE) {
        const ModelStow *s = posed_stow(actor);
        if (!s || !weapon_drawn(actor)) continue;
        u32 base = mem_r32(actor + 0x178u), grip = base + s->grip * BONE_REC, hand = base + s->hand * BONE_REC;
        if (mem_r32(grip) == hand) continue;
        mem_w32(grip, hand);
        set_bone(grip, s->grip_rot, s->grip_tr);
        set_bone(base + s->blade * BONE_REC, s->blade_rot, s->blade_tr);
    }
    orig(c);
    for (u32 actor = ACTORS; actor < POSED_END; actor += ACTOR_SIZE) {
        const ModelStow *s = posed_stow(actor);
        if (!s || weapon_drawn(actor)) continue;
        u32 base = mem_r32(actor + 0x178u), grip = base + s->grip * BONE_REC;
        mem_w32(grip, base + s->body * BONE_REC);
        set_bone(grip, s->mount_rot, s->mount_tr);
        set_bone(base + s->blade * BONE_REC, zero, zero);
    }
}

/* ---- Hitboxes (ModelSwap.hits) ----
 * Hits are animation events (read 2026-11-30). 8002eb48(a0 = actor) walks the playing animation's list (object +0x228,
 * header +0x1c): {u8 type, u8 last, u8 size, u8, s16 start, s16 end, payload @ +8}. An event fires when, with
 * a0s = (start + 1) << 4, v1s = (end + 1) << 4 and the frame counters cur = s16 +0x234, prev = s16 +0x238:
 * a0s <= cur <= v1s, or (cur outside) prev < a0s && cur > v1s, or a0s <= prev < v1s. Type 1 (8002ec28) is skipped
 * when actor +0x88 bit 0 is set; payload kind 0 calls the hit test 8003b4a8(actor, payload + 4, payload + 16, s16
 * payload + 2), from 8002ec68 only. 8003b4a8 turns the two 12-byte point records {s16 x, y, z, vertex, bone; u8 part,
 * use_vertex} into world points with 8003ae18 (calls returning to 8003b508 and 8003b51c), sweeps the segment against
 * the actors and calls 8003b32c(target) on contact; the target's script does the damage. Its caller ignores v0. */

#define MAX_ACTORS 64u
#define RA_EVENT_HIT 0x8002ec70u /* 8002ec68 jal 8003b4a8 */
#define RA_POINT_A 0x8003b508u
#define RA_POINT_B 0x8003b51cu

void f_8003b4a8(Cpu *c); /* generated (funcs.h): goes through assist_modelhit */

static u16 req_asked[MAX_ACTORS], req_played[MAX_ACTORS]; /* per actor slot: last set-0 request, as asked and played */
static u8 req_known[MAX_ACTORS];
static struct {
    u32 actor;
    const s16 *pts; /* {A, B} actor-space points of the frame */
    u8 anim;
} inj;          /* an injected hit test is running */
static u32 hitting; /* the actor whose 8003b4a8 is running, or 0 */
static u8 evt_logged[MAX_ROWS][256];

static int actor_slot(u32 actor) {
    u32 off = actor - ACTORS;
    return off % ACTOR_SIZE == 0u && off / ACTOR_SIZE < MAX_ACTORS ? (int)(off / ACTOR_SIZE) : -1;
}

/* TEST ONLY (TOF_MODEL_FAULT): "nohits" injects nothing, "nosuppress" keeps the worn model's own hit events. */
static int fault(const char *name) {
    static int read;
    static const char *f;
    if (!read) {
        f = getenv("TOF_MODEL_FAULT");
        read = 1;
    }
    return f && strcmp(f, name) == 0;
}

/* The id the actor's playing animation was requested as (before the row's remap), if the record of its last request
 * still matches what plays (+0x232); otherwise (a state loaded mid-animation) what plays. */
static u32 asked_id(u32 actor) {
    u32 playing = mem_r16(actor + 0x232u);
    int s = actor_slot(actor);
    return s >= 0 && req_known[s] && req_played[s] == playing ? req_asked[s] : playing;
}

static void note_request(u32 actor, u32 asked, u32 played) {
    int s = actor_slot(actor);
    if (s < 0) return;
    req_asked[s] = (u16)asked;
    req_played[s] = (u16)played;
    req_known[s] = 1;
}

/* TEST ONLY: TOF_MODEL_HITLOG logs hit tests of actors wearing a row with hits (assist_modelhit) and landings
 * (assist_modelhitlog). */
static int hitlog_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("TOF_MODEL_HITLOG") != 0;
    return on;
}

static int fires(s32 cur, s32 prev, s32 a0s, s32 v1s) {
    if (a0s <= cur && cur <= v1s) return 1;
    if (prev < a0s) return cur > v1s;
    return prev < v1s;
}

/* One source hit event h of row r, for the actor's requested id: the counters are scaled from the worn animation's
 * length (wlen, header s16 +0) to the source's, the window and rule are the game's, and the points come from the frame
 * nearest the scaled counter. The hit test runs on two zeroed point records (bone 0, no vertex) on the guest stack, so
 * 8003ae18 runs its usual path, and assist_modelpt replaces its output. */
static void inject_hit(Cpu *c, u32 actor, const ModelSwap *r, const ModelHit *h, u32 k, u32 id, s32 wlen) {
    s32 cur = (s16)mem_r16(actor + 0x234u) * h->len / wlen, prev = (s16)mem_r16(actor + 0x238u) * h->len / wlen;
    if (!fires(cur, prev, (h->first + 1) << 4, (h->last + 1) << 4)) return;
    s32 f = cur / 16 - 1; /* the frame nearest the scaled counter, inside the window */
    if (f < h->first) f = h->first;
    if (f > h->last) f = h->last;
    Cpu save = *c;
    u32 sp = c->r[29] - 48u; /* 16 bytes of argument space, then the two records */
    for (u32 b = 16u; b < 48u; b += 4u) mem_w32(sp + b, 0u);
    inj.actor = actor;
    inj.pts = h->pts[f - h->first];
    inj.anim = h->anim;
    c->r[29] = sp;
    c->r[4] = actor;
    c->r[5] = sp + 16u;
    c->r[6] = sp + 32u;
    c->r[7] = (u32)(s32)h->a3;
    c->r[31] = RA_EVENT_HIT;
    f_8003b4a8(c);
    inj.actor = 0;
    *c = save;
    if (k < MAX_ROWS && !evt_logged[k][id]) {
        evt_logged[k][id] = 1;
        fprintf(stderr, "r3: %s hitbox %#x (source frames %d..%d) first fired at frame %u\n", r->tag, id, h->first,
                h->last, libetc_frames());
    }
}

/* 8002eb48(a0 = actor): after the worn animation's own events, run the source model's hits for the requested id: every
 * row of the table with that id (an animation can carry more than one hit event, each with its own window). */
void assist_modelevt(Cpu *c, AssistOrig orig) {
    u32 actor = c->r[4], k = 0;
    orig(c);
    const ModelSwap *r = worn_row(actor, &k);
    if (!r || !r->nhits || fault("nohits")) return;
    u32 obj = mem_r32(actor + 0x228u), id = asked_id(actor);
    if (obj == 0u || (mem_r32(actor + 0x88u) & 1u)) return;
    s32 wlen = (s16)mem_r16(mem_r32(obj));
    if (wlen <= 0) return;
    for (u32 i = 0; i < r->nhits; i++)
        if (r->hits[i].anim == id) inject_hit(c, actor, r, &r->hits[i], k, id, wlen);
}

/* ---- Baking a source model's hits (TOF_MODEL_BAKE) ----
 * TOOL ONLY. TOF_MODEL_BAKE=<character id> (decimal, or 0x hex) logs every hit test that the actor with that id at
 * +0x31c runs from its own animation events, as one line per test for tools/model/hitbake.py:
 *   r3: bake hit frame F actor S id C anim X len L start A end B cur U prev P a3 Z pa ax ay az pb bx by bz
 * anim is the requested id (asked_id), len the playing animation's length (object header s16 +0), start and end the
 * event's window (event s16 +4/+6; the event begins 12 bytes before 8003b4a8's a1, which is payload + 4, payload at
 * event + 8), cur and prev the frame counters (s16 +0x234/+0x238), and pa/pb the two points 8003ae18 returned, in actor
 * space (minus the position, turned by -yaw at s16 +0x318), the space ModelHit tables use. Run it on a vanilla run of
 * the source character (a row's swap off), so the events are the source model's own. It also opens the model hooks'
 * gate, so it is off in normal play. */
static struct {
    u32 actor;
    int got;
    s32 p[6];
} bake;

static int bake_id(void) {
    static int read, id = -1;
    if (!read) {
        const char *v = getenv("TOF_MODEL_BAKE");
        if (v && *v) id = (int)strtol(v, 0, 0);
        read = 1;
    }
    return id;
}

/* Before 8003b4a8 runs for an event of the baked character: start a record. */
static int bake_begin(u32 actor, u32 ra) {
    int id = bake_id();
    if (id < 0 || inj.actor || ra != RA_EVENT_HIT || (mem_r32(actor + 0x31cu) & 0xffffu) != (u32)id) return 0;
    bake.actor = actor;
    bake.got = 0;
    return 1;
}

/* After it: one line, or a note when 8003ae18 did not return both points. */
static void bake_end(u32 actor, u32 a1, s32 a3) {
    u32 ev = a1 - 12u, obj = mem_r32(actor + 0x228u);
    s32 len = obj ? (s16)mem_r16(mem_r32(obj)) : -1;
    bake.actor = 0;
    if (bake.got != 3) {
        fprintf(stderr, "r3: bake hit frame %u actor %d skipped (points %d of 2)\n", libetc_frames(), actor_slot(actor),
                (bake.got & 1) + (bake.got >> 1));
        return;
    }
    fprintf(stderr,
            "r3: bake hit frame %u actor %d id %u anim %#x len %d start %d end %d cur %d prev %d a3 %d pa %d %d %d pb %d "
            "%d %d\n",
            libetc_frames(), actor_slot(actor), mem_r32(actor + 0x31cu) & 0xffffu, asked_id(actor), len,
            (s16)mem_r16(ev + 4u), (s16)mem_r16(ev + 6u), (s16)mem_r16(actor + 0x234u), (s16)mem_r16(actor + 0x238u), a3,
            bake.p[0], bake.p[1], bake.p[2], bake.p[3], bake.p[4], bake.p[5]);
}

/* 8003b4a8: an actor wearing a row with hits drops its own hit events (the worn model's moves); only the injected
 * test runs. Other callers and actors are untouched. TEST ONLY with TOF_MODEL_HITLOG: logs each such actor's test,
 * "r3: hit test frame F attacker A anim X src table|own[ dropped]". */
void assist_modelhit(Cpu *c, AssistOrig orig) {
    u32 actor = c->r[4], k = 0, outer = hitting;
    const ModelSwap *r = c->r[31] == RA_EVENT_HIT ? worn_row(actor, &k) : 0;
    int worn_hits = r && r->nhits, drop = worn_hits && !inj.actor && !fault("nosuppress");
    if (worn_hits && hitlog_on())
        fprintf(stderr, "r3: hit test frame %u attacker %d anim %#x src %s%s\n", libetc_frames(), actor_slot(actor),
                inj.actor ? inj.anim : asked_id(actor), inj.actor ? "table" : "own", drop ? " dropped" : "");
    if (drop) return;
    u32 a1 = c->r[5];
    s32 a3 = (s32)c->r[7];
    int baking = bake_begin(actor, c->r[31]);
    hitting = actor;
    orig(c);
    hitting = outer;
    if (baking) bake_end(actor, a1, (s16)a3);
}

/* 8003ae18(a0 = actor, a1 = record, a2 = out): for the injected test's two points, out = the actor's position
 * (+4/+8/+0xc) + the table's point turned by the actor's yaw (s16 +0x318). */
void assist_modelpt(Cpu *c, AssistOrig orig) {
    u32 actor = c->r[4], out = c->r[6], ra = c->r[31];
    orig(c);
    if (bake.actor && actor == bake.actor && (ra == RA_POINT_A || ra == RA_POINT_B)) {
        /* actor space: d = out - pos, turned by -yaw (the inverse of the turn below) */
        double b = (s16)mem_r16(actor + 0x318u) * (6.283185307179586 / 4096.0), cb = cos(b), sb = sin(b);
        s32 dx = (s32)mem_r32(out) - (s32)mem_r32(actor + 4u), dy = (s32)mem_r32(out + 4u) - (s32)mem_r32(actor + 8u),
            dz = (s32)mem_r32(out + 8u) - (s32)mem_r32(actor + 0xcu), *p = bake.p + (ra == RA_POINT_A ? 0 : 3);
        p[0] = (s32)lround(dx * cb - dz * sb);
        p[1] = dy;
        p[2] = (s32)lround(dx * sb + dz * cb);
        bake.got |= ra == RA_POINT_A ? 1 : 2;
        return;
    }
    if (!inj.actor || actor != inj.actor || (ra != RA_POINT_A && ra != RA_POINT_B)) return;
    const s16 *p = inj.pts + (ra == RA_POINT_A ? 0 : 3);
    double b = (s16)mem_r16(actor + 0x318u) * (6.283185307179586 / 4096.0), cb = cos(b), sb = sin(b);
    mem_w32(out, (u32)((s32)mem_r32(actor + 4u) + (s32)lround(p[0] * cb + p[2] * sb)));
    mem_w32(out + 4u, (u32)((s32)mem_r32(actor + 8u) + p[1]));
    mem_w32(out + 8u, (u32)((s32)mem_r32(actor + 0xcu) + (s32)lround(-p[0] * sb + p[2] * cb)));
}

/* 8003b32c(a0 = target): a hit lands. TEST ONLY: with TOF_MODEL_HITLOG set, log
 * "r3: hit frame F attacker A target T anim X src S" (slots; anim the attacker's requested id; src "table" for an
 * injected test, "own" for the attacker's own event, "-" outside 8003b4a8). */
void assist_modelhitlog(Cpu *c, AssistOrig orig) {
    if (hitlog_on()) {
        u32 a = inj.actor ? inj.actor : hitting, anim = 0;
        const char *src = "-";
        if (inj.actor) {
            anim = inj.anim;
            src = "table";
        } else if (a) {
            anim = asked_id(a);
            src = "own";
        }
        fprintf(stderr, "r3: hit frame %u attacker %d target %d anim %#x src %s\n", libetc_frames(),
                a ? actor_slot(a) : -1, actor_slot(c->r[4]), anim, src);
    }
    orig(c);
}
