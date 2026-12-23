/* Music override (audio map, 2026-12-13). Plays one BGM song by doing what the game does for script native n0c9,
 * read from the listing:
 *
 *   n0c9(index)   case 8004ec78 -> 80052c3c(mode 0): entry (id, off, nfiles) of list 80071258(6 | 0x20) = list 14 of
 *                   the map's music table (tools/audio_scan.py);
 *                 8004512c(&0x800a7c00, &0x800a7c04): save the playing track's two words, stop the BGM (8007c674),
 *                   sample upload address 0x800a7ad4 = 0x1010, 0x800a7ad8 = 0;
 *                 the sample bank (map file base+off) is read in 0x800-byte chunks; each chunk goes to SPU RAM through
 *                   800451c8(src, n) (8007bf70 transfer at 0x800a7ad4, then 0x800a7ad4 += n)   [80052de8, a1 != 0];
 *                 the BGMPACK (base+off+1) is read into MusBuf (*0x800a7ac8, capacity *0x800a7acc), its id stored by
 *                   80044f78(id) at 0x800a7ad0                                                    [80052de8, a1 == 0];
 *                 80044fb0(): 8007c0f4(MusBuf, 0) = instrument table into slot 0 (8007c0ac), sequence pointer
 *                   0x800c113c (8007c0e8); 80044f88 volume; 0x800a7a10 = 0                          [80052f48, +0x47 == 0].
 *
 * Here the two files come from the disc image (cd_read_form1) instead of the guest's async CD path, and the steps run
 * at a video-frame boundary from pad_vsync, like TOF_PLAYER. MusBuf doubles as the chunk buffer during the upload:
 * the BGM is stopped by then and the BGMPACK is copied in afterwards. MusBuf smaller than the BGMPACK (or than one
 * chunk) is replaced first by 80044e58(size) ("Bgm Realloc": stop and free the old buffer, allocate size + 16 from the
 * game heap). Not 80044ec0, the map loader's in-place grow (8004657c): it fails when the next heap block is in use, as
 * at the title, and then reports a sound memory error. Nothing here changes what the game does without a request.
 *
 * TOF_MUSIC_PLAY=<frame>:<bank_lba>:<bank_size>:<pack_lba>:<pack_size>:<id> (decimal; diagnostic and extraction) queues
 * one request for that video frame. tools/audio_render.py resolves songs to these numbers.
 *
 * Sound effects (extraction only, TOF_SFX_PLAY): an effect pack (SFXPACK) plays on an effect slot of the second
 * sequencer. 80080ce0(pack, slot) installs it (instruments 8007c0ac, sequences 80080cc8); 80044ce0(slot, effect, volume,
 * pan) queues one effect (80081228; 0x3fff/0x3fff as 800452a8 passes); 80044b24 -> 800814d0 stops every effect
 * channel. A slot's sample base is set by the transfer that uploads its bank: 8007bf70(src, size, spu_addr, slot)
 * stores the SPU address at 0x800c10a0[slot] when slot < 16. Slot 1 holds the system bank from boot (80071674); the
 * extraction loads other banks into slot 3 (character slots are 2 + k, 80044c84), at SPU 0x1010 after stopping the BGM.
 *
 * TOF_SFX_PLAY=<frame>:<gap>:<slot>:<first>:<count>[:<bank_lba>:<bank_size>:<pack_lba>:<pack_off>:<pack_size>] stops
 * the BGM at <frame>, loads the bank and pack when given, then plays effects first..first+count-1 one every <gap> video
 * frames, stopping the previous effect first. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "music.h"
#include "rtx.h"

#define FN_SAVE_STOP 0x8004512Cu  /* (a0 = &word0, a1 = &word1) */
#define FN_UPLOAD 0x800451C8u     /* (src, size) */
#define FN_SET_ID 0x80044F78u     /* (id) */
#define FN_MUSBUF_NEW 0x80044E58u /* (size): free + allocate MusBuf */
#define FN_MUSBUF_FREE 0x80044E0Cu /* stop the BGM (8007c674), free MusBuf, clear 0x800a7ac8 / 0x800a7acc */
#define FN_HEAP_TAG 0x80046978u   /* (tag): owner tag for the next allocation; 80044e58 passes 0x1c */
#define FN_ALLOC 0x8004639Cu      /* (size, 0): game heap allocation; 0 when there is no room */
#define MUSBUF_TAG 0x1Cu
#define MUSBUF_SLACK 0x10u        /* 80044e58 allocates size + 16 and records size */
#define FN_START 0x80044FB0u
#define FN_STOP_BGM 0x80045010u   /* 8007c674 */
#define FN_XFER 0x8007BF70u       /* (src, size, spu_addr, slot) */
#define FN_SFX_LOAD 0x80080CE0u   /* (pack, slot) */
#define FN_SFX_PLAY 0x80044CE0u   /* (slot, effect, volume, pan) */
#define FN_SFX_STOP 0x80044B24u
#define SFX_SPU_BASE 0x1010u
#define SAVE0 0x800A7C00u
#define SAVE1 0x800A7C04u
#define MUSBUF 0x800A7AC8u
#define MUSBUF_CAP 0x800A7ACCu
#define CHUNK 0x800u
#define SECTOR 2048u
#define MAX_BANK (512u * 1024u - 0x1010u) /* SPU RAM above the upload base */
#define MAX_PACK (64u * 1024u)
#define MAX_ID 0xFFFFu /* the disc's ids are 1..56; the game's "no song" is -1 (n0c(5, -1)), which must never be requested */

