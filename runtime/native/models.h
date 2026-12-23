/* Model swaps: one schema for the character mods that dress a character in another model (Maya mode, maya.c; Rue's
 * costume, costume.c). Each mod supplies rows; this layer owns the assist.csv hooks they share (gate
 * "models": models_on(), see assist.h) and applies whichever rows are on.
 *
 * A row says: while active(), the character-cache acquire 800232a0 loads `worn` where the game asks for `id`. The
 * actor keeps `id` (its scripts, moves and +0x31c stay), so an actor wears a row's model when its id (+0x31c) is the
 * row's `id` and the cache slot it holds (+0x184, slot +0 the loaded id) has `worn` (whether or not the row is still
 * active: a costume switched off in the quick menu keeps dressing the actor until it is acquired again). For such an
 * actor:
 *   - sets: the worn bundle's byte +6 (animation-set slots the actor allocates) is raised to `sets` if lower, so the
 *     map sets the game registers for `id` fit (0: leave it);
 *   - map: map sets (slot >= 1) are authored for `id`'s skeleton: each write is retargeted to bone map[b] of the worn
 *     skeleton (rotations; translations and scales only on the root and hips and on the bones in `moved`), or muted
 *     where map[b] < 0;
 *   - remap: set-0 ids the worn bundle lacks become the paired id of its own, so scripts waiting on them still see an
 *     animation play;
 *   - hits: attack hitboxes. Hits are animation events (8002eb48 walks the playing animation's event list; type 1 runs
 *     the hit test 8003b4a8 on a segment between two points). The worn bundle's events belong to its own moves, so for
 *     an actor wearing a row with hits, its own hit events are dropped and each listed source id (as requested, before
 *     remap) runs the source model's hits instead (every row with that id: an animation may carry several events):
 *     the same window and fire rule, scaled to the worn animation's length, with the segment's two points read from the
 *     row's table (actor space) instead of the worn skeleton. Tables are baked from a run of the source character with
 *     TOF_MODEL_BAKE=<its id> (models.c logs each own hit test) by tools/model/hitbake.py;
 *   - stow: the game's own code (8002e7f0) hangs a sheathed weapon on a mount bone by `id`'s bone numbers; a worn
 *     skeleton without that bone uses its grip bone as the mount (see ModelStow). */
#ifndef TOF_MODELS_H
#define TOF_MODELS_H

#include "assist.h" /* AssistOrig */
#include "rt.h"

typedef struct ModelSwap {
    const char *tag;     /* log prefix: "r3: <tag> retargeted map set ...", "r3: <tag> remapped animation ..." */
    const char *applied; /* logged once as "r3: <applied> at frame N" when the swapped model is first acquired, or 0 */
    int (*active)(void); /* the row applies now */
    u32 id, worn;        /* character ids: asked for -> loaded */
    u8 sets;             /* raise bundle byte +6 to this (0: leave) */
    const s8 *map;       /* id's bone -> worn bone, nbones entries; 0: map sets untouched */
    u32 nbones;
    const u8 (*remap)[2]; /* {missing set-0 id, worn bundle's id}, nremap pairs */
    u32 nremap;
    const struct ModelHit *hits; /* source hitboxes by requested id, nhits rows; 0: the worn model's own events */
    u32 nhits;
    u64 moved; /* bit b: map-set translations and scales of id's bone b are retargeted too (see retarget, models.c) */
    const struct ModelStow *stow; /* how the worn skeleton carries a sheathed weapon; 0: as the game leaves it */
} ModelSwap;

/* The weapon bones of a worn skeleton: the grip (child of the hand; no mesh of its own) and the blade (child of the
 * grip). Sheathed, the grip hangs on `body` at mount_rot / mount_tr and the blade sits on it at zero. Drawn, the grip
 * is back on `hand` and both start from their rest pose. */
typedef struct ModelStow {
    u8 grip, blade, hand, body;
    s16 mount_rot[3], mount_tr[3];
    s16 grip_rot[3], grip_tr[3], blade_rot[3], blade_tr[3]; /* rest */
} ModelStow;

/* One hit event of the source model, baked into actor space: on the source animation `anim` (len frames) the event
 * fires over frames first..last (its window, as the event's s16 start/end) and calls 8003b4a8 with a3. pts holds one
 * row per frame first..last: {Ax, Ay, Az, Bx, By, Bz}, the segment's ends relative to the actor's position, unrotated
 * (yaw 0; 4096 units = 360 degrees, world = pos + R(yaw) local about Y). */
typedef struct ModelHit {
    u8 anim, len, first, last;
    s16 a3;
    const s16 (*pts)[6];
} ModelHit;

/* The rows of each mod (maya.c, costume.c). */
extern const ModelSwap maya_swaps[];
extern const u32 maya_nswaps;
extern const ModelSwap costume_swaps[];
extern const u32 costume_nswaps;

/* assist.csv hooks (generated funcs.h declares them too). */
void assist_modelchar(Cpu *c, AssistOrig orig); /* 800232a0, the character-cache acquire (a0 = character id) */
void assist_bundleclose(Cpu *c, AssistOrig orig); /* 8001db6c, closes the gaps between character bundles */
void assist_modelset(Cpu *c, AssistOrig orig);  /* 8002dcfc, the animation-set builder (a0 = actor, a1 = set) */
void assist_modelreq(Cpu *c, AssistOrig orig);  /* 8002d5d4, the animation request (a0 = actor, a1 = id) */
void assist_modelevt(Cpu *c, AssistOrig orig);  /* 8002eb48, the animation event walker (a0 = actor) */
void assist_modelhit(Cpu *c, AssistOrig orig);  /* 8003b4a8, the hit test (a0 = actor, a1/a2 = point records, a3) */
void assist_modelpt(Cpu *c, AssistOrig orig);   /* 8003ae18, a point record to world (a0 = actor, a1 = rec, a2 = out) */
void assist_modelstow(Cpu *c, AssistOrig orig); /* 8002e7f0, the per-frame pose pass over the actor table */
void assist_modelhitlog(Cpu *c, AssistOrig orig); /* 8003b32c, a hit landing (a0 = target); TEST ONLY log */

#endif
