"""Jak 1's beach rocks (sand-rocks; groundonlyrock-02, which is lil-bigrock-02 too): the game's own shapes
with their boxes worn round and wavy strata carved in, and a picture of ours baked for each.
    python scripts/enhanced/proto_sheet.py jak1 beach OBJ_DIR --obj --only sand-rocks,groundonlyrock-02
    blender -b --factory-startup -P scripts/enhanced/beach_rocks.py -- OBJ_DIR PICTURE_DIR [name ...]"""
import math
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Vector, noise

args = sys.argv[sys.argv.index("--") + 1:]
OBJ, PICS = Path(args[0]).resolve(), Path(args[1]).resolve()
ROOT = Path(__file__).resolve().parents[2]
SCENERY, TEXTURES = ROOT / "custom_assets/jak1/scenery", ROOT / "custom_assets/jak1/textures"
# our name: the game's piece, the fine mesh's cell (m), how far its edges wear (m), a ledge's height (m), how deep, triangles
ROCKS = {
    "bch_rock_low": ("sand-rocks", .02, .07, .20, .035, 1800),
    "bch_rock_big": ("groundonlyrock-02", .05, .5, .7, .15, 1700),
}
sc = bpy.context.scene
for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)


def select(ob, *more):
    for o in bpy.data.objects:
        o.select_set(o is ob or o in more)
    bpy.context.view_layer.objects.active = ob


def strata(p, step, wild=1.0):
    """(0 in a layer's groove .. 1 on its belly) the layers' wavy lines at p. They lean, so that they run
    over the tops too instead of ringing them"""
    q = p / step
    w = q.z * .9 + q.x * .30 + q.y * .22
    w += wild * (1.1 * noise.noise(Vector((q.x * .33, q.y * .33, q.z * .3))) + .35 * noise.noise(q * .8 + Vector((9, 2, 5))))
    f = w - math.floor(w)
    # a soft belly, a narrow groove under the next one's lip
    return math.sin(math.pi * .5 * min(f / .3, 1)) if f < .3 else 1 - .25 * ((f - .3) / .55) if f < .85 else .75 * (1 - (f - .85) / .15) ** 1.5


def lumps(piece):
    """the piece's loose parts, each closed"""
    bm = bmesh.new()
    vs, faces = [], []
    for line in (OBJ / piece / "m.obj").read_text().splitlines():
        w = line.split()
        if w and w[0] == "v":
            x, y, z = map(float, w[1:4])
            vs.append(bm.verts.new((x, -z, y)))
        elif w and w[0] == "f":
            faces.append([int(k.split("/")[0]) - 1 for k in w[1:]])
    for f in faces:
        try:
            bm.faces.new([vs[i] for i in f])
        except ValueError:
            pass
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=.01)
    bmesh.ops.holes_fill(bm, edges=[e for e in bm.edges if e.is_boundary], sides=0)
    bmesh.ops.triangulate(bm, faces=bm.faces)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    left, out = set(bm.verts), []
    while left:
        todo, got = [left.pop()], []
        while todo:
            v = todo.pop()
            got.append(v)
            for e in v.link_edges:
                o = e.other_vert(v)
                if o in left:
                    left.discard(o)
                    todo.append(o)
        out.append([([tuple(v.co) for v in f.verts]) for f in {f for v in got for f in v.link_faces}])
    bm.free()
    return out


