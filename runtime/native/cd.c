/* CD drive: the user's .bin as a disc, and the libcd (PsyQ) replacement functions.
 *
 * Model: commands complete asynchronously through a FIFO of events (rt.c) delivered one per
 * rt_poll to the sync callback (intr 2, CdlComplete). ReadN/ReadS additionally stream sectors to
 * the ready callback (intr 1, CdlDataReady) at drive rate on the device clock (rt_time), at most
 * one per rt_poll and only once the event queue is empty.
 * Sector payloads are pulled by the guest with CdGetSector, synchronously (no DMA timing). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "override.h"
#include "rtthread.h"
#include "rtx.h"

static FILE *disc;
static u32 disc_sectors;

/* ---- optional preload (r3 windowed / --live: cd_preload(1) before boot) ----
 * A background thread reads the whole image into memory in large sequential chunks; sectors it has reached are
 * served from memory, the rest from the file as before. The bytes are the same either way. Why: a cold read of
 * the image on a busy or sleeping HDD blocked the main thread for up to 36 s on one 2-sector read (bench
 * out/perf/20261203-013017/running-1, frame 978; 93 ms on the warm second run). The image is about 357 MB. */
#define PRE_CHUNK (4u << 20)
static int pre_want;
static char pre_path[1024];
static u8 *pre_img;
static size_t pre_size, pre_loaded; /* pre_loaded: bytes of pre_img filled (guarded by pre_mtx) */
static int pre_stop, pre_running;
static mtx_t pre_mtx;
static thrd_t pre_thr;

void cd_preload(int on) { pre_want = on; }

static int pre_reader(void *arg) {
    FILE *f = fopen(pre_path, "rb");
    size_t off = 0;
    (void)arg;
    if (!f) return 0;
    while (off < pre_size) {
        size_t n = pre_size - off < PRE_CHUNK ? pre_size - off : PRE_CHUNK;
        int stop;
        if (fread(pre_img + off, 1, n, f) != n) break; /* sectors past here keep coming from the file */
        off += n;
        mtx_lock(&pre_mtx);
        pre_loaded = off;
        stop = pre_stop;
        mtx_unlock(&pre_mtx);
        if (stop) break;
    }
    fclose(f);
    return 0;
}

static void pre_start(const char *path, long long size) {
    if (!pre_want || strlen(path) >= sizeof pre_path) return;
    pre_img = malloc((size_t)size);
    if (!pre_img) return;
    if (mtx_init(&pre_mtx, mtx_plain) != thrd_success) goto fail;
    strcpy(pre_path, path);
    pre_size = (size_t)size;
    pre_loaded = 0;
    pre_stop = 0;
    if (thrd_create(&pre_thr, pre_reader, NULL) != thrd_success) {
        mtx_destroy(&pre_mtx);
        goto fail;
    }
    pre_running = 1;
    return;
fail:
    free(pre_img);
    pre_img = 0;
}

static void pre_end(void) {
    if (!pre_running) return;
    mtx_lock(&pre_mtx);
    pre_stop = 1;
    mtx_unlock(&pre_mtx);
    thrd_join(pre_thr, NULL);
    mtx_destroy(&pre_mtx);
    free(pre_img);
    pre_img = 0;
    pre_running = 0;
}

int cd_open(const char *path) {
    long long size;
    disc = fopen(path, "rb");
    if (!disc) return -1;
    _fseeki64(disc, 0, SEEK_END);
    size = _ftelli64(disc);
    if (size <= 0 || size % CD_RAW) {
        fclose(disc);
        disc = 0;
        return -1;
    }
    disc_sectors = (u32)(size / CD_RAW);
    pre_start(path, size);
    return 0;
}

void cd_close(void) {
    pre_end();
    if (disc) fclose(disc);
    disc = 0;
}

u32 cd_num_sectors(void) { return disc_sectors; }

