"""Which piece of a level draws each part of a view: the name to write in rounded.json or scenery.json.

    python scripts/enhanced/what_draws.py jak1 village1 OUT.png "x,y,z>x,y,z" ["..." ...] [--fov 60]

Meters, as the photo mode and tour views. One picture a view, a color for each piece ("tfrag <texture>",
or "<proto> <texture>" for a TIE one), its names by their share of the view."""
import colorsys
import sys
import zlib
from compression import zstd
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'local/scripts'))
import proto_counts as pc
from proto_counts import MATGROUP, ROOT, U32_MAX

TFV = np.dtype([('o', '<u2', 3), ('c', '<u2'), ('st', '<i2', 2), ('ci', '<u2')])
TIEV = np.dtype([('p', '<f4', 3), ('st', '<f4', 2), ('n', 'i1', 3), ('c', 'u1', 4), ('pad', 'u1')])


def tris(s):
    a, b, c = s[:-2], s[1:-1], s[2:]
    ok = (a != U32_MAX) & (b != U32_MAX) & (c != U32_MAX) & (a != b) & (b != c) & (a != c)
    return np.stack([a, b, c], 1)[ok]


def load(game, lev):
    raw = (ROOT / 'out' / game / 'fr3' / f'{lev}.fr3').read_bytes()
    r = pc.Reader(zstd.decompress(raw[8:])); r.u16(); r.string(); tex = []
    for _ in range(r.size()):
        r.u16(); r.u16(); r.u32(); r.raw(4 * r.size()); tex.append(r.string()); r.string(); r.u8()
    for _ in range(r.size()): pc.index_texture(r)
    P, L = [], []
    tn = lambda t: tex[t] if 0 <= t < len(tex) else '?'
    for geo in range(3):
        for _ in range(r.size()):
            r.u32(); draws = [pc.strip_draw(r) for _ in range(r.size())]; v = r.pod(14, TFV)
            cl = r.pod(6, np.dtype(('<u2', 3))); pc.time_of_day(r); pc.bvh(r); r.u8()
            if geo: continue
            pos = (cl[v['c']].astype(float) * 4096 * 40 + v['o'] * (4096 * 40 / 65535) - 12000 * 4096) / 4096
            for t, runs, plain, vis in draws:
                i = tris(pc.expand_stream(runs, plain)); P.append(pos[i]); L += [f'tfrag {tn(t)}'] * len(i)
    for geo in range(4):
        for _ in range(r.size()):
            draws = [pc.strip_draw(r) for _ in range(r.size())]; r.raw(40)
            for _ in range(r.size()): r.u32(); r.s32(); r.pod(4); r.pod(12); r.u32()
            for _ in range(r.size()): r.raw(64); r.u16(); r.raw(4)
            r.pod(2); mats = r.pod(64, np.dtype(('<f4', (4, 4)))); groups = r.pod(16, MATGROUP); v = r.pod(28, TIEV)
            pc.time_of_day(r); pc.bvh(r); r.u8(); r.u8(); names = r.strings()
            if geo: continue
            n = (groups['end'] - groups['start']).astype(np.int64)
            src = np.concatenate([np.arange(a, b) for a, b in zip(groups['start'], groups['end'])] or [np.zeros(0, int)])
            m = np.repeat(groups['mat'], n); p = v['p'][src].astype(float); w = p.copy(); k = m >= 0; M = mats[m[k]].astype(float)
            w[k] = np.einsum('ij,ijk->ik', p[k], M[:, :3, :3]) + M[:, 3, :3]; w /= 4096
            for t, runs, plain, vis in draws:
                s = pc.expand_stream(runs, plain); at = 0
                for g in vis:
                    i = tris(s[at:at + g['inds']]); at += g['inds']; P.append(w[i]); L += [f"{names[g['proto']].replace('.mb', '')} {tn(t)}"] * len(i)
    return np.concatenate(P), np.array(L)


def view(P, ids, cam, to, fov, W=480, H=270):
    f = to - cam; f /= np.linalg.norm(f); rt = np.cross(f, [0, 1, 0]); rt /= np.linalg.norm(rt); up = np.cross(rt, f)
    q = (P - cam) @ np.stack([rt, up, f], 1); near = (q[..., 2] > 0.3).all(1); q, ids = q[near], ids[near]
    k = H / 2 / np.tan(np.radians(fov / 2)); x = W / 2 + q[..., 0] / q[..., 2] * k; y = H / 2 - q[..., 1] / q[..., 2] * k
    z = 1 / q[..., 2]; buf = np.zeros((H, W)); out = np.full((H, W), -1)
    on = (x.max(1) > 0) & (x.min(1) < W) & (y.max(1) > 0) & (y.min(1) < H)
    for i in np.flatnonzero(on):
        X, Y = x[i], y[i]; x0, x1 = max(int(X.min()), 0), min(int(X.max()) + 2, W); y0, y1 = max(int(Y.min()), 0), min(int(Y.max()) + 2, H)
        d = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0])
        if abs(d) < 1e-9 or x0 >= x1 or y0 >= y1: continue
        gx, gy = np.meshgrid(np.arange(x0, x1) + .5, np.arange(y0, y1) + .5)
        b = ((gx - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (gy - Y[0])) / d; c = ((X[1] - X[0]) * (gy - Y[0]) - (gx - X[0]) * (Y[1] - Y[0])) / d
        a = 1 - b - c; zz = a * z[i, 0] + b * z[i, 1] + c * z[i, 2]; s = np.s_[y0:y1, x0:x1]
        h = (a >= 0) & (b >= 0) & (c >= 0) & (zz > buf[s]); buf[s][h] = zz[h]; out[s][h] = ids[i]
    return out, buf


def main():
    a = sys.argv[1:]; fov = float(a[a.index('--fov') + 1]) if '--fov' in a else 60
    if '--fov' in a: del a[a.index('--fov'):a.index('--fov') + 2]
    P, L = load(a[0], a[1]); names, ids = np.unique(L, return_inverse=True); cells = []
    col = np.array([[int(255 * c) for c in colorsys.hsv_to_rgb((zlib.crc32(n.encode()) % 997) / 997, .55 + .4 * (zlib.crc32(n.encode()) % 7) / 6, .95)] for n in names] + [[40, 40, 40]])
    for v in a[3:]:
        cam, to = (np.array([float(c) for c in s.split(',')]) for s in v.split('>'))
        o, z = view(P, ids, cam, to, fov); shade = np.clip(1 - np.hypot(*np.gradient(np.where(z > 0, 1 / np.maximum(z, 1e-6), 0))) * .5, .45, 1)
        im = Image.fromarray((col[o] * shade[..., None]).astype('u1')).resize((960, 540), 0); d = ImageDraw.Draw(im)
        n, c = np.unique(o[o >= 0], return_counts=True); print('==', v)
        for i, c_ in sorted(zip(n, c), key=lambda e: -e[1])[:22]:
            ys, xs = np.nonzero(o == i); j = np.argmin(np.hypot(xs - np.median(xs), ys - np.median(ys)))
            print(f'{100 * c_ / o.size:5.1f}% {names[i]}'); d.text((xs[j] * 2, ys[j] * 2), names[i], fill='white', stroke_width=2, stroke_fill='black', anchor='mm')
        cells.append(im)
    s = Image.new('RGB', (960, 540 * len(cells)))
    for i, c in enumerate(cells): s.paste(c, (0, 540 * i))
    s.save(a[2])


main()
