"""Two moving models of Sandover: the mirror on its pole (vil1_mirror.glb for reflector-middle-geo) and the rings
of the jungle's machine seen in the sky (vil1_rings.glb for medres-jungle1-lod0, flat cards in the game).
A part's material: "<our picture>@<texture of the game's draw it stands in for>".
    blender -b --factory-startup -P scripts/enhanced/sandover_metal.py -- OUT_DIR [PICTURE_PREFIX]"""
import math
import random
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Matrix, Vector

args = sys.argv[sys.argv.index("--") + 1:]
OUT = Path(args[0])
G = lambda x, y, z: Vector((x, -z, y))
rnd = random.Random(3)
# the squares of vil1_metals.jpg: u0, u1, v0, v1
ZONE = {"iron": (.01, .49, .51, .99), "bronze": (.51, .99, .51, .99), "steel": (.01, .49, .01, .49),
        "bronze_edge": (.51, .67, .01, .49), "iron_edge": (.69, .84, .01, .49), "steel_edge": (.69, .84, .01, .49),
        "dark": (.87, .99, .01, .49)}


class Part:
    """One draw's mesh; each piece is put in with its metal, its sharp edges cut to worn light ones."""

    def __init__(self, material):
        self.bm = bmesh.new()
        self.uv = self.bm.loops.layers.uv.new("UVMap")
        self.material = material

    def add(self, piece, metal, bevel=0.0, size=4.0, smooth=False, at=None):
        bmesh.ops.recalc_face_normals(piece, faces=piece.faces)
        worn = set()
        if bevel:
            edges = [e for e in piece.edges if len(e.link_faces) == 2 and e.calc_face_angle(0) > .6]
            r = bmesh.ops.bevel(piece, geom=edges, offset=bevel, segments=1, affect="EDGES", clamp_overlap=True)
            worn = set(r["faces"])
        bmesh.ops.dissolve_degenerate(piece, dist=1e-4, edges=piece.edges)
        worn = {f for f in worn if f.is_valid}
        if at:
            piece.transform(at)
        piece.normal_update()
        made = {}
        for f in piece.faces:
            if f.calc_area() < 1e-7:
                continue
            u0, u1, v0, v1 = ZONE[metal + "_edge" if f in worn and metal + "_edge" in ZONE else metal]
            n = f.normal
            a = (Vector((0, 0, 1)).cross(n) if abs(n.z) < .9 else Vector((1, 0, 0)).cross(n)).normalized()
            b = n.cross(a)
            q = [(v.co.dot(a) / size * .5, v.co.dot(b) / size * .5) for v in f.verts]
            lo, hi = [min(x[i] for x in q) for i in (0, 1)], [max(x[i] for x in q) for i in (0, 1)]
            k = min(1, (u1 - u0) / max(hi[0] - lo[0], 1e-6), (v1 - v0) / max(hi[1] - lo[1], 1e-6))
            ou = u0 + rnd.random() * (u1 - u0 - (hi[0] - lo[0]) * k)
            ov = v0 + rnd.random() * (v1 - v0 - (hi[1] - lo[1]) * k)
            for v in f.verts:
                if v not in made:
                    made[v] = self.bm.verts.new(v.co)
            g = self.bm.faces.new([made[v] for v in f.verts])
            g.smooth = smooth
            for l, x in zip(g.loops, q):
                l[self.uv].uv = (ou + (x[0] - lo[0]) * k, ov + (x[1] - lo[1]) * k)
        piece.free()

    def make(self):
        bm = self.bm
        bmesh.ops.triangulate(bm, faces=bm.faces)
        print(f"MESH {self.material}: {len(bm.faces)} tris, open edges {sum(e.is_boundary for e in bm.edges)}, more than two "
              f"faces {sum(len(e.link_faces) > 2 for e in bm.edges)}, zero-area {sum(f.calc_area() < 1e-8 for f in bm.faces)}")
        me = bpy.data.meshes.new(self.material)
        bm.to_mesh(me)
        me.materials.append(bpy.data.materials.new(self.material))
        ob = bpy.data.objects.new(self.material, me)
        bpy.context.scene.collection.objects.link(ob)
        return ob


def solid(rings, closed_ends=True):
    """A solid through rings of points (each the same count)."""
    bm = bmesh.new()
    vs = [[bm.verts.new(p) for p in r] for r in rings]
    n = len(vs[0])
    for a, b in zip(vs, vs[1:]):
        for i in range(n):
            bm.faces.new((a[i], a[(i + 1) % n], b[(i + 1) % n], b[i]))
    if closed_ends:
        bm.faces.new(vs[0])
        bm.faces.new(vs[-1])
    else:
        for i in range(n):
            bm.faces.new((vs[-1][i], vs[-1][(i + 1) % n], vs[0][(i + 1) % n], vs[0][i]))
    return bm


