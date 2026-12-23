"""Stage walk mesh: the collision a map's stage model carries, which the game moves actors over.

Input is a decoded stage model (resource list 5, second file, after `tof.formats.character_tex.lz_decode`).
Everything here was read from the EXE on 2026-12-16 (SLUS_010.19, MIPS listing):

  install    80030970 loads the stage model. After the LZ decode it relocates the header offsets against the model
             base: +0x14 placements, +0x18 vertex array, +0x1c meshes, +0x20 the walk-mesh header. When the walk
             header's +4 word is nonzero it calls 80031830(polys, vertices, count): polys -> 0x8009c898,
             vertices -> 0x800a78a0, count -> 0x800a78a8. 800308b4 and 80030dd0 clear the three on unload.
  header     +0x20 points at: s16 polygon count, s16 0, u32 offset of the polygon array (from the model base).
  vertices   8 bytes each (s16 x, y, z, pad), indexed from +0x18. They are the model's own vertex array: the walk
             mesh shares it with the render meshes and uses a small part of it.
  polygon    18 bytes (index * 18 in 80031850 and 80033390): s16 v[4], s16 neighbour[4], u16 code.
             v[3] == v[2] marks a triangle. A quad's corners go round as v0, v1, v3, v2 (the PS1 strip order).
             neighbour[k] is the polygon across edge k, -1 for none (a wall or the map edge). Edges: triangle
             (v0 v1) (v1 v2) (v2 v0); quad (v0 v1) (v1 v3) (v3 v2) (v2 v0). Read from the disc (2026-12-16): 132
             of the 134 stages have a walk mesh (stages 335 and 392 have a header whose polygon offset is 0) and
             their shared edges agree, apart from one one-way link in stage 217 (see walk_check). Not every polygon
             is floor: about one in six is vertical (the step risers and ramp sides between levels, normal y 0),
             with zero area seen from above, so an actor walking over the map crosses it at once.
  floor      80031850(pos, poly) = the height of the plane through the polygon's v0, v1, v2 at (x, z): the plane
             normal comes from 8003eb44 (to 0x800a7868), y = (n . v0 - nx * x - nz * z) / ny. Game y grows
             downward, so a smaller y is higher. For a quad the plane is v0 v1 v2 only (about 30% of quads on the
             disc are not flat, so v3 can sit off that plane).
  movement   80033390(actor, delta) is the walk step. With no walk mesh (0x8009c898 == 0) the actor moves freely and
             its floor (+0x9c) is 0. Otherwise it finds the actor's polygon once (80031af8, kept in +0x2d4), then
             up to four times crosses or slides along edges (80031f9c, 80033108), stores the polygon's code in
             +0x2d6 and the floor height in +0x9c; 8002cbac then sets +0xa8 = +0x9c - y (height above the floor).
  code       800336b8 reads it: code & 0x7f, where 48..63 are looked up in a runtime table (0x800ae3f0, s16 per
             code, set while playing; values unknown). The caller (8002c3c4) treats a result of 16 as no floor: it
             sets flag 0x20000 in +0x84 and the floor to 0x7fff, so the actor falls. That is the one code whose
             meaning was read; the others (seen on the disc: 0-3, 16, 18, 48-62, and high bits 0x6000, 0xa000,
             0xc000) are kept as numbers.
"""
import struct

NO_FLOOR = 16           # code & 0x7f that 800336b8's caller treats as a hole
POLY_SIZE = 18


class WalkMeshError(ValueError):
    pass


def ring(v):
    """Corner indices in order round the polygon."""
    return [v[0], v[1], v[2]] if v[3] == v[2] else [v[0], v[1], v[3], v[2]]


def edges(v):
    """(a, b) vertex index pairs, edge k across from neighbour[k]."""
    r = ring(v)
    return [(r[k], r[(k + 1) % len(r)]) for k in range(len(r))]


