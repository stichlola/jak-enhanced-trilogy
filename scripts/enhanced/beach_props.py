"""Jak 1's beach: the flat tuft (bch-shrub-grass) as a clump of modeled leaves, the flat pebble cards
(shrubpebbles-01, -02) as solid stones, each where the game's card was.
    blender -b --factory-startup -P scripts/enhanced/beach_props.py -- PICTURE_DIR"""
import json
import math
import random
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Matrix, Vector, noise
from mathutils.geometry import delaunay_2d_cdt

PICS = Path(sys.argv[sys.argv.index("--") + 1]).resolve()
ROOT = Path(__file__).resolve().parents[2]
SCENERY, TEXTURES = ROOT / "custom_assets/jak1/scenery", ROOT / "custom_assets/jak1/textures"

for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
sc = bpy.context.scene


def report(name, bm, closed):
    bad = sum(not e.is_manifold for e in bm.edges) if closed else sum(len(e.link_faces) > 2 for e in bm.edges)
    seen = {tuple(round(c, 5) for c in v.co) for v in bm.verts}
    print(f"MESH {name}: {sum(len(f.verts) - 2 for f in bm.faces)} tris, {len(bm.verts)} verts, non-manifold {bad}, "
          f"doubles {len(bm.verts) - len(seen)}, zero-area {sum(f.calc_area() < 1e-7 for f in bm.faces)}, "
          f"loose {sum(not v.link_faces for v in bm.verts)}")


def finish(name, bm, mat):
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    me.materials.append(mat)
    ob = bpy.data.objects.new(name, me)
    sc.collection.objects.link(ob)
    return ob


def export(ob):
    for o in bpy.data.objects:
        o.select_set(o is ob)
    bpy.context.view_layer.objects.active = ob
    bpy.ops.export_scene.gltf(filepath=str(SCENERY / (ob.name + ".glb")), use_selection=True, export_yup=True,
                              export_materials="EXPORT", export_image_format="NONE")


# ---- the tuft ----
LEAF = json.loads((Path(__file__).parent / "beach_leaf.json").read_text())


def flat_leaf():
    """(points, triangles) of the leaf laid flat: its outline, and points along the rib and halfway out"""
    pts = [Vector(p) for p in LEAF["outline"]]
    n = len(pts)
    poly = [Vector(p) for p in LEAF["outline"]]

    def inside(p):
        hit, far = False, 9
        for a, b in zip(poly, poly[1:] + poly[:1]):
            if (a.y > p.y) != (b.y > p.y) and p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x:
                hit = not hit
            t = max(0, min(1, (p - a).dot(b - a) / max((b - a).length_squared, 1e-9)))
            far = min(far, (p - a.lerp(b, t)).length)
        return hit and far > .035

    for y in (.15, .32, .49, .66, .82):
        for x in (.28, .5, .72):
            p = Vector((x, y))
            if inside(p):
                pts.append(p)
    v, _, f, *_ = delaunay_2d_cdt(pts, [], [list(range(n))], 1, 1e-5)
    return v, [t for t in f if len(t) == 3]


def add_leaf(bm, uv, flat, height, turn, lean, droop, rnd):
    """lean: how far from upright it starts (radians), droop: how much more it bends by the tip"""
    pts, tris = flat
    width = height * LEAF["aspect"] * rnd.uniform(.95, 1.12)
    steps, spine, ang = 40, [(0.0, 0.0, lean)], lean
    for i in range(steps):
        ang = lean + droop * ((i + .5) / steps) ** 1.4
        r, z, _ = spine[-1]
        spine.append((r + math.sin(ang) * height / steps, z + math.cos(ang) * height / steps, ang))
    twist, wave = rnd.uniform(-.25, .25), rnd.uniform(0, 6)
    m = Matrix.Rotation(turn, 4, "Z")
    vs = []
    for p in pts:
        t, s = min(max(p.y, 0), 1), (p.x - .5) * 2
        k = min(int(t * steps), steps - 1)
        f = t * steps - k
        r, z, a = (spine[k][j] * (1 - f) + spine[k + 1][j] * f for j in range(3))
        # across: a shallow trough, its lobes curling back out at the rim
        side = s * width / 2
        lift = width * (.30 * abs(s) ** 1.3 - .22 * abs(s) ** 3) + .018 * math.sin(t * 21 + wave) * abs(s)
        side, lift = side * math.cos(twist * t) - lift * math.sin(twist * t), side * math.sin(twist * t) + lift * math.cos(twist * t)
        # (the trough opens upward, to the clump's middle)
        q = Vector((r + .05 - lift * math.cos(a), side, z + lift * math.sin(a)))
        vs.append(bm.verts.new(m @ q))
    for t in tris:
        try:
            f = bm.faces.new([vs[i] for i in t])
        except ValueError:
            continue
        f.smooth = True
        for l, i in zip(f.loops, t):
            l[uv].uv = (min(max(pts[i].x, .004), .996), min(max(pts[i].y, .002), .998))


