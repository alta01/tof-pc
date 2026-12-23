/* Save-state file format, version checks and migration (plan 005 D2-D7; docs/SAVESTATES.md).
 *
 * Portable C: this file and ssfile.c include only the C standard library, so the format layer builds with cl and
 * gcc and is tested without the runtime (tests/test_sscompat.py). savestate.c owns the module table and the module
 * state functions; it hands the table to these functions as an SsTable.
 *
 * File layout, format 3 (all integers little-endian):
 *   header (100 bytes)
 *     off  0  char magic[8] "TOFSTATE"
 *     off  8  u32 format          (3)
 *     off 12  u32 header_bytes    (100)
 *     off 16  u64 disc_hash       FNV-1a 64 of the disc's raw sector 16 (2352 bytes)
 *     off 24  u32 disc_sectors    the disc's sector count
 *     off 28  u32 frame           the video frame
 *     off 32  u32 sections        number of sections that follow
 *     off 36  char provenance[64] NUL-terminated, informational only (never compared): "exe <16 hex>", optionally
 *                                 followed by " rev <git short sha>"; a migrated format-2 file: "exe <16 hex> (format 2)"
 *   section, once per table row in table order (MAIN first)
 *     char tag[4] | u32 version | u32 length | u32 crc32 of the body | length bytes of body
 * Every later format keeps the fields at offsets 0-99 where they are (it may only add header fields after them), so
 * an older build can name a newer file's provenance in its refusal.
 *
 * Format 2 (read and migrated, never written):
 *   header (88 bytes): magic[8] | u32 format (2) | u32 header_bytes (88) | char build[64] | u32 frame | u32 sections
 *   build is "exe <16 lowercase hex> disc <16 lowercase hex> <decimal sector count>"; the disc fields come from it.
 *   Sections are laid out as in format 3. Format 2 -> 3 rewrites the header only and copies every section byte for
 *   byte. A format-2 build string that does not have exactly that form is refused (DAMAGED).
 * Format 1 and older are refused (TOO_OLD).
 *
 * The CRC is zlib's CRC-32 (reflected polynomial 0xEDB88320, initial and final XOR 0xFFFFFFFF).
 *
 * Compatibility policy (plan 005 D1, D11): the key is the format version plus each section's version, never the exe.
 * Changing what a module's state function saves bumps that section's version in savestate.c and adds either a
 * migration step (SsSecMig, from -> from + 1) or raises the section's `oldest`. Adding, removing or reordering a
 * section bumps the format and adds a format step in ssfile.c. */
#ifndef TOF_SSFILE_H
#define TOF_SSFILE_H

#include <stddef.h>
#include <stdint.h>

#define SS_FORMAT 3u        /* the format this build writes */
#define SS_FORMAT_OLDEST 2u /* the oldest format this build migrates */
#define SS_PROV_LEN 64
#define SS_HDR_BYTES 100u   /* format 3 header */
#define SS_HDR2_BYTES 88u   /* format 2 header */
#define SS_SEC_HDR 16u      /* tag, version, length, crc32 */

/* The disc a state was saved with: FNV-1a 64 of raw sector 16 (2352 bytes) and the sector count. */
typedef struct SsDisc {
    uint64_t hash;
    uint32_t sectors;
} SsDisc;

/* One row of this build's section table, in file order (MAIN first). */
typedef struct SsSecDef {
    char tag[4];
    uint32_t version;   /* the version this build writes */
    uint32_t oldest;    /* the oldest version it migrates (== version when it has no migrations); below: TOO_OLD */
    uint32_t fixed_len; /* 0 = any length; else the exact body length after migration (MAIN: sizeof(Cpu)) */
} SsSecDef;

/* One section migration step: body of version `from` -> body of version from + 1. Returns 0 and a malloc'd body in
 * *out (caller frees), or -1 with a reason in err. Pure: depends only on the input bytes. */
typedef int (*SsSecMigFn)(const uint8_t *in, uint32_t inlen, uint8_t **out, uint32_t *outlen, char *err, size_t errn);
typedef struct SsSecMig {
    char tag[4];
    uint32_t from;
    SsSecMigFn fn;
} SsSecMig;

