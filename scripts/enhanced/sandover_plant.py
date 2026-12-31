"""Sandover's broad-leaf plant (palmplant-top): the game's four leaves with jagged rims, and four small ones
low between them.
    blender -b --factory-startup -P scripts/enhanced/sandover_plant.py -- OUT_DIR [PICTURE.png]"""
import math
import random
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Matrix, Vector

args = sys.argv[sys.argv.index("--") + 1:]
OUT = Path(args[0])
G = lambda p: Vector((p[0], -p[2], p[1]))
# the game's leaves, from the crown to the tip: the rib, one rim, the other (meters, y up)
LEAVES = [
    ([(0, 0, 0), (.21, .54, .62), (.42, 1.09, 1.27), (.55, 1.47, 1.72), (.94, 1.69, 2.54), (1.38, 1.18, 3.8)],
     [(-.12, .39, .01), (-.5, 2.19, .96), (-.29, 2.72, 1.52), (.22, 2.72, 2.77), (.5, 2.48, 3.13), (.9, 1.5, 3.72)],
     [(.11, .39, -.07), (.73, 2.03, .4), (1.49, 2.69, 1.49), (1.62, 2.71, 2.21), (1.84, 2.62, 2.73), (1.8, 1.9, 3.5)]),
    ([(0, 0, 0), (-.23, 1.13, -.85), (-.46, 2.26, -1.7), (-.69, 3.01, -2.47), (-.93, 3.76, -3.25), (-1.29, 4.16, -4.5)],
     [(-.12, .39, .01), (-.75, 1.9, -.2), (-1.21, 3.1, -.69), (-1.46, 3.76, -1.67), (-1.4, 4.54, -2.44), (-1.45, 4.5, -3.7)],
     [(.11, .39, -.07), (.45, 1.5, -.35), (.57, 2.65, -.91), (.31, 3.68, -1.99), (-.08, 4.23, -3.02), (-.6, 4.3, -4.0)]),
    ([(-.12, -.11, 0), (.4, .31, -.27), (.93, .73, -.54), (2.44, 1.34, -1.29), (3.47, 1.4, -1.76)],
     [(.02, .4, .07), (.55, 1.44, .24), (1, 1.87, .05), (2.32, 1.95, -.59), (3.1, 1.8, -1.3)],
     [(-.1, .44, -.35), (.06, 1.31, -.75), (.72, 1.79, -1.19), (1.96, 2.07, -1.64), (2.9, 1.75, -1.85)]),
    ([(-.12, -.11, 0), (-1.05, 1.34, .28), (-1.97, 2.78, .57), (-2.95, 4.35, .86), (-3.82, 5.67, 1.14)],
     [(.02, .4, .07), (-.21, 2.01, .73), (-.81, 3.36, 1.14), (-1.6, 4.6, 1.3), (-2.7, 5.6, 1.2)],
     [(-.1, .44, -.35), (-.57, 1.9, -.49), (-.66, 3.59, -.72), (-1.6, 4.7, -.3), (-2.8, 5.6, .3)]),
]


def curve(pts, t):
    x = min(max(t, 0), 1) * (len(pts) - 1)
    i = min(int(x), len(pts) - 2)
    f = x - i
    b, c = pts[i], pts[i + 1]
    a = pts[i - 1] if i else b * 2 - c
    d = pts[i + 2] if i + 2 < len(pts) else c * 2 - b
    return b + (c - a) * (.5 * f) + (a * 2 - b * 5 + c * 4 - d) * (.5 * f * f) + (b * 3 - a - c * 3 + d) * (.5 * f ** 3)


def outline(t):
    knots = [(0, .05), (.07, .1), (.16, .5), (.3, .88), (.5, 1), (.68, .92), (.82, .68), (.93, .32), (1, 0)]
    for (a, x), (b, y) in zip(knots, knots[1:]):
        if t <= b:
            f = (t - a) / (b - a)
            return x + (y - x) * f
    return 0


