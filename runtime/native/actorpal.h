/* Actor palettes (plan 010 D5, mod M-001): recolour one scene entity's model by rewriting the CLUTs its actor uses.
 *
 * Rules come from `palette <map> <entity> hue <deg>` lines in `tofovr 1` recipes (override.c). With no rule (the
 * default) actorpal_vsync returns at its first check and nothing is read or written: off is identical.
 *
 * Why this is per actor: 800240b0, the model setup, builds a texture table for each actor (8002b534, stored at
 * actor +0x180: 6 bytes per texture, the CLUT id at +2) and uploads the bundle's palette row for that actor alone
 * (8002b3b8, y = 255 - vslot / 2, x = 0 or 256 by vslot parity; vslot = actor +0x2d0). Actors that wear the same
 * model share the texture pixels but not the palette, so rewriting the CLUTs one actor's table names changes only
 * that actor. Observed on map 0x6c with four Poppul Purrels (actors 1, 2, 3, 5: rows 255/254/254/253).
 *
 * Untextured faces (the Purrel's hair) take their colour from the primitives, not a CLUT. Each actor owns its
 * primitives: per model part (actor +0x17c, 0x2c bytes each; the count is byte +4 of *(actor +0x174)) two buffers,
 * built once, in which the face handlers (table at 0x80093040, run from 80012ab8 / 80012cc0 through 800121c8) only
 * rewrite XY and the ordering-table link. So their vertex colours are rotated in guest RAM by the same angle. */
#ifndef TOF_ACTORPAL_H
#define TOF_ACTORPAL_H

#include "rt.h"
#include "savestate.h"

/* Register a rule: while map `map` is current, entity `entity`'s model colours are turned around the hue circle by
 * one angle, chosen so that the saturation-weighted mean hue of its clearly coloured entries lands on `hue` degrees
 * (0..359). Each colour keeps its HSL lightness and saturation (to 5-bit rounding), index 0 of each CLUT and each
 * STP bit; greys are unchanged. Returns 0, or -1 when the table of rules is full or hue is out of range. */
int actorpal_add(u32 map, u32 entity, u32 hue);

/* Once per video frame (libetc.c, next to assist_vsync): applies the rules. */
void actorpal_vsync(u32 frame);

/* Save states (section ASST, savestate.c asst_ss): every rule's cache, because the colours it wrote are in guest
 * RAM and VRAM and only the cache knows which are its own. Without it a loaded state's colours are taken for the
 * game's and turned again (plan 010 D12). One shape whatever is registered: MAX_RULES (actorpal.c) slots. On load a slot
 * goes to the rule this run registered for the same (map, entity, hue); a slot that matches none is skipped, and a
 * rule that no slot matches starts empty, as at boot. */
void actorpal_ss(SsIo *io);
/* The bytes actorpal_ss writes (the ASST version 1 -> 2 migration appends this many zero bytes: no rule saved). */
size_t actorpal_ss_bytes(void);

/* The colour transform alone (host-side tests): a 15-bit BGR colour with its STP bit -> its hue turned by `delta`
 * degrees, lightness and saturation kept, STP kept. 0x0000, 0x8000 and greys are returned unchanged. */
u16 actorpal_rotate(u16 c, double delta);

/* The same for a 24-bit GP0 colour (0xBBGGRR). */
u32 actorpal_rotate24(u32 rgb, double delta);

#endif
