/* Combo bells for the Christmas costumes (dress.h): each landed hit rings sleigh bells whose register follows the
 * game's combo. Sound only, and host only: nothing here writes guest memory or a register, and no SPU voice or SPU RAM
 * is used. The bells are synthesised here, mixed into the finished samples (sound_mix, sound.h) and so reach the WAV
 * and the speakers alike. A save state holds none of it.
 *
 * Mint's bells ring on top of her own hit sound. Rue's start with his own hit sound, whose two voices are softened
 * above 900 Hz (spu_soften, spu.h) so that the bells take the place of its bright part. */
#ifndef TOF_JINGLE_H
#define TOF_JINGLE_H

#include "rt.h"

/* Build the eight bells and take sound_mix and spu_key_hook. Only the first call does anything. */
void jingle_init(void);

/* Hero id (0 Rue, 1 Mint) landed a hit with move 0..2 (combo hits 1..3) or 3 (jump attack); any other move rings as
 * hit 1. One bell per hero per video frame, none while the game has its effect sounds off. */
void jingle_hit(u32 id, s32 move);

/* Silence: the bells, a hit still waiting for its sound, and the softened voices (a save state was loaded). */
void jingle_reset(void);

#endif
