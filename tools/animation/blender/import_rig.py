# SPDX-License-Identifier: GPL-2.0-only
# Bring a Luclin rig into a family's .blend: its `chrdump --luclin --gltf` export and the held items it is shown with.
#
# Run inside the family's .blend (README.md "A new family's .blend"):
#   exec(open(path).read(), {"__file__": path})
#   import_rig("IKM", 8.0)              ~/blender/ikm/ikm.glb and ~/blender/ikm/held/ikm_it*.glb, at y = 8
#   import_rig("IKM", 8.0, folder=...)  the exports somewhere else
#
# The rig gets a scene of its own (`<CODE>`) and is linked into `scene` (DAM's) beside the others, at y. Its game
# clips become actions `<CODE>_<clip>` (fake users) and NLA tracks, all muted: the retarget grounds on the posed body,
# and an unmuted game clip lifts every build. The body mesh is `<CODE>_mesh` (the largest mesh: an export can carry a
# small bone shape too, which is dropped). Held items are `<CODE>_IT<n>`, hidden. A rig already there is left alone,
# and so is an item already there, so a second run only adds what is missing. Saves the .blend.

import bpy, os, re

_P = os.path.abspath(globals()["__file__"]) if globals().get("__file__") else \
    os.path.join(os.environ.get("HAILSTONE_ANIM_TOOLS", os.path.expanduser("~/blender/dam")), "import_rig.py")
_TOOLS = os.path.dirname(_P)
_bc = {"__file__": os.path.join(_TOOLS, "build_clips.py"), "__name__": "build_clips"}
exec(open(_bc["__file__"]).read(), _bc)
WORK = _bc["WORK"]

# The held items a family is checked with (the user's picks): sword IT166 in either hand, shield IT10533, bow IT12324,
# spear IT10028, and the caster's staff IT10750 with the rod IT12431 in the left hand. Each line: the export's file
# name after `<code>_`, the item's name after `<CODE>_`, then import_held's materials or point bone.
HELD = [("it166", "IT166", {"point": "R_POINT_TRACK"}),
        ("it166_l", "IT166_L", {"point": "L_POINT_TRACK"}),
        ("it10533", "IT10533", {"prefixes": ("IT10533",)}),
        ("it12324", "IT12324", {"prefixes": ("w37",)}),
        ("it10028", "IT10028", {"prefixes": ("IT10028", "ITGENHAFT", "ITGENPOM")}),
        ("it10750_12431", "IT10750", {"point": "R_POINT_TRACK"})]


def _import_body(code, y, glb, scene):
    A = bpy.data.actions
    dam = bpy.data.scenes[scene]
    before_a, before_o = set(A), set(bpy.data.objects)
    sc = bpy.data.scenes.get(code) or bpy.data.scenes.new(code)
    sc.render.fps = dam.render.fps
    bpy.context.window.scene = sc
    try:
        bpy.ops.import_scene.gltf(filepath=glb)
    finally:
        bpy.context.window.scene = dam
    new_a = [a for a in A if a not in before_a]
    for a in new_a:
        a.name = f"{code}_{re.sub(r'[.][0-9]{3}$', '', a.name)}"
        a.use_fake_user = True
    new_o = [o for o in bpy.data.objects if o not in before_o]
    arm = next(o for o in new_o if o.type == 'ARMATURE')
    arm.name = code
    # The body first: an export may carry a bone's display shape as a second, tiny mesh (the Iksar male's came first
    # once, and the retarget grounded on it).
    meshes = sorted((o for o in new_o if o.type == 'MESH'), key=lambda o: -len(o.data.vertices))
    for i, o in enumerate(meshes):
        o.name = f"{code}_mesh" if i == 0 else f"{code}_mesh{i}"
    ad = arm.animation_data
    if ad:
        ad.action = None
        for t in ad.nla_tracks:
            t.mute = True
    for pb in arm.pose.bones:
        pb.matrix_basis.identity()
    for o in [arm] + meshes:
        if o.name not in dam.collection.objects:
            dam.collection.objects.link(o)
    arm.location.y = y
    shape = bpy.data.objects.get(f"{code}_mesh1")
    if shape and len(shape.data.vertices) < 100:
        for pb in arm.pose.bones:
            if pb.custom_shape == shape:
                pb.custom_shape = None
        me = shape.data
        bpy.data.objects.remove(shape)
        if me.users == 0:
            bpy.data.meshes.remove(me)
    return {"actions": len(new_a), "bones": len(arm.data.bones), "body_vertices": len(meshes[0].data.vertices)}


def import_rig(code, y, folder=None, scene="DAM", save=True):
    """`code`'s export (`<folder>/<code>.glb`, lower case) into `scene` at `y`, with its held items from
    `<folder>/held/`. folder: by default `<code>` (lower case) beside the work folder (~/blender/ikm for IKM).
    Returns what was imported; an item that failed says why."""
    c = code.lower()
    folder = folder or os.path.join(os.path.dirname(os.path.normpath(WORK)), c)
    out = {}
    if bpy.data.objects.get(code):
        out["rig"] = "already there"
    else:
        out["rig"] = _import_body(code, y, os.path.join(folder, f"{c}.glb"), scene)
    held = os.path.join(folder, "held", f"{c}_")
    items = {}
    for file, name, how in HELD:
        if bpy.data.objects.get(f"{code}_{name}"):
            items[name] = "already there"
            continue
        try:
            x = _bc["import_held"](f"{held}{file}.glb", code, f"{code}_{name}", how.get("prefixes", ()),
                                  scene=scene, point=how.get("point"))
            items[name] = x.get("verts") if isinstance(x, dict) else x
        except Exception as e:  # a missing export or item: say so and go on with the rest
            items[name] = f"not imported: {str(e)[:120]}"
    # The rod: the caster's export holds it on the left hand (L_POINT), or on the shield's point on some rigs.
    if bpy.data.objects.get(f"{code}_IT12431"):
        items["IT12431"] = "already there"
    else:
        for point in ("L_POINT_TRACK", "SHIELD_POINT_TRACK"):
            try:
                x = _bc["import_held"](f"{held}it10750_12431.glb", code, f"{code}_IT12431", scene=scene, point=point)
                items["IT12431"] = x.get("verts") if isinstance(x, dict) else x
                if isinstance(items["IT12431"], int) and items["IT12431"] > 0:
                    break
            except Exception as e:
                items["IT12431"] = f"not imported: {str(e)[:120]}"
    out["items"] = items
    for o in bpy.data.objects:
        if o.name.startswith(f"{code}_IT"):
            o.hide_set(True)
    bpy.context.window.scene = bpy.data.scenes[scene]
    if save:
        bpy.ops.wm.save_mainfile()
    return out