def make(name):
    piece, cell, wear, step, deep, tris = ROCKS[name]
    fine = []
    for tri in lumps(piece):
        bm = bmesh.new()
        for t in tri:
            bm.faces.new([bm.verts.new(p) for p in t])
        bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=.001)
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
        me = bpy.data.meshes.new("lump")
        bm.to_mesh(me)
        bm.free()
        ob = bpy.data.objects.new("lump", me)
        sc.collection.objects.link(ob)
        select(ob)
        r = ob.modifiers.new("r", "REMESH")
        r.mode, r.voxel_size = "VOXEL", cell
        bpy.ops.object.modifier_apply(modifier="r")
        bm = bmesh.new()
        bm.from_mesh(ob.data)
        # worn: smoothed, then set back out where the flat faces were
        before = [v.co.copy() for v in bm.verts]
        for _ in range(max(2, int((wear / cell) ** 2 * 1.6))):
            bmesh.ops.smooth_vert(bm, verts=bm.verts, factor=.5, use_axis_x=True, use_axis_y=True, use_axis_z=True)
        bm.normal_update()
        size = max(v.co.z for v in bm.verts) - min(v.co.z for v in bm.verts)
        low = min(v.co.z for v in bm.verts)
        cut = deep * min(1, size / (step * 1.8))  # (the lowest ones would sink in the sand)
        moved = []
        for v, b in zip(bm.verts, before):
            n = v.normal
            swell = .5 * max(0, min((b - v.co).dot(n), wear * .25))
            side = 1 - .75 * max(n.z, 0) ** 2  # (the tops: shallower)
            hollow = noise.noise(v.co / (step * 2.6) + Vector((3, 7, 1))) * cut * .9
            foot = min(max((v.co.z - low) / max(size * .15, .05), 0), 1)
            moved.append(v.co + n * (swell + foot * (cut * side * (strata(v.co, step) - .8) + hollow)))
        for v, p in zip(bm.verts, moved):
            v.co = p
        bm.to_mesh(ob.data)
        bm.free()
        fine.append(ob)
    select(fine[0], *fine[1:])
    if len(fine) > 1:
        bpy.ops.object.join()
    hi = bpy.context.object
    hi.name = name + "_fine"
    hi.data.polygons.foreach_set("use_smooth", [True] * len(hi.data.polygons))
    lo = hi.copy()
    lo.data = hi.data.copy()
    lo.name = name
    sc.collection.objects.link(lo)
    select(lo)
    d = lo.modifiers.new("d", "DECIMATE")
    d.ratio = tris / len(lo.data.polygons) / 2
    bpy.ops.object.modifier_apply(modifier="d")
    bm = bmesh.new()
    bm.from_mesh(lo.data)
    bmesh.ops.triangulate(bm, faces=bm.faces)
    bmesh.ops.dissolve_degenerate(bm, edges=bm.edges, dist=.002)
    bmesh.ops.triangulate(bm, faces=bm.faces)
    seen = {tuple(round(c, 5) for c in v.co) for v in bm.verts}
    print(f"MESH {name}: {len(bm.faces)} tris, non-manifold {sum(not e.is_manifold for e in bm.edges)}, doubles "
          f"{len(bm.verts) - len(seen)}, zero-area {sum(f.calc_area() < 1e-7 for f in bm.faces)}, loose "
          f"{sum(not v.link_faces for v in bm.verts)}, box {[round(c, 2) for c in lo.dimensions]}")
    bm.to_mesh(lo.data)
    bm.free()
    for l in list(lo.data.uv_layers):
        lo.data.uv_layers.remove(l)
    lo.data.uv_layers.new(name="UVMap")
    select(lo)
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(angle_limit=1.15, island_margin=.004)
    bpy.ops.object.mode_set(mode="OBJECT")
    lo.data.materials.clear()
    lo.data.materials.append(bpy.data.materials.new(name))
    paint(hi, step)
    bake(hi, lo, name, cell)
    hi.hide_render = True
    return lo


