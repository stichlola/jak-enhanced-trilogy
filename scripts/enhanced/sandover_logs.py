"""Sandover's roof beams as round logs (in place of the game's boxes), along the same bends.

    blender -b --factory-startup -P scripts/enhanced/sandover_logs.py -- OUT_DIR [PICTURE.png TEXTURES_DIR [sandover_beams.json]]

One glb a TIE proto, in the proto's own space (meters, y up in the file), its materials named as the
level's textures (EnhancedRounded.cpp's "models"). SECTIONS: along the beam, its top and bottom middle
and its half width, read off the game's piece.
"""
import math
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Vector, noise

args = sys.argv[sys.argv.index("--") + 1:]
OUT = Path(args[0])
BARK, CAP = "vil-hut-wood-01", "vil-hut-wood-01endcap"
# top (x, y, z), bottom (x, y, z), half width: game axes
SECTIONS = {
    "vil1_log_front": [((-11.0, 2.91, 0), (-11.5, -1.59, 0), 1.24), ((-7.66, 0.53, 0), (-7.72, -3.05, 0), 0.8),
                       ((-4.94, -0.94, 0), (-4.94, -3.64, 0), 0.72), ((-2.45, -0.98, 0), (-2.17, -3.58, 0), 0.7),
                       ((0.0, 0.0, 0), (0.41, -2.2, 0), 0.68)],
    "vil1_log_back": [((0.06, -0.27, -13.72), (0.06, -2.67, -14.05), 0.86), ((0.05, -1.58, -9.5), (0.08, -3.73, -9.9), 0.68),
                      ((0.05, -2.05, -6.81), (0.08, -4.11, -6.86), 0.68), ((0.02, -1.7, -3.77), (0.02, -3.25, -3.67), 0.58),
                      ((0.0, 0.0, 0.0), (-0.05, -1.89, -0.75), 0.66)],
}
ALONG, AROUND = 34, 22


def spline(p, t):
    x = t * (len(p) - 1)
    i = min(int(x), len(p) - 2)
    f = x - i
    g = lambda k: p[k] if 0 <= k < len(p) else (p[0] * 2 - p[1] if k < 0 else p[-1] * 2 - p[-2])
    a, b, c, d = g(i - 1), g(i), g(i + 1), g(i + 2)
    return b + (c - a) * (0.5 * f) + (a * 2 - b * 5 + c * 4 - d) * (0.5 * f * f) + (b * 3 - a - c * 3 + d) * (0.5 * f**3)


