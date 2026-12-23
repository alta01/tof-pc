/* Rue's costume (option rue_costume: a = his own model, b = hatless Rue): a model-swap row (models.h).
 *
 * Costume B is the hatless Rue the game itself plays in its late scenes: character id 5, archive section 7 file 11
 * (disc file 4596; 2 * id + 1, read from the character directory at 0x800a7e28 in RAM, 2026-11-30). Its bundle has
 * 40 bones and 20 animation-set slots; Rue's own (id 0, file 4586) 38 bones and 70 slots. Rue's actor keeps id 0, so
 * his moves, scripts and menus stay his; the model, its textures and its own set-0 animations (the field moves) come
 * from the hatless bundle.
 *
 * Skeletons (rest positions from tof.formats.character, 2026-11-30): bones 0..16 are the same; Rue's head 17 and 18
 * are hatless 18 and 19 (hatless 17 is an extra neck joint at the chest); Rue's hat 19..22 has no counterpart (the
 * hatless hair 20..23 keeps its own pose); Rue 23..36 (arms, axe, belt) are hatless 24..37 at the same places
 * relative to their parents; Rue 37 has none. The hatless spine is 99 units longer (bone 14 sits higher), which is
 * why only rotations are retargeted below the hips.
 *
 * Rue's set-0 ids 32..36 run parallel to 0..4 (same lengths: 30, 30, 20, 22, 27 frames against 20, 30, 20, 22, 27)
 * and 65 (8 frames) to 5 (10 frames); the hatless bundle has 0..12 and 96..100 only, so those are remapped.
 *
 * Fights (2026-12-16): Rue's moves stay his own script's, but each animation carries its own hit events, so in
 * Costume B his attacks played the hatless bundle's 96..100 (the moves of the final Valen fight) and hit with that
 * model's events. The row carries Rue's own hitboxes (costume_hits.h, baked from a Costume A run with
 * tools/model/hitbake.py; ModelSwap.hits, models.c): his attacks hit where Rue's do, and the hatless model's own hit
 * events are dropped for him. The Valen fight should not be touched: there the game asks for id 5 itself, and
 * 80024254 stores the asked-for id at +0x31c, so that actor has 5 there and never matches this row (models.c worn_row
 * needs 0); its own events, block included, run as in the vanilla game. Inferred from the acquire, not yet checked in
 * the Valen fight itself: with TOF_MODEL_HITLOG on, that fight must log no "src table" hit tests. */
#include <stdio.h>

#include "gp0.h" /* libetc_frames */
#include "maya.h"
#include "models.h"
#include "costume_hits.h" /* RUE_HITS, RUE_NHITS: Rue's own hitboxes, baked by tools/model/hitbake.py */

#define RUE_ID 0u
#define HATLESS_ID 5u
#define RUE_SETS 70u

static const s8 rue_to_hatless[38] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 18, 19, -1, -1, -1, -1, 24, 25, 26, 27, 28, 29, 30,
    31, 32, 33, 34, 35, 36, 37, -1,
};

static const u8 rue_anim_remap[][2] = {{32, 0}, {33, 1}, {34, 2}, {35, 3}, {36, 4}, {65, 5}};

/* Rue's bones whose map-set translations and scales are retargeted too (ModelSwap.moved): each has the same rest
 * translation and scale as its hatless bone, and its parent maps to the hatless bone's parent (file 4586 against 4596,
 * 2026-12-16): legs 2..13, neck 15 and 16, head 18, arms 23..29 and 35, the axe 30..34 (hand grip 30, blade root 31,
 * meshes 32 and 34) and the belt 36. Left out: 0 and 1 (always retargeted), 14 (the hatless spine is 99 longer) and 17
 * (its hatless bone hangs from the extra neck joint). Rue's animations carry the axe by moving the blade root (bone 31
 * translation): his own field moves outside combat (32..36) put it at his side, and a map set that does the same had
 * that write muted, so the axe kept the hatless model's own offset, hundreds of units off (worked from the bundles
 * with tof.formats.character_anim, not yet seen on screen). */
#define BONES(a, b) (((1ull << ((b) - (a) + 1)) - 1ull) << (a))
#define RUE_MOVED (BONES(2, 13) | BONES(15, 16) | (1ull << 18) | BONES(23, 36))

/* The sheathed axe: Rue's mount is his bone 37 on the hips (1), which the hatless skeleton lacks, so its grip (31)
 * stands in, at the pose Rue's standing animations 32 and 33 hold bone 37 (his walks 34..36 sway it; that sway is not
 * reproduced). Rest poses from file 4596. */
static const ModelStow rue_stow = {
    .grip = 31, .blade = 32, .hand = 30, .body = 1,
    .mount_rot = {165, -1226, 510}, .mount_tr = {7, 31, 184},
    .grip_rot = {0, 231, 208}, .grip_tr = {1, 77, 12}, .blade_tr = {0, 31, -518},
};

#define TITLE_CHOICE_ADDR 0x8009b354u /* C[31]: Rue's prompt on the served title leaves 2 (Costume A) or 3 (B) */

/* Costume B is worn. Rue's select-screen prompt (rue_costume = ask, maya_patch.h recipes maya_rue and rue) leaves its
 * choice in C[31]; the first acquire after it stores the choice in the option (so the quick menu's row shows and
 * toggles it) and clears C[31] (0, as vanilla leaves it for Rue). */
static int costume_b(void) {
    u32 asked = maya_title_served() ? mem_r32(TITLE_CHOICE_ADDR) : 0;
    if (asked == 2u || asked == 3u) {
        g_assist.rue_costume = (int)(asked - 2u);
        mem_w32(TITLE_CHOICE_ADDR, 0);
        fprintf(stderr, "r3: costume chosen on the select screen: %s at frame %u\n", asked == 3u ? "b" : "a",
                libetc_frames());
    }
    return g_assist.rue_costume == 1;
}

const ModelSwap costume_swaps[] = {
    {"costume", "costume rue b applied", costume_b, RUE_ID, HATLESS_ID, RUE_SETS, rue_to_hatless,
     sizeof rue_to_hatless, rue_anim_remap, sizeof rue_anim_remap / sizeof rue_anim_remap[0], RUE_HITS, RUE_NHITS,
     RUE_MOVED, &rue_stow},
};
const u32 costume_nswaps = sizeof costume_swaps / sizeof costume_swaps[0];
