"""Threads of Fate music and sound-effect map, read from the user's own disc (local only; writes metadata, no audio).

  py -3.14 tools/audio_scan.py [--disc BIN] calls [--ids c9]    music-native calls in every map script
  py -3.14 tools/audio_scan.py [--disc BIN] songs               numbered song list (one row per distinct song)
  py -3.14 tools/audio_scan.py [--disc BIN] sfx                 numbered sound-effect banks and their effect counts
  py -3.14 tools/audio_scan.py [--disc BIN] tracks [-o OUT]     out/audio/tracks.json, "tof-audio 0" (docs/AUDIO.md)
  py -3.14 tools/audio_scan.py [--disc BIN] ost                 which soundtrack track each song is (Markdown table)

BIN defaults to env TOF_DISC. The format facts below are listing reads and disc checks of 2026-12-13; docs/AUDIO.md has
the evidence and the addresses.

  BGMPACK   "BGMPACK " u32 hdr_size, u32 0, "HOSAWAH\\0", instrument table; at hdr_size "HOSA" + the sequence.
            Played by 8007c0f4(pack, 0): instruments into slot 0 (8007c0ac), sequence pointer 0x800c113c (8007c0e8).
  sample    the song's ADPCM bank is the archive file just before its BGMPACK, streamed to SPU RAM from 0x1010.
  SFXPACK   "SFXPACK " u32 hdr_size, ..., at hdr_size "HOSASFX " u32 effect_count, 8 bytes, u16 offsets[count].
            Played by 80080ce0(pack, slot); one effect by 80044ce0(slot, effect, volume, pan).
  music list  in each map's script file: u32 at 16 + 4 * entity_count is the table offset; table = u16 map x,
            u16 nlists (18), u16 total, u16 count[nlists], then 8-byte entries (s16 song id, s16 off, s16 nfiles, 0).
            80071258(list) maps list numbers through the remap at 0x800959d0 (a number with 0x20 set loses 0x17
            first). List 14 (= 0x26) is what native n0c9(index) plays (80052c3c ori's 0x20 onto 6); list 2 (= 6, no
            flag) is the area song, whose entry 0 id the map loader compares with the playing id (8001c08c). File
            numbers are relative to base = (map table word x & 0xffff) + 1: the bank is base + off, the BGMPACK
            base + off + 1. List 4 holds the map's SFXPACKs.
"""
import argparse
import collections
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from tof.formats import mapscript as M  # noqa: E402
from tof.formats.character import MAGIC as BUNDLE_MAGIC  # noqa: E402

AREA_LIST = 2         # 80071258(6): remap[6]; read by the map loader (8001bc8c -> 0x800a775c)
BGM_LIST = 14         # 80071258(0x26): remap[0x26 - 0x17]; what n0c9(index) plays (80052c3c)
BGM_NATIVE = 0xc9     # case 8004ec78 -> 80052c3c(mode 0)
SYSTEM_SFX = (6, 3)   # 80071674 loads section 6 file 3 into effect slot 1 at boot


def sha(b):
    return hashlib.sha256(b).hexdigest()


def walk(nodes):
    for nd in nodes:
        yield from M._walk(nd)


def lit(nd):
    return nd.vals[0] if 1 <= nd.op <= 4 else M.node_text(nd)


ENGINE_MUSIC = {0x8d: "bgm_volume_restore", 0x8e: "bgm_stop", 0x8f: "bgm_fade_out(t)", 0x90: "bgm_fade_in(t)",
                0xcb: "bgm_fade_to(t, vol)", 0xcd: "sfx_stop_all"}  # 80015300 cases (table 0x80093158)


def calls(mi, ids=(BGM_NATIVE,), state=True):
    """[(map, s5, (entity, event), native id, node offset, args)] for every call of the natives in ids. state=True:
    natives of the 0x80 dispatcher (flags & 0xe0 == 0x80, 8004db24); False: the other one (80015300)."""
    out = []
    for mid in mi.maps():
        for s5, b in mi.script_files(mid):
            try:
                sc = M.parse(b)
            except M.ScriptError:
                continue
            for h in sc.handlers():
                for nd in walk(h.nodes):
                    if nd.op == 0x06 and nd.vals[1] in ids and ((nd.vals[0] & 0xE0) == 0x80) == state:
                        a = nd.kids[0]
                        args = [lit(k) for k in a.kids] if a.op == 0x0A else [lit(a)]
                        out.append((mid, s5, h.refs[0], nd.vals[1], nd.off, args))
    return out


