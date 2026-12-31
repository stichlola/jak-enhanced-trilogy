"""Sandover's roofs: the tile (vil1_tile.glb, in the game's tile's own space) and the shingles along the
huts' brims (vil1_shingles.glb, in the level's space, over the game's own board).

    blender -b --factory-startup -P scripts/enhanced/sandover_roof.py -- OUT_DIR sandover_brims.json [PICTURE.png WOOD.png]
"""
import json
import math
import random
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Vector

args = sys.argv[sys.argv.index("--") + 1:]
OUT = Path(args[0])
G = lambda x, y, z: Vector((x, -z, y))  # (the game's y up to Blender's z up)
lerp = lambda a, b, t: a + (b - a) * t


def along(knots, x):
    for (a, va), (b, vb) in zip(knots, knots[1:]):
        if x <= b:
            return lerp(va, vb, max(0, (x - a) / (b - a)))
    return knots[-1][1]


def finish(bm, name, mat, sharp=None):
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    print(f"MESH {name}: {sum(len(f.verts) - 2 for f in bm.faces)} tris, open edges {sum(e.is_boundary for e in bm.edges)}, "
          f"more than two faces {sum(len(e.link_faces) > 2 for e in bm.edges)}, zero-area {sum(f.calc_area() < 1e-7 for f in bm.faces)}")
    if sharp:
        for e in bm.edges:
            if len(e.link_faces) == 2 and e.calc_face_angle(0) > math.radians(sharp):
                e.smooth = False
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    me.materials.append(bpy.data.materials.new(mat))
    ob = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(ob)
    bpy.ops.object.select_all(action="DESELECT")
    ob.select_set(True)
    bpy.context.view_layer.objects.active = ob
    bpy.ops.export_scene.gltf(filepath=str(OUT / f"{name}.glb"), use_selection=True, export_yup=True, export_materials="EXPORT")
    return ob


def tile():
    C = 0.797
    front = [(-2.1, 3.6), (-1.594, 3.52), (-C, 3.24), (0, 3.56), (C, 3.24), (1.594, 3.5), (2.1, 3.6)]
    nicks = [(-1.18, 0.16), (0.42, 0.2), (1.21, 0.1)]
    xs = [-2.1, -1.85, -1.594]
    for c in (-C, C):
        xs += [c + C * t for t in (-0.75, -0.5, -0.28, -0.1, 0, 0.1, 0.28, 0.5, 0.75, 1)]
    xs += [n + d for n, _ in nicks for d in (-0.06, 0, 0.06)] + [1.85, 2.1]
    xs = sorted(set(round(x, 3) for x in xs))

    def height(x, t):  # t: 0 back, 1 front
        crest, valley = lerp(0.47, 0.68, t), lerp(-0.05, 0.0, t)
        if abs(x) > 1.594:
            return lerp(valley, -0.22, (abs(x) - 1.594) / 0.506)
        d = abs(abs(x) - C) / C
        return valley + (crest - valley) * (0.78 * (0.5 + 0.5 * math.cos(math.pi * d)) + 0.22 * (1 - d))

    bm = bmesh.new()
    uv = bm.loops.layers.uv.new("UVMap")
    # (the last one: a wall under it, as the game's has: no sky between two rows)
    # down the tile: how far (0..1 of its length), how much over its face, v; then under the rim
    rows = [(0, 0, 0), (0.45, 0, 0.4), (0.82, 0, 0.73), (0.88, 0.035, 0.78), (0.97, 0.045, 0.85), (1, 0.01, 0.88), (0.99, -0.15, 1.0), (0.86, -0.13, 0.97), (0.84, None, 0.99)]
    grid = []
    for t, over, _ in rows:
        line = []
        for x in xs:
            z1 = along(front, x)
            for n, deep in nicks:
                if t > 0.9 and abs(x - n) < 0.02:
                    z1 -= deep
            line.append(bm.verts.new(G(x, height(x, t) + over if over is not None else -0.42, lerp(-0.5, z1, t))))
        grid.append(line)
    for r in range(len(rows) - 1):
        for i in range(len(xs) - 1):
            f = bm.faces.new((grid[r][i], grid[r + 1][i], grid[r + 1][i + 1], grid[r][i + 1]))
            f.smooth = True
            for l, (rr, ii) in zip(f.loops, ((r, i), (r + 1, i), (r + 1, i + 1), (r, i + 1))):
                l[uv].uv = ((xs[ii] + 2.1) / 4.2, 1 - rows[rr][2])
    ob_faces = [f for f in bm.faces]
    # (an open sheet: which way is out can't be told by recalc: up)
    ob = finish(bm, "vil1_tile", "vil-hut-roof-tile-01", 50)
    top = max(ob.data.polygons, key=lambda p: abs(p.normal.z) * p.area)
    if top.normal.z < 0:
        ob.data.flip_normals()
        bpy.ops.export_scene.gltf(filepath=str(OUT / "vil1_tile.glb"), use_selection=True, export_yup=True, export_materials="EXPORT")
    return ob


