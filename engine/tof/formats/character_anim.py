"""Character bundle: the animation section.

  py -3.14 -m tof.formats.character_anim FILE...       list the animations of each bundle

Bundle header word [4] points to the section. Offsets are relative to the section unless noted.

  section header  u32 0; u8 nids, u8 nids2, u8 bank, u8 nanims; u32 off_table, off_ids, off_ids2
  table           nanims x u32 offset of an animation (0 = none)
  ids             nids x u8: animation id -> index in the table, 0xff = none. ids2 is a second map for
                  ids with bit 7 set.
  animation (32)  s16 frames, s16 ?, s16 nconst, s16 ntracks, s16 nrestore, s16 ?, u32 ?,
                  u32 off_const, off_tracks, off_restore, off_? (the last is not read by the code traced)
  const           nconst x (u8 bone, u8 channel, s16 value): channels held at one value
  tracks          ntracks x (u8 bone, u8 channel, s16 offset of the track's bytes from the animation)
  restore         nrestore x (u8 bone, u8 channel, s16 value): applied when the animation is left, to
                  channels the next animation does not set. Not used to pose a single animation.

Channels are those of the pose table (tof.formats.character): 0..2 rotation, 3..5 translation,
6..8 scale.

A track is a byte stream stepped once per frame (evaluator 0x8002e554). Each track keeps a value, a
delta and a repeat count, all 0 at the start of the animation and at each loop:
  if count > 0: count -= 1
  else read b:  0x00..0x7f  delta = b as a signed 7-bit number
                0x80..0xbf  count = b & 0x3f (the delta is kept for that many further frames)
                0xc0..0xff  delta = (b & 0x3f) | (next byte, signed) << 6
  value += delta (16 bits, wrapping)
Frame k of an animation is the state after k steps, k = 1..frames.

When an animation starts with no blend, the game reloads the bundle's pose table (0x8002d994), then
writes the constants and the track values every frame. With a blend the channels move towards those
values over several frames; rotations take the short way round (0x8002e200).
"""
import struct
import sys
from pathlib import Path

from tof.formats import character


def decode_track(d, o, frames):
    """Step a track `frames` times. Returns (values, end offset, repeat count left over)."""
    val = delta = count = 0
    out = []
    for _ in range(frames):
        if count:
            count -= 1
        else:
            b = d[o]
            o += 1
            if b & 0x80:
                if b & 0x40:
                    hi = d[o] - 256 if d[o] & 0x80 else d[o]
                    delta = (b & 0x3f) | hi << 6
                    o += 1
                else:
                    count = b & 0x3f
            else:
                delta = b - 128 if b & 0x40 else b
        val = (val + delta) & 0xffff
        out.append(val - 0x10000 if val & 0x8000 else val)
    return out, o, count


def parse(d):
    """Parse the animation section of bundle bytes `d`.

    Returns a dict: bank, ids and ids2 (animation id -> table index), anims (list, None where the table
    has no entry) and notes (structural problems).
    An animation is a dict: frames, const and restore [(bone, channel, value)], tracks
    {(bone, channel): [value per frame]}, span (start, end of the track bytes).
    A note is added when a track does not end where the next one begins (the last track may be followed
    by up to 3 bytes of padding) or ends inside a repeat.
    """
    hdr = struct.unpack_from('<10I', d, 0)
    if hdr[8] != character.MAGIC:
        raise ValueError('no magic')
    a = hdr[4]
    _zero, nids, nids2, bank, nanims, o_tab, o_ids, o_ids2 = struct.unpack_from('<I4B3I', d, a)
    out = {'bank': bank, 'anims': [], 'notes': [],
           'ids': {i: x for i, x in enumerate(d[a + o_ids:a + o_ids + nids]) if x != 0xff},
           'ids2': {i | 0x80: x for i, x in enumerate(d[a + o_ids2:a + o_ids2 + nids2]) if x != 0xff}}
    for i, off in enumerate(struct.unpack_from('<%dI' % nanims, d, a + o_tab)):
        if not off:
            out['anims'].append(None)
            continue
        h = a + off
        frames, _u, nconst, ntracks, nrestore = struct.unpack_from('<5h', d, h)
        o_const, o_tracks, o_restore = struct.unpack_from('<3I', d, h + 0x10)
        an = {'frames': frames, 'tracks': {},
              'const': [struct.unpack_from('<BBh', d, a + o_const + 4 * k) for k in range(nconst)],
              'restore': [struct.unpack_from('<BBh', d, a + o_restore + 4 * k) for k in range(nrestore)]}
        spans = []
        for k in range(ntracks):
            bone, ch, rel = struct.unpack_from('<BBh', d, a + o_tracks + 4 * k)
            vals, end, left = decode_track(d, h + rel, frames)
            an['tracks'][(bone, ch)] = vals
            spans.append((h + rel, end, left, bone, ch))
        spans.sort()
        for k, (start, end, left, bone, ch) in enumerate(spans):
            last = k + 1 == len(spans)
            nxt = a + o_tracks if last else spans[k + 1][0]
            if left or not (end == nxt or (last and 0 <= nxt - end < 4)):
                out['notes'].append('anim %d bone %d channel %d: track %#x..%#x, next %#x, count %d' % (
                    i, bone, ch, start, end, nxt, left))
        an['span'] = (spans[0][0], spans[-1][1]) if spans else (0, 0)
        out['anims'].append(an)
    return out


def frame_channels(m, an, frame):
    """{bone: {channel: value}} for frame 1..frames of animation `an`, on top of model m's pose table."""
    if not 1 <= frame <= an['frames']:
        raise ValueError('frame %d is outside 1..%d' % (frame, an['frames']))
    ch = {b: dict(c) for b, c in character.channels(m).items()}
    for bone, c, v in an['const']:
        ch.setdefault(bone, {})[c] = v
    for (bone, c), vals in an['tracks'].items():
        ch.setdefault(bone, {})[c] = vals[frame - 1]
    return ch


def frame_pose(m, an, frame):
    """bone -> (R, t) in model space for one frame of an animation."""
    return character.pose_from(m, frame_channels(m, an, frame))


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    for name in argv:
        a = parse(Path(name).read_bytes())
        print(name, 'bank', a['bank'], 'animations', len(a['anims']), 'notes', a['notes'] or 'none')
        print(' ids', ' '.join('%d>%d' % kv for kv in sorted({**a['ids'], **a['ids2']}.items())))
        for i, an in enumerate(a['anims']):
            if an is None:
                print(' anim %2d: none' % i)
            else:
                print(' anim %2d: %3d frames, %2d constants, %2d tracks, %2d restore, track bytes %#x..%#x' % (
                    (i, an['frames'], len(an['const']), len(an['tracks']), len(an['restore'])) + an['span']))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