def log(name, secs, side=None, turn=0):
    to = lambda v: Vector((v[0], -v[2], v[1]))  # (the game's y up to Blender's z up)
    top, bot = [to(s[0]) for s in secs], [to(s[1]) for s in secs]
    half = [Vector((s[2], 0, 0)) for s in secs]
    if side is not None:
        side = to(side)
        half = [Vector((max(s[2], 0.31 * math.dist(s[0], s[1])), 0, 0)) for s in secs]
    along_x = abs(top[0].x - top[-1].x) > abs(top[0].y - top[-1].y)
    side = side if side is not None else Vector((0, 1, 0)) if along_x else Vector((1, 0, 0))
    bm = bmesh.new()
    uv = bm.loops.layers.uv.new("UVMap")
    seed = Vector((len(name) * 3.1 + turn, 7.7, 1.3))
    length, prev = 0.0, None
    rings, lens = [], []
    knots = [(0.24, 0.7 + turn), (0.47, 3.9 + turn), (0.71, 1.9 + turn)]
    for r in range(ALONG + 1):
        t = r / ALONG
        a, b, w = spline(top, t), spline(bot, t), spline(half, t).x
        mid, up = (a + b) / 2, (a - b) / 2
        if prev is not None:
            length += (mid - prev).length
        prev = mid
        lens.append(length)
        # (its rims worn round)
        e = min(t, 1 - t) * ALONG
        rim = {0: 0.9, 1: 0.975}.get(int(round(e)), 1.0)
        ring = []
        for k in range(AROUND):
            an = 2 * math.pi * k / AROUND
            q = up * math.cos(an) + side * (w * math.sin(an))
            p = mid + q
            swell = 0.05 * noise.noise(p * 0.7 + seed) + 0.022 * noise.noise(Vector((an * 3.2 * 0.8, t * 2.5, 5)) + seed)
            for kt, ka in knots:
                d = math.hypot((t - kt) * 14.0, math.atan2(math.sin(an - ka), math.cos(an - ka)) * 1.5)
                swell += 0.13 * math.exp(-d * d * 3.5)
            ring.append(bm.verts.new(mid + q * ((1 + swell) * rim)))
        rings.append((ring, mid.copy(), up.copy(), w))
    for r in range(ALONG):
        for k in range(AROUND):
            n = (k + 1) % AROUND
            f = bm.faces.new((rings[r][0][k], rings[r][0][n], rings[r + 1][0][n], rings[r + 1][0][k]))
            f.smooth = True
            for l, (rr, kk) in zip(f.loops, ((r, k), (r, k + 1), (r + 1, k + 1), (r + 1, k))):
                l[uv].uv = (lens[rr] / 5.0, 2.0 * kk / AROUND)
    for r in (0, ALONG):
        ring, mid, up, w = rings[r]
        out = (rings[r][1] - rings[1 if r == 0 else ALONG - 1][1]).normalized()
        inner = []
        for k in range(AROUND):
            q = (ring[k].co - mid) * 0.9
            inner.append(bm.verts.new(mid + q + out * 0.035))
        c = bm.verts.new(mid + out * 0.05)

        def cap_uv(face):
            face.material_index = 1
            face.smooth = True
            for l in face.loops:
                q = l.vert.co - mid
                l[uv].uv = (0.5 + 0.43 * q.dot(side) / w, 0.5 + 0.43 * q.dot(up) / up.length_squared)

        for k in range(AROUND):
            n = (k + 1) % AROUND
            cap_uv(bm.faces.new((ring[k], ring[n], inner[n], inner[k])))
            cap_uv(bm.faces.new((inner[k], inner[n], c)))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    # (the end's rim: a hard edge between bark and wood)
    for ed in bm.edges:
        if len({f.material_index for f in ed.link_faces}) == 2:
            ed.smooth = False
    zero = sum(f.calc_area() < 1e-7 for f in bm.faces)
    print(f"MESH {name}: {sum(len(f.verts) - 2 for f in bm.faces)} tris, open edges {sum(e.is_boundary for e in bm.edges)}, "
          f"non-manifold {sum(not e.is_manifold for e in bm.edges)}, zero-area {zero}, loose {sum(not v.link_faces for v in bm.verts)}")
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    ob = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(ob)
    return ob