def shingles(brims):
    rnd = random.Random(7)
    bm = bmesh.new()
    uv = bm.loops.layers.uv.new("UVMap")
    for brim in brims:
        cols = [[G(*p) for p in c] for c in brim["cols"]]
        n = len(cols)

        def at(a, s):  # a: columns around, s: 0 the brim's inner line, 1 its outer
            i = int(math.floor(a))
            f = a - i
            pt = lambda c: cols[c % n][0].lerp(cols[c % n][1], s * 2) if s < 0.5 else cols[c % n][1].lerp(cols[c % n][2], s * 2 - 1)
            return pt(i).lerp(pt(i + 1), f)

        rim = [0.0]
        for i in range(n):
            rim.append(rim[-1] + (cols[(i + 1) % n][1] - cols[i][1]).length)
        for s0, s1, lift, tip in ((0.36, 1.1, 0.03, 0.05), (-0.02, 0.66, 0.17, 0.1)):
            d = rnd.random()
            stop = rim[-1] + d - 0.45
            while d < stop:
                wide = min(rnd.uniform(0.78, 1.2), stop + 0.45 - d)
                a = lambda q: along(list(zip(rim, range(n + 1))), q % rim[-1])
                gap, end, tilt = 0.035, s1 + rnd.uniform(-0.07, 0.07), rnd.uniform(-0.035, 0.035)
                up = lift + rnd.uniform(0, 0.035)
                thick = 0.115
                # (a crack from its end, now and then: a narrow notch)
                mid = rnd.uniform(0.25, 0.75)
                across = [0, mid - 0.035 / wide, mid, mid + 0.035 / wide, 1]
                cut = [rnd.uniform(-0.03, 0.02), 0, 0, 0, rnd.uniform(-0.03, 0.02)]
                cut[1] = cut[3] = rnd.uniform(-0.015, 0.03)
                cut[2] = cut[1] - (rnd.uniform(0.09, 0.2) if rnd.random() < 0.65 else 0)
                us, vs = rnd.random(), rnd.uniform(0.05, 0.75)
                top, low = [], []
                for s in (s0, lerp(s0, end, 0.6), end):
                    lt, lw = [], []
                    for q in range(5):
                        x = d + gap + (wide - 2 * gap) * across[q]
                        k = s + (cut[q] + tilt * (across[q] * 4 - 2) if s == end else 0)
                        an = a(x)
                        p = at(an, min(k, 1))
                        e = 0.02
                        out = at(an, 1) - at(an, 1 - e)
                        if k > 1:
                            p = p + out * ((k - 1) / e)
                        side = at(an + 0.05, min(k, 0.98)) - at(an - 0.05, min(k, 0.98))
                        down = at(an, min(k, 0.98) + 0.02) - at(an, min(k, 0.98) - 0.02)
                        nor = side.cross(down).normalized()
                        if nor.z < 0:
                            nor.negate()
                        edge = 0.03 if q in (0, 4) or s == end else 0
                        h = up + tip * (s - s0) / (end - s0) + thick
                        lt.append((bm.verts.new(p + nor * (h - edge)), q, s))
                        lw.append((bm.verts.new(p + nor * (h - thick)), q, s))
                    top.append(lt)
                    low.append(lw)

                def quad(c, sidey=False):
                    f = bm.faces.new([v for v, _, _ in c])
                    f.smooth = False
                    for l, (vert, q, s) in zip(f.loops, c):
                        # (the grain down the shingle: along u; the thickness: a step across it)
                        t = 0.03 if sidey and any(vert is w[0] for r in low for w in r) else 0
                        l[uv].uv = (us + 0.42 * (s - s0) / 0.7 + t, vs + 0.2 * wide * across[q] + t)

                for r in range(2):
                    for q in range(4):
                        quad((top[r][q], top[r + 1][q], top[r + 1][q + 1], top[r][q + 1]))
                    quad((low[r][0], low[r + 1][0], top[r + 1][0], top[r][0]), True)
                    quad((top[r][4], top[r + 1][4], low[r + 1][4], low[r][4]), True)
                for q in range(4):
                    quad((top[2][q], low[2][q], low[2][q + 1], top[2][q + 1]), True)
                    quad((low[2][q], low[1][q], low[1][q + 1], low[2][q + 1]))
                    quad((low[1][q], low[0][q], low[0][q + 1], low[1][q + 1]))
                    quad((low[0][q], top[0][q], top[0][q + 1], low[0][q + 1]), True)
                d += wide
    return finish(bm, "vil1_shingles", "vil-under-roof")


