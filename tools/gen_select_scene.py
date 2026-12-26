#!/usr/bin/env python3
"""Makes scenes/select, the scene behind character select and creation (docs/graphics.md "Character select scene").

A flagstone terrace on a mountain ledge at dusk, looking over a gorge at Hailstone Keep. The geometry is made here; the
surfaces are Poly Haven's (polyhaven.com, CC0), graded and block compressed.

  tools/gen_select_scene.py --materials DIR [--out scenes/select] [--fetch]

DIR holds the photos as <asset>_<map>_1k.jpg; --fetch downloads the missing ones. Needs numpy and Pillow (11.2 or later,
for DDS). The same inputs give the same files.

World frame: Z up, the character at 0, 0, 0 facing +X, the camera on +X looking along -X, so +Y is the picture's right.
"""

import argparse
import io
import json
import math
import struct
import sys
import urllib.request
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

PHOTOS = {  # asset: (side in pixels, saturation, brightness multipliers, with a normal map)
    'rock_wall_08': ('masonry', 1024, 0.35, (1.55, 1.52, 1.62), True),
    'stone_tiles_02': ('flags', 1024, 0.6, (0.80, 0.80, 0.86), True),
    'roof_slates_02': ('slates', 512, 0.25, (0.36, 0.39, 0.50), False),
    'snow_02': ('snow', 512, 0.5, (1.12, 1.14, 1.20), False),
    'rock_face': ('rock', 1024, 0.12, (1.0, 1.0, 1.12), False),
    'pine_bark': ('bark', 256, 0.4, (0.75, 0.75, 0.80), False),
}


# ---- Textures ----

def dds(levels, fourcc):
    """A DDS file of the images `levels` (a whole mip chain), each compressed by Pillow."""
    data = b''
    for im in levels:
        w, h = im.size
        pad = Image.new(im.mode, (max(4, w), max(4, h)))
        for y in range(0, pad.size[1], h):
            for x in range(0, pad.size[0], w):
                pad.paste(im, (x, y))
        buf = io.BytesIO()
        pad.save(buf, 'DDS', pixel_format=fourcc)
        raw = buf.getvalue()
        header = 128 + (20 if raw[84:88] == b'DX10' else 0)
        size = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * (8 if fourcc == 'DXT1' else 16)
        data += raw[header:header + size]
    w, h = levels[0].size
    code = {'DXT1': b'DXT1', 'DXT5': b'DXT5'}[fourcc]
    top = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * (8 if fourcc == 'DXT1' else 16)
    head = struct.pack('<4s7I44x2I4s5I5I', b'DDS ', 124, 0xA1007, h, w, top, 0, len(levels), 32, 4, code, 0, 0, 0, 0, 0,
                       0x401008, 0, 0, 0, 0)
    return head + data