def tuft():
    rnd = random.Random(11)
    bm = bmesh.new()
    uv = bm.loops.layers.uv.new("UVMap")
    flat = flat_leaf()
    # the tall ones in the middle, then the ring that opens outward
    for i in range(5):
        add_leaf(bm, uv, flat, rnd.uniform(1.5, 1.85), i * 2 * math.pi / 5 + rnd.uniform(-.25, .25), rnd.uniform(.06, .2),
                 rnd.uniform(.25, .5), rnd)
    for i in range(7):
        add_leaf(bm, uv, flat, rnd.uniform(1.0, 1.25), (i + .5) * 2 * math.pi / 7 + rnd.uniform(-.2, .2),
                 rnd.uniform(.5, .75), rnd.uniform(.9, 1.3), rnd)
    for v in bm.verts:
        v.co.z -= .05
    bm.normal_update()
    report("bch_tuft", bm, False)
    return finish("bch_tuft", bm, bpy.data.materials.new("bch_leaf"))


# ---- the stones ----
# the game's cards: x, z, half the width (meters, y up)
STONES = {
    "bch_pebbles1": [(-.34, -.58, .21), (-.52, .63, .16), (-.09, .62, .15), (.75, 0, .16), (.09, .25, .24), (.53, .70, .42)],
    "bch_pebbles2": [(-.66, .18, .21), (.82, -.83, .23), (-.74, .71, .14), (.56, .55, .21), (.77, .34, .15), (-.47, .40, .18),
                     (.22, -.14, .37), (.51, .13, .12), (.28, .33, .13), (-.05, .75, .12)],
}


def stone(rnd, rounded):
    bm = bmesh.new()
    if rounded:
        bmesh.ops.create_icosphere(bm, subdivisions=2, radius=1)
        off = Vector((rnd.uniform(0, 50), rnd.uniform(0, 50), 0))
        for v in bm.verts:
            v.co *= 1 + .16 * noise.noise(v.co * .9 + off)
    else:
        n = 15
        for i in range(n):  # (spread over a ball, shaken: chipped faces of uneven size)
            z = 1 - 2 * (i + .5) / n
            a = i * 2.39996 + rnd.uniform(-.35, .35)
            r = math.sqrt(1 - z * z)
            bm.verts.new(Vector((r * math.cos(a), r * math.sin(a), z)) * rnd.uniform(.88, 1.08))
        bmesh.ops.convex_hull(bm, input=bm.verts)
        bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context="VERTS")
        bmesh.ops.dissolve_limit(bm, angle_limit=.3, verts=bm.verts, edges=bm.edges)
        bmesh.ops.bevel(bm, geom=list(bm.edges), offset=.07, segments=1, profile=.5, affect="EDGES", clamp_overlap=True)
    bmesh.ops.triangulate(bm, faces=bm.faces)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=.012)
    bmesh.ops.dissolve_degenerate(bm, edges=bm.edges, dist=.004)
    bmesh.ops.triangulate(bm, faces=bm.faces)
    return bm