int cd_read_raw(u32 lba, u8 *buf) {
    if (!disc || lba >= disc_sectors) return -1;
    if (pre_running) {
        size_t at = (size_t)lba * CD_RAW;
        int have;
        mtx_lock(&pre_mtx);
        have = at + CD_RAW <= pre_loaded;
        mtx_unlock(&pre_mtx);
        if (have) {
            memcpy(buf, pre_img + at, CD_RAW);
            return 0;
        }
    }
    if (_fseeki64(disc, (long long)lba * CD_RAW, SEEK_SET)) return -1;
    return fread(buf, 1, CD_RAW, disc) == CD_RAW ? 0 : -1;
}

int cd_read_form1(u32 lba, u32 count, u8 *out) {
    u8 raw[CD_RAW];
    for (u32 i = 0; i < count; i++) {
        if (cd_read_raw(lba + i, raw)) return -1;
        if (raw[15] != 2 || (raw[18] & 0x20)) return -1; /* not Mode 2 Form 1 */
        memcpy(out + (size_t)i * 2048, raw + 24, 2048);
    }
    return 0;
}

/* ---- drive state ---- */
static u32 sync_cb, ready_cb, data_cb;
static s32 debug_level;
static u32 mode;            /* last Setmode byte */
static int motor;
static int reading;
static int loc_pending;
static s32 loc_lba;         /* from Setloc, applied by the next seek/read */
static s32 next_lba;        /* next sector the stream will deliver */
static u8 sec[CD_RAW];
static u32 sec_off, sec_end;
static int sec_valid;
static int data_fired;      /* the data callback has been queued for the current sector */
static u64 sector_due;      /* rt_time at which the next streamed sector is ready */
static int trace;
static int trace_init;

static void tr(const char *what, u32 a, u32 b) {
    if (!trace_init) {
        trace = getenv("TOF_CD_TRACE") != 0;
        trace_init = 1;
    }
    if (trace) fprintf(stderr, "[cd] %s %u %u\n", what, a, b);
}

void cd_reset(void) {
    sync_cb = ready_cb = data_cb = 0;
    mode = 0;
    motor = 1;
    reading = 0;
    loc_pending = 0;
    next_lba = 0;
    sec_valid = 0;
    sector_due = 0;
}

/* override_relayout (override.h): after a load that changed the served disc layout, the stream's pending LBAs (a
 * Setloc target, the next sector) were computed in the old one; map each to the same sector in the new one. */
void cd_relayout_map(u32 (*map)(u32)) {
    if (loc_lba >= 0) loc_lba = (s32)map((u32)loc_lba);
    if (next_lba >= 0) next_lba = (s32)map((u32)next_lba);
}

static u32 status(void) { return (motor ? 0x02u : 0u) | (reading ? 0x20u : 0u); }

/* Run a game CD callback as callback(intr, result): result[0] = status, the rest zero. With no
 * callback set, the hardware acknowledges the interrupt and drops it. */
static void call_cd(u32 cb, u32 intr, u32 st) {
    if (!cb) return;
    mem_w8(RT_STACK_BASE, (u8)st);
    for (u32 i = 1; i < 16; i++) mem_w8(RT_STACK_BASE + i, 0);
    rt_call_guest(cb, intr, RT_STACK_BASE);
}

void cd_deliver(int kind, u32 intr, u32 st) {
    if (kind == EV_DATA) { /* no arguments; dropped if the callback was cleared since it was queued */
        if (data_cb) rt_call_guest(data_cb, 0, 0);
        return;
    }
    call_cd(kind == EV_SYNC ? sync_cb : ready_cb, intr, st);
}

/* Drive rate: 75 sectors/s, or 150 at double speed (Setmode bit 7). */
static u64 sector_period(void) { return RT_CPU_HZ / ((mode & 0x80) ? 150u : 75u); }

