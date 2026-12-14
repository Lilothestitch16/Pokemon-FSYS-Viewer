"""Imports an FBX or GLB written by fsysview into Blender (the bpy module) and compares
the deformed vertices with an OBJ export of the same pose.

usage: python3 tools/fbx_check.py model.fbx|model.glb reference.obj [animation-index frame]

Blender's importer converts FBX's Y-up axes to its Z-up ones; the script maps
the vertices back (x, y, z) -> (x, z, -y) and matches them to the OBJ's by
nearest point."""
import sys
import bpy
import numpy as np
from scipy.spatial import cKDTree

verbose = '-v' in sys.argv
sys.argv = [a for a in sys.argv if a != '-v']
fbx, obj = sys.argv[1], sys.argv[2]
anim = int(sys.argv[3]) if len(sys.argv) > 3 else None
frame = int(sys.argv[4]) if len(sys.argv) > 4 else 0

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.context.scene.render.fps = 60  # keys are converted to frames at the scene rate
if fbx.lower().endswith(('.glb', '.gltf')):
    bpy.ops.import_scene.gltf(filepath=fbx)
else:
    bpy.ops.import_scene.fbx(filepath=fbx, use_anim=True, ignore_leaf_bones=False)
arms = [o for o in bpy.data.objects if o.type == 'ARMATURE']
shapes = {pb.custom_shape for a in arms for pb in a.pose.bones if pb.custom_shape}  # glTF importer's bone display shapes
meshes = [o for o in bpy.data.objects if o.type == 'MESH' and o not in shapes]
acts = list(bpy.data.actions)
print(f"Blender {bpy.app.version_string}: {len(meshes)} meshes, {len(arms)} armature(s) with "
      f"{sum(len(a.data.bones) for a in arms)} bones, {len(bpy.data.materials)} materials, "
      f"{len(bpy.data.images)} images, {len(acts)} actions")
for m in meshes:
    print(f"  {m.name}: {len(m.data.vertices)} vertices, UV layers {[u.name for u in m.data.uv_layers]}, "
          f"colour layers {len(m.data.color_attributes)}, shape keys "
          f"{len(m.data.shape_keys.key_blocks) - 1 if m.data.shape_keys else 0}, modifiers {[x.type for x in m.modifiers]}")
scene = bpy.context.scene
hidden = [m.name for m in meshes if m.hide_viewport]
for m in meshes:
    m.hide_viewport = False  # hidden meshes are not evaluated otherwise
if hidden:
    print(f'  hidden meshes (Visibility 0): {hidden}')
if anim is not None:
    a = arms[0]
    names = sorted(acts, key=lambda x: x.name)
    act = [x for x in acts][anim]
    a.animation_data_create()
    a.animation_data.action = act
    if hasattr(a.animation_data, 'action_slot') and act.slots:
        a.animation_data.action_slot = act.slots[0]
    print('  action', act.name)
    scene.render.fps = 60
    # the FBX importer puts time 0 on frame 1, the glTF importer on frame 0
    scene.frame_set(frame + (0 if fbx.lower().endswith(('.glb', '.gltf')) else 1))
else:
    for a in arms:
        if a.animation_data:
            a.animation_data.action = None
        for pb in a.pose.bones:
            pb.matrix_basis.identity()
    scene.frame_set(0)
dg = bpy.context.evaluated_depsgraph_get()
pts = []
for m in meshes:
    e = m.evaluated_get(dg)
    me = e.to_mesh()
    M = np.array(e.matrix_world)
    for v in me.vertices:
        p = M @ np.array([*v.co, 1.0])
        pts.append([p[0], p[2], -p[1]])
    e.to_mesh_clear()
P = np.array(pts) / (arms[0].matrix_world.to_scale()[0] if arms else 1.0)  # undo the cm -> m unit scale
O = np.array([list(map(float, l.split()[1:4])) for l in open(obj) if l.startswith('v ')])
d1, _ = cKDTree(O).query(P)
d2, _ = cKDTree(P).query(O)
print(f"  {len(P)} Blender vertices vs {len(O)} OBJ vertices: max distance {max(d1.max(), d2.max()):.6f} "
      f"(model size {np.ptp(O, axis=0).max():.1f})")
if verbose:
    print('  blender bbox', P.min(0).round(2), P.max(0).round(2))
    print('  obj bbox    ', O.min(0).round(2), O.max(0).round(2))
    for m in meshes:
        print('  ', m.name, [round(x, 3) for x in m.matrix_world.to_euler()], m.parent_type, m.vertex_groups[:3] and [g.name for g in m.vertex_groups[:5]])