def stones(name, seed, mat):
    rnd = random.Random(seed)
    out = bmesh.new()
    for i, (x, z, half) in enumerate(STONES[name]):
        bm = stone(rnd, rounded=(i % 2 == 0) != (seed % 2 == 0))
        tall = rnd.uniform(.58, .72)
        # (about half sunk in the sand, each its own way)
        m = (Matrix.Translation((x, -z, half * tall * rnd.uniform(-.1, .2))) @ Matrix.Rotation(rnd.uniform(0, 6.3), 4, "Z")
             @ Matrix.Rotation(rnd.uniform(-.25, .25), 4, "X") @ Matrix.Diagonal((half, half * rnd.uniform(.74, .92), half * tall, 1)))
        bm.transform(m)
        # under its widest line it goes straight down, a little wider: on a slope too it's the tip of a
        # buried stone, never a ball lying there
        mid = m.translation
        for v in bm.verts:
            under = mid.z - v.co.z
            if under > 0:
                k = min(under / (half * tall), 1)
                flat = Vector((v.co.x - mid.x, v.co.y - mid.y, 0))
                v.co += flat * (1.12 / max(math.sqrt(1 - .8 * k * k), .3) - 1) * min(k * 4, 1)
                v.co.z -= half * .9 * k
        me = bpy.data.meshes.new("t")
        bm.to_mesh(me)
        out.from_mesh(me)
        bm.free()
    bmesh.ops.recalc_face_normals(out, faces=out.faces)
    for f in out.faces:
        f.smooth = True
    report(name, out, True)
    ob = finish(name, out, mat)
    # the chipped faces stay flat, only their worn edges turn
    w = ob.modifiers.new("w", "WEIGHTED_NORMAL")
    w.mode, w.weight, w.keep_sharp = "FACE_AREA", 100, False
    bpy.context.view_layer.objects.active = ob
    bpy.ops.object.modifier_apply(modifier="w")
    return ob


def bake_stones(obs):
    """both sets share one picture: warm gray, paler tops and worn edges, darker by the sand"""
    bpy.ops.object.select_all(action="DESELECT")
    for o in obs:
        o.select_set(True)
        o.data.uv_layers.new(name="UVMap")
    bpy.context.view_layer.objects.active = obs[0]
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(angle_limit=1.1, island_margin=.006)
    bpy.ops.object.mode_set(mode="OBJECT")
    mat = obs[0].data.materials[0]
    if not mat.node_tree:
        mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    N, L = nt.nodes.new, nt.links.new

    def math_(op, a, b, clamp=False):
        n = N("ShaderNodeMath")
        n.operation, n.use_clamp = op, clamp
        for s, v in zip(n.inputs, (a, b)):
            if isinstance(v, (int, float)):
                s.default_value = v
            else:
                L(v, s)
        return n.outputs[0]

    def mix(f, a, b):
        n = N("ShaderNodeMix")
        n.data_type = "RGBA"
        cs = [s for s in n.inputs if s.type == "RGBA"]
        for s, v in zip([n.inputs[0]] + cs, (f, a, b)):
            if isinstance(v, (int, float)):
                s.default_value = v
            elif isinstance(v, tuple):
                s.default_value = (*v, 1)
            else:
                L(v, s)
        return next(s for s in n.outputs if s.type == "RGBA")

    geo, bev = N("ShaderNodeNewGeometry"), N("ShaderNodeBevel")
    bev.samples, bev.inputs["Radius"].default_value = 12, .022
    dot = N("ShaderNodeVectorMath")
    dot.operation = "DOT_PRODUCT"
    L(geo.outputs["Normal"], dot.inputs[0])
    L(bev.outputs[0], dot.inputs[1])
    edge = math_("MULTIPLY", math_("SUBTRACT", 1, dot.outputs["Value"]), 30, True)
    sep, pos = N("ShaderNodeSeparateXYZ"), N("ShaderNodeSeparateXYZ")
    L(geo.outputs["Normal"], sep.inputs[0])
    L(geo.outputs["Position"], pos.inputs[0])

    def tex(scale, detail, dist):
        n = N("ShaderNodeTexNoise")
        L(geo.outputs["Position"], n.inputs["Vector"])
        n.inputs["Scale"].default_value, n.inputs["Detail"].default_value, n.inputs["Distortion"].default_value = scale, detail, dist
        return n.outputs[0]

    top = math_("ADD", math_("MULTIPLY", sep.outputs[2], .5), .42, True)
    c = mix(top, (.24, .205, .165), (.58, .50, .395))
    c = mix(math_("MULTIPLY", math_("SUBTRACT", tex(7, 2, 1.5), .48), 3.5, True), c, (.37, .37, .35))  # (cool patches)
    c = mix(math_("MULTIPLY", math_("SUBTRACT", tex(11, 2, 2), .56), 3, True), c, (.66, .50, .36))  # (warm ones)
    c = mix(math_("MULTIPLY", math_("SUBTRACT", tex(60, 3, .5), .5), 1.2, True), c, (.26, .24, .21))
    c = mix(math_("MULTIPLY", edge, .8), c, (.82, .76, .67))
    # (sand clinging where it goes in, up to an uneven line)
    line = math_("ADD", .035, math_("MULTIPLY", math_("SUBTRACT", tex(14, 2, .5), .5), .09))
    c = mix(math_("MULTIPLY", math_("SUBTRACT", line, pos.outputs[2]), 22, True), c, (.46, .37, .24))
    em, out = N("ShaderNodeEmission"), N("ShaderNodeOutputMaterial")
    L(c, em.inputs[0])
    L(em.outputs[0], out.inputs[0])
    im = bpy.data.images.new("bch_stone", 1024, 1024)
    t = N("ShaderNodeTexImage")
    t.image = im
    nt.nodes.active = t
    sc.render.engine = "CYCLES"
    sc.cycles.device, sc.cycles.samples = "CPU", 16
    bpy.ops.object.bake(type="EMIT", margin=12)
    sc.render.image_settings.file_format = "JPEG"
    sc.render.image_settings.quality = 90
    sc.view_settings.view_transform = "Standard"
    im.save_render(str(TEXTURES / "bch_stone.jpg"), scene=sc)


