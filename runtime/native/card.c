/* libcard replacement (R2) and the memory card model (R-008).
 *
 * InitCARD / StartCARD (game library code, replaced through hle.csv) do nothing. The BIOS memory
 * card and file calls the save menu uses (rt_bios sends them here through card_bios_call) work on a
 * 128 KB raw image per port slot, loaded by card_attach and written back whole after every change
 * (write-through: a temp file beside the card, renamed over it, so a crash leaves the old card or the
 * new one). With no card_attach call there is no card: _card_info delivers TIMEOUT, open returns -1,
 * firstfile returns 0, format returns 0.
 *
 * Image layout [psx-spx "Memory Card Data Format"]: 16 blocks of 8 KB, each 64 frames of 128 bytes.
 *   block 0   frame 0       "MC", 125 zero bytes, XOR of bytes 0..0x7E at 0x7F
 *             frames 1-15   directory, one entry per data block 1-15:
 *                             00 state  A0 free, 51 first block of a file, 52 middle, 53 last
 *                                       (A1/A2/A3 = deleted, treated as free here)
 *                             04 u32 LE file size in bytes (first block's entry)
 *                             08 u16 LE next block of the file as a 0-based directory index (block
 *                                       number - 1), FFFF = last
 *                             0A name, 20 bytes ASCII, NUL padded
 *                             7F XOR of bytes 0..0x7E
 *             frames 16-35  broken sector list: sector number u32 FFFFFFFF = none, checksum at 7F
 *             frames 36-62  broken sector replacement data, unused: zero [psx-spx recall]
 *             frame 63      write test frame, a copy of frame 0 on a fresh card [psx-spx recall]
 *   blocks 1-15 file data.
 * What a fresh format writes: frame 0 as above; each directory frame A0, size 0, next FFFF, rest zero,
 * checksum; each broken sector frame FFFFFFFF then zeros, checksum; frames 36-62 zero; frame 63 = frame 0
 * [psx-spx recall for the frames 36-63 contents and for the A0 / FFFF fresh directory entry].
 *
 * Events (class SwCARD 0xF4000001, specs IOE 4, ERROR 0x8000, TIMEOUT 0x100, NEWCARD 0x2000) go to
 * bios_event_deliver: the game opens them EvMdNOINTR and polls TestEvent in later frames. A request
 * delivers its event during the call; the game drains the four events before each request
 * (8007bba0), so the early delivery cannot be mistaken for an older one.
 *
 * Semantics that are not on any page I am sure of are marked [psx-spx recall]. Arguments are in
 * c->r[4..7], the result in c->r[2]. */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <io.h>
#include <stdio.h>
#include <stdlib.h>

#include "rtb1.h"

#define CARD_BYTES 131072u
#define CARD_BLOCK 8192u
#define CARD_FRAME 128u
#define CARD_DIR_ENTRIES 15
#define CARD_RETRY_MS 2000u /* how long a write waits for another program (OneDrive, antivirus) to let go of the card */

#define SW_CARD 0xF4000001u
#define SPEC_IOE 0x0004u
#define SPEC_ERROR 0x8000u
#define SPEC_TIMEOUT 0x0100u
#define SPEC_NEWCARD 0x2000u

#define O_FREAD 0x0001u
#define O_FWRITE 0x0002u
#define O_FCREAT 0x0200u
#define O_FASYNC 0x8000u

#define NAME_BYTES 20
#define FD_FIRST 2 /* the BIOS keeps descriptors 0 and 1 for the tty [psx-spx recall] */
#define FD_COUNT 16

typedef struct CardSlot {
    u8 img[CARD_BYTES];
    char path[1024];
    char tmp[1024 + 4]; /* path.tmp: a write goes here first */
    int attached;
    int is_new; /* "new card" status: set at attach, cleared by _new_card + _card_write(0x3f, NULL) */
} CardSlot;

typedef struct CardFd {
    int used, port;
    u32 mode;
    int first;  /* directory index (1-15) of the file's first block */
    u32 size;   /* bytes */
    u32 pos;
} CardFd;

