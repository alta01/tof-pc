/* Christmas costumes (options rue_costume = christmas and mint_costume = christmas): the hero's own character file
 * with an edited mesh and textures, baked from the user's disc by tools/model/festive.py into
 * <exe dir>\mods\xmas-rue.tofovr and xmas-mint.tofovr.
 *
 * The character keeps its id, skeleton, animations and vertex numbers, so nothing is retargeted (unlike models.h).
 *
 * Three loaders bring a character in: the map loader (8001aa78, the usual one; every map section carries its own copy
 * of the hero's file, byte-identical on the disc), 8001c268 and 8001c3d0. Each asks the file's size (80049cc8),
 * allocates that much and registers the block in the file cache; the read may finish later, and the cache may move the
 * block. The first acquire relocates it (80023020) and uploads its textures. So the size call answers the costume's
 * size, and the costume is written over the file just before the relocation. The disc read, the file table and the
 * save-state layout stay the game's own.
 *
 * A hero stays cached from map to map, so a costume picked in play needs a reload: when a map's first acquire of him
 * (800232a0) looks in the cache (8001d674) and he wears the wrong bundle, his entry is dropped the way the game's own
 * evictor (8001d22c) does it, and the acquire reads him again (8001c3d0). Which bundle a block holds is read from the
 * block. */
#ifndef TOF_DRESS_H
#define TOF_DRESS_H

#include "assist.h" /* AssistOrig, dress_on */
#include "rt.h"

/* Where the recipes are (with a trailing separator). Without it, or with a recipe missing or refused, the option
 * prints "r3: warning: costume <name> unavailable" once and the character keeps the disc's model. */
void dress_dir(const char *dir);

/* After a save-state load: a hero on his way in belongs to the game that was replaced, and so does the snow. A state
 * made in costume runs no loader, so the recipes of the chosen costumes are read here. */
void dress_reset(void);

/* 1 when hero id (0 Rue, 1 Mint) is loaded in his costume (dressfx.h). */
int dress_worn(u32 id);

/* assist.csv hooks, gate "dress" (dress_on). */
void assist_dresssize(Cpu *c, AssistOrig orig);  /* 80049cc8, a file's size */
void assist_dressfind(Cpu *c, AssistOrig orig);  /* 8001d674, find a cached file (a0 = kind, a1 = id) */
void assist_dressreloc(Cpu *c, AssistOrig orig); /* 80023020, relocate a character bundle (a0 = data) */

#endif
