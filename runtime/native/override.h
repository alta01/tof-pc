/* File overrides (plan 010 item 4): serve patched copies of archive files in place of the disc's, in one virtual disc
 * layout. Maya mode registers its title file here; --override PATH loads mod recipes (`tofovr 1`, tools/override.py).
 * Off (the default, nothing registered): nothing is read and every call returns at its first check.
 *
 * The game takes a file's byte size from its TOC word's pad (top byte) and its sector count from the next entry's LBA
 * (tof/archive.py parse_toc), and reads every file through the TOC (docs/ARCHIVE.md). So a file that grows cannot move
 * alone: the served TOC keeps each overridden file at its LBA with its new sector count, and every later entry, up to
 * and including the end sentinel, moves up by the sectors added before it. override_map turns the virtual LBAs the
 * game asks for back into physical ones; the zero sectors after the sentinel absorb the shift. */
#ifndef TOF_OVERRIDE_H
#define TOF_OVERRIDE_H

#include "rt.h"

/* Register a served file before override_commit: archive file `file` (absolute index) becomes len bytes copied from
 * bytes, in `sectors` sectors (0: the fewest that hold len, never fewer than the disc's). A file already registered is
 * refused: "r3: warning: override <who>: file N already served by <other>"; returns 0 when registered, -1 if not. */
int override_add(u32 file, const u8 *bytes, u32 len, u32 sectors, const char *who);

/* Load a `tofovr 1` recipe (copy ranges from the disc's file + our bytes) and register every file it patches. The
 * recipe is all or nothing: any error prints "r3: warning: override PATH unavailable (<reason>)" and registers
 * none of it. Returns 0 when registered. */
int override_recipe(const char *path);

/* Read a recipe that patches exactly archive file `file`, without serving it: *disc (disc_len bytes) becomes the disc's
 * file and *out (out_len bytes) the patched one, both malloc'd. Any error prints the same warning as override_recipe
 * and returns -1. */
int override_read(const char *path, u32 file, u8 **disc, u32 *disc_len, u8 **out, u32 *out_len);

/* Once, after every override_add / override_recipe and before the game boots: build the served TOC and the layout.
 * With nothing registered it does nothing. Prints "r3: override layout: N file(s), +S sector(s) (...)". A layout that
 * does not fit the disc prints "r3: warning: override layout unavailable (<reason>)" and serves vanilla. */
void override_commit(void);

/* 1 when at least one file is served. */
int override_active(void);

/* cd.c, per streamed sector: if lba is a served TOC sector or a served file's sector, overwrite the 2048 user-data
 * bytes and return 1; else return 0 and touch nothing. */
int override_sector(u32 lba, u8 *user2048);

/* cd.c: the physical LBA to read for a virtual one (lba itself when nothing is served). */
u32 override_map(u32 lba);

/* After a save-state load, before the guest runs: the guest's RAM copy of the archive TOC (0x80095a7c, copied once at
 * boot) has the layout the state was saved under. Any layout of the disc's files is recognised (the disc's own, or one
 * that grows files and moves later entries up); it is rewritten to the layout served now and the CD stream's pending
 * LBAs are moved with their files (cd_relayout_map), printing "r3: override layout: guest file table rewritten
 * (layout F -> T)" (0 = the disc's layout, 1 = an override layout). A table not loaded yet is left alone; one it
 * cannot recognise prints "r3: warning: override layout: guest file table not recognised". Reads the disc's TOC on
 * its first call when override_commit did not. */
void override_relayout(void);

#endif
