/* Maya mode, title screen (S3, S6): serve a patched copy of the title-screen script file (archive file 4560) and the
 * archive TOC in place of the disc's sectors, so the New Game select screen is a carousel of Mint, Maya and Rue, and
 * confirming Mint asks for her costume (Mint or Maya).
 * The patched bytes are built at startup from the user's own disc; nothing disc-derived is stored in the source.
 * The patched file is served through the override layer (override.h), which owns the virtual disc layout.
 * Off (the default): maya_init reads nothing and registers nothing. */
#ifndef TOF_MAYA_H
#define TOF_MAYA_H

#include "assist.h" /* AssistOrig */
#include "rt.h"

/* Once, after the disc image is open and before the game boots. When Maya mode is on, reads the TOC sector and file
 * 4560 from the disc, checks them, and builds the patched sectors. Any mismatch prints
 * "r3: warning: maya unavailable (<reason>)" and leaves the mode inactive (vanilla). */
void maya_init(void);

/* After override_commit (r3.c on_disc): drops the mode if the layer refused the layout, and writes the TEST ONLY
 * TOF_MAYA_DUMP files (the built 4560.bin and the served TOC sectors 32-33 as toc32.bin). */
void maya_after_commit(void);

/* 1 when a patched title is served (Maya mode, or rue_costume = ask with its prompt): costume.c reads the prompt's
 * choice from C[31] only then. */
int maya_title_served(void);

/* Maya mode's model-swap rows (models.h: maya_swaps). While the Maya title was served and Maya was confirmed (C[31]
 * at 0x8009b354 == 1): the hero (id 1) wears Maya's model (0x1d) with Mint's 107 set slots, Mint's map sets retargeted
 * and the set-0 ids Maya lacks remapped; the Maya NPC (id 0x1d) wears Mint's model with Maya's map sets retargeted.
 * Logs "r3: maya player applied at frame N" once. */

#endif