def paint(hi, step):
    """the fine mesh's colors at its points: the layers' lines dark, their worn lips pale, broad warm patches"""
    lin = lambda c: tuple(((k / 255 + .055) / 1.055) ** 2.4 for k in c)
    deepc, mid, pale, red = (Vector(lin(c)) for c in ((96, 54, 34), (170, 112, 72), (216, 164, 108), (148, 92, 60)))
    me = hi.data
    bm = bmesh.new()
    bm.from_mesh(me)
    bm.normal_update()
    # how far each point stands out of its surroundings, near and wider
    bend = [sum(((v.co - e.other_vert(v).co).dot(v.normal) / max(e.calc_length(), 1e-6) for e in v.link_edges), 0.0)
            / max(len(v.link_edges), 1) for v in bm.verts]
    for _ in range(2):
        bend = [(bend[v.index] + sum(bend[e.other_vert(v).index] for e in v.link_edges)) / (1 + len(v.link_edges))
                for v in bm.verts]
    attr = me.color_attributes.new("paint", "FLOAT_COLOR", "POINT")
    for v in bm.verts:
        p, k = v.co, bend[v.index] * 5
        s, s2, s3 = strata(p, step), strata(p + Vector((4, 1, 0)), step * .33, 1.5), strata(p + Vector((1, 6, 2)), step * .13, 2.2)
        # (the thin lines come and go)
        on = min(max(.55 + 1.2 * noise.noise(p / (step * 1.3) + Vector((5, 5, 5))), .1), 1)
        c = red.lerp(mid, min(max(.6 + 1.1 * noise.noise(p / (step * 3)), 0), 1))
        c = c.lerp(pale, min(max(.22 * v.normal.z + .16 + .9 * k + .22 * (s2 - .6) * on, 0), .8))
        c = c.lerp(deepc, min(max(.42 * (1 - s) ** 2 - 1.2 * k, 0), .6))
        c = c.lerp(deepc, .72 * on * (1 - s2) ** 1.4)
        c = c.lerp(deepc, .55 * (1.15 - on) * (1 - s3) ** 1.3)
        attr.data[v.index].color = (*c, 1)
    bm.free()
    m = bpy.data.materials.new("paint")
    if not m.node_tree:
        m.use_nodes = True
    nt = m.node_tree
    nt.nodes.clear()
    a, e, o = nt.nodes.new("ShaderNodeVertexColor"), nt.nodes.new("ShaderNodeEmission"), nt.nodes.new("ShaderNodeOutputMaterial")
    a.layer_name = "paint"
    # the finest veins, finer than the mesh: noise stretched along the layers, bent by a wider one
    N, L = nt.nodes.new, nt.links.new
    geo, bend_, add, lay = N("ShaderNodeNewGeometry"), N("ShaderNodeTexNoise"), N("ShaderNodeVectorMath"), N("ShaderNodeMapping")
    bend_.inputs["Scale"].default_value = .9 / step
    L(geo.outputs["Position"], bend_.inputs["Vector"])
    soft = N("ShaderNodeVectorMath")
    soft.operation, soft.inputs[1].default_value = "SCALE", (0, 0, 0)
    next(i for i in soft.inputs if i.name == "Scale").default_value = step * 1.1
    L(bend_.outputs[1], soft.inputs[0])
    L(geo.outputs["Position"], add.inputs[0])
    L(soft.outputs[0], add.inputs[1])
    lay.inputs["Rotation"].default_value = (-.24, .32, 0)
    lay.inputs["Scale"].default_value = (.8 / step, .8 / step, 13 / step)
    L(add.outputs[0], lay.inputs["Vector"])
    veins, ramp, mul = N("ShaderNodeTexNoise"), N("ShaderNodeValToRGB"), N("ShaderNodeMix")
    veins.inputs["Scale"].default_value, veins.inputs["Detail"].default_value = 1, 3
    L(lay.outputs[0], veins.inputs["Vector"])
    for el, (at, k) in zip(ramp.color_ramp.elements, ((.36, (.50, .42, .36)), (.60, (1.14, 1.15, 1.16)))):
        el.position, el.color = at, (*k, 1)
    L(veins.outputs[0], ramp.inputs[0])
    mul.data_type, mul.blend_type = "RGBA", "MULTIPLY"
    mul.inputs[0].default_value = 1
    cs = [i for i in mul.inputs if i.type == "RGBA"]
    L(a.outputs[0], cs[0])
    L(ramp.outputs[0], cs[1])
    L(next(o_ for o_ in mul.outputs if o_.type == "RGBA"), e.inputs[0])
    nt.links.new(e.outputs[0], o.inputs[0])
    me.materials.clear()
    me.materials.append(m)