for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
brims = json.load(open(args[1]))
t, sh = tile(), shingles(brims)
if len(args) > 2:
    for ob, pic in ((t, "custom_assets/jak1/textures/vil1_tile.jpg"), (sh, args[3])):
        m = ob.data.materials[0]
        if not m.node_tree:
            m.use_nodes = True
        x = m.node_tree.nodes.new("ShaderNodeTexImage")
        x.image = bpy.data.images.load(str(Path(pic).resolve()))
        b = next(q for q in m.node_tree.nodes if q.type == "BSDF_PRINCIPLED")
        b.inputs["Roughness"].default_value = 0.8
        m.node_tree.links.new(x.outputs[0], b.inputs["Base Color"])
    sc = bpy.context.scene
    c = [G(*p) for p in brims[2]["cols"][12]]
    o = (c[1] - G(brims[2]["mid"][0], c[1].z, brims[2]["mid"][1])).normalized()
    s = Vector((-o.y, o.x, 0))
    if s.cross(Vector((0, 0, 1))).dot(o) < 0:
        s.negate()
    # a few of the tiles by hand above the brim, for the picture
    for i in range(-2, 3):
        for r in range(3):
            q = t.copy()
            sc.collection.objects.link(q)
            from mathutils import Matrix
            down = (o * 0.85 - Vector((0, 0, 0.5))).normalized()
            x = down.cross(Vector((0, 0, 1))).normalized()
            m = Matrix((-x, -down, (-x).cross(-down))).transposed().to_4x4()
            m.translation = c[0] + s * (i * 3.2) - down * (3.6 + r * 3.0) + Vector((0, 0, 0.55))
            q.matrix_world = m
    t.hide_render = True
    cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
    sc.collection.objects.link(cam)
    sc.camera = cam
    cam.location = c[2] + o * 7 + Vector((0, 0, 1.2)) + s * 3
    cam.rotation_euler = (c[0] + Vector((0, 0, 0.8)) - cam.location).to_track_quat("-Z", "Y").to_euler()
    sun = bpy.data.objects.new("s", bpy.data.lights.new("s", "SUN"))
    sun.data.energy = 4
    sun.rotation_euler = (o * 1.2 + s * 0.8 + Vector((0, 0, 1.6))).to_track_quat("Z", "Y").to_euler()
    sc.collection.objects.link(sun)
    sc.world = sc.world or bpy.data.worlds.new("w")
    sc.render.resolution_x, sc.render.resolution_y = 1100, 700
    sc.render.filepath = args[2]
    bpy.ops.render.render(write_still=True)
