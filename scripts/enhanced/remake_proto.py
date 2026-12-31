"""Rounds off the game's own low-poly pieces, keeping their shape, their UVs and their textures.

    blender -b --factory-startup -P scripts/enhanced/remake_proto.py -- IN_DIR OUT_DIR [name ...]

IN_DIR/<name>/m.obj comes from scripts/enhanced/proto_sheet.py --obj (the piece in its own space). Each
texture of a piece is treated by a rule (RULES): leaves and trunks are bent along their curves
(subdivision with their folds kept), timber gets worn, rounded edges (bevel). Writes OUT_DIR/<name>.glb,
a before/after picture OUT_DIR/<name>.png and prints the mesh hygiene counts.
"""
import math
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Vector

args = sys.argv[sys.argv.index("--") + 1:]
src, out = Path(args[0]), Path(args[1])
out.mkdir(parents=True, exist_ok=True)
names = args[2:] or [d.name for d in sorted(src.iterdir()) if (d / "m.obj").exists()]

# texture name part -> (kind, value): "curve" = subdivision levels, "bevel" = the edge's width, as a
# share of the part's thinnest side
RULES = [("leaf", ("curve", 2)), ("beard", ("curve", 1)), ("trunk", ("curve", 2)), ("rope", ("curve", 2)),
         ("barrel", ("curve", 2)), ("beachrock", ("keep", 0)), ("wood", ("curve", 2)), ("", ("bevel", 0.09))]


def rule(tex):
    return next(v for k, v in RULES if k in tex)


def load(name):
    bpy.ops.wm.obj_import(filepath=str(src / name / "m.obj"), forward_axis="NEGATIVE_Z", up_axis="Y")
    ob = bpy.context.selected_objects[0]
    for m in ob.data.materials:
        for n in m.node_tree.nodes:
            if n.type == "BSDF_PRINCIPLED":
                n.inputs["Roughness"].default_value = 0.8
                n.inputs["Specular IOR Level"].default_value = 0.1
                t = next((x for x in m.node_tree.nodes if x.type == "TEX_IMAGE"), None)
                if t and any(k in m.name for k in ("leaf", "beard")):
                    m.node_tree.links.new(t.outputs["Alpha"], n.inputs["Alpha"])
    return ob


def name_of(ob):
    return ob.data.materials[ob.data.polygons[0].material_index].name


def activate(ob):
    bpy.ops.object.select_all(action="DESELECT")
    ob.select_set(True)
    bpy.context.view_layer.objects.active = ob


def smooth(ob):
    """A copy of ob, each texture's part by its rule."""
    parts = []
    activate(ob)
    bpy.ops.object.duplicate()
    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.separate(type="MATERIAL")
    bpy.ops.object.mode_set(mode="OBJECT")
    for p in list(bpy.context.selected_objects):
        kind, val = rule(p.data.materials[p.data.polygons[0].material_index].name)
        activate(p)
        bm = bmesh.new()
        bm.from_mesh(p.data)
        bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.004)
        bmesh.ops.dissolve_degenerate(bm, dist=0.001, edges=bm.edges)
        # (strips drawn from both sides leave the same face twice)
        seen, twice = set(), []
        for f in bm.faces:
            k = frozenset(v.index for v in f.verts)
            twice.append(f) if k in seen else seen.add(k)
        bmesh.ops.delete(bm, geom=twice, context="FACES")
        bmesh.ops.join_triangles(bm, faces=bm.faces, cmp_seam=False, cmp_sharp=False, cmp_uvs=True, cmp_vcols=False,
                                 cmp_materials=True, angle_face_threshold=math.radians(35), angle_shape_threshold=math.radians(60))
        if kind != "keep":
            bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
        bm.to_mesh(p.data)
        bm.free()
        dim = sorted(p.dimensions)
        if kind == "curve":
            # its folds (a leaf's rib) stay, softened; the bends along it become curves
            bm = bmesh.new()
            bm.from_mesh(p.data)
            cr = bm.edges.layers.float.get("crease_edge") or bm.edges.layers.float.new("crease_edge")
            for e in bm.edges:
                if len(e.link_faces) == 2:
                    a = e.calc_face_angle(0)
                    e[cr] = 0.75 if a > math.radians(70) else 0.0
            bm.to_mesh(p.data)
            bm.free()
            m = p.modifiers.new("s", "SUBSURF")
            m.levels = m.render_levels = val
            m.boundary_smooth = "PRESERVE_CORNERS"
            m.uv_smooth = "PRESERVE_BOUNDARIES"
        elif kind == "bevel":
            m = p.modifiers.new("b", "BEVEL")
            m.width = max(dim[0] * val, 0.01)
            m.segments = 3
            m.limit_method = "ANGLE"
            m.angle_limit = math.radians(35)
            m.harden_normals = False
        if kind == "curve":
            # (subdivision pulls everything in: move the cage until the surface goes through the
            # game's own vertices again, so the piece keeps its size and still meets its neighbours)
            goal = [v.co.copy() for v in p.data.vertices]
            for _ in range(6):
                bpy.context.view_layer.update()
                ev = p.evaluated_get(bpy.context.evaluated_depsgraph_get())
                me = ev.to_mesh()
                off = [g - me.vertices[i].co for i, g in enumerate(goal)]
                ev.to_mesh_clear()
                for v, d in zip(p.data.vertices, off):
                    v.co += d * 0.8
                p.data.update()
            print("  fit", name_of(p), "worst", round(max(d.length for d in off), 4), "m")
        for m in list(p.modifiers):
            bpy.ops.object.modifier_apply(modifier=m.name)
        bpy.ops.object.shade_smooth_by_angle(angle=math.radians(50))
        parts.append(p)
    activate(parts[0])
    for p in parts:
        p.select_set(True)
    if len(parts) > 1:
        bpy.ops.object.join()
    return bpy.context.view_layer.objects.active