def bake(hi, lo, name, cell):
    sc.render.engine = "CYCLES"
    sc.cycles.device, sc.cycles.samples = "CPU", 4
    sc.view_settings.view_transform = "Standard"
    m = lo.data.materials[0]
    if not m.node_tree:
        m.use_nodes = True
    select(lo, hi)
    for kind, end, fmt in (("EMIT", ".jpg", "JPEG"), ("NORMAL", "_nrm.png", "PNG")):
        side = 2048 if kind == "EMIT" and lo.dimensions.z > 2 else 1024
        im = bpy.data.images.new(name + end, side, side, is_data=kind == "NORMAL")
        im.generated_color = (.5, .5, 1, 1) if kind == "NORMAL" else (.73, .42, .26, 1)
        t = m.node_tree.nodes.new("ShaderNodeTexImage")
        t.image = im
        m.node_tree.nodes.active = t
        bpy.ops.object.bake(type=kind, use_selected_to_active=True, cage_extrusion=max(cell * 2, .05), margin=24, use_clear=False)
        im.filepath_raw, im.file_format = str(TEXTURES / (name + end)), fmt
        im.save(quality=88) if fmt == "JPEG" else im.save()
    m.node_tree.nodes.clear()


def look(obs):
    cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
    sun = bpy.data.objects.new("s", bpy.data.lights.new("s", "SUN"))
    sun.data.energy, sun.rotation_euler = 4, (.8, .2, .7)
    sc.collection.objects.link(cam)
    sc.collection.objects.link(sun)
    sc.camera = cam
    sc.world = sc.world or bpy.data.worlds.new("w")
    if not sc.world.node_tree:
        sc.world.use_nodes = True
    next(n for n in sc.world.node_tree.nodes if n.type == "BACKGROUND").inputs[0].default_value = (.5, .55, .62, 1)
    sc.render.resolution_x, sc.render.resolution_y, sc.cycles.samples = 800, 560, 24
    for ob in obs:
        m = bpy.data.materials.new("look")
        if not m.node_tree:
            m.use_nodes = True
        b = next(q for q in m.node_tree.nodes if q.type == "BSDF_PRINCIPLED")
        b.inputs["Roughness"].default_value = .85
        x, n, nm = (m.node_tree.nodes.new(k) for k in ("ShaderNodeTexImage", "ShaderNodeTexImage", "ShaderNodeNormalMap"))
        x.image, n.image = (bpy.data.images.load(str(TEXTURES / (ob.name + e))) for e in (".jpg", "_nrm.png"))
        n.image.colorspace_settings.name = "Non-Color"
        m.node_tree.links.new(x.outputs[0], b.inputs["Base Color"])
        m.node_tree.links.new(n.outputs[0], nm.inputs["Color"])
        m.node_tree.links.new(nm.outputs[0], b.inputs["Normal"])
        ob.data.materials[0] = m
        for o in bpy.data.objects:
            o.hide_render = o.type == "MESH" and o is not ob
        mid = sum((Vector(c) for c in ob.bound_box), Vector()) / 8
        r = max(ob.dimensions)
        cam.location = mid + Vector((.9, -1.25, .75)) * r
        cam.rotation_euler = (mid - cam.location).to_track_quat("-Z", "Y").to_euler()
        sc.render.image_settings.file_format = "JPEG"
        sc.render.filepath = str(PICS / (ob.name + ".jpg"))
        bpy.ops.render.render(write_still=True)


done = []
for name in args[2:] or ROCKS:
    ob = make(name)
    select(ob)
    bpy.ops.export_scene.gltf(filepath=str(SCENERY / (name + ".glb")), use_selection=True, export_yup=True,
                              export_materials="EXPORT", export_image_format="NONE")
    done.append(ob)
look(done)