static int tried, pending;
static u32 req_frame, bank_lba, bank_size, pack_lba, pack_size, song_id;

/* [lba, lba + ceil(size / 2048)) inside the open disc, without u32 overflow. */
static int in_disc(u32 lba, u32 size) {
    u32 n = (size + SECTOR - 1) / SECTOR, total = cd_num_sectors();
    return lba < total && n <= total - lba;
}

int music_request(u32 blba, u32 bsize, u32 plba, u32 psize, u32 id) {
    if (!bsize || bsize > MAX_BANK || psize < 0x20u || psize > MAX_PACK) return 0;
    if (id > MAX_ID || !in_disc(blba, bsize) || !in_disc(plba, psize)) return 0;
    tried = 1; /* a later music_apply must not read TOF_MUSIC_PLAY over this request */
    bank_lba = blba, bank_size = bsize, pack_lba = plba, pack_size = psize, song_id = id;
    req_frame = 0;
    pending = 1;
    return 1;
}

static void init_env(void) {
    const char *env = getenv("TOF_MUSIC_PLAY");
    unsigned long v[6];
    char *end;
    tried = 1;
    if (!env || !*env) return;
    for (int i = 0; i < 6; i++) {
        v[i] = strtoul(env, &end, 10);
        if (end == env || (i < 5 ? *end != ':' : *end != 0))
            rt_abort("music: TOF_MUSIC_PLAY needs <frame>:<bank_lba>:<bank_size>:<pack_lba>:<pack_size>:<id>, got '%s'",
                     getenv("TOF_MUSIC_PLAY"));
        env = end + 1;
    }
    if (!music_request((u32)v[1], (u32)v[2], (u32)v[3], (u32)v[4], (u32)v[5]))
        rt_abort("music: TOF_MUSIC_PLAY sizes out of range (bank %lu, pack %lu)", v[2], v[4]);
    req_frame = (u32)v[0];
}

/* The file's sectors, or NULL (message printed) when the host is out of memory or the disc read fails. */
static u8 *try_read_file(u32 lba, u32 size) {
    u32 n = (size + SECTOR - 1) / SECTOR;
    u8 *b = malloc((size_t)n * SECTOR);
    if (!b) {
        fprintf(stderr, "r3: music: out of memory for %u bytes\n", size);
        return NULL;
    }
    if (cd_read_form1(lba, n, b)) {
        fprintf(stderr, "r3: music: cannot read %u sector(s) at LBA %u\n", n, lba);
        free(b);
        return NULL;
    }
    return b;
}