def picture(name, obs, texs, size):
    """a look at them, lit, on sand"""
    for ob, tex in zip(obs, texs):
        m = bpy.data.materials.new("look")
        if not m.node_tree:
            m.use_nodes = True
        x = m.node_tree.nodes.new("ShaderNodeTexImage")
        x.image = bpy.data.images.load(str(TEXTURES / (tex + ".jpg")), check_existing=True)
        b = next(q for q in m.node_tree.nodes if q.type == "BSDF_PRINCIPLED")
        b.inputs["Roughness"].default_value = .8
        m.node_tree.links.new(x.outputs[0], b.inputs["Base Color"])
        ob.data.materials[0] = m
    for o in bpy.data.objects:
        o.hide_render = o not in obs and o.type == "MESH" and o.name != "sand"
    cam = sc.camera
    mid = sum((o.location for o in obs), Vector()) / len(obs)
    cam.location = mid + Vector((1.5, -3.0, 1.7)) * size
    cam.rotation_euler = (mid + Vector((0, 0, .3 * size)) - cam.location).to_track_quat("-Z", "Y").to_euler()
    sc.render.filepath = str(PICS / name)
    bpy.ops.render.render(write_still=True)


t = tuft()
export(t)
sm = bpy.data.materials.new("bch_stone")
p1, p2 = stones("bch_pebbles1", 3, sm), stones("bch_pebbles2", 8, sm)
p2.location.x = 3  # (apart while the edges are baked)
bpy.context.view_layer.update()
bake_stones([p1, p2])
p2.location.x = 0
bpy.context.view_layer.update()
export(p1)
export(p2)

cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
sc.collection.objects.link(cam)
sc.camera = cam
sun = bpy.data.objects.new("s", bpy.data.lights.new("s", "SUN"))
sun.data.energy, sun.rotation_euler = 4, (.7, .3, .6)
sc.collection.objects.link(sun)
sc.world = sc.world or bpy.data.worlds.new("w")
if not sc.world.node_tree:
    sc.world.use_nodes = True
next(n for n in sc.world.node_tree.nodes if n.type == "BACKGROUND").inputs[0].default_value = (.5, .55, .62, 1)
bpy.ops.mesh.primitive_plane_add(size=40)
sand = bpy.context.object
sand.name = "sand"
sm2 = bpy.data.materials.new("sand")
if not sm2.node_tree:
    sm2.use_nodes = True
next(q for q in sm2.node_tree.nodes if q.type == "BSDF_PRINCIPLED").inputs["Base Color"].default_value = (.45, .33, .2, 1)
sand.data.materials.append(sm2)
sc.render.resolution_x, sc.render.resolution_y = 800, 640
p1.location.x, p2.location.x = -1.1, 1.1
bpy.context.view_layer.update()
picture("tuft.jpg", [t], ["bch_leaf"], 1.6)
picture("stones.jpg", [p1, p2], ["bch_stone", "bch_stone"], 1.5)