def music_lists(mi, which=BGM_LIST):
    """{(map, s5): (x, base, [entries])} with entries (song id, off, nfiles) of list `which`."""
    words = struct.unpack_from("<%dI" % M.MAP_TABLE_WORDS, mi.read(6, 1))
    out = {}
    for mid in mi.maps():
        for s5, b in mi.script_files(mid):
            n = struct.unpack_from("<I", b, 4)[0]
            to = struct.unpack_from("<I", b, 16 + 4 * n)[0]
            x, nl, _total = struct.unpack_from("<HHH", b, to)
            counts = struct.unpack_from("<%dH" % nl, b, to + 6)
            p, lists = to + 6 + 2 * nl, []
            for c in counts:
                lists.append([struct.unpack_from("<hhh", b, p + 8 * k) for k in range(c)])
                p += 8 * c
            out[(mid, s5)] = (x, (words[x] & 0xFFFF) + 1, lists[which] if len(lists) > which else [])
    return out


def fileref(mi, section, rel):
    f = mi.by[(section, rel)]
    return {"section": section, "rel": rel, "index": f["index"], "lba": f["lba"], "size": f["size"]}


def songs(mi):
    """Distinct songs (bank + BGMPACK content), numbered in order of first use by map id. Each entry also lists every
    (map, list index) that names it and every n0c9 call that plays it."""
    lists = music_lists(mi, BGM_LIST)
    area = music_lists(mi, AREA_LIST)
    by_key, order = {}, []
    rows = [(k, v, "n0c9") for k, v in sorted(lists.items())] + [(k, v, "area") for k, v in sorted(area.items())]
    for (mid, s5), (x, base, ents), which in rows:
        for li, (sid, off, nfiles) in enumerate(ents):
            bank_rel, pack_rel = base + off, base + off + 1
            pack, bank = mi.read(5, pack_rel), mi.read(5, bank_rel)
            if pack[:8] != b"BGMPACK " or nfiles != 2:
                raise SystemExit("map %03x s5 %d list entry %d (%d, %d, %d): no BGMPACK at s5 %d"
                                 % (mid, s5, li, sid, off, nfiles, pack_rel))
            key = (sha(bank), sha(pack))
            if key not in by_key:
                by_key[key] = {"song_id": sid, "bank": fileref(mi, 5, bank_rel), "pack": fileref(mi, 5, pack_rel),
                               "pack_sha256": key[1], "bank_sha256": key[0], "lists": [], "area_of": [],
                               "triggers": []}
                order.append(key)
            elif mi.by[(5, pack_rel)]["index"] < by_key[key]["pack"]["index"]:
                # the song's file refs (and so its track id) are its lowest-numbered copy, whatever order maps are read
                by_key[key]["bank"], by_key[key]["pack"] = fileref(mi, 5, bank_rel), fileref(mi, 5, pack_rel)
            if which == "area":
                by_key[key]["area_of"].append(mid)
            else:
                by_key[key]["lists"].append({"map": mid, "script_s5": s5, "list_index": li, "song_id": sid})
    for mid, s5, ref, _nid, off, args in calls(mi):
        x, base, ents = lists[(mid, s5)]
        i = args[0] if args and isinstance(args[0], int) else None
        trig = {"map": mid, "script_s5": s5, "handler": "E%d.%d" % ref, "node": off, "n0c9_index": args[0] if args else None}
        if i is None or not 0 <= i < len(ents):
            continue  # computed or out-of-list index: reported by `calls`, not tied to one song
        sid, off_, _n = ents[i]
        key = (sha(mi.read(5, base + off_)), sha(mi.read(5, base + off_ + 1)))
        by_key[key]["triggers"].append(trig)
    return [by_key[k] for k in order]


def sfx_count(pack, at=0):
    """Effect count of the SFXPACK starting at `at` in pack, or None when the HOSASFX block is not where it should be."""
    hdr = struct.unpack_from("<I", pack, at + 8)[0]
    p = at + hdr
    if pack[p:p + 8] != b"HOSASFX ":
        return None
    return struct.unpack_from("<I", pack, p + 8)[0]


