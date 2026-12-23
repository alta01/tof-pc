"""The one place that builds, checks and writes the audio track list: out/audio/tracks.json in Scene Studio's
"tof-audio 0" format (docs/AUDIO.md#track-list-tracksjson).

  {"format": "tof-audio 0", "tool": ..., "music": [entry, ...], "sfx": [entry, ...]}
  entry: id, n, name, group, [file, seconds], [loop (music)], source, recomp

Ids come from where the data sits on the disc, so they are the same on every run and every machine with the same disc:
  music  bgm.s<section>.<rel>           the song's BGMPACK, the lowest-numbered archive copy
  sfx    sfx.s<section>.<rel>.<eee>      the effect bank's SFXPACK file (lowest copy) and the effect number
`file` is "<id>.mp3" in the same folder as tracks.json, written only by tools/audio_render.py. The document holds
metadata (archive file numbers, LBAs, sizes, map ids, durations, file names) and no game bytes, but it describes the
user's disc, so it lives under ignored out/ with the renders. tracks.json is the single source for Scene Studio and for
the recomp's quick-menu music picker: a music entry's `recomp` holds the music_request arguments and the n0c9 data,
and nothing else may hold a second copy of the track list. Writers: `py -3.14 tools/audio_scan.py tracks` (disc
data, keeps the render results already in the file) and tools/audio_render.py (after rendering).
"""
import collections
import html
import json
import os
import re
import struct

FORMAT = "tof-audio 0"
TRACKS = os.path.join("out", "audio", "tracks.json")
ID_RE = re.compile(r"^[a-z0-9][a-z0-9_.-]{0,31}$")
FILE_RE = re.compile(r"^[A-Za-z0-9_.-]{1,64}$")
AUDIO_EXT = (".wav", ".ogg", ".mp3", ".flac")
SFX_SLOT = 3  # a character slot (2 + k) that nothing uses at the New Game menu; the renders play banks there


def _loc(f):
    return "s%d.%d" % (f["section"], f["rel"])


def music_id(song):
    return "bgm." + _loc(song["pack"])


def bank_name(bank):
    w = bank["where"][0]
    kind = "system" if bank["system"] else ("char" if bank["kind"] == "character bundle" else "map")
    return "%s %s" % (kind, _loc(w))


def sfx_id(bank, effect):
    return "sfx.%s.%03d" % (_loc(bank["where"][0]), effect)


def max_sample_offset(b, at):
    """Largest sample offset any instrument of the SFXPACK at `at` names (groups at pack+0x10, count at +0x18)."""
    ng = struct.unpack_from("<I", b, at + 0x18)[0]
    m = 0
    for o in struct.unpack_from("<%dI" % ng, b, at + 0x1C):
        g = at + 0x10 + o
        for k in range(struct.unpack_from("<I", b, g)[0]):
            m = max(m, struct.unpack_from("<I", b, g + 4 + 16 * k)[0])
    return m


def bank_files(mi, bank, fileref):
    """(sample bank fileref, pack copy, rule) for a non-system SFX bank, or (None, first copy, reason). Rules are
    inferred from fits (docs/AUDIO.md): a character bank's samples are the next section 7 file; a standalone bank's are
    file -1 (else -2, -3), an ADPCM file that starts with 16 zero bytes and is longer than the largest sample offset."""
    def adpcm_fits(sec, rel, need):
        if (sec, rel) not in mi.by:
            return False
        b = mi.read(sec, rel)
        return len(b) > need and len(b) % 16 == 0 and not any(b[:16])
    for w in sorted(bank["where"], key=lambda w: (w["section"] != 7, w["index"])):
        need = max_sample_offset(mi.read(w["section"], w["rel"]), w["offset"])
        if bank["kind"] == "character bundle":
            if w["section"] == 7 and adpcm_fits(7, w["rel"] + 1, need):
                return fileref(mi, 7, w["rel"] + 1), w, "next section 7 file"
            continue
        for d in (-1, -2, -3):
            if adpcm_fits(w["section"], w["rel"] + d, need):
                return fileref(mi, w["section"], w["rel"] + d), w, "file %+d" % d
    return None, bank["where"][0], "no sample bank file found next to any copy"


