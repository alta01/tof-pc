/* PROTOTYPE. Snowfall over the winter forest (tools bake its rooms), drawn like dressfx.h's snow: host-side, inside the
 * walk of the ordered table, over the world and under the HUD. Also turns the palette that makes the descent's
 * meltwater run. Never writes guest memory. */
#ifndef TOF_WEATHER_H
#define TOF_WEATHER_H

#include "rt.h"

/* One tick: called from dressfx_draw, so it runs only in a Christmas costume. */
void weather_draw(void);

/* A backdrop quad's colour (0xBBGGRR) under the winter sky: gp0_backdrop, gp0.h. */
u32 weather_backdrop(u32 bgr);

/* How hard it blows at s seconds, -1 .. 1. */
float weather_gust(float s);

#endif