def sfx_banks(mi):
    """Distinct SFXPACKs: standalone files and the ones inside character bundles (header word 9), numbered with the
    system bank first, then by first archive index."""
    found = collections.OrderedDict()
    for (section, rel), f in sorted(mi.by.items(), key=lambda kv: kv[1]["index"]):
        b = mi.read(section, rel)
        at = None
        if b[:8] == b"SFXPACK ":
            at, owner = 0, "standalone"
        elif len(b) >= 0x28 and struct.unpack_from("<I", b, 0x20)[0] == BUNDLE_MAGIC:
            w9 = struct.unpack_from("<I", b, 0x24)[0]
            if 0 < w9 < len(b) - 0x20 and b[w9:w9 + 8] == b"SFXPACK ":
                at, owner = w9, "character bundle"
        if at is None:
            continue
        size = struct.unpack_from("<I", b, at + 8)[0]
        end = len(b)  # the pack runs to the end of its file (standalone) or bundle
        body = b[at:end]
        key = sha(body)
        if key not in found:
            found[key] = {"kind": owner, "effects": sfx_count(b, at), "hdr_size": size, "sha256": key,
                          "where": [], "system": (section, rel) == SYSTEM_SFX}
        found[key]["where"].append(dict(fileref(mi, section, rel), offset=at))
    banks = sorted(found.values(), key=lambda v: (not v["system"], v["where"][0]["index"]))
    return banks


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--disc", default=os.environ.get("TOF_DISC"))
    ap.add_argument("what", choices=("calls", "songs", "sfx", "tracks", "ost"))
    ap.add_argument("--ids", default="c9", help="calls: native ids in hex, comma separated")
    ap.add_argument("--engine", action="store_true", help="calls: natives of the 80015300 dispatcher (flags not 0x80)")
    ap.add_argument("-o", "--output")
    a = ap.parse_args(argv)
    if not a.disc:
        ap.error("no disc image: pass --disc or set TOF_DISC")
    mi = M.MapIndex(a.disc)
    if a.what == "calls":
        rows = calls(mi, {int(x, 16) for x in a.ids.split(",")}, state=not a.engine)
        for mid, s5, ref, nid, off, args in rows:
            print("map %03x s5 %-5d E%d.%d +%04x n%02x %s" % (mid, s5, ref[0], ref[1], off, nid, args))
        print("# %d calls; per native %s" % (len(rows), dict(collections.Counter("n%02x" % r[3] for r in rows))))
    elif a.what == "songs":
        for s in sorted(songs(mi), key=lambda s: s["song_id"]):
            maps = sorted({l["map"] for l in s["lists"]} | set(s["area_of"]))
            print("M%02d pack s5 %-5d (%6d B) bank s5 %-5d (%6d B) maps %d (%s) area of %d, n0c9 calls %d"
                  % (s["song_id"], s["pack"]["rel"], s["pack"]["size"], s["bank"]["rel"], s["bank"]["size"], len(maps),
                     " ".join("%03x" % m for m in maps[:6]) + (" ..." if len(maps) > 6 else ""), len(s["area_of"]),
                     len(s["triggers"])))
    elif a.what == "sfx":
        total = 0
        for n, s in enumerate(sfx_banks(mi), 1):
            total += s["effects"] or 0
            w = s["where"][0]
            print("B%03d %-16s effects %-4s first s%d/%-5d +%-6d copies %d%s"
                  % (n, s["kind"], s["effects"], w["section"], w["rel"], w["offset"], len(s["where"]),
                     "  (system bank, slot 1)" if s["system"] else ""))
        print("# effects in all distinct banks: %d" % total)
    elif a.what == "ost":  # the soundtrack match table (tools/audio_ost.json), in Markdown, for review
        from tools import audio_tracks as T
        from tools.scene import mapnames
        places, ost = mapnames.names(), T.ost_load()
        ordered = sorted(songs(mi), key=lambda s: s["song_id"])
        matches = T.ost_matches(ordered, places, ost)
        labels = T.music_names(ordered, places)
        print("| n | song | where it plays | soundtrack | confidence |")
        print("|---|---|---|---|---|")
        for n, (s, label, m) in enumerate(zip(ordered, labels, matches), 1):
            print("| %d | %d | %s | %s | %s |" % (
                n, s["song_id"], label or "-", "%s %s (%s)" % (m[0]["track"], m[0]["en"], m[0]["ja"]) if m else "-",
                m[1]["confidence"] if m else "place label"))
        print("# %d of %d songs matched: %d high, %d medium" % (
            sum(1 for m in matches if m), len(matches), sum(1 for m in matches if m and m[1]["confidence"] == "high"),
            sum(1 for m in matches if m and m[1]["confidence"] == "medium")))
    else:
        from tools import audio_tracks as T
        out = a.output or T.TRACKS
        music, sfx = T.entries(mi, songs(mi), sfx_banks(mi), fileref)
        music, sfx = T.attach(music, sfx, T.rendered(out))
        T.write(out, music, sfx, "tof-re tools/audio_scan.py tracks")
        print("wrote %s: %d music tracks, %d sound effects, %d with a file" % (
            out, len(music), len(sfx), sum(1 for e in music + sfx if "file" in e)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