/* Same, for the diagnostic paths (TOF_SFX_PLAY), where a failure is an abort. */
static u8 *read_file(u32 lba, u32 size) {
    u8 *b = try_read_file(lba, size);
    if (!b) rt_abort("music: cannot load %u bytes at LBA %u", size, lba);
    return b;
}

/* A request that cannot run is logged and dropped; the game keeps playing what it had. Nothing before the "commit"
 * line below touches the guest, so every early return leaves the song, MusBuf and the SPU RAM as they were. */
void music_apply(u32 frame) {
    u8 *bank = NULL, *pack = NULL;
    u32 buf, need, nbuf;
    if (!tried) init_env();
    if (!pending || frame < req_frame) return;
    pending = 0;
    need = pack_size > CHUNK ? pack_size : CHUNK;
    if (!mem_r32(MUSBUF)) {
        fprintf(stderr, "r3: music: no music buffer yet; request dropped at video frame %u\n", frame);
        return;
    }
    bank = try_read_file(bank_lba, bank_size);
    pack = bank ? try_read_file(pack_lba, pack_size) : NULL;
    if (!pack) {
        free(bank);
        fprintf(stderr, "r3: music: song id %u dropped at video frame %u (disc read failed)\n", song_id, frame);
        return;
    }
    if (memcmp(pack, "BGMPACK ", 8)) {
        fprintf(stderr, "r3: music: the file at LBA %u is not a BGMPACK; song id %u dropped at video frame %u\n", pack_lba,
                song_id, frame);
        goto drop;
    }
    /* Allocate the new MusBuf before freeing the old one (80044e58 frees first): a full game heap then drops the request
     * with the old buffer and the playing song intact. Needs room for both buffers at once. */
    nbuf = 0;
    if (mem_r32(MUSBUF_CAP) < need) {
        rt_call_guest(FN_HEAP_TAG, MUSBUF_TAG, 0);
        nbuf = rt_call_guest(FN_ALLOC, need + MUSBUF_SLACK, 0);
        if (!nbuf) {
            fprintf(stderr, "r3: music: no %u-byte music buffer (heap full); song id %u dropped at video frame %u\n", need,
                    song_id, frame);
            goto drop;
        }
    }
    /* commit */
    rt_call_guest(FN_SAVE_STOP, SAVE0, SAVE1);
    if (nbuf) {
        rt_call_guest(FN_MUSBUF_FREE, 0, 0); /* stops the BGM, frees the old buffer and clears both words */
        mem_w32(MUSBUF, nbuf);
        mem_w32(MUSBUF_CAP, need);
    }
    buf = mem_r32(MUSBUF);
    for (u32 off = 0; off < bank_size; off += CHUNK) {
        u32 n = bank_size - off < CHUNK ? bank_size - off : CHUNK;
        for (u32 i = 0; i < n; i++) mem_w8(buf + i, bank[off + i]);
        rt_call_guest(FN_UPLOAD, buf, n);
    }
    for (u32 i = 0; i < pack_size; i++) mem_w8(buf + i, pack[i]);
    rt_call_guest(FN_SET_ID, song_id, 0);
    rt_call_guest(FN_START, 0, 0);
    fprintf(stderr, "r3: music: song id %u (bank LBA %u, %u bytes; BGMPACK LBA %u, %u bytes) started at video frame %u\n",
            song_id, bank_lba, bank_size, pack_lba, pack_size, frame);
    rt_trace("music %u frame %u", song_id, frame);
drop:
    free(bank);
    free(pack);
}

/* ---- TOF_SFX_PLAY (extraction) ---- */
static int sfx_tried, sfx_on, sfx_loaded;
static u32 sfx_v[10], sfx_n, sfx_next;