def rod(a, b, r, n=6, r2=None):
    d = (b - a).normalized()
    x = d.orthogonal().normalized()
    y = d.cross(x)
    c = lambda p, q: [p + (x * math.cos(t) + y * math.sin(t)) * q for t in (2 * math.pi * (i + .5) / n for i in range(n))]
    return solid([c(a, r), c(b, r if r2 is None else r2)])


def bar(points, wide, thick, across):
    """A flat bar bent through points; across: its wide side's direction."""
    rings = []
    for i, p in enumerate(points):
        d0 = (p - points[i - 1]).normalized() if i else None
        d1 = (points[i + 1] - p).normalized() if i + 1 < len(points) else None
        d = ((d0 or d1) + (d1 or d0)).normalized()
        n = d.cross(across).normalized()
        k = thick / 2 / max(n.dot((d0 or d1).cross(across).normalized()), .5)
        rings.append([p + across * (wide / 2) + n * k, p + across * (wide / 2) - n * k,
                      p - across * (wide / 2) - n * k, p - across * (wide / 2) + n * k])
    return solid(rings)


def arc(r0, r1, z, a0, a1, steps, closed=False):
    """A piece of a ring in the plane x, z(up), z thick along y; angles in degrees."""
    rings = []
    for i in range(steps + (0 if closed else 1)):
        t = math.radians(a0 + (a1 - a0) * i / steps)
        c, s = math.cos(t), math.sin(t)
        rings.append([Vector((r * c, y, r * s)) for r, y in ((r0, -z), (r1, -z), (r1, z), (r0, z))])
    return solid(rings, not closed)


def panels(r, squash):
    """A ball of raised plates (a football's), dark in the seams: (plates, seams)."""
    ico = bmesh.new()
    bmesh.ops.create_icosphere(ico, subdivisions=2, radius=1)
    bm = bmesh.new()
    for v in ico.verts:
        cs = [f.calc_center_median() for f in v.link_faces]
        x = v.co.orthogonal().normalized()
        y = v.co.normalized().cross(x)
        cs.sort(key=lambda c: math.atan2(c.dot(y), c.dot(x)))
        mid = sum(cs, Vector()) / len(cs)
        low = [mid.lerp(c, .93).normalized() * .95 for c in cs]
        top = [mid.lerp(c, .9).normalized() * 1.0 for c in cs]
        a, b = [bm.verts.new(p) for p in low], [bm.verts.new(p) for p in top]
        m = bm.verts.new(mid.normalized() * 1.012)
        for i in range(len(cs)):
            j = (i + 1) % len(cs)
            bm.faces.new((a[i], a[j], b[j], b[i]))
            bm.faces.new((b[i], b[j], m))
    seam = bmesh.new()
    bmesh.ops.create_icosphere(seam, subdivisions=3, radius=.965)
    for q in (bm, seam):
        q.transform(Matrix.Diagonal((r, r, r * squash, 1)))
    return bm, seam


def export(name, obs):
    bpy.ops.object.select_all(action="DESELECT")
    for o in obs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = obs[0]
    bpy.ops.export_scene.gltf(filepath=str(OUT / f"{name}.glb"), use_selection=True, export_yup=True, export_materials="EXPORT")


