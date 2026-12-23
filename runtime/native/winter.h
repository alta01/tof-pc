/* PROTOTYPE. The winter forest under foot and in the ear, only in a Christmas costume:
 *   the drift layer of a baked room (a texture the pack marks) is blended by adding;
 *   the forest's water is frozen: its bed counts as a floor at the water's height, so nobody wades, falls in or is hurt;
 *   the hero slides a little when he stops on snow; on ice he gathers speed slowly and slides far;
 *   wind over the music on the peak and at the tower, muffled wind and drips in the caves. */
#ifndef TOF_WINTER_H
#define TOF_WINTER_H

#include "assist.h"

/* assist.csv hooks, gate "dress": 8002ade0(pack) fills the texture table; 80033390(actor, step) walks an actor. */
void assist_snowtex(Cpu *c, AssistOrig orig);
void assist_snowstep(Cpu *c, AssistOrig orig);

/* Once per drawn frame (weather_draw): keeps the wind in the mix. */
void winter_tick(void);

#endif