def leaf(bm, uv, rib, rims, rows, cols, rnd):
    v = rnd.random() * .02
    ribs = [curve(rib, r / rows) for r in range(rows + 1)]
    ends = [bm.verts.new(p) for p in ribs]
    for side, rim in enumerate(rims):
        # two or three deep splits, small teeth between them, leaning to the tip
        cuts = {}
        for c in (.3, .52, .72):
            if rnd.random() < .8:
                cuts[int((c + rnd.uniform(-.07, .07)) * rows)] = rnd.uniform(.42, .68)
        # the rim's teeth, uneven: each swells toward the tip, then drops back
        teeth, r = [0.0] * (rows + 1), 1
        while r < rows - 1:
            n, deep = rnd.randint(2, 5), rnd.uniform(.02, .11)
            for k in range(n):
                if r + k < rows - 1:
                    teeth[r + k] = deep * (1 - k / (n - 1))
            r += n
        grid = []
        for r in range(rows + 1):
            t = r / rows
            w = outline(t)
            tooth = 1 - teeth[r]
            # (a split is a narrow wedge, not one deep tooth)
            cut = min(cuts.get(r, 1), .5 + .5 * cuts.get(r - 1, 1))
            line = []
            for c in range(1, cols + 1):
                s = c / cols
                lean = .5 / rows * s ** 3 * (1 if 1 < r < rows - 2 else 0)
                x = s * w * (1 + (tooth - 1) * s ** 4) * (1 - (1 - cut) * s ** 2)
                b, e = curve(rib, t + lean), curve(rim, t + lean)
                # out flat from the rib first, then up; its rim falls outward a little, with waves
                p = b.lerp(e, x)
                out = Vector((e.x - b.x, e.y - b.y, 0))
                p += Vector((0, 0, -1)) * (.16 * out.length + .1) * math.sin(math.pi * min(x, 1)) * .6
                if out.length > 1e-4:
                    p += out.normalized() * .12 * x * x
                p.z += .05 * math.sin(t * 34 + side * 2) * x * x
                line.append((bm.verts.new(p) if r < rows else ends[-1], x, t + lean))
            grid.append([(ends[r], 0, t)] + line)
        for r in range(rows):
            for c in range(cols):
                q = [grid[r][c], grid[r + 1][c], grid[r + 1][c + 1], grid[r][c + 1]]
                ks = []
                for k in q:
                    if all(k[0] is not o[0] for o in ks):
                        ks.append(k)
                if len(ks) < 3:
                    continue
                if side:
                    ks.reverse()
                f = bm.faces.new([k[0] for k in ks])
                f.smooth = True
                for l, k in zip(f.loops, ks):
                    # (the drawing's rim goes with the leaf's own)
                    w = max(outline(k[2]), .05)
                    l[uv].uv = (min(k[1] / w, 1) * .97 + .01, min(max(k[2] * .97 + .01 + v, .01), .99))


for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
rnd = random.Random(4)
bm = bmesh.new()
uv = bm.loops.layers.uv.new("UVMap")
for rib, a, b in LEAVES:
    leaf(bm, uv, [G(p) for p in rib], ([G(p) for p in a], [G(p) for p in b]), 72, 5, rnd)
# (the small ones: the first leaf, smaller, turned to where there is none)
for turn, size, lift in ((95, .55, .25), (178, .62, .1), (250, .5, .3), (318, .5, .15)):
    m = Matrix.Rotation(math.radians(turn), 4, "Z") @ Matrix.Rotation(-lift, 4, "X") @ Matrix.Scale(size, 4)
    rib, a, b = LEAVES[0]
    leaf(bm, uv, [m @ G(p) for p in rib], ([m @ G(p) for p in a], [m @ G(p) for p in b]), 44, 4, rnd)
print(f"MESH vil1_plant: {sum(len(f.verts) - 2 for f in bm.faces)} tris (leaves are open sheets), more than two faces "
      f"{sum(len(e.link_faces) > 2 for e in bm.edges)}, zero-area {sum(f.calc_area() < 1e-7 for f in bm.faces)}, "
      f"loose {sum(not v.link_faces for v in bm.verts)}")
me = bpy.data.meshes.new("vil1_plant")
bm.to_mesh(me)
mat = bpy.data.materials.new("vil1_plantleaf")
me.materials.append(mat)
ob = bpy.data.objects.new("vil1_plant", me)
sc = bpy.context.scene
sc.collection.objects.link(ob)
ob.select_set(True)
bpy.context.view_layer.objects.active = ob
bpy.ops.export_scene.gltf(filepath=str(OUT / "vil1_plant.glb"), use_selection=True, export_yup=True, export_materials="EXPORT")
if len(args) > 1:
    if not mat.node_tree:
        mat.use_nodes = True
    x = mat.node_tree.nodes.new("ShaderNodeTexImage")
    x.image = bpy.data.images.load(str(Path("custom_assets/jak1/textures/vil1_plantleaf.jpg").resolve()))
    b = next(q for q in mat.node_tree.nodes if q.type == "BSDF_PRINCIPLED")
    b.inputs["Roughness"].default_value = .7
    mat.node_tree.links.new(x.outputs[0], b.inputs["Base Color"])
    cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
    sc.collection.objects.link(cam)
    sc.camera = cam
    cam.location = (9, -8, 5)
    cam.rotation_euler = (Vector((-.2, 0, 2.2)) - cam.location).to_track_quat("-Z", "Y").to_euler()
    sun = bpy.data.objects.new("s", bpy.data.lights.new("s", "SUN"))
    sun.data.energy = 4
    sun.rotation_euler = (.6, .3, .6)
    sc.collection.objects.link(sun)
    sc.world = sc.world or bpy.data.worlds.new("w")
    if not sc.world.node_tree:
        sc.world.use_nodes = True
    next(n for n in sc.world.node_tree.nodes if n.type == "BACKGROUND").inputs[0].default_value = (.6, .65, .7, 1)
    sc.render.resolution_x, sc.render.resolution_y = 1000, 800
    sc.render.filepath = args[1]
    bpy.ops.render.render(write_still=True)