int cd_stream_tick(void) {
    if (!reading || rt_time < sector_due) return 0;
    sector_due += sector_period(); /* a backlog (a frame raised rt_time past several due times) drains one per poll */
    u32 phys = next_lba < 0 ? 0u : override_map((u32)next_lba); /* served files' virtual layout (override.h); off: the LBA */
    if (next_lba < 0 || cd_read_raw(phys, sec))
        rt_abort("CD stream: cannot read LBA %d (disc has %u sectors)", next_lba, disc_sectors);
    if (phys != (u32)next_lba) { /* a moved sector: the header names the virtual LBA */
        u32 v = (u32)next_lba + 150u;
        sec[12] = (u8)(v / 4500u / 10u << 4 | v / 4500u % 10u);
        sec[13] = (u8)(v / 75u % 60u / 10u << 4 | v / 75u % 60u % 10u);
        sec[14] = (u8)(v % 75u / 10u << 4 | v % 75u % 10u);
    }
    override_sector((u32)next_lba, sec + 24); /* served TOC and file sectors (override.h); off: returns at once */
    if (mode & 0x20) { /* whole sector: 12-byte header + subheader + data, 2340 bytes */
        sec_off = 12;
        sec_end = 12 + 2340;
    } else {           /* user data only */
        sec_off = 24;
        sec_end = 24 + 2048;
    }
    sec_valid = 1;
    data_fired = 0;
    rt_trace("cd read %d", next_lba);
    next_lba++;
    rt_stats.sectors++;
    call_cd(ready_cb, 1, 0x22);
    return 1;
}

static u32 bcd(u32 b) { return (b >> 4) * 10 + (b & 15); }

static void command(u32 com, u32 param) {
    static int logged13;
    rt_stats.commands++;
    tr("command", com, param);
    switch (com) {
    case 1: /* Nop */
        break;
    case 2: { /* Setloc: min, sec, frame, track (BCD) */
        if (!param) rt_abort("CdControl Setloc with a null parameter");
        s32 lba = (s32)((bcd(mem_r8(param)) * 60 + bcd(mem_r8(param + 1))) * 75 + bcd(mem_r8(param + 2))) - 150;
        if (lba < 0) rt_abort("Setloc to a negative LBA (%d)", lba);
        loc_lba = lba;
        loc_pending = 1;
        break;
    }
    case 6:    /* ReadN */
    case 0x1B: /* ReadS */
        if (loc_pending) next_lba = loc_lba;
        loc_pending = 0;
        motor = 1;
        reading = 1;
        /* AMBIGUOUS: a real drive first seeks (tens of ms, distance-dependent). Chosen: no seek time; the first
         * sector arrives one sector period after the read command. */
        sector_due = rt_time + sector_period();
        break;
    case 7: /* Standby */
        motor = 1;
        break;
    case 8: /* Stop */
        motor = 0;
        reading = 0;
        break;
    case 9: /* Pause */
        reading = 0;
        break;
    case 0x0E: /* Setmode */
        if (!param) rt_abort("CdControl Setmode with a null parameter");
        mode = mem_r8(param);
        /* CD audio would start here: bit 0x40 = XA-ADPCM to the SPU, bit 0x01 = CD-DA. There is no CD audio source
         * (the SPU model treats the CD input as silence), so refuse by name. The boot's Setmode is 0xA0. */
        if (mode & 0x41) rt_abort("CD: Setmode 0x%02x enables XA-ADPCM/CD-DA audio: not implemented", mode);
        break;
    case 0x15: /* SeekL */
        if (loc_pending) next_lba = loc_lba;
        loc_pending = 0;
        break;
    case 0x13: /* used by the game's error path; complete OK */
        if (!logged13++) fprintf(stderr, "[cd] command 0x13 issued (game error path), completing OK\n");
        break;
    default:
        rt_abort("CdControl command 0x%02x is not implemented", com);
    }
    rt_event_push(EV_SYNC, 2, status());
}

/* ---- libcd HLE: arguments in c->r[4..7], result in c->r[2] ---- */
void hle_CdInit(Cpu *c) {
    if (!disc) rt_abort("CdInit: no disc image open");
    cd_reset();
    c->r[2] = 1;
}