class WalkMesh:
    def __init__(self, polys, verts):
        self.polys = polys          # [{'v': [4], 'nb': [4], 'code': int}]
        self.verts = verts          # {index: (x, y, z)} for the vertices the polygons use

    def surface(self, i):
        return self.polys[i]['code'] & 0x7F

    def walkable(self, i):
        return self.surface(i) != NO_FLOOR

    def corners(self, i):
        return [self.verts[v] for v in ring(self.polys[i]['v'])]

    def floor_y(self, i, x, z):
        """80031850: height (game y, down positive) of polygon i's plane at (x, z); None for a vertical plane."""
        a, b, c = (self.verts[v] for v in self.polys[i]['v'][:3])
        u = [b[k] - a[k] for k in range(3)]
        w = [c[k] - a[k] for k in range(3)]
        n = (u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0])
        if n[1] == 0:
            return None
        return (n[0] * a[0] + n[1] * a[1] + n[2] * a[2] - n[0] * x - n[2] * z) / n[1]

    def contains(self, i, x, z):
        """(x, z) inside polygon i's footprint, edges included."""
        pts = [(p[0], p[2]) for p in self.corners(i)]
        s = [(bx - ax) * (z - az) - (bz - az) * (x - ax) for (ax, az), (bx, bz) in zip(pts, pts[1:] + pts[:1])]
        return all(t >= 0 for t in s) or all(t <= 0 for t in s)

    def locate(self, x, z, walkable_only=True):
        """Index of the polygon under (x, z), or None. Ties go to the lowest index."""
        for i in range(len(self.polys)):
            if (self.walkable(i) or not walkable_only) and self.contains(i, x, z):
                return i
        return None

    def walls(self):
        """[(polygon, edge k, (a, b))] for every edge with no neighbour: where an actor is stopped."""
        return [(i, k, e) for i, p in enumerate(self.polys) for k, e in enumerate(edges(p['v'])) if p['nb'][k] < 0]

    def triangles(self, walkable_only=True):
        """[(polygon index, (p, q, r))] with each quad split along v0-v3, the corners as (x, y, z)."""
        out = []
        for i, p in enumerate(self.polys):
            if walkable_only and not self.walkable(i):
                continue
            r = [self.verts[v] for v in ring(p['v'])]
            out.append((i, (r[0], r[1], r[2])))
            if len(r) == 4:
                out.append((i, (r[0], r[2], r[3])))
        return out


def parse(model):
    """WalkMesh of a decoded stage model, or None when it carries none (header word 0 or count 0)."""
    if len(model) < 0x24:
        raise WalkMeshError('model is %d bytes, shorter than its header' % len(model))
    vb, wh = struct.unpack_from('<II', model, 0x18)[0], struct.unpack_from('<I', model, 0x20)[0]
    if wh == 0:
        return None
    if wh + 8 > len(model):
        raise WalkMeshError('walk header at %#x is outside the model (%d bytes)' % (wh, len(model)))
    count, _pad, po = struct.unpack_from('<hhI', model, wh)
    if po == 0 or count <= 0:            # 80030970 installs nothing when the offset word is 0
        return None
    if po + POLY_SIZE * count > len(model):
        raise WalkMeshError('%d polygons at %#x run past the model end' % (count, po))
    polys, verts = [], {}
    for i in range(count):
        r = struct.unpack_from('<4h4hH', model, po + POLY_SIZE * i)
        v, nb = list(r[0:4]), list(r[4:8])
        for x in v:
            if x < 0 or vb + 8 * x + 6 > len(model):
                raise WalkMeshError('polygon %d names vertex %d outside the model' % (i, x))
            if x not in verts:
                verts[x] = struct.unpack_from('<3h', model, vb + 8 * x)
        polys.append({'v': v, 'nb': nb, 'code': r[8]})
    return WalkMesh(polys, verts)


def walk_check(m):
    """Problems with the neighbour links: [(polygon, edge, text)]. One-way links are listed but are legal data (the
    game only follows a link out of the polygon it is in); the rest mean a wrong reading of the format."""
    out = []
    n = len(m.polys)
    for i, p in enumerate(m.polys):
        if p['v'][3] == p['v'][2] and p['nb'][3] != -1:
            out.append((i, 3, 'triangle with a fourth neighbour'))
        for k, e in enumerate(edges(p['v'])):
            j = p['nb'][k]
            if j < 0:
                continue
            if j >= n:
                out.append((i, k, 'neighbour %d out of range' % j))
                continue
            theirs = [set(f) for f in edges(m.polys[j]['v'])]
            if set(e) not in theirs:
                out.append((i, k, 'edge not shared with neighbour %d' % j))
            elif m.polys[j]['nb'][theirs.index(set(e))] != i:
                out.append((i, k, 'one-way link to %d' % j))
    return out