static void sfx_init(void) {
    const char *env = getenv("TOF_SFX_PLAY"), *p = env;
    char *end;
    sfx_tried = 1;
    if (!env || !*env) return;
    for (sfx_n = 0; sfx_n < 10; sfx_n++) {
        sfx_v[sfx_n] = (u32)strtoul(p, &end, 10);
        if (end == p) break;
        p = end;
        if (*p != ':') { sfx_n++; break; }
        p++;
    }
    if (*p || (sfx_n != 5 && sfx_n != 10))
        rt_abort("music: TOF_SFX_PLAY needs <frame>:<gap>:<slot>:<first>:<count>[:<bank_lba>:<bank_size>:<pack_lba>:"
                 "<pack_off>:<pack_size>], got '%s'", env);
    if (!sfx_v[1] || sfx_v[2] >= 16) rt_abort("music: TOF_SFX_PLAY gap 0 or slot %u out of range", sfx_v[2]);
    if (sfx_n == 10 && (!sfx_v[6] || sfx_v[6] > MAX_BANK || sfx_v[9] < 0x20u || sfx_v[9] > MAX_PACK))
        rt_abort("music: TOF_SFX_PLAY sizes out of range (bank %u, pack %u)", sfx_v[6], sfx_v[9]);
    sfx_on = 1;
    sfx_next = 0;
}

static void sfx_load(u32 frame) {
    u32 bank_l = sfx_v[5], bank_n = sfx_v[6], pk_l = sfx_v[7], pk_off = sfx_v[8], pk_n = sfx_v[9], slot = sfx_v[2];
    u32 need = pk_n > CHUNK ? pk_n : CHUNK, buf;
    u8 *bank = read_file(bank_l, bank_n), *file = read_file(pk_l, pk_off + pk_n), *pack = file + pk_off;
    if (memcmp(pack, "SFXPACK ", 8)) rt_abort("music: no SFXPACK at LBA %u +%u", pk_l, pk_off);
    rt_call_guest(FN_MUSBUF_NEW, need, 0); /* stops and frees the BGM buffer, allocates a fresh one */
    buf = mem_r32(MUSBUF);
    if (!buf || mem_r32(MUSBUF_CAP) < need) rt_abort("music: no %u-byte buffer for the effect pack (heap full)", need);
    for (u32 off = 0; off < bank_n; off += CHUNK) {
        u32 n = bank_n - off < CHUNK ? bank_n - off : CHUNK;
        for (u32 i = 0; i < n; i++) mem_w8(buf + i, bank[off + i]);
        /* the first chunk sets the slot's sample base; the rest pass slot -1 */
        rt_call_guest4(FN_XFER, buf, n, SFX_SPU_BASE + off, off ? 0xFFFFFFFFu : slot);
    }
    for (u32 i = 0; i < pk_n; i++) mem_w8(buf + i, pack[i]);
    rt_call_guest(FN_SFX_LOAD, buf, slot);
    free(bank);
    free(file);
    fprintf(stderr, "r3: sfx: bank LBA %u (%u bytes) and pack LBA %u +%u (%u bytes) in slot %u at video frame %u\n", bank_l,
            bank_n, pk_l, pk_off, pk_n, slot, frame);
}

void sfx_apply(u32 frame) {
    u32 start, gap, slot, first, count, i;
    if (!sfx_tried) sfx_init();
    if (!sfx_on) return;
    start = sfx_v[0], gap = sfx_v[1], slot = sfx_v[2], first = sfx_v[3], count = sfx_v[4];
    if (frame < start) return;
    if (!sfx_loaded) {
        sfx_loaded = 1;
        rt_call_guest(FN_STOP_BGM, 0, 0);
        if (sfx_n == 10) sfx_load(frame);
        sfx_next = start + gap;
        return;
    }
    if (frame < sfx_next) return;
    i = (sfx_next - start) / gap - 1;
    sfx_next += gap;
    rt_call_guest(FN_SFX_STOP, 0, 0);
    if (i >= count) {
        sfx_on = 0;
        fprintf(stderr, "r3: sfx: done at video frame %u\n", frame);
        return;
    }
    rt_call_guest4(FN_SFX_PLAY, slot, first + i, 0x3FFF, 0x3FFF);
    fprintf(stderr, "r3: sfx: effect %u (slot %u) at video frame %u\n", first + i, slot, frame);
}