static CardSlot cards[2];
static CardFd fds[FD_COUNT];
static int newcard_armed; /* _new_card was called: the next _card_write acknowledges the new card */

/* firstfile / nextfile state. The BIOS keeps it in the DIRENTRY; one native iterator is enough
 * because the game lists one directory at a time. */
static struct {
    int active, port, next; /* next: directory index to examine on the next nextfile call */
    char pat[NAME_BYTES + 8];
} iter;

/* InitCARD(val) 800927ec: void in the library (0 here). */
void hle_InitCARD(Cpu *c) {
    rt_trace("card InitCARD %u", c->r[4]);
    c->r[2] = 0;
}

/* StartCARD() 8009287c: returns 0 on every path of the original. */
void hle_StartCARD(Cpu *c) {
    rt_trace("card StartCARD");
    c->r[2] = 0;
}

/* ---- image ---------------------------------------------------------------------------------- */

static u8 frame_xor(const u8 *f) {
    u8 x = 0;
    for (unsigned i = 0; i < CARD_FRAME - 1; i++) x ^= f[i];
    return x;
}

static void dir_sum(u8 *f) { f[CARD_FRAME - 1] = frame_xor(f); }

static void format_image(u8 *img) {
    memset(img, 0, CARD_BYTES);
    img[0] = 'M';
    img[1] = 'C';
    dir_sum(img);
    for (int k = 1; k <= CARD_DIR_ENTRIES; k++) {
        u8 *f = img + (u32)k * CARD_FRAME;
        f[0] = 0xA0;
        f[8] = f[9] = 0xFF;
        dir_sum(f);
    }
    for (int k = 16; k < 36; k++) {
        u8 *f = img + (u32)k * CARD_FRAME;
        memset(f, 0xFF, 4);
        dir_sum(f);
    }
    memcpy(img + 63u * CARD_FRAME, img, CARD_FRAME);
}

static int header_ok(const CardSlot *s) {
    return s->img[0] == 'M' && s->img[1] == 'C' && frame_xor(s->img) == s->img[CARD_FRAME - 1];
}

/* The image at path, on the disk and not only in Windows' cache. 0 = written. */
static int write_image(const u8 *img, const char *path) {
    FILE *f = fopen(path, "wb");
    int bad = !f || fwrite(img, 1, CARD_BYTES, f) != CARD_BYTES || fflush(f) || _commit(_fileno(f));
    if (f && fclose(f)) bad = 1;
    return bad;
}