NAME_MAX = 60  # the format's name length
OST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "audio_ost.json")  # the soundtrack's titles
OST_FORMAT = "tof-ost 0"


def ost_load(path=OST):
    """tools/audio_ost.json, checked: {"tracks": [...], "areas": {area: rule}, "songs": {song id: rule}}; a rule is
    {"track": "<disc>-<nn>", "confidence": "high"|"medium", "why": text}. Raises ValueError on anything else."""
    with open(path, encoding="utf-8") as f:
        doc = json.load(f)
    if set(doc) != {"format", "note", "tracks", "areas", "songs"} or doc["format"] != OST_FORMAT:
        raise ValueError("%s: top level must be format %r, note, tracks, areas, songs" % (path, OST_FORMAT))
    keys = set()
    from tools.scene import mapnames
    for t in doc["tracks"]:
        if (set(t) != {"track", "ja", "en", "en_alt", "seconds"} or not re.fullmatch(r"[12]-\d\d", t["track"])
                or t["track"] in keys or not 1 <= len(t["en"]) <= NAME_MAX - 1 or set(t["en"]) - mapnames.FONT):
            raise ValueError("%s: bad track %r" % (path, t.get("track")))
        keys.add(t["track"])
    for kind in ("areas", "songs"):
        used = set()
        for key, r in doc[kind].items():
            if (set(r) != {"track", "confidence", "why"} or r["track"] not in keys or r["track"] in used
                    or r["confidence"] not in ("high", "medium") or (kind == "songs" and not key.isdigit())):
                raise ValueError("%s: bad %s rule %r" % (path, kind, key))
            used.add(r["track"])
    return doc


def ost_matches(songs, places, ost):
    """[(track, rule) or None] for `songs` (in the given order): the soundtrack track each song most likely is.
    ost["songs"] (by song id) first; then each ost["areas"] rule, in story order, goes to the song that is the area song
    of the most maps in that area. No song, a tie, or a track already taken: the rule is left unused. A high rule drops
    to medium when that area is not the song's main area or another song is the area song of at least half as many maps
    there. A song is given one track and a track one song."""
    tracks = {t["track"]: t for t in ost["tracks"]}
    out, taken = [None] * len(songs), set()
    for i, s in enumerate(songs):
        r = ost["songs"].get(str(s["song_id"]))
        if r and r["track"] not in taken:
            out[i] = (tracks[r["track"]], dict(r))
            taken.add(r["track"])
    order = {}
    for m in places.values():
        order.setdefault(m["area"], m["area_order"])
    for area in sorted(ost["areas"], key=lambda a: (order.get(a, len(order)), a)):
        rule = ost["areas"][area]
        if rule["track"] in taken:
            continue
        count = []
        for i, s in enumerate(songs):
            mine = [m for m in set(s["area_of"]) if m in places]
            n = sum(1 for m in mine if places[m]["area"] == area)
            if n and out[i] is None:
                main = collections.Counter(places[m]["area"] for m in mine).most_common()
                count.append((n, i, main[0][0] == area and (len(main) < 2 or main[1][1] < main[0][1])))
        count.sort(key=lambda c: (-c[0], c[1]))
        if not count or (len(count) > 1 and count[1][0] == count[0][0]):
            continue
        n, i, is_main = count[0]
        r = dict(rule)
        if not is_main or (len(count) > 1 and 2 * count[1][0] >= n):
            r["confidence"] = "medium"
        out[i] = (tracks[rule["track"]], r)
        taken.add(rule["track"])
    return out


def ost_name(match):
    """The picker label for a match: the album's English title, with "?" when the match is a guess (medium)."""
    t, r = match
    return t["en"] + ("" if r["confidence"] == "high" else "?")


