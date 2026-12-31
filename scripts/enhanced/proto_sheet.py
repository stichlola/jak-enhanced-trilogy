"""Pictures of a level's TIE and shrub protos, as the player sees them (HD textures when there are).

    python scripts/enhanced/proto_sheet.py jak1 village1 OUT_DIR [--only a,b]

One copy of each proto from out/<game>/fr3/<level>.fr3, drawn by a small software rasterizer; a
sheet every 30 protos, plus stats.json (triangles, size, texels per meter, hard edges on the outline)."""
import json, struct, sys
from compression import zstd
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'local/scripts'))
import proto_counts as pc
from proto_counts import RUN, VISGROUP, INSTGROUP, MATGROUP, SHRUBGROUP, U32_MAX, ROOT

TIEV = np.dtype([('p', '<f4', 3), ('st', '<f4', 2), ('n', 'i1', 3), ('c', 'u1', 4), ('pad', 'u1')])
SHV = np.dtype([('p', '<f4', 3), ('st', '<f4', 2), ('c', 'u1', 3), ('pad', 'u1')])
assert TIEV.itemsize == 28 and SHV.itemsize == 24


def tris_of(seg):
    out, a, b, flip = [], None, None, False
    for i in seg.tolist():
        if i == U32_MAX:
            a = b = None; continue
        if a is None: a = i; flip = False; continue
        if b is None: b = i; continue
        if a != b and b != i and a != i: out.append((b, a, i) if flip else (a, b, i))
        a, b, flip = b, i, not flip
    return out