typedef struct SsTable {
    const SsSecDef *sec;
    size_t nsec;
    const SsSecMig *mig;
    size_t nmig;
} SsTable;

/* A header read from either format. */
typedef struct SsHeader {
    uint32_t format; /* as stored */
    uint64_t disc_hash;
    uint32_t disc_sectors;
    uint32_t frame;
    uint32_t sections;
    char provenance[SS_PROV_LEN]; /* format 2: "exe <16 hex> (format 2)" built from the build string */
} SsHeader;

typedef enum SsClass {
    SS_LOADABLE = 0,      /* current format and section versions */
    SS_LOADABLE_MIGRATED, /* loads after migration (an older format or older section versions) */
    SS_NEWER,             /* a newer format or a newer section version: made by a newer build */
    SS_OTHER_DISC,        /* saved with another disc */
    SS_TOO_OLD,           /* format 1 or older, or a section older than its `oldest` */
    SS_DAMAGED            /* not a state, cut short, bad checksum, bad header, sections out of order */
} SsClass;

/* "loadable", "loadable_migrated", "newer", "other_disc", "too_old", "damaged" */
const char *ss_class_name(SsClass c);

uint32_t ss_crc32(const uint8_t *p, size_t n);

/* Read the header of a format-2 or format-3 file (a newer format: its offsets 0-99 as format 3 lays them out).
 * 0, or -1 with a reason in err (not a state, too short, format 1 or older, unterminated or unparsable fields). */
int ss_header(const uint8_t *buf, size_t n, SsHeader *h, char *err, size_t errn);

/* Classify a file and, when it can load, produce its current-format bytes.
 * LOADABLE or LOADABLE_MIGRATED: *out is a malloc'd copy in format SS_FORMAT with every section at its current version,
 * which passes every check below (caller frees; a copy even when nothing migrated). Any other class: *out is NULL and
 * why holds the reason. Never touches anything but its own allocations.
 * Checks, in this order (the first that fails decides the class):
 *   shorter than 16 bytes or wrong magic                          DAMAGED  "not a save state" / "N bytes, too short..."
 *   format > SS_FORMAT                                            NEWER    names the format, the range this build
 *                                                                          reads and the provenance when readable
 *   format < SS_FORMAT_OLDEST                                     TOO_OLD
 *   header size, termination, format-2 build string               DAMAGED
 *   disc differs                                                  OTHER_DISC
 *   section count or a tag differs from the table                 DAMAGED
 *   a section version above the table's                           NEWER    names the section and the provenance
 *   a section version below its `oldest`, or no step to migrate    TOO_OLD
 *   a section cut short, a bad checksum, bytes after the last     DAMAGED
 *   a migration step fails, or a length differs from fixed_len    DAMAGED
 * The header checks (through the section count) come first. Then the sections are walked in file order and each one
 * is checked in turn: tag, newer version, too old / no step, cut short, checksum, then migration and fixed_len; the
 * first failing check of the first failing section decides. So a newer section outranks damage in any later section
 * (a newer build's file is not reported as damaged), and damage in an earlier section outranks a later section's
 * version. Bytes after the last section are checked last.
 * The prepared copy keeps the file's frame, disc and provenance (a format-2 file: "exe <16 hex> (format 2)"). */
SsClass ss_prepare(const uint8_t *buf, size_t n, const SsTable *t, const SsDisc *disc, uint8_t **out, size_t *outn,
                   char *why, size_t whyn);

/* ss_prepare without keeping the bytes. */
SsClass ss_probe(const uint8_t *buf, size_t n, const SsTable *t, const SsDisc *disc, char *why, size_t whyn);

/* Write a format-3 header (SS_HDR_BYTES bytes). prov longer than SS_PROV_LEN - 1 is cut. */
void ss_write_header(uint8_t out[SS_HDR_BYTES], const SsDisc *disc, const char *prov, uint32_t frame, uint32_t sections);

#endif