def music_names(songs, places, titles=None):
    """[name or None] for `songs` (in the given order): where each song plays, in the words of tools/scene/map_names.json
    (`places`: {map id: tools.scene.mapnames.names() entry}). The disc has no titles, so this is a place label, not the
    song's official title:
      area song of maps in one area   "<area>"                 (the area with most of those maps; ties: story order)
      ... in two areas                "<area> / <area>"        more than two: "<area> / <area> +<k>"
      only started by n0c9 calls      "Event: <area>"          ("Cutscene" for the Cutscene area)
      neither, or no named map        None (the picker shows "Music <n>")
    Two songs with the same label each get " (<place>)", the place of the lowest-numbered map of their first area that
    no other song with that label shares (else their own first map's place); still equal, " #<n>" in list order.
    `titles` ([title or None], same order) replaces a song's place label with its soundtrack title (ost_name)."""
    def area_rank(pool):
        count = collections.Counter(places[m]["area"] for m in pool)
        first = {}
        for m in pool:
            first.setdefault(places[m]["area"], m)
        return sorted(count, key=lambda a: (-count[a], places[first[a]]["area_order"], first[a]))

    base, pools = [], []
    for s in songs:
        area = sorted(m for m in set(s["area_of"]) if m in places)
        trig = sorted({t["map"] for t in s["triggers"]} & set(places))
        pool = area or trig
        pools.append(pool)
        if not pool:
            base.append(None)
            continue
        areas = area_rank(pool)
        if not area:
            base.append("Cutscene" if areas[0] == "Cutscene" else "Event: " + areas[0])
        elif len(areas) == 1:
            base.append(areas[0])
        else:
            base.append(" / ".join(areas[:2]) + (" +%d" % (len(areas) - 2) if len(areas) > 2 else ""))
    titled = set()
    for i, t in enumerate(titles or []):
        if t is not None:
            base[i] = t
            titled.add(i)
    names = list(base)
    same = collections.defaultdict(list)
    for i, b in enumerate(base):
        if b is not None and i not in titled:
            same[b].append(i)
    for b, idx in same.items():
        if len(idx) < 2:
            continue
        maps_of = {i: [m for m in pools[i] if places[m]["area"] == area_rank(pools[i])[0]] for i in idx}
        for i in idx:
            others = {m for j in idx if j != i for m in maps_of[j]}
            own = [m for m in maps_of[i] if m not in others] or maps_of[i]
            names[i] = "%s (%s)" % (b, places[own[0]]["place"])
    def fit(text, tail=""):
        if len(text) + len(tail) > NAME_MAX:
            text = text[:NAME_MAX - len(tail) - 2].rstrip() + ".."
        return text + tail
    names = [None if nm is None else fit(nm) for nm in names]
    seen = collections.Counter(names)
    k = collections.Counter()
    for i, nm in enumerate(names):
        if nm is not None and seen[nm] > 1:
            k[nm] += 1
            names[i] = fit(nm, " #%d" % k[nm])
    return names