def main():
    game, lev, out = sys.argv[1], sys.argv[2], Path(sys.argv[3]); out.mkdir(parents=True, exist_ok=True)
    only = set(sys.argv[sys.argv.index('--only') + 1].split(',')) if '--only' in sys.argv else None
    raw = (ROOT / 'out' / game / 'fr3' / f'{lev}.fr3').read_bytes()
    r = pc.Reader(zstd.decompress(raw[8:])); r.u16(); r.string()
    tex = []
    for _ in range(r.size()):
        w, h = r.u16(), r.u16(); r.u32(); n = r.size(); px = np.frombuffer(r.raw(4 * n), 'u1')
        name, page = r.string(), r.string(); r.u8()
        tex.append((name, page, w, h, px))
    for _ in range(r.size()): pc.index_texture(r)
    for _ in range(3):
        for _ in range(r.size()): pc.tfrag_tree(r)
    protos = {}

    def add(name, kind, segs, verts, groups, mats):
        """segs: (texture, unpacked vertex ids with strip cuts)"""
        ends = np.cumsum((groups['end'] - groups['start']).astype(np.int64))
        p = protos.setdefault(name, dict(kind=kind, tris=[], mat=None, n=set()))
        for t, seg in segs:
            ok = seg != U32_MAX
            g = np.searchsorted(ends, np.where(ok, seg, 0), side='right')
            g = np.minimum(g, len(groups) - 1)
            m = np.where(ok, groups['mat'][g], -1)
            p['n'].update(np.unique(m[ok]).tolist())
            if p['mat'] is None: p['mat'] = int(m[ok][0]) if ok.any() else None
            vid = groups['start'][g] + np.where(ok, seg, 0) - np.where(g > 0, ends[g - 1], 0)
            # the first copy only
            keep = np.where(m == p['mat'], np.where(ok, vid, U32_MAX), U32_MAX)
            for a, b, c in tris_of(keep): p['tris'].append((t, verts[[a, b, c]]))
        if p['mat'] is not None: p['m4'] = mats[p['mat']]

    for geo in range(4):
        for _ in range(r.size()):
            draws = [pc.strip_draw(r) for _ in range(r.size())]
            r.raw(40)
            for _ in range(r.size()):
                r.u32(); r.s32(); r.pod(4); r.pod(12); r.u32()
            for _ in range(r.size()): r.raw(64); r.u16(); r.raw(4)
            r.pod(2); mats = r.pod(64, np.dtype(('<f4', (4, 4)))); groups = r.pod(16, MATGROUP); verts = r.pod(28, TIEV)
            pc.time_of_day(r); pc.bvh(r); r.u8(); r.u8(); names = r.strings()
            if geo: continue
            for t, runs, plain, vis in draws:
                s = pc.expand_stream(runs, plain); pos = 0
                for g in vis:
                    add(names[g['proto']], 'tie', [(t, s[pos:pos + g['inds']])], verts, groups, mats); pos += g['inds']
    for _ in range(r.size()):
        pc.time_of_day(r); idx = r.pod(4, '<u4'); mats = r.pod(64, np.dtype(('<f4', (4, 4)))); groups = r.pod(16, SHRUBGROUP); verts = r.pod(24, SHV); r.u32()
        draws = [(r.u32(), r.u32(), r.u32(), r.u32(), r.u32(), r.u16()) for _ in range(r.size())]
        r.u8(); names = r.strings()
        for _, t, _, first, num, pi in draws: add(names[pi], 'shrub', [(t, idx[first:first + num])], verts, groups, mats)

    cache = {}
    def image(t):
        if t not in cache:
            if not 0 <= t < len(tex): return np.full((4, 4, 4), 128, 'u1'), 4
            name, page, w, h, px = tex[t]
            f = ROOT / 'custom_assets' / game / 'texture_replacements' / page / f'{name}.png'
            im = np.asarray(Image.open(f).convert('RGBA').resize((min(512, w * 4), min(512, h * 4)))) if f.exists() else px.reshape(h, w, 4)
            cache[t] = im, w
        return cache[t]

    S = 300; cells = []; stats = []
    for name, p in sorted(protos.items()):
        nm = name.replace('.mb', '')
        if not p['tris'] or (only and nm not in only): continue
        m = p['m4']; P = np.array([v['p'] for _, v in p['tris']]).astype('f8')
        W = P @ m[:3, :3].astype('f8') / 4096
        size = np.ptp(W.reshape(-1, 3), axis=0)
        ST = np.array([v['st'] for _, v in p['tris']]).astype('f8')
        if p['kind'] == 'shrub': ST = ST / 4096
        area = np.linalg.norm(np.cross(W[:, 1] - W[:, 0], W[:, 2] - W[:, 0]), axis=1) / 2
        d1, d2 = ST[:, 1] - ST[:, 0], ST[:, 2] - ST[:, 0]
        uva = np.abs(d1[:, 0] * d2[:, 1] - d1[:, 1] * d2[:, 0]) / 2
        tw = np.array([image(t)[1] for t, _ in p['tris']])
        dens = float(np.sqrt((uva * tw * tw).sum() / max(area.sum(), 1e-9)))
        stats.append(dict(name=nm, kind=p['kind'], copies=len(p['n']), tris=len(P), size=[round(float(x), 1) for x in size],
                          orig_texels_per_m=round(dens), tris_per_m2=round(len(P) / max(area.sum(), 1e-6), 1)))
        if '--obj' in sys.argv:
            # the proto's own space, meters, y up; one material per texture
            d0 = out / nm; d0.mkdir(exist_ok=True); Q = P / 4096; o = ['mtllib m.mtl']; mt = []
            for v in Q.reshape(-1, 3): o.append('v %.5f %.5f %.5f' % tuple(v))
            for v in ST.reshape(-1, 2): o.append('vt %.5f %.5f' % (v[0], 1 - v[1]))
            last = None
            for i, (t, _) in enumerate(p['tris']):
                if t != last:
                    last = t; tn = tex[t][0] if 0 <= t < len(tex) else 'none'; o.append('usemtl ' + tn)
                    if tn not in mt:
                        mt.append(tn); a_ = image(t)[0].copy(); a_[..., 3] = np.minimum(a_[..., 3].astype(int) * 2, 255) if a_[..., 3].max() <= 130 else a_[..., 3]; Image.fromarray(a_).save(d0 / (tn + '.png'))
                o.append('f ' + ' '.join(f'{3*i+j+1}/{3*i+j+1}' for j in range(3)))
            (d0 / 'm.obj').write_text('\n'.join(o))
            (d0 / 'm.mtl').write_text('\n'.join(f'newmtl {m}\nmap_Kd {m}.png' for m in mt))
            print(nm, len(P), np.ptp(Q.reshape(-1, 3), axis=0).round(2), mt)
        # view from the front left, a little above
        a, e = 0.7, 0.35
        R = np.array([[np.cos(a), 0, -np.sin(a)], [np.sin(a) * np.sin(e), np.cos(e), np.cos(a) * np.sin(e)], [np.sin(a) * np.cos(e), -np.sin(e), np.cos(a) * np.cos(e)]])
        V = W @ R.T; lo, hi = V.reshape(-1, 3).min(0), V.reshape(-1, 3).max(0)
        k = (S - 24) / max(hi[0] - lo[0], hi[1] - lo[1], 1e-6)
        X = (V[..., 0] - (lo[0] + hi[0]) / 2) * k + S / 2; Y = S / 2 - (V[..., 1] - (lo[1] + hi[1]) / 2) * k; Z = V[..., 2]
        col = np.full((S, S, 3), 70, 'f4'); zb = np.full((S, S), np.inf)
        for i, (t, _) in enumerate(p['tris']):
            x, y, z, st = X[i], Y[i], Z[i], ST[i]
            det = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])
            if abs(det) < 1e-6: continue
            x0, x1, y0, y1 = max(int(x.min()), 0), min(int(x.max()) + 2, S), max(int(y.min()), 0), min(int(y.max()) + 2, S)
            gx, gy = np.meshgrid(np.arange(x0, x1) + .5, np.arange(y0, y1) + .5)
            b = ((gx - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (gy - y[0])) / det
            c = ((x[1] - x[0]) * (gy - y[0]) - (gx - x[0]) * (y[1] - y[0])) / det
            q = 1 - b - c; zz = q * z[0] + b * z[1] + c * z[2]
            im = image(t)[0]; h, w = im.shape[:2]
            u = ((q * st[0, 0] + b * st[1, 0] + c * st[2, 0]) % 1 * w).astype(int) % w
            v = ((q * st[0, 1] + b * st[1, 1] + c * st[2, 1]) % 1 * h).astype(int) % h
            px = im[v, u]; ok = (q >= -1e-3) & (b >= -1e-3) & (c >= -1e-3) & (zz < zb[y0:y1, x0:x1]) & (px[..., 3] > 50)
            n = np.cross(V[i, 1] - V[i, 0], V[i, 2] - V[i, 0]); n /= np.linalg.norm(n) + 1e-9
            sh = 0.55 + 0.6 * abs(n @ np.array([0.4, 0.6, -0.69]))
            col[y0:y1, x0:x1][ok] = px[ok][:, :3] * sh; zb[y0:y1, x0:x1][ok] = zz[ok]
        im = Image.fromarray(col.clip(0, 255).astype('u1')); d = ImageDraw.Draw(im)
        d.text((4, 2), f'{nm}', fill='white'); d.text((4, S - 14), f'{len(P)} tri  x{len(p["n"])}  {size.max():.1f} m  {dens:.0f} tx/m', fill='yellow')
        cells.append(im)
    (out / 'stats.json').write_text(json.dumps(stats, indent=0))
    for k in range(0, len(cells), 30):
        sh = Image.new('RGB', (6 * S, 5 * S))
        for i, c in enumerate(cells[k:k + 30]): sh.paste(c, (i % 6 * S, i // 6 * S))
        sh.save(out / f'sheet{k // 30}.jpg', quality=85)
    print(len(cells), 'protos')
main()
