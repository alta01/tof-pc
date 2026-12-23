/* Christmas costumes: see dress.h. */
#include "dress.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dressfx.h"
#include "gp0.h" /* libetc_frames */
#include "jingle.h"
#include "override.h"

/* The size calls that allocate a character: the return address, and the register that holds the character id. */
static const struct {
    u32 ra, id_reg;
} size_calls[] = {{0x8001b06cu, 19u}, {0x8001c33cu, 17u}, {0x8001c47cu, 18u}};

#define ACQUIRE_FIND 0x80023330u /* return address of the acquire's look in the cache */

/* The file cache: 32 pointers to entries. */
#define CACHE 0x800a84b0u
#define CACHE_ENTRIES 32u
#define E_ID 0u
#define E_KIND 4u
#define E_USED 5u
#define E_LOADING 6u
#define E_DATA 12u
#define KIND_CHARACTER 1u

#define FILE_OF(id) (4585u + 2u * (id) + 1u) /* the character's own file, in archive section 7 */

typedef struct {
    const char *name;
    u32 id;
    enum { UNREAD, READY, FAILED } state;
    u8 *disc, *worn; /* the disc's file, and the costume's */
    u32 disc_len, worn_len;
    int sized; /* the hero on his way in has a block of the costume's size */
} Dress;

void f_800466e4(Cpu *c);

static Dress dresses[] = {{"rue", 0u}, {"mint", 1u}};
#define N_DRESSES (sizeof dresses / sizeof dresses[0])

static char dir[1024];

static int wanted(const Dress *d) {
    return d->id == 0u ? g_assist.rue_costume == RUE_CHRISTMAS : g_assist.mint_costume;
}

int dress_on(void) {
    for (size_t i = 0; i < N_DRESSES; i++)
        if (wanted(&dresses[i]) || dresses[i].state == READY) return 1;
    return 0;
}

void dress_dir(const char *path) { snprintf(dir, sizeof dir, "%s", path); }

static Dress *dress_of(u32 id) {
    for (size_t i = 0; i < N_DRESSES; i++)
        if (dresses[i].id == id) return &dresses[i];
    return 0;
}

static int ready(Dress *d) {
    if (d->state == UNREAD) {
        char path[1100];
        snprintf(path, sizeof path, "%sxmas-%s.tofovr", dir, d->name);
        d->state = override_read(path, FILE_OF(d->id), &d->disc, &d->disc_len, &d->worn, &d->worn_len) ? FAILED : READY;
        if (d->state == FAILED) fprintf(stderr, "r3: warning: costume christmas %s unavailable\n", d->name);
        else {
            dressfx_install(dress_worn);
            jingle_init();
        }
    }
    return d->state == READY;
}

void dress_reset(void) {
    dressfx_reset();
    jingle_reset();
    for (size_t i = 0; i < N_DRESSES; i++) {
        dresses[i].sized = 0;
        if (wanted(&dresses[i])) ready(&dresses[i]);
    }
}

static void refuse(Dress *d, const char *why) {
    d->state = FAILED;
    fprintf(stderr, "r3: warning: costume christmas %s not applied (%s)\n", d->name, why);
}

void assist_dresssize(Cpu *c, AssistOrig orig) {
    Dress *d = 0;
    for (size_t i = 0; i < sizeof size_calls / sizeof size_calls[0]; i++)
        if (c->r[31] == size_calls[i].ra) d = dress_of(c->r[size_calls[i].id_reg]);
    orig(c);
    if (!d) return;
    d->sized = 0;
    if (!wanted(d) || !ready(d)) return;
    if (c->r[2] != d->disc_len) {
        refuse(d, "the loaded file is not the disc's");
        return;
    }
    d->sized = 1;
    c->r[2] = (d->worn_len + 7u) & ~7u; /* the game's own sizes are multiples of 8 */
}

/* The cache entry of hero d, 0 none. */
static u32 cached(const Dress *d) {
    for (u32 i = 0; i < CACHE_ENTRIES; i++) {
        u32 e = mem_r32(CACHE + 4u * i);
        if (mem_r32(e + E_DATA) && mem_r32(e + E_ID) == d->id && mem_r8(e + E_KIND) == KIND_CHARACTER) return e;
    }
    return 0;
}

/* The mesh is longer in the costume, so its texture section starts elsewhere. Words 0 and 5 of a bundle are its own
 * address and that section's, both 0-based until the relocation. */
static int is_worn(const Dress *d, u32 data) {
    u32 textures;
    memcpy(&textures, d->worn + 20, 4);
    return mem_r32(data + 20u) - mem_r32(data) == textures;
}

int dress_worn(u32 id) {
    const Dress *d = dress_of(id);
    u32 e = d && d->state == READY ? cached(d) : 0;
    return e && !mem_r8(e + E_LOADING) && is_worn(d, mem_r32(e + E_DATA));
}

void assist_dressfind(Cpu *c, AssistOrig orig) {
    Dress *d = c->r[31] == ACQUIRE_FIND && c->r[4] == KIND_CHARACTER ? dress_of(c->r[5]) : 0;
    if (d && wanted(d)) ready(d);
    if (d && d->state == READY && !d->sized) {
        u32 e = cached(d);
        if (e && !mem_r8(e + E_USED) && !mem_r8(e + E_LOADING) && is_worn(d, mem_r32(e + E_DATA)) != wanted(d)) {
            Cpu saved = *c;
            c->r[4] = mem_r32(e + E_DATA);
            f_800466e4(c); /* free */
            *c = saved;
            mem_w32(e + E_ID, 0xffffffffu);
            mem_w32(e + E_DATA, 0u);
            fprintf(stderr, "r3: costume %s reloads at frame %u\n", d->name, libetc_frames());
        }
    }
    orig(c);
}

static int ram_is(u32 at, const u8 *want, u32 n) {
    for (u32 i = 0; i < n; i++)
        if (mem_r8(at + i) != want[i]) return 0;
    return 1;
}

void assist_dressreloc(Cpu *c, AssistOrig orig) {
    for (size_t i = 0; i < N_DRESSES; i++) {
        Dress *d = &dresses[i];
        u32 e = d->sized ? cached(d) : 0;
        if (!e || mem_r32(e + E_DATA) != c->r[4]) continue;
        d->sized = 0;
        if (!ram_is(c->r[4], d->disc, d->disc_len)) {
            refuse(d, "the loaded file is not the disc's");
            continue;
        }
        for (u32 k = 0; k < d->worn_len; k++) mem_w8(c->r[4] + k, d->worn[k]);
        fprintf(stderr, "r3: costume christmas %s applied at frame %u\n", d->name, libetc_frames());
    }
    orig(c);
}