def entries(mi, songs, banks, fileref, places=None, ost=None):
    """(music, sfx) entries from disc data alone: no file, seconds or loop yet. Music names are the soundtrack title
    where ost_matches places the song (`ost`, default tools/audio_ost.json), else music_names's place label, with
    `places` ({map id: entry}; default tools/scene/map_names.json)."""
    if places is None:
        from tools.scene import mapnames
        places = mapnames.names()
    if ost is None:
        ost = ost_load()
    music = []
    ordered = sorted(songs, key=lambda s: s["song_id"])
    matches = ost_matches(ordered, places, ost)
    labels = music_names(ordered, places, [ost_name(m) if m else None for m in matches])
    for n, (s, name, match) in enumerate(zip(ordered, labels, matches), 1):
        maps = sorted({l["map"] for l in s["lists"]} | set(s["area_of"]))
        music.append({
            "id": music_id(s), "n": n, "name": name, "group": "bgm " + _loc(s["pack"]),
            "source": "song %d: BGMPACK s5/%d, samples s5/%d; %d maps (area song of %d); %d n0c9 calls"
                      % (s["song_id"], s["pack"]["rel"], s["bank"]["rel"], len(maps), len(set(s["area_of"])),
                         len(s["triggers"]))
                      + ("; soundtrack %s %s (%s): %s" % (match[0]["track"], match[0]["ja"], match[1]["confidence"],
                                                          match[1]["why"]) if match else ""),
            "recomp": {"call": "music_request", "song_id": s["song_id"],
                       "bank_lba": s["bank"]["lba"], "bank_size": s["bank"]["size"],
                       "pack_lba": s["pack"]["lba"], "pack_size": s["pack"]["size"],
                       # the scene compiler's n0c9(index) trigger: node 06 80 c9 00, index into the map's list 14;
                       # `maps` gives the index where the song is already listed. Elsewhere, add the list-14 entry
                       # (song_id, bank_rel - base, nfiles) to the map's music table, base = (map word[x] & 0xffff) + 1.
                       "n0c9": {"native": "0xc9", "list": 14,
                                "maps": [{"map": "0x%03x" % l["map"], "index": l["list_index"]} for l in s["lists"]],
                                "entry": {"song_id": s["song_id"], "section": 5, "bank_rel": s["bank"]["rel"],
                                          "nfiles": 2}}},
        })
    sfx = []
    for b in banks:
        group = bank_name(b)
        w = b["where"][0]
        if b["system"]:
            rc, note = {"call": "80044ce0", "slot": 1}, "system bank, loaded at boot into slot 1"
        else:
            sb, pw, rule = bank_files(mi, b, fileref)
            rc = {"call": "80044ce0", "slot": SFX_SLOT}
            if sb:
                rc.update(bank_lba=sb["lba"], bank_size=sb["size"], pack_lba=pw["lba"], pack_offset=pw["offset"],
                          pack_size=pw["size"] - pw["offset"])
                note = "samples s%d/%d (%s)" % (sb["section"], sb["rel"], rule)
            else:
                note = rule
        for e in range(b["effects"] or 0):
            sfx.append({
                "id": sfx_id(b, e), "n": len(sfx) + 1, "name": None, "group": group,
                "source": "%s SFXPACK s%d/%d +%d, effect %d of %d; %d copies; %s"
                          % (b["kind"], w["section"], w["rel"], w["offset"], e, b["effects"], len(b["where"]), note),
                "recomp": dict(rc, effect=e),
            })
    return music, sfx


def rendered(path=TRACKS):
    """{id: (file, seconds)} for entries of an existing tracks.json whose file is still beside it."""
    if not os.path.exists(path):
        return {}
    folder = os.path.dirname(os.path.abspath(path))
    doc = json.load(open(path, encoding="utf8"))
    return {e["id"]: (e["file"], e.get("seconds")) for k in ("music", "sfx") for e in doc.get(k, [])
            if e.get("file") and os.path.exists(os.path.join(folder, e["file"]))}


def attach(music, sfx, got):
    """Put file and seconds from `got` ({id: (file, seconds)}) on the entries, in the field order of the format."""
    def one(e):
        out = {k: e[k] for k in ("id", "n", "name", "group")}
        if e["id"] in got:
            out["file"], out["seconds"] = got[e["id"]]
        for k in ("loop", "source", "recomp"):
            if k in e:
                out[k] = e[k]
        return out
    return [one(e) for e in music], [one(e) for e in sfx]