def hygiene(ob):
    bm = bmesh.new()
    bm.from_mesh(ob.data)
    r = dict(faces=sum(len(f.verts) - 2 for f in bm.faces), open=sum(len(e.link_faces) == 1 for e in bm.edges),
             nonmanifold=sum(len(e.link_faces) > 2 for e in bm.edges), thin=sum(f.calc_area() < 1e-8 for f in bm.faces),
             loose=sum(not v.link_faces for v in bm.verts))
    bm.free()
    return r


def picture(a, b, path):
    sc = bpy.context.scene
    ids = [i.identifier for i in bpy.types.RenderSettings.bl_rna.properties["engine"].enum_items]
    sc.render.engine = next((i for i in ids if "EEVEE" in i), ids[0])
    sc.view_settings.view_transform = "Standard"
    lo = Vector([min((o.matrix_world @ Vector(c))[i] for o in (a,) for c in o.bound_box) for i in range(3)])
    hi = Vector([max((o.matrix_world @ Vector(c))[i] for o in (a,) for c in o.bound_box) for i in range(3)])
    size = hi - lo
    away = Vector((0.75, -1.0, 0.35)).normalized()
    side = Vector((0, 0, 1)).cross(away).normalized()
    b.location += side * size.length * 0.95
    cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
    sc.collection.objects.link(cam)
    cam.data.type = "ORTHO"
    cam.data.ortho_scale = size.length * 2.0
    cam.data.clip_end = 1000
    mid = (lo + hi) / 2 + side * size.length * 0.475
    cam.location = mid + away * 200
    cam.rotation_euler = away.to_track_quat("Z", "Y").to_euler()
    sun = bpy.data.objects.new("s", bpy.data.lights.new("s", "SUN"))
    sun.data.energy = 3.5
    sun.rotation_euler = (0.7, 0.35, 0.9)
    sc.collection.objects.link(sun)
    w = bpy.data.worlds.new("w")
    sc.world = w
    w.use_nodes = True
    bg = next((n for n in w.node_tree.nodes if n.type == "BACKGROUND"), None) or w.node_tree.nodes.new("ShaderNodeBackground")
    bg.inputs[0].default_value = (0.42, 0.42, 0.55, 1)
    sc.camera = cam
    sc.render.resolution_x, sc.render.resolution_y = 1400, 700
    sc.render.filepath = str(path)
    bpy.ops.render.render(write_still=True)


for name in names:
    bpy.ops.wm.read_factory_settings(use_empty=True)
    old = load(name)
    new = smooth(old)
    print("MESH", name, len(old.data.polygons), "->", hygiene(new), flush=True)
    activate(new)
    bpy.ops.export_scene.gltf(filepath=str((out / f"{name}.glb").resolve()), use_selection=True, export_yup=True)
    picture(old, new, (out / f"{name}.png").resolve())