def mirror():
    c = G(0, 29.84, 0)
    n = G(.125, -.175, .977).normalized()
    # its frame: x along the hinge, y the lens' axis, z up
    x = (Vector((1, 0, 0)) - n * n.x).normalized()
    turn = Matrix((x, n, x.cross(n))).transposed().to_4x4()
    turn.translation = c
    if turn.to_3x3().determinant() < 0:
        raise SystemExit("mirrored")
    rim = Part("vil1_metals@vil-towerpole-01")
    rim.add(arc(3.12, 3.8, .62, 0, 360, 14, True), "iron", .09, 3, at=turn)
    rim.add(arc(2.98, 3.2, .4, 0, 360, 28, True), "dark", .0, 3, at=turn)
    for i in range(10):
        t = math.radians(36 * i + 18)
        for s in (-1, 1):
            p = Vector((3.46 * math.cos(t), s * .56, 3.46 * math.sin(t)))
            rim.add(rod(p, p + Vector((0, s * .2, 0)), .15, 7, .09), "iron", .0, 3, at=turn)
    lens = bmesh.new()
    bmesh.ops.create_uvsphere(lens, u_segments=28, v_segments=14, radius=3.1)
    lens.transform(Matrix.Diagonal((1, .52, 1, 1)))
    glass = Part("vil-lens")
    glass.add(lens, "dark", 0, 1, True, at=turn)
    inv = turn.inverted()
    for f in glass.bm.faces:  # (the game's glass, laid from the front)
        for l in f.loops:
            p = inv @ l.vert.co
            l[glass.uv].uv = (.5 + p.x / 6.4, .5 + p.z / 6.4)
    fork = Part("vil1_metals@vil1-metalbrace")
    y = Vector((0, 1, 0))
    for s in (-1, 1):
        fork.add(bar([G(s * 4.3, 30.75, 0), G(s * 4.3, 27.5, 0), G(s * 2.2, 24.65, 0), G(s * .9, 24.45, 0)], 1.15, .5, y), "iron", .08, 3)
        fork.add(rod(G(s * 3.6, 29.84, 0), G(s * 5.0, 29.84, 0), .26, 10), "dark")
        fork.add(rod(G(s * 4.0, 29.84, 0), G(s * 4.18, 29.84, 0), .55, 12), "iron", .03, 3)
        fork.add(rod(G(s * 4.75, 29.84, 0), G(s * 5.2, 29.84, 0), .5, 6), "iron", .06, 3)
        for h in (28.0, 30.45):
            fork.add(rod(G(s * 4.5, h, 0), G(s * 4.68, h, 0), .15, 7, .1), "iron")
    ring = Part("vil1_metals@vil-fireplace-metalrim-01")
    ring.add(rod(G(0, 23.1, 0), G(0, 24.75, 0), 1.32, 14), "iron", .09, 3)
    ring.add(rod(G(0, 24.65, 0), G(0, 24.95, 0), 1.45, 14), "iron", .08, 3)
    band = Part("vil1_metals@vil-plankwood")
    band.add(rod(G(0, 22.95, 0), G(0, 23.3, 0), 1.42, 14), "iron", .06, 3)
    for i in range(6):
        t = math.radians(60 * i + 20)
        d = G(math.cos(t), 0, math.sin(t))
        band.add(rod(d * 1.25 + G(0, 23.95, 0), d * 1.46 + G(0, 23.95, 0), .15, 7, .1), "iron")
    # the post: a plain trunk, a little uneven
    post = Part("vil-hut-wood-01")
    lines, sides = [], 16
    wob = [rnd.uniform(-.05, .05) for _ in range(sides)]
    for j in range(13):
        h = 23.4 * j / 12
        r = 1.0 - .1 * j / 12
        lines.append([G((r + wob[i] + .03 * math.sin(j * 1.7 + i)) * math.cos(2 * math.pi * i / sides) + .07 * math.sin(h * .3), h,
                        (r + wob[i]) * math.sin(2 * math.pi * i / sides)) for i in range(sides)])
    vs = [[post.bm.verts.new(p) for p in l] for l in lines]
    for j in range(12):
        for i in range(sides):
            k = (i + 1) % sides
            f = post.bm.faces.new((vs[j][k], vs[j][i], vs[j + 1][i], vs[j + 1][k]))
            f.smooth = True
            for l, (a, b) in zip(f.loops, ((i + 1, j), (i, j), (i, j + 1), (i + 1, j + 1))):
                l[post.uv].uv = (a / sides * 2, b * 23.4 / 12 / 6)
    post.bm.normal_update()
    if sum(f.normal.dot(f.calc_center_median() * Vector((1, 1, 0))) for f in post.bm.faces) < 0:
        bmesh.ops.reverse_faces(post.bm, faces=post.bm.faces)
    obs = [p.make() for p in (rim, glass, fork, ring, band, post)]
    export("vil1_mirror", obs)
    return obs


