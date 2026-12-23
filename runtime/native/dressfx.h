/* Snow for the Christmas costumes (dress.h): a landed hit throws snow at the contact point, and Rue's blade tip and
 * both of Mint's rings shed a little all the time. Looks only: nothing here writes guest memory or a register.
 *
 * The snow is host-side. Once per tick, inside the walk of the game's ordered table (gp0_overlay, gp0.h), guest RAM
 * holds the pose and camera the table was built from, so the effect projects from RAM, steps its particles and draws
 * them over the world and under the HUD. A fixed seed and a fixed pool make a run repeat exactly.
 *
 * TEST ONLY: env TOF_DRESSFX=off, read once, keeps the snow off with the costume on. */
#ifndef TOF_DRESSFX_H
#define TOF_DRESSFX_H

#include "assist.h" /* AssistOrig */
#include "rt.h"

/* Turn the snow on: sets gp0_overlay. worn(id) tells whether hero id (0 Rue, 1 Mint) is loaded in costume. */
void dressfx_install(int (*worn)(u32 id));

/* One tick: queued hits, the passive shedding, one step, the drawing. Called through gp0_overlay. */
void dressfx_draw(void);

/* Forget every particle and queued hit, and reseed (a save state was loaded). */
void dressfx_reset(void);

/* assist.csv hook, gate "dress": 800457ac(a0 = actor, a1 = effect) plays an actor's own effect. The hit test calls it
 * for each target it touches, which queues a burst and rings the bells (jingle.h). The game's own call runs
 * unchanged. */
void assist_dresshit(Cpu *c, AssistOrig orig);

#endif