static void flush(CardSlot *s) {
    const char *tmp = s->tmp;
    ULONGLONG failed_at = 0; /* the wait counts from the first failure, not from the start of a slow write */
    int written = 0;
    for (;;) {
        if (!written) written = !write_image(s->img, tmp);
        if (written && MoveFileExA(tmp, s->path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
        if (!failed_at) failed_at = GetTickCount64();
        if (GetTickCount64() - failed_at >= CARD_RETRY_MS) break;
        Sleep(20);
    }
    remove(tmp);
    rt_abort("card: cannot write the card image %s", s->path);
}

/* 1 if flush can make its temp file: it is made and deleted again here, and the card itself is not touched. */
static int folder_writable(const CardSlot *s) {
    HANDLE h = CreateFileA(s->tmp, GENERIC_WRITE | DELETE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    return 1;
}

int card_attach(int slot, const char *path) {
    CardSlot *s;
    FILE *f;
    if (slot < 0 || slot > 1 || !path || strlen(path) >= sizeof s->path) return -1;
    s = &cards[slot];
    memset(s, 0, sizeof *s);
    memset(fds, 0, sizeof fds);
    iter.active = 0;
    strcpy(s->path, path);
    snprintf(s->tmp, sizeof s->tmp, "%s.tmp", path);
    f = fopen(path, "rb");
    if (f) {
        long n;
        fseek(f, 0, SEEK_END);
        n = ftell(f);
        rewind(f);
        if (n != (long)CARD_BYTES) rt_abort("card_attach: %s is %ld bytes; a memory card image is exactly %u", path, n, CARD_BYTES);
        if (fread(s->img, 1, CARD_BYTES, f) != CARD_BYTES) rt_abort("card_attach: cannot read %s", path);
        fclose(f);
    } /* else: an unformatted (all zero) card, created on the first write */
    if (!folder_writable(s)) {
        fprintf(stderr, "card: cannot write in the folder of %s\n", path); /* now, not at the player's first save */
        return -1;
    }
    s->attached = 1;
    s->is_new = 1;
    rt_trace("card attach slot=%d path=%s %s", slot, path, f ? "loaded" : "blank");
    return 0;
}

/* ---- directory ------------------------------------------------------------------------------ */

static u8 *dirent(CardSlot *s, int k) { return s->img + (u32)k * CARD_FRAME; }
static int is_free(const u8 *e) { return e[0] >= 0xA0 && e[0] <= 0xA3; }

/* Directory index of the first-block entry named name (exact match), or 0. */
static int find_file(CardSlot *s, const char *name) {
    for (int k = 1; k <= CARD_DIR_ENTRIES; k++) {
        const u8 *e = dirent(s, k);
        if (e[0] == 0x51 && !strncmp((const char *)e + 0x0A, name, NAME_BYTES) &&
            (strlen(name) >= NAME_BYTES || e[0x0A + strlen(name)] == 0))
            return k;
    }
    return 0;
}

/* Fill list[] with the file's directory indices in order -> count. Follows the next pointers; a
 * pointer past the table or a chain longer than the directory ends the walk. */
static int chain(CardSlot *s, int first, int *list) {
    int n = 0, k = first;
    while (k >= 1 && k <= CARD_DIR_ENTRIES && n < CARD_DIR_ENTRIES) {
        const u8 *e = dirent(s, k);
        u32 next = (u32)e[8] | (u32)e[9] << 8;
        list[n++] = k;
        if (next >= CARD_DIR_ENTRIES) break; /* FFFF = last */
        k = (int)next + 1;
    }
    return n;
}

static u32 file_size(CardSlot *s, int first) {
    const u8 *e = dirent(s, first);
    return (u32)e[4] | (u32)e[5] << 8 | (u32)e[6] << 16 | (u32)e[7] << 24;
}

/* Create a file of blocks 8 KB blocks -> its first directory index, or 0 (no room, name taken, bad
 * name or count). The data blocks are zeroed. */
static int create_file(CardSlot *s, const char *name, int blocks) {
    int pick[CARD_DIR_ENTRIES], n = 0;
    size_t len = strlen(name);
    if (blocks < 1 || blocks > CARD_DIR_ENTRIES || !len || len > NAME_BYTES || find_file(s, name)) return 0;
    for (int k = 1; k <= CARD_DIR_ENTRIES && n < blocks; k++)
        if (is_free(dirent(s, k))) pick[n++] = k;
    if (n < blocks) return 0;
    for (int i = 0; i < blocks; i++) {
        u8 *e = dirent(s, pick[i]);
        u32 size = i == 0 ? (u32)blocks * CARD_BLOCK : 0; /* the size lives in the first entry [psx-spx recall] */
        u32 next = i + 1 < blocks ? (u32)pick[i + 1] - 1 : 0xFFFFu;
        memset(e, 0, CARD_FRAME);
        e[0] = i == 0 ? 0x51 : i + 1 < blocks ? 0x52 : 0x53;
        memcpy(e + 4, &size, 4); /* little endian host */
        e[8] = (u8)next;
        e[9] = (u8)(next >> 8);
        if (i == 0) memcpy(e + 0x0A, name, len); /* the name only in the first entry [psx-spx recall] */
        dir_sum(e);
        memset(s->img + (u32)pick[i] * CARD_BLOCK, 0, CARD_BLOCK);
    }
    return pick[0];
}

/* ---- guest helpers -------------------------------------------------------------------------- */

static void read_cstr(u32 addr, char *out, size_t cap, const char *what) {
    for (size_t i = 0; i < cap; i++) {
        out[i] = (char)mem_r8(addr + (u32)i);
        if (!out[i]) return;
    }
    rt_abort("card %s: string at 0x%08x is not terminated within %u bytes", what, addr, (unsigned)cap);
}

/* "bu<port><slot>:<name>" -> port, and name (a pointer into path). Anything else aborts: the card
 * module models only the memory card device. */
static int parse_bu(const char *path, const char *what, const char **name) {
    if (strncmp(path, "bu", 2) != 0)
        rt_abort("card %s: '%s' is not a memory card path (bu<port><slot>:<name>); only the card device is modelled", what, path);
    if ((path[2] != '0' && path[2] != '1') || path[3] != '0' || path[4] != ':')
        rt_abort("card %s: malformed memory card path '%s' (want bu00: or bu10:, slot 0 only)", what, path);
    *name = path + 5;
    return path[2] - '0';
}

static void deliver(u32 spec, const char *label) {
    rt_trace("card deliver %s", label);
    bios_event_deliver(SW_CARD, spec);
}
#define DELIVER(spec) deliver(spec, #spec + 5) /* "IOE", "NEWCARD", ... (skips "SPEC_") */

static CardSlot *slot_of_chan(u32 chan, const char *what) {
    if ((chan & 0xFu) || (chan >> 4) > 1)
        rt_abort("card %s: channel 0x%x is not port 0 or 1 slot 0 (multitap is not modelled)", what, chan);
    return &cards[chan >> 4];
}

/* ---- BIOS calls ----------------------------------------------------------------------------- */

static void bios_card_info(Cpu *c) { /* _card_info(chan) A:AB -> 1 */
    CardSlot *s = slot_of_chan(c->r[4], "_card_info");
    rt_trace("card _card_info chan=%u", c->r[4]);
    if (!s->attached) DELIVER(SPEC_TIMEOUT);
    else if (s->is_new) DELIVER(SPEC_NEWCARD);
    else DELIVER(SPEC_IOE);
    c->r[2] = 1;
}

static void bios_card_load(Cpu *c) { /* _card_load(chan) A:AC -> 1 */
    CardSlot *s = slot_of_chan(c->r[4], "_card_load");
    rt_trace("card _card_load chan=%u", c->r[4]);
    if (!s->attached) DELIVER(SPEC_TIMEOUT);
    else if (header_ok(s)) DELIVER(SPEC_IOE);
    else DELIVER(SPEC_NEWCARD); /* no valid "MC" frame: the game offers to format */
    c->r[2] = 1;
}

static void bios_new_card(Cpu *c) { /* _new_card() B:50 */
    rt_trace("card _new_card");
    newcard_armed = 1;
    c->r[2] = 0; /* return value unknown: 0 */
}

static void bios_card_write(Cpu *c) { /* _card_write(chan, sector, buf) B:4E -> 1 */
    CardSlot *s = slot_of_chan(c->r[4], "_card_write");
    u32 sector = c->r[5], buf = c->r[6];
    rt_trace("card _card_write chan=%u sector=0x%x buf=0x%08x", c->r[4], sector, buf);
    c->r[2] = 1;
    if (!s->attached) {
        DELIVER(SPEC_TIMEOUT);
        return;
    }
    if (!buf) {
        /* _card_clear: _new_card, then sector 0x3F with no data acknowledges the new card */
        if (sector != 0x3F || !newcard_armed)
            rt_abort("card _card_write: NULL buffer for sector 0x%x (only _card_clear's 0x3f after _new_card is modelled)", sector);
        s->is_new = 0;
    } else {
        if (sector >= CARD_BYTES / CARD_FRAME) rt_abort("card _card_write: sector 0x%x out of range", sector);
        for (u32 i = 0; i < CARD_FRAME; i++) s->img[sector * CARD_FRAME + i] = mem_r8(buf + i);
        flush(s);
    }
    newcard_armed = 0;
    DELIVER(SPEC_IOE);
}

static void bios_open(Cpu *c) { /* open(path, mode) B:32 -> fd, or -1 */
    char path[64];
    const char *name;
    int port, first, fd;
    CardSlot *s;
    u32 mode = c->r[5];
    read_cstr(c->r[4], path, sizeof path, "open");
    port = parse_bu(path, "open", &name);
    s = &cards[port];
    c->r[2] = 0xFFFFFFFFu;
    if (!s->attached || !header_ok(s)) {
        rt_trace("card open %s mode=0x%x -> -1 (%s)", path, mode, s->attached ? "unformatted" : "no card");
        return;
    }
    if (mode & O_FCREAT) {
        first = create_file(s, name, (int)(mode >> 16));
        if (first) flush(s);
    } else {
        first = find_file(s, name);
    }
    if (!first) {
        rt_trace("card open %s mode=0x%x -> -1", path, mode);
        return;
    }
    for (fd = FD_FIRST; fd < FD_COUNT && fds[fd].used; fd++) {}
    if (fd == FD_COUNT) {
        rt_trace("card open %s -> -1 (no free descriptor)", path);
        return;
    }
    fds[fd].used = 1;
    fds[fd].port = port;
    fds[fd].mode = (mode & O_FCREAT) ? mode | O_FWRITE : mode;
    fds[fd].first = first;
    fds[fd].size = file_size(s, first);
    fds[fd].pos = 0;
    c->r[2] = (u32)fd;
    rt_trace("card open %s mode=0x%x -> fd %d first=%d size=%u", path, mode, fd, first, fds[fd].size);
}

/* Copy n bytes between guest memory and the file's blocks at f->pos; to_card selects the direction. */
static void file_copy(CardSlot *s, CardFd *f, u32 addr, u32 n, int to_card) {
    int list[CARD_DIR_ENTRIES];
    int count = chain(s, f->first, list);
    for (u32 i = 0; i < n; i++) {
        u32 p = f->pos + i;
        u32 b = p / CARD_BLOCK;
        u8 *cell;
        if ((int)b >= count) rt_abort("card file: offset %u is past the file's %d block(s)", p, count);
        cell = s->img + (u32)list[b] * CARD_BLOCK + p % CARD_BLOCK;
        if (to_card) *cell = mem_r8(addr + i);
        else mem_w8(addr + i, *cell);
    }
    f->pos += n;
}

static CardFd *fd_of(Cpu *c, const char *what) {
    u32 fd = c->r[4];
    if (fd >= FD_COUNT || !fds[fd].used) {
        rt_trace("card %s fd=%u -> -1 (not open)", what, fd);
        c->r[2] = 0xFFFFFFFFu;
        return 0;
    }
    return &fds[fd];
}

static void bios_read_write(Cpu *c, int writing) { /* read/write(fd, buf, n) B:34 / B:35 -> bytes, or -1 */
    CardFd *f = fd_of(c, writing ? "write" : "read");
    u32 n = c->r[6], limit;
    CardSlot *s;
    if (!f) return;
    s = &cards[f->port];
    if (!(f->mode & (writing ? O_FWRITE : O_FREAD))) {
        rt_trace("card %s fd=%u -> -1 (not opened for it)", writing ? "write" : "read", c->r[4]);
        c->r[2] = 0xFFFFFFFFu;
        return;
    }
    limit = f->size - f->pos;
    if (n > limit) n = limit;
    file_copy(s, f, c->r[5], n, writing);
    if (writing) flush(s);
    c->r[2] = n;
    rt_trace("card %s fd=%u buf=0x%08x -> %u bytes%s", writing ? "write" : "read", c->r[4], c->r[5], n,
             (f->mode & O_FASYNC) ? " async" : "");
    if (f->mode & O_FASYNC) DELIVER(SPEC_IOE);
}

static void bios_close(Cpu *c) { /* close(fd) B:36 -> fd, or -1 */
    CardFd *f = fd_of(c, "close");
    if (!f) return;
    rt_trace("card close fd=%u", c->r[4]);
    f->used = 0;
    c->r[2] = c->r[4]; /* the BIOS returns the descriptor [psx-spx recall] */
}

static void bios_format(Cpu *c) { /* format("bu00:") B:41 -> 1, or 0 */
    char path[64];
    const char *name;
    int port;
    read_cstr(c->r[4], path, sizeof path, "format");
    port = parse_bu(path, "format", &name);
    if (*name) rt_abort("card format: '%s' names a file; format takes a bare device (bu00:)", path);
    c->r[2] = 0;
    if (!cards[port].attached) {
        rt_trace("card format %s -> 0 (no card)", path);
        return;
    }
    format_image(cards[port].img);
    for (int i = 0; i < FD_COUNT; i++)
        if (fds[i].used && fds[i].port == port) fds[i].used = 0;
    flush(&cards[port]);
    c->r[2] = 1;
    rt_trace("card format %s -> 1", path);
}

/* '*' matches any run of characters (empty too), '?' exactly one [psx-spx recall]. */
static int glob(const char *p, const char *s) {
    if (!*p) return !*s;
    if (*p == '*') {
        for (;; s++) {
            if (glob(p + 1, s)) return 1;
            if (!*s) return 0;
        }
    }
    if (*s && (*p == '?' || *p == *s)) return glob(p + 1, s + 1);
    return 0;
}

/* Write the 40-byte DIRENTRY [psx-spx]: name[20], long attr, long size, DIRENTRY *next, long head,
 * char system[4]. attr, next and system are zero and head is the first directory index
 * [psx-spx recall]; the save menu (80063b30) reads the name and the size at +0x18. */
static void fill_dirent(u32 ea, CardSlot *s, int k) {
    const u8 *e = dirent(s, k);
    for (u32 i = 0; i < 40; i++) mem_w8(ea + i, 0);
    for (u32 i = 0; i < NAME_BYTES; i++) mem_w8(ea + i, e[0x0A + i]);
    mem_w32(ea + 0x18, file_size(s, k));
    mem_w32(ea + 0x20, (u32)k);
}

/* The next in-use first-block entry from iter.next on that matches iter.pat, written to the
 * DIRENTRY at ea -> ea, or 0 at the end of the directory. */
static u32 scan(u32 ea) {
    CardSlot *s = &cards[iter.port];
    for (int k = iter.next; k <= CARD_DIR_ENTRIES; k++) {
        const u8 *e = dirent(s, k);
        char name[NAME_BYTES + 1];
        if (e[0] != 0x51) continue;
        memcpy(name, e + 0x0A, NAME_BYTES);
        name[NAME_BYTES] = 0;
        if (!glob(iter.pat, name)) continue;
        iter.next = k + 1;
        fill_dirent(ea, s, k);
        rt_trace("card listing -> %s size=%u", name, file_size(s, k));
        return ea;
    }
    iter.active = 0;
    rt_trace("card listing -> end");
    return 0;
}

static void do_firstfile(Cpu *c) { /* firstfile(pattern, DIRENTRY *) B:42 -> the pointer, or 0 */
    char path[64];
    const char *name;
    int port;
    read_cstr(c->r[4], path, sizeof path, "firstfile");
    port = parse_bu(path, "firstfile", &name);
    rt_trace("card firstfile %s entry=0x%08x", path, c->r[5]);
    c->r[2] = 0;
    if (!cards[port].attached || !header_ok(&cards[port])) return;
    if (strlen(name) > NAME_BYTES) rt_abort("card firstfile: pattern '%s' is longer than a file name", name);
    iter.active = 1;
    iter.port = port;
    iter.next = 1;
    strcpy(iter.pat, *name ? name : "*"); /* a bare "bu00:" lists everything [psx-spx recall] */
    c->r[2] = scan(c->r[5]);
}

static void do_nextfile(Cpu *c) { /* nextfile(DIRENTRY *) B:43 -> the pointer, or 0 */
    rt_trace("card nextfile entry=0x%08x", c->r[4]);
    c->r[2] = iter.active ? scan(c->r[4]) : 0;
}

/* 8008355c: the libapi wrapper looks the device up in the kernel's table at RAM 0x150 (empty here)
 * and only then calls the BIOS B42, so with no device table it returned 0 for every path. The card
 * model answers directly. */
void hle_firstfile(Cpu *c) { do_firstfile(c); }

int card_bios_call(Cpu *c, int table, u32 n) {
    switch (((u32)table << 8) | n) {
    case 'A' << 8 | 0xAB: bios_card_info(c); return 1;
    case 'A' << 8 | 0xAC: bios_card_load(c); return 1;
    case 'B' << 8 | 0x32: bios_open(c); return 1;
    case 'B' << 8 | 0x34: bios_read_write(c, 0); return 1;
    case 'B' << 8 | 0x35: bios_read_write(c, 1); return 1;
    case 'B' << 8 | 0x36: bios_close(c); return 1;
    case 'B' << 8 | 0x41: bios_format(c); return 1;
    case 'B' << 8 | 0x42: do_firstfile(c); return 1;
    case 'B' << 8 | 0x43: do_nextfile(c); return 1;
    case 'B' << 8 | 0x4E: bios_card_write(c); return 1;
    case 'B' << 8 | 0x50: bios_new_card(c); return 1;
    default: return 0;
    }
}

/* Save state (savestate.h). Saves the protocol state: each slot's "new card" flag, the open file descriptors, the
 * firstfile/nextfile iterator and the armed flag of _new_card.
 * Leaves out: img (the player's card file, written through on every change and not rewritten by a load), path
 * (a host path) and attached (set by the host's card_attach; a load assumes the same cards are attached, S3).
 * A load refuses what would index past cards[], the directory or the file: an open fd's port, first block or
 * position, and the iterator's port, next index (while a listing is active; it is 0 before the first firstfile) and
 * an unterminated pattern. */
#include "savestate.h"

void card_ss(SsIo *io) {
    for (int i = 0; i < 2; i++) SS(io, cards[i].is_new);
    SS_ARR(io, fds);
    for (int i = 0; i < FD_COUNT; i++) {
        if (!fds[i].used) continue;
        ss_refuse(io, fds[i].port < 0 || fds[i].port > 1, "fd %d port %d is not 0 or 1", i, fds[i].port);
        ss_refuse(io, fds[i].first < 1 || fds[i].first > CARD_DIR_ENTRIES, "fd %d first block %d is not 1..%d", i,
                  fds[i].first, CARD_DIR_ENTRIES);
        ss_refuse(io, fds[i].pos > fds[i].size, "fd %d position %u is past its size %u", i, fds[i].pos, fds[i].size);
        /* img is not in the state: an open file must still be the attached card's file at that block, or its next
         * write would land in another file's blocks (the card changed since the save) */
        ss_refuse(io, fds[i].port >= 0 && fds[i].port <= 1 && fds[i].first >= 1 && fds[i].first <= CARD_DIR_ENTRIES &&
                          (!cards[fds[i].port].attached || dirent(&cards[fds[i].port], fds[i].first)[0] != 0x51 ||
                           file_size(&cards[fds[i].port], fds[i].first) != fds[i].size),
                  "fd %d is a file the card in port %d no longer has at block %d (the card changed since the save)", i,
                  fds[i].port + 1, fds[i].first);
    }
    SS(io, iter);
    ss_refuse(io, iter.port < 0 || iter.port > 1, "listing port %d is not 0 or 1", iter.port);
    ss_refuse(io, iter.active && iter.next < 1, "listing next index %d is below 1", iter.next);
    ss_refuse(io, !memchr(iter.pat, 0, sizeof iter.pat), "listing pattern is not terminated");
    SS(io, newcard_armed);
}

/* The undo state of a load (boot_core.c) does not hold the card images, but the guest runs between the load and the
 * moment it is checked through, and it may write the card. The images are kept beside the undo state and written back
 * on a rollback, so the player's card files match the game the rollback returns to. */
size_t card_images_size(void) { return sizeof cards[0].img * 2u; }

void card_images_take(u8 *out) {
    for (int i = 0; i < 2; i++) memcpy(out + i * sizeof cards[i].img, cards[i].img, sizeof cards[i].img);
}

void card_images_restore(const u8 *in) {
    for (int i = 0; i < 2; i++) {
        const u8 *p = in + i * sizeof cards[i].img;
        if (!cards[i].attached || !memcmp(cards[i].img, p, sizeof cards[i].img)) continue;
        memcpy(cards[i].img, p, sizeof cards[i].img);
        flush(&cards[i]);
        rt_trace("card restore slot=%d (written while a load was checked, before its rollback)", i);
    }
}