def mips(im):
    out = [im]
    while out[-1].size != (1, 1):
        w, h = out[-1].size
        out.append(im.resize((max(1, w // 2), max(1, h // 2)), Image.Resampling.BOX, reducing_gap=None))
    return out


def cutout_mips(im, reference=0.5):
    """Mips whose alpha keeps the first level's cover at the alpha test, so distant needles do not thin out."""
    a0 = np.asarray(im)[..., 3] / 255.0
    cover = (a0 >= reference).mean()
    out = []
    for level in mips(im):
        a = np.asarray(level).astype(np.float64).copy()
        alpha = a[..., 3] / 255.0
        cut = np.quantile(alpha, 1.0 - cover) if alpha.size > 4 else reference
        a[..., 3] = np.clip(alpha * reference / max(cut, 0.05), 0, 1) * 255.0
        out.append(Image.fromarray(a.round().astype(np.uint8), 'RGBA'))
    return out


def photo(materials, asset, kind, fetch):
    path = materials / f'{asset}_{kind}_1k.jpg'
    if not path.exists() and fetch:
        url = f'https://dl.polyhaven.org/file/ph-assets/Textures/jpg/1k/{asset}/{path.name}'
        request = urllib.request.Request(url, headers={'User-Agent': 'Hailstone-gen-select-scene'})
        with urllib.request.urlopen(request, timeout=60) as r:
            path.write_bytes(r.read())
    if not path.exists():
        sys.exit(f'{path} is missing (--fetch downloads it)')
    return Image.open(path).convert('RGB')


def graded(im, size, saturation, gain):
    a = np.asarray(im.resize((size, size), Image.Resampling.LANCZOS)).astype(np.float64)
    grey = (a @ [0.2126, 0.7152, 0.0722])[..., None]
    a = (grey + (a - grey) * saturation) * np.array(gain)
    return Image.fromarray(np.clip(a, 0, 255).round().astype(np.uint8), 'RGB')


def window_texture():
    """A lit, leaded window in a pointed arch: warm, brighter low down where the lamps are."""
    w, h, s = 128, 256, 4
    mask = Image.new('L', (w * s, h * s), 0)
    d = ImageDraw.Draw(mask)
    m = 8 * s
    r = (w * s - 2 * m)
    d.rectangle((m, int(r * 0.87) + m, w * s - m, h * s - m), fill=255)
    left, right = Image.new('L', mask.size, 0), Image.new('L', mask.size, 0)
    top = int(r * 0.87) + m
    ImageDraw.Draw(left).ellipse((m, top - r, m + 2 * r, top + r), fill=255)
    ImageDraw.Draw(right).ellipse((w * s - m - 2 * r, top - r, w * s - m, top + r), fill=255)
    arch = np.minimum(np.asarray(left), np.asarray(right)).copy()
    arch[top + 1:] = 0
    mask = Image.fromarray(np.maximum(np.asarray(mask), arch))
    d = ImageDraw.Draw(mask)
    d.rectangle((w * s // 2 - 3 * s, 0, w * s // 2 + 3 * s, h * s), fill=0)
    for y in range(m + 40 * s, h * s, 38 * s):
        d.rectangle((0, y, w * s, y + 4 * s), fill=0)
    cover = np.asarray(mask.resize((w, h), Image.Resampling.LANCZOS)) / 255.0
    y = np.linspace(0, 1, h)[:, None]
    x = np.linspace(-1, 1, w)[None, :]
    glow = (0.55 + 0.45 * y) * (1.0 - 0.35 * x * x)
    rgb = np.stack([glow * 1.0, glow * 0.62 * (0.85 + 0.15 * y), glow * 0.24], -1) * cover[..., None]
    a = np.concatenate([rgb, cover[..., None]], -1)
    return Image.fromarray((np.clip(a, 0, 1) * 255).round().astype(np.uint8), 'RGBA')


def flame_texture():
    n = 128
    y, x = np.mgrid[0:n, 0:n] / (n - 1.0)
    up = 1.0 - y
    half = 0.36 * np.sqrt(np.clip(up * 6, 0, 1)) * (1 - up) ** 0.75 + 1e-4
    centre = 0.5 + 0.05 * np.sin(up * 7)
    body = np.clip(1.0 - ((x - centre) / half) ** 2, 0, 1) * (up < 0.98)
    rgb = np.stack([body ** 0.6, body ** 1.3 * 0.72, body ** 3 * 0.35], -1)
    return Image.fromarray((np.clip(rgb, 0, 1) * 255).round().astype(np.uint8), 'RGB')


def fall_texture(rng):
    """Streaked falling water, tiling both ways: white threads whose alpha is their thickness."""
    n = 256
    fx = np.fft.fftfreq(n)[None, :] * n
    fy = np.fft.fftfreq(n)[:, None] * n
    spectrum = np.exp(-(fx / 40.0) ** 2 - (fy / 3.0) ** 2) * (np.abs(fx) > 1)
    noise = np.fft.ifft2(np.fft.fft2(rng.standard_normal((n, n))) * spectrum).real
    noise = (noise - noise.mean()) / noise.std()
    a = np.clip(0.62 + 0.30 * noise, 0.12, 1)
    v = np.clip(0.70 + 0.18 * noise, 0, 1)
    rgb = np.stack([v * 0.88, v * 0.95, v], -1)
    return Image.fromarray((np.concatenate([rgb, a[..., None]], -1) * 255).round().astype(np.uint8), 'RGBA')


def needles_texture(rng):
    """A spruce branch seen from above, stem from the left edge's middle, with snow lying along it."""
    n, s = 512, 2
    im = Image.new('RGBA', (n * s, n * s), (34, 48, 40, 0))
    d = ImageDraw.Draw(im)

    def twig(x, y, angle, length, depth):
        steps = max(3, int(length / 7))
        for i in range(steps):
            t = i / steps
            px, py = x + math.cos(angle) * length * t, y + math.sin(angle) * length * t
            if depth and i > 1 and i % 3 == 0:
                for side in (-1, 1):
                    twig(px, py, angle + side * rng.uniform(0.65, 0.95), length * (1 - t) * rng.uniform(0.42, 0.58),
                         depth - 1)
            for side in (-1, 1):
                for _ in range(2):
                    a = angle + side * rng.uniform(0.5, 1.0)
                    reach = rng.uniform(20, 34)
                    snow = rng.random() < 0.30
                    k = rng.uniform(0.7, 1.25)
                    c = (int(150 * k), int(162 * k), int(182 * k)) if snow else (int(30 * k), int(50 * k), int(40 * k))
                    d.line((px, py, px + math.cos(a) * reach, py + math.sin(a) * reach),
                           fill=tuple(min(255, v) for v in c) + (255,), width=4)
        d.line((x, y, x + math.cos(angle) * length, y + math.sin(angle) * length), fill=(52, 42, 36, 255), width=6)

    twig(4, n * s / 2, 0.0, n * s * 0.95, 2)
    rgba = np.asarray(im.resize((n, n), Image.Resampling.LANCZOS)).astype(np.float64)
    # The colour spreads under the clear texels, so the smaller mips' edges stay green.
    a = rgba[..., 3:] / 255.0
    pre = Image.fromarray((rgba[..., :3] * a).round().astype(np.uint8), 'RGB').filter(ImageFilter.GaussianBlur(12))
    weight = np.asarray(Image.fromarray((a[..., 0] * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(12))) / 255.0
    spread = np.asarray(pre) / np.maximum(weight, 0.02)[..., None]
    rgba[..., :3] = rgba[..., :3] * a + np.clip(spread, 0, 255) * (1 - a)
    return Image.fromarray(np.clip(rgba, 0, 255).round().astype(np.uint8), 'RGBA')


# ---- Geometry ----

class Mesh:
    """Triangles by material; counter-clockwise from the front in the world frame."""

    def __init__(self):
        self.parts = {}

    def add(self, material, pos, normal, uv, index, uv2=None):
        pos = np.asarray(pos, float).reshape(-1, 3)
        part = self.parts.setdefault(material, [[], [], [], [], [], 0])
        part[0].append(pos)
        part[1].append(np.broadcast_to(np.asarray(normal, float), pos.shape))
        part[2].append(np.asarray(uv, float).reshape(-1, 2))
        part[3].append(np.zeros((len(pos), 2)) if uv2 is None else np.asarray(uv2, float))
        part[4].append(np.asarray(index).reshape(-1) + part[5])
        part[5] += len(pos)

    def face(self, material, corners, scale, uv=None):
        """A flat convex polygon; its texture laid along its level and its upward direction, `scale` units a repeat."""
        c = np.asarray(corners, float)
        n = np.cross(c[1] - c[0], c[2] - c[0])
        n /= np.linalg.norm(n)
        if uv is None:
            u = np.cross((0, 0, 1), n) if abs(n[2]) < 0.95 else np.array((0.0, 1.0, 0.0))
            u /= np.linalg.norm(u)
            v = np.cross(n, u)
            uv = np.stack([c @ u, -(c @ v)], -1) / scale
        self.add(material, c, n, uv, [k for i in range(1, len(c) - 1) for k in (0, i, i + 1)])

    def box(self, material, lo, hi, scale, bottom=False, top=None):
        (a, b, c), (d, e, f) = lo, hi
        self.face(material, [(d, b, c), (d, e, c), (d, e, f), (d, b, f)], scale)
        self.face(material, [(a, e, c), (a, b, c), (a, b, f), (a, e, f)], scale)
        self.face(material, [(d, e, c), (a, e, c), (a, e, f), (d, e, f)], scale)
        self.face(material, [(a, b, c), (d, b, c), (d, b, f), (a, b, f)], scale)
        self.face(top or material, [(a, b, f), (d, b, f), (d, e, f), (a, e, f)], scale)
        if bottom:
            self.face(material, [(a, e, c), (d, e, c), (d, b, c), (a, b, c)], scale)

    def drum(self, material, centre, r0, r1, z0, z1, scale, sides=32, cap=None):
        """A cylinder or cone frustum with smooth sides."""
        t = np.linspace(0, 2 * math.pi, sides + 1)
        out = np.stack([np.cos(t), np.sin(t), np.zeros_like(t)], -1)
        c = np.array((centre[0], centre[1], 0.0))
        pos = np.concatenate([c + out * r0 + (0, 0, z0), c + out * r1 + (0, 0, z1)])
        slope = (r0 - r1) / max(abs(z1 - z0), 1e-6)
        n = out + (0, 0, slope)
        n /= np.linalg.norm(n, axis=1, keepdims=True)
        round_repeats = max(1, round(2 * math.pi * max(r0, r1) / scale))
        u = t / (2 * math.pi) * round_repeats
        v0, v1 = -z0 / scale, -(z0 + math.hypot(z1 - z0, r1 - r0)) / scale
        uv = np.concatenate([np.stack([u, np.full_like(u, v0)], -1), np.stack([u, np.full_like(u, v1)], -1)])
        k = sides + 1
        index = [q for i in range(sides) for q in (i, i + 1, i + 1 + k, i, i + 1 + k, i + k)]
        self.add(material, pos, np.concatenate([n, n]), uv, index)
        if cap:
            ring = c + out[:-1] * r1 + (0, 0, z1)
            self.face(cap, ring, scale)

    def gable(self, wall, roof, lo, hi, rise, along, scale, over=1.2):
        """A pitched roof on the box lo..hi's top: its ridge along x (along=0) or y (1), gable walls at its ends."""
        (a, b, _), (d, e, z) = lo, hi
        if along == 0:
            m, top = (b + e) / 2, z + rise
            self.face(wall, [(d, b, z), (d, e, z), (d, m, top)], scale)
            self.face(wall, [(a, e, z), (a, b, z), (a, m, top)], scale)
            drop = rise * over / ((e - b) / 2)
            a, d = a - over, d + over
            self.face(roof, [(d, e + over, z - drop), (a, e + over, z - drop), (a, m, top), (d, m, top)], scale)
            self.face(roof, [(a, b - over, z - drop), (d, b - over, z - drop), (d, m, top), (a, m, top)], scale)
            for s in (-1, 1):  # the verge's edge, seen from the front
                y = b - over if s < 0 else e + over
                p = [(d, y, z - drop), (d, m, top), (d, m, top + 0.9), (d, y, z - drop + 0.9)]
                self.face(roof, p if s > 0 else p[::-1], scale)
        else:
            m, top = (a + d) / 2, z + rise
            self.face(wall, [(d, e, z), (a, e, z), (m, e, top)], scale)
            self.face(wall, [(a, b, z), (d, b, z), (m, b, top)], scale)
            drop = rise * over / ((d - a) / 2)
            b, e = b - over, e + over
            self.face(roof, [(d + over, b, z - drop), (d + over, e, z - drop), (m, e, top), (m, b, top)], scale)
            self.face(roof, [(a - over, e, z - drop), (a - over, b, z - drop), (m, b, top), (m, e, top)], scale)

    def crenels(self, material, lo, hi, scale, merlon=2.2, height=2.4, thick=1.2):
        """Merlons round the top of the box lo..hi."""
        (a, b, _), (d, e, z) = lo, hi
        for (p, q, fixed, axis) in ((b, e, d - thick, 1), (b, e, a, 1), (a, d, b, 0), (a, d, e - thick, 0)):
            count = max(2, int((q - p) / (merlon * 1.8)))
            step = (q - p - merlon) / (count - 1)
            for i in range(count):
                s = p + i * step
                if axis == 1:
                    self.box(material, (fixed, s, z), (fixed + thick, s + merlon, z + height), scale)
                else:
                    self.box(material, (s, fixed, z), (s + merlon, fixed + thick, z + height), scale)

    def window(self, x, y, z, w, h):
        """A lit window on a wall facing +X: a stone surround and the glow just before the wall."""
        t = max(0.35, w * 0.12)
        for lo, hi in (((x - 0.2, y - w / 2 - t, z - t), (x + 0.5, y - w / 2, z + h * 0.62)),
                       ((x - 0.2, y + w / 2, z - t), (x + 0.5, y + w / 2 + t, z + h * 0.62)),
                       ((x - 0.2, y - w / 2 - 2 * t, z - 2 * t), (x + 0.8, y + w / 2 + 2 * t, z - t))):
            self.box('masonry', lo, hi, 14)
        c = [(x + 0.15, y - w / 2, z), (x + 0.15, y + w / 2, z), (x + 0.15, y + w / 2, z + h), (x + 0.15, y - w / 2, z + h)]
        self.face('window', c, 1, uv=np.array([(0, 1), (1, 1), (1, 0), (0, 0)]))

    def side_window(self, x, y, z, w, h):
        """The same on a wall facing -Y, without the surround."""
        c = [(x - w / 2, y - 0.15, z), (x + w / 2, y - 0.15, z), (x + w / 2, y - 0.15, z + h), (x - w / 2, y - 0.15, z + h)]
        self.face('window', c, 1, uv=np.array([(0, 1), (1, 1), (1, 0), (0, 0)]))


TEXTURE = {'paving': 'flags.dds', 'window': 'window.dds', 'fall': 'fall.dds', 'terrain': 'rock.dds', 'needles': 'needles.dds'}


def write_glb(path, mesh):
    """One glTF primitive a material, its normals in bytes and the weights of the second UV set in bytes too."""
    blob, views, accessors, prims, materials = b'', [], [], [], []

    def put(data, target, **accessor):
        nonlocal blob
        views.append({'buffer': 0, 'byteOffset': len(blob), 'byteLength': len(data), 'target': target})
        if accessor.pop('stride', None):
            views[-1]['byteStride'] = 4
        blob += data + b'\0' * (-len(data) % 4)
        accessors.append({'bufferView': len(views) - 1, **accessor})
        return len(accessors) - 1

    for name, (pos, normal, uv, uv2, index, _) in sorted(mesh.parts.items()):
        p, n, t, t2, k = (np.concatenate(v) for v in (pos, normal, uv, uv2, index))
        p = np.stack([p[:, 0], p[:, 2], -p[:, 1]], -1).astype('<f4')
        n = np.stack([n[:, 0], n[:, 2], -n[:, 1]], -1)
        n = np.concatenate([np.clip(np.round(n * 127), -127, 127), np.zeros((len(n), 1))], 1).astype('i1')
        count = len(p)
        attributes = {
            'POSITION': put(p.tobytes(), 34962, componentType=5126, count=count, type='VEC3',
                            min=[float(v) for v in p.min(0)], max=[float(v) for v in p.max(0)]),
            'NORMAL': put(n.tobytes(), 34962, componentType=5120, normalized=True, count=count, type='VEC3', stride=4),
            'TEXCOORD_0': put(t.astype('<f4').tobytes(), 34962, componentType=5126, count=count, type='VEC2')}
        if t2.any():
            w = np.concatenate([np.round(t2 * 255), np.zeros((count, 2))], 1).astype('u1')
            attributes['TEXCOORD_1'] = put(w.tobytes(), 34962, componentType=5121, normalized=True, count=count,
                                           type='VEC2', stride=4)
        small = count < 65536
        prims.append({'attributes': attributes, 'material': len(materials),
                      'indices': put(k.astype('<u2' if small else '<u4').tobytes(), 34963,
                                     componentType=5123 if small else 5125, count=len(k), type='SCALAR')})
        m = {'name': name, 'pbrMetallicRoughness': {'baseColorTexture': {'index': len(materials)}, 'metallicFactor': 0}}
        if name == 'needles':
            m.update(alphaMode='MASK', alphaCutoff=0.5, doubleSided=True)
        materials.append(m)
    doc = {'asset': {'version': '2.0', 'generator': 'tools/gen_select_scene.py'}, 'scene': 0,
           'scenes': [{'nodes': [0]}], 'nodes': [{'mesh': 0}], 'meshes': [{'primitives': prims}], 'materials': materials,
           'textures': [{'source': i} for i in range(len(materials))],
           'images': [{'uri': TEXTURE.get(m['name'], m['name'] + '.dds')} for m in materials],
           'accessors': accessors, 'bufferViews': views, 'buffers': [{'byteLength': len(blob)}]}
    text = json.dumps(doc, separators=(',', ':')).encode()
    text += b' ' * (-len(text) % 4)
    path.write_bytes(struct.pack('<4sII', b'glTF', 2, 28 + len(text) + len(blob)) + struct.pack('<I4s', len(text), b'JSON') +
                     text + struct.pack('<I4s', len(blob), b'BIN\0') + blob)
    print(f'{path.name}: {sum(len(np.concatenate(p[4])) for p in mesh.parts.values()) // 3} triangles')


# ---- The land ----

class Noise:
    def __init__(self, seed):
        self.table = np.random.default_rng(seed).random((256, 256))

    def value(self, x, y):
        i, j = np.floor(x).astype(int), np.floor(y).astype(int)
        u, v = x - i, y - j
        u, v = u * u * u * (u * (u * 6 - 15) + 10), v * v * v * (v * (v * 6 - 15) + 10)
        t = self.table
        a, b = t[i & 255, j & 255], t[(i + 1) & 255, j & 255]
        c, d = t[i & 255, (j + 1) & 255], t[(i + 1) & 255, (j + 1) & 255]
        return (a + (b - a) * u) * (1 - v) + (c + (d - c) * u) * v

    def fbm(self, x, y, octaves=5):
        total, amplitude = 0.0, 0.5
        for _ in range(octaves):
            total = total + amplitude * (self.value(x, y) * 2 - 1)
            x, y, amplitude = x * 1.6 + y * 1.2 + 17.3, y * 1.6 - x * 1.2 + 9.1, amplitude * 0.5
        return total

    def ridged(self, x, y, octaves=6):
        total, amplitude, weight = 0.0, 0.5, 1.0
        for _ in range(octaves):
            n = (1 - np.abs(self.value(x, y) * 2 - 1)) ** 2 * weight
            total = total + n * amplitude
            weight = np.clip(n * 1.6, 0, 1)
            x, y, amplitude = x * 1.6 + y * 1.2 + 5.7, y * 1.6 - x * 1.2 + 31.9, amplitude * 0.5
        return total


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


NOISE = Noise(7)
VALLEY = -170.0
# Crags: centre, half sizes along x and y, top, how far their foot spreads.
CRAGS = [(-262, 70, 44, 46, -10, 55), (-243, -52, 17, 17, -14, 45), (-318, -8, 26, 60, -34, 70), (-360, -42, 34, 26, 34, 60),
         (-330, 158, 46, 38, 44, 90)]
# Peaks: x, y, height, spread.
PEAKS = [(-760, 330, 330, 420), (-1150, 20, 300, 480), (-900, -400, 285, 420), (-1650, 420, 470, 700),
         (-1650, -330, 520, 640), (-480, -330, 60, 260), (-430, 330, 130, 240), (300, 700, 330, 450),
         (500, -650, 330, 450), (900, 100, 360, 500), (-300, -760, 300, 330)]


def ledge(x, y):
    """The near ledge's height: level round the terrace, banks at its sides, and its lip over the gorge."""
    z = -1.35 + 0.5 * NOISE.fbm(x * 0.13, y * 0.13, 4)
    z = z + 13 * smooth(17, 40, np.abs(y) + 4 * NOISE.fbm(x * 0.09 + 4, y * 0.09, 3)) * (0.6 + 0.8 * NOISE.ridged(x * 0.05, y * 0.05, 4))
    return z + 9 * smooth(26, 60, x)


def ledge_lip(x, y):
    return -21 + 5 * NOISE.fbm(y * 0.11 + 3, 0 * x + 2.5, 3) - 0.004 * y * y


def land(x, y):
    r = np.hypot(x, y)
    z = VALLEY + 22 * NOISE.fbm(x * 0.012, y * 0.012, 4)
    # The ridges wander: their place is bent by a broader noise.
    bx, by = 60 * NOISE.fbm(x * 0.004, y * 0.004, 3), 60 * NOISE.fbm(x * 0.004 + 50, y * 0.004 + 9, 3)
    rug = NOISE.ridged((x + bx) * 0.0030 + 2.2, (y + by) * 0.0030 + 7.7, 8)
    for px, py, h, s in PEAKS:
        d = np.hypot(x - px, y - py) / s
        z = np.maximum(z, VALLEY + (h - VALLEY) * (1 - smooth(0, 1.5, d)) ** 1.25 * (0.62 + 0.62 * rug))
    z = z + 40 * smooth(500, 1500, r) * (rug - 0.4)
    bump = NOISE.fbm(x * 0.045, y * 0.045, 5)
    crack = NOISE.ridged(x * 0.06 + 11, y * 0.06 + 3, 4)
    for cx, cy, hx, hy, top, foot in CRAGS:
        d = np.hypot(np.maximum(np.abs(x - cx) - hx * 0.75, 0) / 1.0, np.maximum(np.abs(y - cy) - hy * 0.75, 0) / 1.0)
        d = d + 7 * bump - 0.25 * min(hx, hy)
        cliff = top - (top - VALLEY) * smooth(0, foot, d) ** 0.8 + 9 * (crack - 0.45) * smooth(0, 8, d)
        z = np.maximum(z, cliff)
    return z


def terrain_arrays(x, y, z, u, v, snow_line):
    """Vertex normals, UVs and rock and snow weights of a grid (rows of columns)."""
    p = np.stack([x, y, z], -1)
    du, dv = np.gradient(p, axis=1), np.gradient(p, axis=0)
    n = np.cross(du, dv)
    n /= np.maximum(np.linalg.norm(n, axis=-1, keepdims=True), 1e-9)
    if n[..., 2].mean() < 0:
        n = -n
    patch = NOISE.fbm(x * 0.05 + 40, y * 0.05, 4) * 0.22 + NOISE.fbm(x * 0.4, y * 0.4 + 60, 3) * 0.10
    fine = NOISE.fbm(u * 5, v * 5 + 80, 3) * 0.22
    snow = smooth(0.54, 0.68, n[..., 2] + patch + fine + snow_line)
    return p, n, np.stack([u, v], -1), np.stack([1 - snow, snow], -1)


def grid_index(rows, columns, p, n):
    i = np.arange(rows * columns).reshape(rows, columns)
    a, b, c, d = i[:-1, :-1], i[:-1, 1:], i[1:, 1:], i[1:, :-1]
    index = np.stack([a, b, c, a, c, d], -1).reshape(-1, 3)
    q = p.reshape(-1, 3)[index[0]]
    if np.cross(q[1] - q[0], q[2] - q[0]) @ n.reshape(-1, 3)[index[0, 0]] < 0:
        index = index[:, ::-1]
    return index


def add_land(mesh):
    front = np.radians(np.arange(-40, 40.01, 0.36))
    back = np.radians(np.arange(43, 318, 4.2))
    angles = np.concatenate([front, back, [front[0] + 2 * math.pi]])
    radii = np.concatenate([np.arange(24, 190, 7), np.arange(190, 350, 2.6), 350 * 1.022 ** np.arange(0, 82)])
    a, r = np.meshgrid(angles, radii)
    x, y = -r * np.cos(a), r * np.sin(a)
    z = land(x, y)
    # Under the ledge the land keeps out of the way; the ledge has its own finer grid.
    z = np.where(r < 110, np.minimum(z, VALLEY + 10), z)
    high = np.clip((z - 60) / 700, 0, 0.18)
    # Texture along the slope itself, as wide as it is high, so that cliffs do not streak.
    step = np.hypot(np.diff(r, axis=0), np.diff(z, axis=0)) / (26 * np.maximum(r[1:], 250) / 250)
    v = np.concatenate([np.zeros((1, len(angles))), -np.cumsum(step, axis=0)])
    p, n, uv, w = terrain_arrays(x, y, z, a * 250 / 26, v, high)
    mesh.add('terrain', p, n.reshape(-1, 3), uv, grid_index(*x.shape, p, n), w.reshape(-1, 2))


def add_ledge(mesh):
    ys = np.concatenate([np.linspace(-95, -30, 34), np.linspace(-29, 29, 74), np.linspace(30, 95, 34)])
    # s runs from behind the camera to the lip, then down the cliff.
    s = np.concatenate([np.linspace(60, 20, 18), np.linspace(18.8, 0, 26), np.linspace(-0.7, -5, 7)])
    y, t = np.meshgrid(ys, s)
    lip = ledge_lip(0 * y, y)
    span = np.clip(t, 0, None) / 60.0
    x = np.where(t >= 0, lip + span ** 1.15 * (62 - lip), lip)
    down = np.clip(-t, 0, None)
    z = ledge(x, y)
    fall = down ** 2.0 * 6
    rough = NOISE.fbm(y * 0.12, fall * 0.06 + 20, 4)
    x = x + np.where(down > 0, -down * 1.6 + 5 * rough * smooth(0, 2, down), 0)
    z = z - fall - 1.4 * smooth(3.5, 0, t)
    p, n, uv, w = terrain_arrays(x, y, z, y / 13, (x - z) / 13, 0.12)
    mesh.add('terrain', p, n.reshape(-1, 3), uv, grid_index(*x.shape, p, n), w.reshape(-1, 2))


def add_rock(mesh, rng, centre, size):
    """A boulder: a sphere pushed in and out by noise, snow on its top."""
    rows, columns = 13, 21
    a, b = np.meshgrid(np.linspace(0, 2 * math.pi, columns), np.linspace(0, math.pi, rows))
    d = np.stack([np.sin(b) * np.cos(a), np.sin(b) * np.sin(a), np.cos(b)], -1)
    o = rng.uniform(0, 50, 2)
    bump = NOISE.fbm(d[..., 0] * 1.7 + d[..., 2] + o[0], d[..., 1] * 1.7 - d[..., 2] + o[1], 4)
    p = d * (1 + 0.65 * bump)[..., None] * np.asarray(size) + np.asarray(centre)
    x, y, z = p[..., 0], p[..., 1], p[..., 2]
    p, n, uv, w = terrain_arrays(x, y, z, a * 0.35, -b * 0.35, 0.0)
    if ((p - np.asarray(centre)) * n).sum() < 0:
        n = -n
    snow = smooth(0.45, 0.75, n[..., 2] + 0.3 * bump)
    # grid_index looks at the first triangle, which at a pole is empty: this looks at one on the equator.
    mid = 6 * columns + 3
    index = grid_index(rows, columns, p, n)
    q = p.reshape(-1, 3)[index[2 * (6 * (columns - 1) + 3)]]
    if np.cross(q[1] - q[0], q[2] - q[0]) @ n.reshape(-1, 3)[mid] < 0:
        index = index[:, ::-1]
    mesh.add('terrain', p, n.reshape(-1, 3), uv, index, np.stack([1 - snow, snow], -1).reshape(-1, 2))


# ---- What is built on it ----

def snow_cap(mesh, ring, z, depth):
    """Snow lying on a flat top: `ring` counter-clockwise from above; a little out over the edge, rounded off."""
    ring = np.asarray(ring, float)
    centre = ring.mean(0)
    rings = [np.column_stack([centre + (ring - centre) * k, np.full(len(ring), z + h * depth)])
             for k, h in ((1.03, -0.15), (1.02, 0.55), (0.86, 1.0))]
    n = len(ring)
    out = np.column_stack([(ring - centre) / np.linalg.norm(ring - centre, axis=1, keepdims=True), np.zeros(n)])
    pos = np.concatenate(rings)
    normal = np.concatenate([out + (0, 0, 0.2), out * 0.8 + (0, 0, 0.7), out * 0.15 + (0, 0, 1)])
    normal /= np.linalg.norm(normal, axis=1, keepdims=True)
    index = [q for k in (0, n) for i in range(n)
             for q in (k + i, k + (i + 1) % n, k + n + (i + 1) % n, k + i, k + n + (i + 1) % n, k + n + i)]
    index += [q for i in range(1, n - 1) for q in (2 * n, 2 * n + i, 2 * n + i + 1)]
    mesh.add('snow', pos, normal, pos[:, :2] / 6, index)


def add_terrace(mesh, rng):
    mesh.drum('masonry', (0, 0), 9.0, 9.0, -0.62, -0.10, 6, 64)
    mesh.drum('flags', (0, 0), 9.0, 8.85, -0.10, 0.0, 10, 64, cap='flags')
    # The original's height rule holds the model a little over the floor: the paving one sees lies over the solid one.
    mesh.drum('paving', (0, 0), 8.85, 8.8, 0.0, 0.1, 10, 64, cap='paving')
    mesh.drum('masonry', (0, 0), 12.2, 12.2, -2.4, -0.72, 6, 72)
    mesh.drum('flags', (0, 0), 12.2, 12.05, -0.72, -0.62, 10, 72, cap='flags')
    # The parapet round its far side, broken in places.
    t = 0.62
    while t < 2 * math.pi - 0.62:
        length = rng.uniform(0.085, 0.115)
        mid = abs(t - math.pi)
        height = 1.7 + 0.25 * rng.random()
        if rng.random() < 0.18:
            height *= rng.uniform(0.35, 0.7)
        if 0.30 < mid < 2.3:
            r0, r1 = 15.0, 16.4
            a, b = t, t + length * 0.97
            ring = [(r0, a), (r0, b), (r1, b), (r1, a)]
            c = [(math.cos(q) * r, math.sin(q) * r) for r, q in ring]
            for i in range(4):
                (x0, y0), (x1, y1) = c[(i + 1) % 4], c[i]
                mesh.face('masonry', [(x0, y0, -2.6), (x1, y1, -2.6), (x1, y1, height - 0.6), (x0, y0, height - 0.6)], 5)
            mesh.face('masonry', [(x, y, height - 0.6) for x, y in c[::-1]], 5)
            snow_cap(mesh, c[::-1], height - 0.6, 0.22)
        t += length
    # Two pillars with fire bowls.
    for side in (-1, 1):
        x, y = -6.4, side * 6.6
        mesh.box('masonry', (x - 1.15, y - 1.15, -0.7), (x + 1.15, y + 1.15, 0.0), 5)
        mesh.box('masonry', (x - 0.8, y - 0.8, 0.0), (x + 0.8, y + 0.8, 3.0), 5)
        mesh.box('masonry', (x - 1.1, y - 1.1, 3.0), (x + 1.1, y + 1.1, 3.4), 5)
        mesh.drum('iron', (x, y), 0.45, 1.0, 3.4, 4.1, 3, 20)
        mesh.drum('iron', (x, y), 1.0, 0.82, 4.1, 4.02, 3, 20, cap='iron')


def add_bridge(mesh, y0, y1, x0, x1, deck, arches):
    """A bridge along y: piers, round arches and a parapet."""
    span = (y1 - y0) / arches
    pier = 3.2
    for i in range(arches):
        a, b = y0 + i * span + pier / 2, y0 + (i + 1) * span - pier / 2
        c, r = (a + b) / 2, (b - a) / 2
        spring = deck - 3 - r
        t = np.linspace(0, math.pi, 17)
        ay, az = c + r * np.cos(t), spring + r * np.sin(t)
        for k in range(16):
            for x, flip in ((x1, False), (x0, True)):
                q = [(x, ay[k + 1], az[k + 1]), (x, ay[k], az[k]), (x, ay[k], deck), (x, ay[k + 1], deck)]
                mesh.face('masonry', q[::-1] if flip else q, 14)
            mesh.face('masonry', [(x1, ay[k], az[k]), (x1, ay[k + 1], az[k + 1]), (x0, ay[k + 1], az[k + 1]), (x0, ay[k], az[k])], 14)
    for i in range(arches + 1):
        y = y0 + i * span
        mesh.box('masonry', (x0, y - pier / 2, VALLEY), (x1, y + pier / 2, deck), 14)
        mesh.box('masonry', (x1, y - pier / 2 + 0.4, VALLEY), (x1 + 1.6, y + pier / 2 - 0.4, deck - 6), 14)
    mesh.box('masonry', (x0 - 0.6, y0 - 1, deck), (x1 + 0.6, y1 + 1, deck + 1), 14, bottom=True, top='flags')
    mesh.crenels('masonry', (x0 - 0.6, y0 - 1, 0), (x1 + 0.6, y1 + 1, deck + 1), 14, height=2.0, thick=0.9)


def add_keep(mesh):
    s = 14  # units a repeat of the masonry
    base = -40
    # The great hall, its gable to the gorge.
    lo, hi = (-268, 34, base), (-226, 62, 20)
    mesh.box('masonry', lo, hi, s)
    mesh.gable('masonry', 'slates', lo, hi, 20, 0, s)
    mesh.window(-226, 48, 4, 9, 22)
    for y in (39.5, 56.5):
        mesh.window(-226, y, 3, 3.6, 12)
    for y in (34.8, 61.2):
        mesh.box('masonry', (-226, y - 1.4, base), (-223.2, y + 1.4, 17), s)
        mesh.drum('slates', (-224.6, y), 2.0, 0.05, 17, 25, s, 4)
    for x in (-233, -241, -249, -257):
        mesh.side_window(x, 34, 3, 3.4, 12)
    # The porch and its lit door.
    lo, hi = (-226, 40, base), (-215, 56, 1)
    mesh.box('masonry', lo, hi, s)
    mesh.gable('masonry', 'slates', lo, hi, 11, 0, s, 0.9)
    mesh.window(-215, 48, -10, 8, 13)
    # The long wing.
    lo, hi = (-262, 62, base), (-234, 110, 13)
    mesh.box('masonry', lo, hi, s)
    mesh.gable('masonry', 'slates', lo, hi, 15, 1, s)
    for i in range(5):
        y = 67 + i * 9.4
        mesh.window(-234, y, -2, 3.8, 10.5)
        mesh.box('masonry', (-234, y + 3.8, base), (-231.6, y + 5.6, 8), s)
    # The great tower, in three stages.
    mesh.box('masonry', (-292, 70, base), (-266, 96, 56), s)
    mesh.box('masonry', (-293, 69, 56), (-265, 97, 58), s, bottom=True)
    mesh.crenels('masonry', (-293, 69, 0), (-265, 97, 58), s, 2.6, 2.8, 1.4)
    mesh.box('masonry', (-288, 74, 58), (-270, 92, 80), s)
    mesh.box('masonry', (-289, 73, 80), (-269, 93, 81.5), s, bottom=True)
    mesh.drum('slates', (-279, 83), 14.6, 0.1, 81.5, 112, s, 4)
    for y in (76.5, 83, 89.5):
        mesh.window(-266, y, 34, 3, 10)
    for y in (79, 87):
        mesh.window(-270, y, 64, 3.2, 11)
        mesh.window(-266, y, 48, 2, 4.5)
    for x in (-284, -274):
        mesh.side_window(x, 70, 34, 3, 10)
    # Corner turrets of the hall's rear and a lesser tower at the far end.
    mesh.drum('masonry', (-266, 32), 5.5, 5.5, base, 36, s, 20)
    mesh.drum('masonry', (-266, 32), 5.5, 6.6, 36, 38, s, 20)
    mesh.drum('slates', (-266, 32), 7.0, 0.05, 38, 56, s, 20)
    mesh.window(-260.4, 32, 26, 2, 6)
    mesh.box('masonry', (-258, 110, base), (-238, 128, 30), s)
    mesh.box('masonry', (-259, 109, 30), (-237, 129, 31.5), s, bottom=True)
    mesh.crenels('masonry', (-259, 109, 0), (-237, 129, 31.5), s)
    for y in (115, 123):
        mesh.window(-238, y, 14, 3, 9)
    # The curtain wall to the bridge, the bridge and the round tower.
    mesh.box('masonry', (-246, 14, base), (-238, 36, 4), s)
    mesh.crenels('masonry', (-246, 14, 0), (-238, 36, 4), s)
    mesh.window(-238, 25, -9, 4.4, 8)
    add_bridge(mesh, -38, 14, -246, -238, -7, 3)
    c = (-243, -52)
    mesh.drum('masonry', c, 15.5, 14.0, -60, -10, s, 40)
    mesh.drum('masonry', c, 14.0, 14.0, -10, 18, s, 40)
    mesh.drum('masonry', c, 14.0, 15.6, 18, 20, s, 40)
    mesh.drum('masonry', c, 15.6, 15.6, 20, 22, s, 40, cap='flags')
    for i in range(20):
        a0, a1 = i * math.pi / 10, (i + 0.55) * math.pi / 10
        q = [(c[0] + math.cos(a) * r, c[1] + math.sin(a) * r) for r, a in ((14.4, a0), (14.4, a1), (15.6, a1), (15.6, a0))]
        for k in range(4):
            (xa, ya), (xb, yb) = q[(k + 1) % 4], q[k]
            mesh.face('masonry', [(xa, ya, 22), (xb, yb, 22), (xb, yb, 24.6), (xa, ya, 24.6)], s)
        mesh.face('masonry', [(x, y, 24.6) for x, y in q[::-1]], s)
    mesh.drum('masonry', c, 8.5, 8.5, 22, 36, s, 32)
    mesh.drum('slates', c, 10.0, 0.05, 36, 54, s, 32)
    for y, z in ((-52, 0), (-58.5, 5), (-45.5, 5)):
        mesh.window(c[0] + math.sqrt(14.05 ** 2 - (y + 52) ** 2) + 0.1, y, z, 2.8, 8.5)
    mesh.window(c[0] + 8.6, -52, 25.5, 2.6, 7)


def add_falls(mesh):
    """The river over the saddle behind the bridge, and a thin fall beside the keep: bowed sheets that spread as they drop."""
    for x, y, top, bottom, w0, w1 in ((-360, -42, 33, -45, 5.0, 8.5), (-330, 146, 43, -20, 2.6, 5)):
        rows, columns = 24, 9
        v, u = np.meshgrid(np.linspace(0, 1, rows), np.linspace(-1, 1, columns), indexing='ij')
        width = w0 + (w1 - w0) * v ** 0.7
        py = y + u * width + 1.2 * np.sin(v * 7 + u * 2)
        pz = top + (bottom - top) * v
        # On the cliff's face: from the gorge in to the first rock as high, never back in under a ledge above.
        steps = np.arange(x + 150, x - 30, -0.5)[:, None, None]
        rock = land(steps + 0 * pz, py + 0 * steps) >= pz - 1
        px = np.where(rock.any(0), steps[rock.argmax(0), 0, 0], x)
        px = np.maximum.accumulate(px.max(1))[:, None] + 1.5 + 1.5 * (1 - u * u)
        p = np.stack([px, py, pz], -1)
        n = np.stack([np.ones_like(u), 0.35 * u, 0.2 + 0 * u], -1)
        n /= np.linalg.norm(n, axis=-1, keepdims=True)
        uv = np.stack([u * w0 / 10, v * (top - bottom) / 42], -1)
        mesh.add('fall', p, n.reshape(-1, 3), uv, grid_index(rows, columns, p, n))


def pine(rng, whorls, cards, rise):
    """A snowy spruce one unit high: a trunk and whorls of drooping branch cards."""
    mesh = Mesh()
    mesh.drum('bark', (0, 0), 0.022, 0.002, -0.05, 0.98, 0.12, 7)
    for i in range(whorls):
        t = i / (whorls - 1)
        z = 0.10 + 0.86 * t ** 0.92
        reach = (0.235 * (1 - t) ** 0.85 + 0.018) * rng.uniform(0.88, 1.1)
        turn = rng.uniform(0, 2 * math.pi)
        n_cards = max(4, round(cards * (1 - 0.45 * t)))
        for k in range(n_cards):
            a = turn + 2 * math.pi * k / n_cards + rng.uniform(-0.18, 0.18)
            out, side = np.array((math.cos(a), math.sin(a), 0)), np.array((-math.sin(a), math.cos(a), 0))
            length = reach * rng.uniform(0.85, 1.15)
            half = length * 0.46
            pos, normal, uv = [], [], []
            for f, sag in ((0.0, 0.0), (0.55, 0.10), (1.0, 0.42)):
                centre = np.array((0, 0, z)) + out * length * f + np.array((0, 0, rise * length * f - sag * length))
                for e in (-1, 1):
                    pos.append(centre + side * half * e + np.array((0, 0, -0.16 * length * (1 if f else 0))))
                    v = out * (0.35 + 0.6 * f) + side * e * 0.35 + np.array((0, 0, 0.75))
                    normal.append(v / np.linalg.norm(v))
                    uv.append((f, 0.5 + 0.5 * e))
            mesh.add('needles', pos, np.array(normal), uv, [0, 2, 3, 0, 3, 1, 2, 4, 5, 2, 5, 3])
    return mesh


def far_pines(rng):
    """Where pines stand on the far slopes: footholds not too steep, off the buildings, in clumps."""
    out = []
    while len(out) < 420:
        a, r = rng.uniform(-0.62, 0.62), rng.uniform(150, 620) ** 1.0
        x, y = -r * math.cos(a), r * math.sin(a)
        if -300 < x < -205 and -72 < y < 134:
            continue
        z, zx, zy = (float(land(np.array(px), np.array(py))) for px, py in ((x, y), (x + 3, y), (x, y + 3)))
        steep = math.hypot(zx - z, zy - z) / 3
        if steep > 1.05 or z > 70 or z < VALLEY + 30 or NOISE.fbm(np.array(x * 0.02), np.array(y * 0.02), 3) < -0.08:
            continue
        out.append((x, y, z - 1.0, rng.uniform(15, 27), rng.uniform(0, 360)))
    return out


# ---- All of it ----

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--materials', type=Path, required=True)
    parser.add_argument('--out', type=Path, default=Path(__file__).resolve().parent.parent / 'scenes' / 'select')
    parser.add_argument('--fetch', action='store_true')
    parser.add_argument('--no-textures', action='store_true', help='geometry and scene.txt only')
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    rng = np.random.default_rng(20)

    if not args.no_textures:
        def save(name, levels, fourcc):
            (args.out / f'{name}.dds').write_bytes(dds(levels, fourcc))
        for asset, (name, size, saturation, gain, normal) in PHOTOS.items():
            save(name, mips(graded(photo(args.materials, asset, 'diff', args.fetch), size, saturation, gain)), 'DXT1')
            if normal:
                # Three channels: the shader takes an EQG normal map's blue as stored.
                save(name + '_n', mips(photo(args.materials, asset, 'nor_dx', args.fetch).resize((size, size))), 'DXT1')
        save('mask', mips(Image.new('RGB', (4, 4), (128, 128, 128))), 'DXT1')
        iron = np.random.default_rng(3).normal(46, 5, (64, 64, 1)).clip(20, 80) * np.array((1.0, 0.95, 0.92))
        save('iron', mips(Image.fromarray(iron.astype(np.uint8), 'RGB')), 'DXT1')
        texture_rng = np.random.default_rng(5)
        save('window', mips(window_texture()), 'DXT5')
        save('flame', mips(flame_texture()), 'DXT1')
        save('fall', mips(fall_texture(texture_rng)), 'DXT5')
        save('needles', cutout_mips(needles_texture(texture_rng)), 'DXT5')

    near = Mesh()
    add_ledge(near)
    add_terrace(near, rng)
    for x, y, r in ((-15, -21, 3.0), (-12, -24.5, 2.0), (-17, 20.5, 2.6), (-11, 23, 3.6), (-7, 19, 1.3), (-19, 13, 1.2),
                    (2, -19, 1.7), (4, 20, 2.0)):
        z = float(ledge(np.array(float(x)), np.array(float(y))))
        add_rock(near, rng, (x, y, z + r * 0.25), (r, r * rng.uniform(0.8, 1.2), r * 0.8))
    write_glb(args.out / 'terrace.glb', near)
    far = Mesh()
    add_land(far)
    add_keep(far)
    add_falls(far)
    write_glb(args.out / 'keep.glb', far)
    write_glb(args.out / 'pine.glb', pine(rng, 24, 9, 0.12))
    write_glb(args.out / 'pine_far.glb', pine(rng, 11, 6, 0.10))

    lines = ['# Generated by tools/gen_select_scene.py. Do not edit; the format is in src/assets/client_scene.h.',
             'scene terrace.glb', 'scene keep.glb', 'material terrain blend snow.dds mask.dds',
             'material masonry bump masonry_n.dds', 'material flags bump flags_n.dds', 'material window glow',
             'material fall fall 0 -0.32 0.01 -0.24', 'material needles passable', 'flame_texture flame.dds',
             'hour 17.95', 'key 0.7 0.6 0.5', 'material paving bump flags_n.dds', 'material paving passable', 'sky 1', 'fog 92 88 122 300 3000']
    for side in (-1, 1):
        lines.append(f'flame -6.4 {side * 6.6:g} 4 1.5 2.6')
        lines.append(f'light -6.4 {side * 6.6:g} 6 1 0.62 0.28 34')
    for x, y, z, r in ((-205, 48, -3, 48), (-216, 86, 4, 42), (-225, -52, 6, 40), (-228, 25, -5, 30), (-255, 83, 44, 40)):
        lines.append(f'light {x} {y} {z} 1 0.58 0.24 {r}')
    for x, y, h in ((-18, -18.5, 21), (-14, -22, 27), (-19, -25, 24), (-17, 19, 25), (-19, 23.5, 20), (-12, 24, 29), (8, -28, 28),
                    (10, 30, 30)):
        z = float(ledge(np.array(float(x)), np.array(float(y))))
        lines.append(f'place pine.glb {x} {y} {z - 0.5:.2f} {h} {rng.uniform(0, 360):.0f}')
    for x, y, z, h, turn in far_pines(rng):
        lines.append(f'place pine_far.glb {x:.1f} {y:.1f} {z:.1f} {h:.1f} {turn:.0f}')
    (args.out / 'scene.txt').write_text('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