def rope(name, pts, r=0.33, step=0.12, around=18, strands=3, lay=1.6):
    """A hanging rope through pts: its strands' grooves on the texture's dark stripes
    (v = u / 2 + 0.2; a repeat every lay meters)."""
    pts = [Vector((p[0], -p[2], p[1])) for p in pts]
    fine = [spline(pts, i / 400) for i in range(401)]
    acc = [0.0]
    for a, b in zip(fine, fine[1:]):
        acc.append(acc[-1] + (b - a).length)
    n = int(acc[-1] / step)
    path, j = [], 0
    for i in range(n + 1):
        want = acc[-1] * i / n
        while j < 399 and acc[j + 1] < want:
            j += 1
        path.append(fine[j].lerp(fine[j + 1], (want - acc[j]) / max(acc[j + 1] - acc[j], 1e-6)))
    flat = (pts[0] - pts[-1]).cross(pts[len(pts) // 2] - pts[0]).normalized()  # (the loop hangs in a plane)
    bm = bmesh.new()
    uv = bm.loops.layers.uv.new("UVMap")
    rings = []
    for i, c in enumerate(path):
        t = (path[min(i + 1, n)] - path[max(i - 1, 0)]).normalized()
        out = t.cross(flat).normalized()
        ring = []
        for k in range(around):
            a = k / around
            groove = abs(math.sin(math.pi * (2 * (i * step / lay - 0.2) - strands * a)))
            ring.append(bm.verts.new(c + (out * math.cos(2 * math.pi * a) + flat * math.sin(2 * math.pi * a)) * (r * (0.76 + 0.34 * groove**0.55))))
        rings.append(ring)
    for i in range(n):
        for k in range(around):
            m = (k + 1) % around
            f = bm.faces.new((rings[i][k], rings[i][m], rings[i + 1][m], rings[i + 1][k]))
            f.smooth = True
            for l, (ii, kk) in zip(f.loops, ((i, k), (i, k + 1), (i + 1, k + 1), (i + 1, k))):
                l[uv].uv = (strands * kk / around, 1 - ii * step / lay)
    for ring in (rings[0], rings[-1]):
        f = bm.faces.new(ring)
        for l in f.loops:
            l[uv].uv = (0, 0)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    print(f"MESH {name}: {sum(len(f.verts) - 2 for f in bm.faces)} tris, non-manifold {sum(not e.is_manifold for e in bm.edges)}, "
          f"zero-area {sum(f.calc_area() < 1e-7 for f in bm.faces)}")
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    me.materials.append(bpy.data.materials.get("vil1-sages-rope") or bpy.data.materials.new("vil1-sages-rope"))
    ob = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(ob)
    return ob


for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
mats = []
for n in (BARK, CAP):
    m = bpy.data.materials.new(n)
    mats.append(m)
obs = []
jobs = [(n, [log(n, s)]) for n, s in SECTIONS.items()]
if len(args) > 3:
    # the ground's 25 beams, where they stand: each one's sections, read off the level (sandover_beams.json)
    import json
    jobs.append(("vil1_logs", [log(f"g{i:02}", b["secs"], b["side"], i * 1.7) for i, b in enumerate(json.load(open(args[3])))]))
    # the sage's hut: the two long posts under it, the two hanging ropes
    more = json.load(open(Path(args[3]).with_name("sandover_ropes.json")))
    jobs.append(("vil1_posts", [log(f"p{i:02}", b["secs"], b["side"], i * 2.3 + 0.9) for i, b in enumerate(more["posts"])]))
    jobs.append(("vil1_ropes", [rope(f"r{i}", r) for i, r in enumerate(more["ropes"])]))
for name, parts in jobs:
    ob = parts[0]
    for p in parts:
        for m in mats if name != "vil1_ropes" else []:
            p.data.materials.append(m)
    if len(parts) > 1:
        bpy.ops.object.select_all(action="DESELECT")
        for p in parts:
            p.select_set(True)
        bpy.context.view_layer.objects.active = ob
        bpy.ops.object.join()
    bpy.ops.object.select_all(action="DESELECT")
    ob.select_set(True)
    bpy.context.view_layer.objects.active = ob
    bpy.ops.export_scene.gltf(filepath=str(OUT / f"{name}.glb"), use_selection=True, export_yup=True, export_materials="EXPORT")
    obs.append(ob)

if len(args) > 1:
    for m in mats:
        if not m.node_tree:
            m.use_nodes = True
        t = m.node_tree.nodes.new("ShaderNodeTexImage")
        t.image = bpy.data.images.load(str(Path(args[2]) / f"{m.name}.png"))
        b = next(x for x in m.node_tree.nodes if x.type == "BSDF_PRINCIPLED")
        m.node_tree.links.new(t.outputs[0], b.inputs["Base Color"])
    obs[1].location = (4, -6, -5)
    sc = bpy.context.scene
    cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
    sc.collection.objects.link(cam)
    cam.location = (-24, -14, 6)
    cam.rotation_euler = (Vector((-4, 0, -2)) - cam.location).to_track_quat("-Z", "Y").to_euler()
    sun = bpy.data.objects.new("s", bpy.data.lights.new("s", "SUN"))
    sun.data.energy = 4
    sun.rotation_euler = (0.7, -0.5, 0)
    sc.collection.objects.link(sun)
    sc.camera = cam
    sc.world = sc.world or bpy.data.worlds.new("w")
    sc.render.resolution_x, sc.render.resolution_y = 1000, 600
    sc.render.filepath = args[1]
    bpy.ops.render.render(write_still=True)
