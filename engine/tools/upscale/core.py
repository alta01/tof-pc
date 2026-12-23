"""Batch texture upscaling around an external Real-ESRGAN ncnn-vulkan executable.

Stdlib only. The exe is invoked as
  <exe> -i <in_dir> -o <out_dir> -n <model> -s <scale> -f png -m <models_dir>
If the exe path ends in ``.py`` it is run through ``sys.executable`` (used by the tests' fake exe).
Only the RGB channels of the exe output are used; alpha is rebuilt from the source (exact
nearest-neighbour), or from an upscaled white-on-black mask for ``mask_mode`` shas (fonts).
"""
import base64
import collections
import hashlib
import html
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

from tools import vram_texture as vt

DEFAULT_EXE = 'realesrgan-ncnn-vulkan.exe'
TEX_RE = re.compile(r'^tex_([0-9a-fA-F]{4})_([0-9a-fA-F]{4})\.png$')
# r3 --hd-dump-misses DIR/misses.txt: "key tpage clut first_frame draws" (16 hex, 4 hex, 4 hex, decimal, decimal)
MISS_RE = re.compile(r'^([0-9a-f]{16}) ([0-9a-f]{4}) ([0-9a-f]{4}) (\d+) (\d+)$')
MISS_RIP = 'misses'  # the index.json "rip" of pages ingested from a miss dump
MAP_RE = re.compile(r'^(map_Kd|map_d)([ \t]+)(\S+)', re.M)
MTLLIB_RE = re.compile(r'^(mtllib[ \t]+)scene\.mtl[ \t]*$', re.M)

# Store layout (assets/README.md): <out>/original/<sha>.png, <out>/hd/<model>/<sha>.png, <out>/index.json.
REPO = Path(__file__).resolve().parents[2]
DEFAULT_OUT = REPO / 'assets' / 'textures'
SCENES = REPO / 'assets' / 'scenes'
ORIGINAL = 'original'


def model_dir(out, model):
    """HD textures from one upscaler model, named by the original's sha256."""
    return Path(out) / 'hd' / model


def repo_rel(path):
    """POSIX path relative to the repo when inside it, else absolute. Keeps machine paths out of index.json."""
    p = Path(path).resolve()
    try:
        return p.relative_to(REPO).as_posix()
    except ValueError:
        return str(p)


def scene_name(rip_dir):
    """Index name of a rip dir: <route>/<run>-<frame> under assets/scenes, else the directory name."""
    rd = Path(rip_dir).resolve()
    try:
        return rd.relative_to(SCENES).as_posix()
    except ValueError:
        return rd.name


class UpscaleError(Exception):
    pass


# ---------------------------------------------------------------- PNG / pixel helpers