def rings():
    at = Matrix.Translation(G(1, 146.2, 20.7))
    side = Matrix.Translation(G(-33.6, 146.2, 20.7))
    outer = Part("vil1_metals@jng-ttop-lod-ring-03")
    outer.add(arc(25.2, 26.6, .9, 0, 360, 72, True), "dark", 0, 30, at=at)
    for i in range(20):
        outer.add(arc(24.95, 27.1, 1.5, 18 * i + .7, 18 * i + 17.3, 5), "steel", .16, 22, at=at)
    for i in range(5):  # big plates astride it, each with its rivets
        a = 72 * i + 30 + rnd.uniform(-6, 6)
        outer.add(arc(24.75, 28.2, 2.1, a - 8, a + 8, 4), "bronze", .22, 22, at=at)
        outer.add(arc(25.6, 27.4, 2.5, a - 4, a + 4, 2), "bronze", .18, 22, at=at)
        for d, r in ((-6.6, 25.5), (-6.6, 27.4), (6.6, 25.5), (6.6, 27.4)):
            t = math.radians(a + d)
            for s in (-1, 1):
                p = Vector((r * math.cos(t), s * 2.0, r * math.sin(t)))
                outer.add(rod(p, p + Vector((0, s * .35, 0)), .34, 6, .22), "bronze", at=at)
    for i in range(5):
        a = 72 * i + 66
        outer.add(arc(24.85, 27.5, 1.8, a - 2.6, a + 2.6, 2), "bronze", .18, 22, at=at)
    inner = Part("vil1_metals@jng-ttop-lod-ring-02")
    inner.add(arc(22.1, 23.3, .7, 0, 360, 64, True), "dark", 0, 30, at=at)
    for i in range(16):
        inner.add(arc(21.8, 23.7, 1.1, 22.5 * i + .8, 22.5 * i + 21.7, 5), "bronze", .14, 22, at=at)
    for i in range(4):  # the game's four blocks, facing inward
        a = 90 * i
        inner.add(arc(20.2, 24.1, 1.9, a - 6, a + 6, 3), "bronze", .2, 22, at=at)
        inner.add(arc(19.3, 20.6, 1.3, a - 3.6, a + 3.6, 2), "steel", .16, 22, at=at)
        t = math.radians(a)
        for s in (-1, 1):
            p = Vector((22.1 * math.cos(t), s * 1.8, 22.1 * math.sin(t)))
            inner.add(rod(p, p + Vector((0, s * .5, 0)), .85, 8, .6), "steel", .08, 22, at=at)
    small = Part("vil1_metals@jng-ttop-lod-ring-01")
    small.add(arc(6.2, 6.9, .5, 0, 360, 40, True), "dark", 0, 30, at=side)
    for i in range(10):
        small.add(arc(5.9, 7.3, .85, 36 * i + 1.5, 36 * i + 34.5, 4), "bronze", .13, 22, at=side)
    egg = Part("vil1_metals@jng-ttop-lod-blue-01")
    a, b = panels(7.4, 1.25)
    egg.add(a, "steel", 0, 22, at=at)
    egg.add(b, "dark", 0, 30, True, at=at)
    ball = Part("vil1_metals@jng-precursor-metal-plain-01-lores")
    a, b = panels(4.4, 1)
    ball.add(a, "bronze", 0, 22, at=side)
    ball.add(b, "dark", 0, 30, True, at=side)
    obs = [p.make() for p in (outer, inner, small, egg, ball)]
    export("vil1_rings", obs)
    return obs


for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
sets = {"mirror": (mirror(), G(0, 28.4, 0), 9.5, (.55, -1, .1)), "rings": (rings(), G(-4, 146, 20.7), 34, (.6, -1, .15))}
if len(args) > 1:
    sc = bpy.context.scene
    for m in bpy.data.materials:
        if not m.node_tree:
            m.use_nodes = True
        b = next(q for q in m.node_tree.nodes if q.type == "BSDF_PRINCIPLED")
        b.inputs["Roughness"].default_value = .6
        if "@" in m.name:
            x = m.node_tree.nodes.new("ShaderNodeTexImage")
            x.image = bpy.data.images.load(str(Path("custom_assets/jak1/textures/vil1_metals.jpg").resolve()), check_existing=True)
            m.node_tree.links.new(x.outputs[0], b.inputs["Base Color"])
        else:
            b.inputs["Base Color"].default_value = (.5, .7, .75, 1) if "lens" in m.name else (.35, .2, .1, 1)
            if "lens" in m.name:
                b.inputs["Roughness"].default_value = .1
    sun = bpy.data.objects.new("s", bpy.data.lights.new("s", "SUN"))
    sun.data.energy = 4
    sun.rotation_euler = (.7, .3, .5)
    sc.collection.objects.link(sun)
    sc.world = sc.world or bpy.data.worlds.new("w")
    if not sc.world.node_tree:
        sc.world.use_nodes = True
    next(q for q in sc.world.node_tree.nodes if q.type == "BACKGROUND").inputs[0].default_value = (.6, .65, .7, 1)
    cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
    cam.data.clip_end = 5000
    sc.collection.objects.link(cam)
    sc.camera = cam
    sc.render.resolution_x = sc.render.resolution_y = 800
    for name, (obs, mid, r, d) in sets.items():
        for o in bpy.data.objects:
            if o.type == "MESH":
                o.hide_render = o not in obs
        d = Vector(d).normalized()
        cam.location = mid + d * r * 2.9
        cam.rotation_euler = (-d).to_track_quat("-Z", "Y").to_euler()
        sc.render.filepath = f"{args[1]}_{name}.png"
        bpy.ops.render.render(write_still=True)