def check(doc, folder=None):
    """Raise ValueError on the first rule of the format that `doc` breaks; with `folder`, files must exist there."""
    def bad(msg):
        raise ValueError("tracks.json: " + msg)
    if set(doc) - {"format", "tool", "music", "sfx"} or doc.get("format") != FORMAT:
        bad("top level must be format %r, tool, music, sfx" % FORMAT)
    if not isinstance(doc.get("tool"), str) or not doc["tool"]:
        bad("tool must be a non-empty string")
    allowed = {"id", "n", "name", "group", "file", "seconds", "source", "recomp"}
    ids = set()
    for kind in ("music", "sfx"):
        ns = set()
        for e in doc[kind]:
            where = "%s %r" % (kind, e.get("id"))
            extra = set(e) - allowed - ({"loop"} if kind == "music" else set())
            if extra:
                bad("%s: unknown fields %s" % (where, sorted(extra)))
            if not isinstance(e.get("id"), str) or not ID_RE.match(e["id"]) or e["id"] in ids:
                bad("%s: id missing, malformed or not unique across both lists" % where)
            ids.add(e["id"])
            n = e.get("n")
            if type(n) is not int or n < 1 or n in ns:
                bad("%s: n must be a whole number from 1, unique in its list" % where)
            ns.add(n)
            if e.get("name") is not None and not (isinstance(e["name"], str) and 1 <= len(e["name"]) <= 60):
                bad("%s: name must be null or 1-60 characters" % where)
            if "group" in e and not (isinstance(e["group"], str) and 1 <= len(e["group"]) <= 40):
                bad("%s: group must be 1-40 characters" % where)
            if "file" in e:
                f = e["file"]
                if not (isinstance(f, str) and FILE_RE.match(f) and f.lower().endswith(AUDIO_EXT)):
                    bad("%s: file must be a bare .wav/.ogg/.mp3/.flac name" % where)
                if folder and not os.path.exists(os.path.join(folder, f)):
                    bad("%s: file %s is not in %s" % (where, f, folder))
            if "seconds" in e and not (isinstance(e["seconds"], (int, float)) and e["seconds"] >= 0):
                bad("%s: seconds must be a number >= 0" % where)
            if "loop" in e:
                lp = e["loop"]
                if not (isinstance(lp, list) and len(lp) == 2 and all(isinstance(x, (int, float)) for x in lp)
                        and 0 <= lp[0] < lp[1]):
                    bad("%s: loop must be [start, end] seconds with start < end" % where)
            if "source" in e and not isinstance(e["source"], str):
                bad("%s: source must be text" % where)
            if "recomp" in e and not isinstance(e["recomp"], dict):
                bad("%s: recomp must be an object" % where)


def write(path, music, sfx, tool):
    """Check and write tracks.json, then the local listening page index.html beside it."""
    doc = {"format": FORMAT, "tool": tool, "music": music, "sfx": sfx}
    folder = os.path.dirname(os.path.abspath(path))
    check(doc, folder)
    os.makedirs(folder, exist_ok=True)
    with open(path, "w", encoding="utf8") as fh:
        json.dump(doc, fh, indent=1)
    write_html(folder, doc)
    return doc


def write_html(folder, doc):
    rows = ["<!doctype html><meta charset=utf-8><title>ToF audio (local)</title>",
            "<style>body{font:14px system-ui;margin:2em}td{padding:2px 8px}audio{height:28px}</style>",
            "<h1>Threads of Fate audio, rendered from your disc (local only)</h1><h2>Music</h2><table>"]
    for e in doc["music"]:
        rows.append("<tr><td>%d</td><td>%s</td><td>%s s</td><td>%s</td></tr>" % (
            e["n"], e["id"], e.get("seconds", "-"),
            "<audio controls preload=none src='%s'></audio>" % html.escape(e["file"]) if "file" in e else "not rendered"))
    rows.append("</table><h2>Sound effects</h2>")
    group = None
    for e in doc["sfx"]:
        if e["group"] != group:
            group = e["group"]
            rows.append("<h3>%s</h3>" % html.escape(group))
        if "file" in e:
            rows.append("<span>%s <audio controls preload=none src='%s'></audio></span> "
                        % (e["id"].rsplit(".", 1)[1], html.escape(e["file"])))
    with open(os.path.join(folder, "index.html"), "w", encoding="utf8") as fh:
        fh.write("\n".join(rows))