def decode_png(data):
    """Decode an 8-bit non-interlaced RGB (2) or RGBA (6) PNG to (w, h, rgba bytes)."""
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise UpscaleError('not a PNG file')
    pos, ihdr, idat = 8, None, []
    while pos + 8 <= len(data):
        n, kind = struct.unpack_from('>I4s', data, pos)
        body = data[pos + 8:pos + 8 + n]
        if len(body) != n:
            raise UpscaleError('truncated PNG chunk')
        if kind == b'IHDR':
            ihdr = struct.unpack('>IIBBBBB', body)
        elif kind == b'IDAT':
            idat.append(body)
        elif kind == b'IEND':
            break
        pos += 12 + n
    if ihdr is None:
        raise UpscaleError('PNG has no IHDR')
    w, h, depth, ctype, comp, filt, interlace = ihdr
    if depth != 8 or ctype not in (2, 6) or interlace != 0 or comp != 0 or filt != 0:
        raise UpscaleError('unsupported PNG (need 8-bit, non-interlaced, colour type 2 or 6; got depth=%d type=%d interlace=%d)'
                           % (depth, ctype, interlace))
    bpp = 3 if ctype == 2 else 4
    stride = w * bpp
    try:
        raw = zlib.decompress(b''.join(idat))
    except zlib.error as e:
        raise UpscaleError('bad PNG image data: %s' % e)
    if len(raw) != h * (stride + 1):
        raise UpscaleError('PNG image data has wrong length')
    out = bytearray()
    prev = bytearray(stride)
    for y in range(h):
        ft = raw[y * (stride + 1)]
        cur = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if ft == 0:
            pass
        elif ft == 1:
            for i in range(bpp, stride):
                cur[i] = (cur[i] + cur[i - bpp]) & 255
        elif ft == 2:
            for i in range(stride):
                cur[i] = (cur[i] + prev[i]) & 255
        elif ft == 3:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 255
        elif ft == 4:
            for i in range(stride):
                a = cur[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                cur[i] = (cur[i] + pred) & 255
        else:
            raise UpscaleError('bad PNG filter type %d' % ft)
        out += cur
        prev = cur
    if bpp == 4:
        return w, h, bytes(out)
    rgba = bytearray(w * h * 4)
    rgba[0::4], rgba[1::4], rgba[2::4], rgba[3::4] = out[0::3], out[1::3], out[2::3], b'\xff' * (w * h)
    return w, h, bytes(rgba)


def read_png(path):
    return decode_png(Path(path).read_bytes())


def nn_up(w, h, pix, ch, s):
    """Nearest-neighbour upscale of an interleaved ``ch``-channel image by integer ``s``."""
    rows = []
    for y in range(h):
        row = pix[y * w * ch:(y + 1) * w * ch]
        wide = b''.join(row[x * ch:(x + 1) * ch] * s for x in range(w))
        rows.extend([wide] * s)
    return b''.join(rows)


def crop(w, h, pix, ch, x, y, cw, chh):
    if x < 0 or y < 0 or cw <= 0 or chh <= 0 or x + cw > w or y + chh > h:
        raise UpscaleError('crop %d,%d,%d,%d outside %dx%d image' % (x, y, cw, chh, w, h))
    return b''.join(pix[((y + r) * w + x) * ch:((y + r) * w + x + cw) * ch] for r in range(chh))


def pad_edge(w, h, pix, ch, pad):
    """Pad on all sides by ``pad`` px with edge replication."""
    if pad == 0:
        return pix
    rows = []
    for y in range(h):
        row = pix[y * w * ch:(y + 1) * w * ch]
        rows.append(row[:ch] * pad + row + row[-ch:] * pad)
    return b''.join([rows[0]] * pad + rows + [rows[-1]] * pad)


def fill_transparent(w, h, rgba):
    """RGB (3 bytes/px) where every alpha-0 pixel takes the colour of the nearest opaque pixel."""
    rgb = bytearray(w * h * 3)
    seen = bytearray(w * h)
    queue = collections.deque()
    for i in range(w * h):
        if rgba[i * 4 + 3]:
            rgb[i * 3:i * 3 + 3] = rgba[i * 4:i * 4 + 3]
            seen[i] = 1
            queue.append(i)
    while queue:
        i = queue.popleft()
        x, y = i % w, i // w
        for j, ok in ((i - 1, x > 0), (i + 1, x < w - 1), (i - w, y > 0), (i + w, y < h - 1)):
            if ok and not seen[j]:
                seen[j] = 1
                rgb[j * 3:j * 3 + 3] = rgb[i * 3:i * 3 + 3]
                queue.append(j)
    return bytes(rgb)  # an all-transparent image stays black


def rgb_to_rgba(rgb):
    out = bytearray(len(rgb) // 3 * 4)
    out[0::4], out[1::4], out[2::4], out[3::4] = rgb[0::3], rgb[1::3], rgb[2::3], b'\xff' * (len(rgb) // 3)
    return bytes(out)


def rgba_to_png(w, h, rgb_pix, ch=3):
    return vt.png(w, h, rgb_to_rgba(rgb_pix) if ch == 3 else rgb_pix)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def write_json(path, obj):
    Path(path).write_text(json.dumps(obj, indent=1, sort_keys=True) + '\n', encoding='utf-8', newline='\n')


# ---------------------------------------------------------------- collect

def read_misses(miss_dir):
    """The pages of an r3 --hd-dump-misses DIR: [(png path, tpage, clut, rgba)] in misses.txt order. Each <key>.png must
    be a 256 x 256 page whose key (tools.upscale.keys, the runtime's) is its file name; anything else fails closed."""
    from tools.upscale import keys  # keys imports this module
    d = Path(miss_dir)
    listing = d / 'misses.txt'
    if not listing.is_file():
        raise UpscaleError('no misses.txt in %s (written by r3 --hd-dump-misses at exit)' % d)
    pages = []
    for n, line in enumerate(listing.read_text(encoding='ascii').splitlines(), 1):
        if not line.strip() or line.startswith('#'):
            continue
        m = MISS_RE.match(line.strip())
        if not m:
            raise UpscaleError('%s:%d: not "key tpage clut first_frame draws": %r' % (listing, n, line[:80]))
        png = d / (m.group(1) + '.png')
        if not png.is_file():
            raise UpscaleError('%s:%d: %s is missing' % (listing, n, png.name))
        w, h, rgba = decode_png(png.read_bytes())
        if (w, h) != (256, 256):
            raise UpscaleError('%s is %dx%d, not a 256 x 256 page' % (png, w, h))
        if keys.key_hex(rgba) != m.group(1):
            raise UpscaleError('%s: its pixels key to %s, not to its name' % (png, keys.key_hex(rgba)))
        pages.append((png, int(m.group(2), 16), int(m.group(3), 16), rgba))
    return pages


def collect(rip_dirs, out, extras=(), misses=()):
    """Originals into <out>/original/<sha>.png + index.json: tex_*.png of rip dirs, standalone extras, and the pages
    of r3 --hd-dump-misses dirs (rip "misses"; re-encoded with vram_texture.png, the rips' encoder, so a page that is
    also ripped gets the same sha)."""
    out = Path(out)
    src = out / ORIGINAL
    src.mkdir(parents=True, exist_ok=True)
    index_path = out / 'index.json'
    index = json.loads(index_path.read_text(encoding='utf-8')) if index_path.exists() else {}
    pages = [p for md in misses for p in read_misses(md)]  # all checked before anything is written

    def add(path, rip, tpage, clut, data=None):
        if data is None:
            data = path.read_bytes()
        sha = hashlib.sha256(data).hexdigest()
        dst = src / (sha + '.png')
        if not dst.exists():
            dst.write_bytes(data)
        entry = {'rip': rip, 'path': repo_rel(path), 'file': path.name, 'tpage': tpage, 'clut': clut}
        lst = index.setdefault(sha, [])
        if entry not in lst:
            lst.append(entry)
            lst.sort(key=lambda e: (e['rip'] or '', e['path']))

    for rd in rip_dirs:
        rd = Path(rd)
        if not rd.is_dir():
            raise UpscaleError('rip dir not found: %s' % rd)
        for p in sorted(rd.glob('tex_*.png')):
            m = TEX_RE.match(p.name)
            if m:
                add(p, scene_name(rd), int(m.group(1), 16), int(m.group(2), 16))
    for e in extras:
        e = Path(e)
        if not e.is_file():
            raise UpscaleError('extra PNG not found: %s' % e)
        add(e, None, None, None)
    for png, tpage, clut, rgba in pages:
        add(png, MISS_RIP, tpage, clut, vt.png(256, 256, rgba))
    write_json(index_path, index)
    return index


# ---------------------------------------------------------------- run

def _exe_cmd(exe):
    return [sys.executable, str(exe)] if str(exe).lower().endswith('.py') else [str(exe)]


def prepare_input(w, h, rgba, pad):
    """Padded, halo-free RGB image (as RGBA PNG bytes) to feed the upscaler."""
    rgb = fill_transparent(w, h, rgba)
    return rgba_to_png(w + 2 * pad, h + 2 * pad, pad_edge(w, h, rgb, 3, pad))


def prepare_mask(w, h, rgba, pad):
    mask = bytearray(w * h * 3)
    for i in range(w * h):
        if rgba[i * 4 + 3]:
            mask[i * 3:i * 3 + 3] = b'\xff\xff\xff'
    return rgba_to_png(w + 2 * pad, h + 2 * pad, pad_edge(w, h, bytes(mask), 3, pad))


def _load_output(path, w, h, pad, scale):
    if not path.is_file():
        raise UpscaleError('upscaler produced no output %s' % path.name)
    ow, oh, rgba = read_png(path)
    want = ((w + 2 * pad) * scale, (h + 2 * pad) * scale)
    if (ow, oh) != want:
        raise UpscaleError('%s: output is %dx%d, expected %dx%d' % (path.name, ow, oh, want[0], want[1]))
    c = pad * scale
    return crop(ow, oh, rgba, 4, c, c, w * scale, h * scale)


def run(out, model, exe=DEFAULT_EXE, models_dir=None, scale=4, pad=16, only=None, mask_shas=()):
    out = Path(out)
    exe = Path(exe)
    models_dir = Path(models_dir) if models_dir else exe.parent / 'models'
    if not exe.is_file():
        raise UpscaleError('upscaler exe not found: %s' % exe)
    param, binf = models_dir / (model + '.param'), models_dir / (model + '.bin')
    for f in (param, binf):
        if not f.is_file():
            raise UpscaleError('model file missing: %s' % f)
    shas = sorted(p.stem for p in (out / ORIGINAL).glob('*.png'))
    if only:
        missing = [s for s in only if s not in shas]
        if missing:
            raise UpscaleError('unknown sha(s) not in src: %s' % ', '.join(missing))
        shas = sorted(only)
    if not shas:
        raise UpscaleError('no source textures (run collect first)')
    mask_shas = set(mask_shas)
    mdir = model_dir(out, model)
    meta = {'model': model, 'scale': scale, 'pad': pad, 'exe': str(exe.resolve()), 'exe_sha256': sha256_file(exe),
            'model_param_sha256': sha256_file(param), 'model_bin_sha256': sha256_file(binf),
            'args': ['-n', model, '-s', str(scale), '-f', 'png', '-m', str(models_dir.resolve())]}
    items = {}
    mpath = mdir / 'manifest.json'
    if mpath.exists():
        old = json.loads(mpath.read_text(encoding='utf-8'))
        if all(old.get(k) == v for k, v in meta.items()):
            items = {s: it for s, it in old['items'].items()
                     if (mdir / (s + '.png')).is_file() and sha256_file(mdir / (s + '.png')) == it['out_sha256']}
    todo = []
    for s in shas:
        it = items.get(s)
        if not it or it['mask_mode'] != (s in mask_shas):
            items.pop(s, None)
            todo.append(s)
    results = {}
    if todo:
        (out / '.tmp').mkdir(parents=True, exist_ok=True)
        tmp = Path(tempfile.mkdtemp(dir=out / '.tmp'))
        try:
            din, dout = tmp / 'in', tmp / 'out'
            din.mkdir()
            dout.mkdir()
            dims = {}
            for s in todo:
                w, h, rgba = read_png(out / ORIGINAL / (s + '.png'))
                dims[s] = (w, h, rgba)
                (din / (s + '.png')).write_bytes(prepare_input(w, h, rgba, pad))
                if s in mask_shas:
                    (din / (s + '__mask.png')).write_bytes(prepare_mask(w, h, rgba, pad))
            cmd = _exe_cmd(exe) + ['-i', str(din), '-o', str(dout)] + meta['args']
            try:
                r = subprocess.run(cmd, capture_output=True, text=True)
            except OSError as e:
                raise UpscaleError('could not run upscaler: %s' % e)
            if r.returncode != 0:
                raise UpscaleError('upscaler exited %d: %s' % (r.returncode, (r.stderr or r.stdout).strip()[-400:]))
            for s in todo:
                w, h, rgba = dims[s]
                big = _load_output(dout / (s + '.png'), w, h, pad, scale)
                alpha = nn_up(w, h, rgba[3::4], 1, scale)
                if s in mask_shas:
                    mk = _load_output(dout / (s + '__mask.png'), w, h, pad, scale)
                    alpha = bytes(255 if (299 * mk[i] + 587 * mk[i + 1] + 114 * mk[i + 2]) >= 128000 else 0
                                  for i in range(0, len(mk), 4))
                px = bytearray(big)
                px[3::4] = alpha
                results[s] = (w, h, vt.png(w * scale, h * scale, bytes(px)))
            stage = tmp / 'stage'
            stage.mkdir()
            for s, (w, h, data) in results.items():
                (stage / (s + '.png')).write_bytes(data)
        except BaseException:
            shutil.rmtree(tmp, ignore_errors=True)
            _rmdir_if_empty(out / '.tmp')
            raise
        mdir.mkdir(parents=True, exist_ok=True)
        for s, (w, h, data) in results.items():
            shutil.move(str(stage / (s + '.png')), str(mdir / (s + '.png')))
            items[s] = {'out_sha256': hashlib.sha256(data).hexdigest(), 'mask_mode': s in mask_shas, 'w': w, 'h': h}
        shutil.rmtree(tmp, ignore_errors=True)
        _rmdir_if_empty(out / '.tmp')
    mdir.mkdir(parents=True, exist_ok=True)
    manifest = dict(meta)
    manifest['items'] = {s: items[s] for s in sorted(items)}
    write_json(mpath, manifest)
    return {'done': len(results), 'skipped': len(shas) - len(results), 'manifest': manifest}


def _rmdir_if_empty(p):
    try:
        p.rmdir()
    except OSError:
        pass


# ---------------------------------------------------------------- apply

def apply(out, model, rip_dirs):
    out = Path(out)
    plans = []
    for rd in map(Path, rip_dirs):
        mtl = rd / 'scene.mtl'
        if not mtl.is_file():
            raise UpscaleError('no scene.mtl in %s' % rd)
        text = mtl.read_bytes().decode('utf-8')
        names = sorted({m.group(3) for m in MAP_RE.finditer(text)})
        copies, missing = [], []
        for n in names:
            tex = rd / n
            if not tex.is_file():
                missing.append('%s: source texture %s' % (rd.name, n))
                continue
            hd = model_dir(out, model) / (sha256_file(tex) + '.png')
            if hd.is_file():
                copies.append((hd, n))
            else:
                missing.append('%s: %s (expected %s)' % (rd.name, n, hd.name))
        plans.append((rd, text, copies, missing))
    allmissing = [m for p in plans for m in p[3]]
    if allmissing:
        raise UpscaleError('missing HD textures, nothing written:\n  ' + '\n  '.join(allmissing))
    total = 0
    for rd, text, copies, _ in plans:
        (rd / 'hd').mkdir(exist_ok=True)
        for hd, n in copies:
            shutil.copyfile(hd, rd / 'hd' / n)
        new = MAP_RE.sub(lambda m: m.group(1) + m.group(2) + 'hd/' + m.group(3), text)
        (rd / 'scene_hd.mtl').write_bytes(new.encode('utf-8'))
        obj = rd / 'scene.obj'
        if obj.is_file():
            text_obj, n = MTLLIB_RE.subn(r'\1scene_hd.mtl', obj.read_bytes().decode('utf-8'))
            if n != 1:
                raise UpscaleError('%s: expected one "mtllib scene.mtl" line, found %d' % (obj, n))
            (rd / 'scene_hd.obj').write_bytes(text_obj.encode('utf-8'))
        total += len(copies)
    return total


# ---------------------------------------------------------------- font

def font(vram, tpage_x, tpage_y, depth, clut, rect, out):
    rgba, _ = vt.decode(Path(vram).read_bytes(), tpage_x, tpage_y, depth,
                        clut[0] if depth != 16 else None, clut[1] if depth != 16 else None)
    x, y, w, h = rect
    if x < 0 or y < 0 or w <= 0 or h <= 0 or x + w > 256 or y + h > 256:
        raise UpscaleError('rect must lie within the 256x256 page')
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    Path(out).write_bytes(vt.png(w, h, crop(256, 256, rgba, 4, x, y, w, h)))


# ---------------------------------------------------------------- compare

def _uri(w, h, rgba):
    return 'data:image/png;base64,' + base64.b64encode(vt.png(w, h, rgba)).decode('ascii')


def compare(out, models, shas, html_path, crop_rect=None, scale=4):
    out = Path(out)
    manifests = {}
    for m in models:
        mp = model_dir(out, m) / 'manifest.json'
        if mp.exists():
            manifests[m] = json.loads(mp.read_text(encoding='utf-8'))
    if models and models[0] in manifests:
        scale = manifests[models[0]]['scale']
    rows = []
    for sha in shas:
        sp = out / ORIGINAL / (sha + '.png')
        if not sp.is_file():
            raise UpscaleError('no source for sha %s' % sha)
        w, h, rgba = read_png(sp)
        cells = []
        if crop_rect:
            x, y, cw, chh = crop_rect
            pix = crop(w, h, rgba, 4, x, y, cw, chh)
            cw0, ch0 = cw, chh
        else:
            pix, cw0, ch0 = rgba, w, h
        cells.append(('original (nearest x%d)' % scale,
                      _uri(cw0 * scale, ch0 * scale, nn_up(cw0, ch0, pix, 4, scale)), True))
        for m in models:
            mp = model_dir(out, m) / (sha + '.png')
            if not mp.is_file():
                cells.append((m, None, False))
                continue
            ow, oh, orgba = read_png(mp)
            s = ow // w
            if crop_rect:
                orgba = crop(ow, oh, orgba, 4, x * s, y * s, cw * s, chh * s)
                ow, oh = cw * s, chh * s
            cells.append((m, _uri(ow, oh, orgba), False))
        figs = ''.join(
            '<figure><figcaption>%s</figcaption>%s</figure>' % (
                html.escape(label), '<img%s src="%s">' % (' class="px"' if px else '', uri) if uri
                else '<div class="missing">missing</div>') for label, uri, px in cells)
        rows.append('<section><h2>%s</h2><div class="row">%s</div></section>' % (html.escape(sha[:16]), figs))
    doc = ('<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">'
           '<title>Upscale comparison</title><style>'
           ':root{--bg:#fff;--fg:#222;--chk:#ccc}'
           '@media(prefers-color-scheme:dark){:root{--bg:#181818;--fg:#ddd;--chk:#333}}'
           'body{background:var(--bg);color:var(--fg);font:14px system-ui,sans-serif;margin:16px}'
           '.row{display:flex;flex-wrap:wrap;gap:16px;align-items:flex-start}'
           'figure{margin:0}figcaption{margin-bottom:4px;font-weight:600}'
           'img{display:block;background:repeating-conic-gradient(var(--chk) 0 25%%,transparent 0 50%%) 0 0/16px 16px}'
           'img.px{image-rendering:pixelated}.missing{padding:8px;border:1px dashed var(--fg)}'
           '</style></head><body><h1>Upscale comparison</h1>%s</body></html>\n' % ''.join(rows))
    Path(html_path).parent.mkdir(parents=True, exist_ok=True)
    Path(html_path).write_text(doc, encoding='utf-8')