void hle_CdSetDebug(Cpu *c) {
    s32 old = debug_level;
    debug_level = (s32)c->r[4];
    c->r[2] = (u32)old;
}

void hle_CdControlF(Cpu *c) {
    command(c->r[4] & 0xFFu, c->r[5]);
    c->r[2] = 1;
}

void hle_CdControl(Cpu *c) { hle_CdControlF(c); }

void hle_CdReadyCallback(Cpu *c) {
    u32 old = ready_cb;
    ready_cb = c->r[4];
    c->r[2] = old;
}

void hle_CdSyncCallback(Cpu *c) {
    u32 old = sync_cb;
    sync_cb = c->r[4];
    c->r[2] = old;
}

void hle_CdDataCallback(Cpu *c) {
    u32 old = data_cb; /* invoked via EV_DATA when CdGetSector completes a sector's data transfer */
    data_cb = c->r[4];
    c->r[2] = old;
}

/* CdGetSector(madr, size): size is in words; successive calls continue through the sector. */
void hle_CdGetSector(Cpu *c) {
    u32 dst = c->r[4];
    u32 bytes = c->r[5] * 4u;
    if (!sec_valid) rt_abort("CdGetSector with no sector buffered");
    if (sec_off + bytes > sec_end)
        rt_abort("CdGetSector overruns the sector buffer (%u bytes requested)", bytes);
    for (u32 i = 0; i < bytes; i++) mem_w8(dst + i, sec[sec_off + i]);
    sec_off += bytes;
    /* AMBIGUOUS: the reference (libcd) does not say which CdGetSector call the data callback follows; on hardware it
     * is the DMA3 completion of the sector data. Chosen: the call that brings the read position to or past the end of
     * the 2048-byte user-data portion (raw offset 24+2048), at most once per sector. The game runs in whole-sector
     * mode (Setmode 0xA0) but reads only 12 header bytes + 2048 data bytes (position 12+12+2048), never the full
     * 2340, so "end of the payload" would never fire; the user-data end is reached by that read and by a full
     * 2340-byte read alike. The 12-byte header read stops well short of it and never fires. The callback is only
     * queued (EV_DATA): it runs after the ready callback that issued the reads returns, before the next sector. */
    if (sec_off >= 24 + 2048 && !data_fired && data_cb) {
        data_fired = 1;
        rt_event_push(EV_DATA, 0, 0);
    }
    c->r[2] = 1;
}

void hle_CdDataSync(Cpu *c) { c->r[2] = 0; }

/* Save state (savestate.h). Saves the drive and stream: the three guest callbacks, SetDebug level, Setmode byte,
 * motor/reading flags, the pending Setloc, the next LBA, the buffered sector with its read position and
 * data-callback flag, and the device-clock time the next sector is due.
 * Leaves out: disc and disc_sectors (a host file; a load assumes the same disc is open, S3 checks identity),
 * trace and trace_init (a host log flag), logged13 (a host once-only stderr note). The command and data events
 * in flight live in rt.c's queue (the RT section). A load refuses a read position or end past the sector buffer
 * (CdGetSector copies sec[sec_off .. sec_end)). */
#include "savestate.h"

void cd_ss(SsIo *io) {
    SS(io, sync_cb);
    SS(io, ready_cb);
    SS(io, data_cb);
    SS(io, debug_level);
    SS(io, mode);
    SS(io, motor);
    SS(io, reading);
    SS(io, loc_pending);
    SS(io, loc_lba);
    SS(io, next_lba);
    SS_ARR(io, sec);
    SS(io, sec_off);
    SS(io, sec_end);
    ss_refuse(io, sec_end > CD_RAW, "sector end %u is past the %u-byte sector", sec_end, CD_RAW);
    ss_refuse(io, sec_off > sec_end, "sector read position %u is past its end %u", sec_off, sec_end);
    SS(io, sec_valid);
    SS(io, data_fired);
    SS(io, sector_due);
}
