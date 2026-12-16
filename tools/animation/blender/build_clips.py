# SPDX-License-Identifier: GPL-2.0-only
# Build the pack's clips from clips.json: import each source from the library, retarget it onto the target rig with
# retarget_rpg.py, join the pieces of a joined clip, and bake it again on each rig of the same skeleton family.
#
# Run inside dam.blend:
#   exec(open(path).read(), {"__file__": path})
#   build()                              every clip in clips.json
#   build(["C05_RPG_1H_Up_S12"])         only these
#   build(..., reimport=True)            import the sources again even when dam.blend has them
#
# A new clip is added to clips.json (and to DAM.ini) first, then built from there, so the list stays the one record
# of how every clip was made.

import bpy, json, os

import os as _os
# Where these scripts are (the bone map sits beside them) and the work folder (the .blend, clips.json, the
# manifest). Exec a script with {"__file__": its path}; without one, HAILSTONE_ANIM_TOOLS or the work folder.
TOOLS = _os.path.dirname(_os.path.abspath(globals()["__file__"])) if globals().get("__file__") else \
    _os.environ.get("HAILSTONE_ANIM_TOOLS", _os.path.expanduser("~/blender/dam"))
WORK = _os.environ.get("HAILSTONE_ANIM_WORK", _os.path.expanduser("~/blender/dam"))
CLIPS_FILE = os.path.join(WORK, "clips.json")
exec(open(os.path.join(TOOLS, "retarget_rpg.py")).read())
exec(open(os.path.join(TOOLS, "eq_pose.py")).read())


def load_recipes():
    d = json.load(open(CLIPS_FILE))
    return d["library"], {c["name"]: c for c in d["clips"]}


def _import_clip(path, name):
    """The FBX's skeleton action, renamed `name` and kept; the FBX's objects are dropped."""
    A = bpy.data.actions
    keep_scene = bpy.context.window.scene
    tmp = bpy.data.scenes.new("TMP_IMPORT")
    bpy.context.window.scene = tmp
    bo, ba = set(bpy.data.objects), set(A)
    bpy.ops.import_scene.fbx(filepath=path)
    no = [o for o in bpy.data.objects if o not in bo]
    na = [a for a in A if a not in ba]
    act = next(o for o in no if o.type == 'ARMATURE').animation_data.action
    if A.get(name):
        A.remove(A[name])
    act.name = name
    act.use_fake_user = True
    for o in no:
        bpy.data.objects.remove(o)
    for a in na:
        if a != act and a.users == 0:
            A.remove(a)
    bpy.context.window.scene = keep_scene
    bpy.data.scenes.remove(tmp)
    for m in [m for m in bpy.data.meshes if m.users == 0]:
        bpy.data.meshes.remove(m)
    for d in [d for d in bpy.data.armatures if d.users == 0]:
        bpy.data.armatures.remove(d)
    return act


def _source(library, src, src_action, reimport):
    A = bpy.data.actions
    if reimport or src_action not in A:
        return _import_clip(library + src, src_action)
    return A[src_action]


def _curves(act):
    out = {}
    for layer in act.layers:
        for strip in layer.strips:
            for cb in strip.channelbags:
                for fc in cb.fcurves:
                    out[(fc.data_path, fc.array_index)] = fc
    return out


def copy_for(name, code, target="DAM"):
    """`name` again as `<code>_<name>` for a rig whose bones are the target's with its code (ELM's for DAM's)."""
    A = bpy.data.actions
    out = f"{code}_{name}"
    if A.get(out):
        A.remove(A[out])
    c = A[name].copy()
    c.name = out
    c.use_fake_user = True
    for layer in c.layers:
        for strip in layer.strips:
            for cb in strip.channelbags:
                for g in cb.groups:
                    if g.name.startswith(target):
                        g.name = code + g.name[len(target):]
                for fc in cb.fcurves:
                    fc.data_path = fc.data_path.replace(f'pose.bones["{target}', f'pose.bones["{code}')
    return c


def _build_joined(r, library, reimport, opts, target="DAM", out=None):
    """Pieces baked on the lower of their grounds, each piece's keys after the last one's; the source pieces are
    joined the same way, for showing beside it."""
    A = bpy.data.actions
    step = bpy.data.scenes["DAM"].render.fps / 30.0
    # The pieces bake under temporary names: give them the clip's own straightening and weapon adjust, which
    # retarget() would otherwise look up by the temporary name.
    name = r["name"]
    opts = dict(opts)
    opts.setdefault("straighten", CLIP_STRAIGHTEN.get(
        name, STRAIGHTEN_UP if "_Up" in name and name.startswith(STRAIGHTEN_CODES) else 0.0))
    if "weapon_adjust" not in opts and name in CLIP_WEAPON_ADJUST:
        opts["weapon_adjust"] = CLIP_WEAPON_ADJUST[name]
    pieces = []
    for i, p in enumerate(r["join"]):
        src = _source(library, p["src"], p["src_action"], reimport)
        kw = dict(opts)
        if "frames" in p:
            kw["src_frames"] = tuple(p["frames"])
        pieces.append((src, kw, f"_tmp_join_{i}"))
    infos = [retarget(src.name, tmp, target=target, **kw) for src, kw, tmp in pieces]
    lift = min(i["ground_lift"] for i in infos)
    infos = [retarget(src.name, tmp, ground_lift=lift, target=target, **kw) for src, kw, tmp in pieces]

    name = out or r["name"]
    if A.get(name):
        A.remove(A[name])
    J = A[pieces[0][2]].copy()
    J.name = name
    J.use_fake_user = True
    cj = _curves(J)
    off = infos[0]["keys"] * step
    for (src, kw, tmp), info in list(zip(pieces, infos))[1:]:
        for k, fc in _curves(A[tmp]).items():
            for kp in fc.keyframe_points:
                cj[k].keyframe_points.insert(kp.co[0] + off, kp.co[1], options={'FAST'})
        off += info["keys"] * step
    for fc in cj.values():
        fc.update()
    for _, _, tmp in pieces:
        A.remove(A[tmp])

    sname = r["src_action"]
    if A.get(sname):
        A.remove(A[sname])
    S = pieces[0][0].copy()
    S.name = sname
    S.use_fake_user = True
    cs = _curves(S)
    first = r["join"][0]
    cut = first["frames"][1] if "frames" in first else int(pieces[0][0].frame_range[1])
    for fc in cs.values():
        for kp in reversed(list(fc.keyframe_points)):
            if kp.co[0] > cut + 0.5:
                fc.keyframe_points.remove(kp)
    at = cut
    for (src, kw, _), p in list(zip(pieces, r["join"]))[1:]:
        for k, fc in _curves(src).items():
            if k in cs:
                for kp in fc.keyframe_points:
                    cs[k].keyframe_points.insert(kp.co[0] + at, kp.co[1], options={'FAST'})
        at += p["frames"][1] if "frames" in p else int(src.frame_range[1])
    for fc in cs.values():
        fc.update()
    return {"keys": sum(i["keys"] for i in infos), "ground_lift": lift}


def _build_posed(r, recipes, target="DAM", prefix=None):
    """A clip built from another one (`from`, built first when it is not in dam.blend), reposed with eq_pose.py.
    prefix: build_family's; the base clip and the result are `<prefix>_<name>`, the game clip `<target>_<arm>`."""
    A = bpy.data.actions
    base = f"{prefix}_{r['from']}" if prefix else r["from"]
    if base not in A:
        if prefix:
            build_family(target, [r["from"]], prefix=prefix)
        else:
            build([base], copies=(), save=False)
    pose = r.get("pose", {})
    name = f"{prefix}_{r['name']}" if prefix else r["name"]
    if "arm" in pose:
        eq_arm(base, name, pose["arm"] if target == "DAM" else f"{target}_{pose['arm']}", target=target)
    else:
        if A.get(name):
            A.remove(A[name])
        c = A[base].copy()
        c.name = name
        c.use_fake_user = True
    if pose.get("match_shoulder"):
        match_shoulder(name, base, target=target)
    if "sword_aim" in pose:
        hang_sword(name, target=target, aim=tuple(pose["sword_aim"]))
    if pose.get("mirror_left"):
        mirror_arm(name, target=target)
    if "mirror_right" in pose:
        m = pose["mirror_right"]
        mirror_arm(name, target=target, to="R", phase=m.get("phase", 0.0), points=m.get("points", False))
    _lay_items(name, pose, target)
    return {"keys": None, "ground_lift": None}


def _lay_items(name, pose, target="DAM"):
    """pose "cancel_turn": true takes a turn-in-place clip's turn out of the hips (eq_pose.cancel_turn: the game
    turns the spawn itself). pose "aim_point": [{point, aim, ramp?, item?}, ...]: an item turned on its point
    (eq_pose.aim_point), such as a dual wielder's left sword laid across the lap while seated. pose "step_swing":
    a gain: a swing added to the right arm in step with the right leg (eq_pose.step_swing). Any recipe may carry them after its
    retarget."""
    if pose.get("cancel_turn"):
        cancel_turn(name, target=target)
    if "step_swing" in pose:
        step_swing(name, gain=pose["step_swing"], target=target)
    if "narrow_stance" in pose:
        narrow_stance(name, keep=pose["narrow_stance"], target=target)
    for a in pose.get("aim_point", []):
        aim_point(name, point=a.get("point", "L_POINT"), aim=tuple(a["aim"]), target=target,
                  ramp=tuple(a["ramp"]) if a.get("ramp") else None, item=a.get("item", "_IT166_L"))


def _partner(name, bones):
    for a, b in (("Left_", "Right_"), ("Right_", "Left_")):
        if name.startswith(a) and b + name[len(a):] in bones:
            return b + name[len(a):]
    for a, b in (("_l", "_r"), ("_r", "_l")):
        if name.endswith(a) and name[:-len(a)] + b in bones:
            return name[:-len(a)] + b
    return name


def mirror_action(src, out, rig="Skeleton", scene="DAM"):
    """`src` (an action of the source rig) mirrored left for right: each bone takes its partner's pose reflected
    across the rig's X (its lateral axis), with each bone's own rest axes kept. The library has no left-hand
    weapon clips; a mirrored one-hand attack swings with the left hand (weapon_l takes weapon_r's motion)."""
    from mathutils import Matrix, Quaternion
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    S = sc.objects[rig]
    ad = S.animation_data
    keep = (ad.action, ad.action_slot)
    mutes = [(t, t.mute) for t in ad.nla_tracks]
    for t, _ in mutes:
        t.mute = True
    ad.action = A[src]
    ad.action_slot = A[src].slots[0]
    X = Matrix.Diagonal((-1.0, 1.0, 1.0, 1.0))
    names = [b.name for b in S.data.bones]
    rest = {n: S.data.bones[n].matrix_local for n in names}
    part = {n: _partner(n, rest) for n in names}
    corr = {n: (X @ rest[part[n]] @ X).inverted() @ rest[n] for n in names}
    keys = sorted({kp.co[0] for fc in _curves(A[src]).values() for kp in fc.keyframe_points})
    poses = []
    for f in keys:
        sc.frame_set(int(f), subframe=f - int(f))
        M = {n: S.pose.bones[n].matrix.copy() for n in names}
        poses.append({n: X @ M[part[n]] @ X @ corr[n] for n in names})
    ad.action = keep[0]
    if keep[0] is not None:
        ad.action_slot = keep[1]
    for t, m in mutes:
        t.mute = m
    if A.get(out):
        A.remove(A[out])
    act = A.new(out)
    act.use_fake_user = True
    slot = act.slots.new('OBJECT', rig)
    layer = act.layers.new("Layer")
    strip = layer.strips.new(type='KEYFRAME')
    cb = strip.channelbag(slot, ensure=True)
    prev = {}
    for n in names:
        b = S.data.bones[n]
        dp = f'pose.bones["{n}"]'
        fl = [cb.fcurves.new(dp + ".location", index=i, group_name=n) for i in range(3)]
        fr = [cb.fcurves.new(dp + ".rotation_quaternion", index=i, group_name=n) for i in range(4)]
        for f, P in zip(keys, poses):
            if b.parent:
                pn = b.parent.name
                basis = (rest[pn].inverted() @ rest[n]).inverted() @ P[pn].inverted() @ P[n]
            else:
                basis = rest[n].inverted() @ P[n]
            loc, q, _ = basis.decompose()
            if n in prev and prev[n].dot(q) < 0:
                q = -q
            prev[n] = q
            for i in range(3):
                fl[i].keyframe_points.insert(f, loc[i], options={'FAST'})
            for i in range(4):
                fr[i].keyframe_points.insert(f, q[i], options={'FAST'})
        for fc in fl + fr:
            fc.update()
    return act


def make_mirrored_item(item="SRC_Sword", out="SRC_Sword_L", rig="Skeleton", scene="DAM"):
    """A left-hand copy of a pack item on the source rig: its mesh reflected, placed on the partner bone at the
    mirror (across the rig's X) of where `item` sits at rest. L_POINT calibrated against it holds the EQ item as
    the mirror of R_POINT's (the pack's own items are all right-handed)."""
    from mathutils import Matrix
    sc = bpy.data.scenes[scene]
    S = sc.objects[rig]
    src = bpy.data.objects[item]
    bone = src.parent_bone
    other = _partner(bone, S.data.bones)
    X = Matrix.Diagonal((-1.0, 1.0, 1.0, 1.0))
    Xl = Matrix.Diagonal((-1.0, 1.0, 1.0, 1.0))
    sc.frame_set(sc.frame_current)
    pose_r = S.pose.bones[bone].matrix
    off_r = pose_r.inverted() @ S.matrix_world.inverted() @ src.matrix_world
    rest_arm = X @ S.data.bones[bone].matrix_local @ off_r @ Xl
    off_l = S.data.bones[other].matrix_local.inverted() @ rest_arm
    if bpy.data.objects.get(out):
        bpy.data.objects.remove(bpy.data.objects[out])
    me = src.data.copy()
    me.name = out
    me.transform(Xl)
    me.flip_normals()
    o = bpy.data.objects.new(out, me)
    for c in src.users_collection:
        c.objects.link(o)
    o.parent = S
    o.parent_type = 'BONE'
    o.parent_bone = other
    bpy.context.view_layer.update()
    o.matrix_world = S.matrix_world @ S.pose.bones[other].matrix @ off_l
    return o


def _clear_chain():
    """show_clip.py's chain (an NLA track on DAM and ELM) would play under the clip being baked and move the ground
    the retarget measures: take it off before building."""
    for n in ("DAM", "ELM"):
        o = bpy.data.objects.get(n)
        if o and o.animation_data:
            for t in [t for t in o.animation_data.nla_tracks if t.name.startswith("chain")]:
                o.animation_data.nla_tracks.remove(t)


def build(names=None, copies=("ELM",), reimport=False, save=True):
    _clear_chain()
    library, recipes = load_recipes()
    names = list(recipes) if names is None else names
    out = {}
    for n in names:
        r = recipes[n]
        opts = dict(r.get("options", {}))
        if "from" in r:
            info = _build_posed(r, recipes)
        elif "join" in r:
            info = _build_joined(r, library, reimport, opts)
        elif r.get("mirror"):
            # the left hand's: the source mirrored first; L_POINT is calibrated on the mirrored pack sword
            src = _source(library, r["src"], r["src_action"], reimport)
            if "SRC_Sword_L" not in bpy.data.objects:
                make_mirrored_item()
            mirror_action(src.name, src.name + "_M")
            info = retarget(src.name + "_M", n, **opts)
        else:
            _source(library, r["src"], r["src_action"], reimport)
            info = retarget(r["src_action"], n, **opts)
        if "pose" in r and "from" not in r:
            _lay_items(n, r["pose"])
        robe_follow(n, target="DAM")  # last: it reads the legs as posed
        # Each other rig of the family is baked on its own body (build_family), not copied: per-frame grounding
        # depends on the body, so a copy of DAM's floats or sinks on another rig.
        for code in copies:
            build_family(code, [n])
        out[n] = {"keys": info["keys"], "ground_lift": info["ground_lift"]}
    if save:
        bpy.ops.wm.save_mainfile()
    return out


# Rigs whose two-handed clips take DAM's left-hand grip (eq_pose.grip_from): built as DAM is, their left hand closed
# on air short of the hilt (the ogre female's shoulders are 1.64 apart, DAM's 1.15), and the short races' arms
# fall short of it; the human and Erudite males' left hand sat 0.87 from the right on the hilt, the barbarian male's
# 0.93, the Iksar male's 0.85, the Vah Shir male's 0.90, DAM's 0.58; the Vah Shir female's 0.69, her hand 0.38 to
# 0.49 off the hilt's line where DAM's is 0.31 to 0.36. The elves' and the human, Erudite, barbarian and Iksar
# females' builds match DAM's and keep their own.
GRIP_RIGS = ("OGF", "OGM", "TRF", "TRM", "DWF", "DWM", "HOF", "HOM", "GNF", "GNM", "HUM", "ERM", "BAM", "IKM", "KEM", "KEF")


def two_handed(name):
    """A clip holding one item in both hands: the two-handed sword's and the two-handed spear's."""
    return "_2H_" in name or "_SP2_" in name


def build_family(code, names=None, prefix=None, save=False):
    """The recipes baked straight onto another rig of DAM's family (`code`: ELM), named `<prefix>_<clip>` (prefix
    defaults to the code). The per-clip rules go by the plain clip name. The rig's game-clip NLA tracks keep their
    mutes. Use another prefix (ELMX) to compare against build()'s ELM_ copies."""
    prefix = prefix or code
    library, recipes = load_recipes()
    names = list(recipes) if names is None else names
    O = bpy.data.objects[code]
    mutes = [(t, t.mute) for t in O.animation_data.nla_tracks] if O.animation_data else []
    # the active action put back too: a baked clip left active overrides the rig's NLA (show_chain's loop)
    active = O.animation_data.action if O.animation_data else None
    out = {}
    try:
        for n in names:
            r = recipes[n]
            opts = dict(r.get("options", {}))
            o = f"{prefix}_{n}"
            if "from" in r:
                info = _build_posed(r, recipes, target=code, prefix=prefix)
            elif "join" in r:
                info = _build_joined(r, library, False, opts, target=code, out=o)
            elif r.get("mirror"):
                src = _source(library, r["src"], r["src_action"], False)
                if "SRC_Sword_L" not in bpy.data.objects:
                    make_mirrored_item()
                if src.name + "_M" not in bpy.data.actions:
                    mirror_action(src.name, src.name + "_M")
                info = retarget(src.name + "_M", o, target=code, rules_name=n, **opts)
            else:
                _source(library, r["src"], r["src_action"], False)
                info = retarget(r["src_action"], o, target=code, rules_name=n, **opts)
            if "pose" in r and "from" not in r:
                _lay_items(o, r["pose"], code)
            if code in SHIELD_TILT:
                tilt_point(o, code, "SHIELD_POINT", *SHIELD_TILT[code])
            if code in GRIP_RIGS and two_handed(n) and n in bpy.data.actions:
                grip_from(o, code, n)  # DAM's left hand on the hilt, reached on this body
            robe_follow(o, target=code)
            if tail_from_game(o, code):  # the game's own tail motion for this slot (Iksar, Vah Shir)
                tail_floor(o, code)  # and its tip kept out of the floor
                if n.startswith("D05"):
                    tail_lay(o, code)  # a death ends with the tail laid down to the floor
            out[n] = {"keys": info["keys"], "ground_lift": info["ground_lift"]}
    finally:
        for t, m in mutes:
            t.mute = m
        if O.animation_data:
            O.animation_data.action = active
    if save:
        bpy.ops.wm.save_mainfile()
    return out


def sources():
    """Retargeted clip -> the source action shown beside it (show_clip.py)."""
    return {n: r["src_action"] + ("_M" if r.get("mirror") else "") for n, r in load_recipes()[1].items()}


def import_held(glb, target, out_name, prefixes=(), scene="DAM", point=None):
    """A held item from a `chrdump --primary/--secondary N --gltf` export: the faces whose material starts with one
    of `prefixes` (an item may be several parts: a spear's blade, haft and pommel), kept as a mesh skinned to
    `target`'s point bone as exported. The export's body and armature are dropped.
    point: instead of materials, the faces skinned to that bone (`target` + point, "R_POINT_TRACK"), for items whose
    materials have no useful name ("Material #1"), or an export holding two items."""
    import bmesh
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    prefixes = tuple(prefixes)
    tmp = bpy.data.scenes.new("TMP_IMPORT")
    bpy.context.window.scene = tmp
    bo, ba = set(bpy.data.objects), set(A)
    try:
        bpy.ops.import_scene.gltf(filepath=glb)
        no = [o for o in bpy.data.objects if o not in bo]
        arm_i = next(o for o in no if o.type == 'ARMATURE')
        if point:
            mesh_o = next(o for o in no if o.type == 'MESH' and (target + point) in o.vertex_groups)
        else:
            mesh_o = next(o for o in no if o.type == 'MESH' and
                          any(m and m.name.startswith(prefixes) for m in o.data.materials))
        rel = arm_i.matrix_world.inverted() @ mesh_o.matrix_world
        me = mesh_o.data.copy()
        me.name = out_name
        bm = bmesh.new()
        bm.from_mesh(me)
        if point:
            gi = mesh_o.vertex_groups[target + point].index
            dl = bm.verts.layers.deform.verify()
            on = lambda v: v[dl].get(gi, 0.0) > 0.5
            bmesh.ops.delete(bm, geom=[f for f in bm.faces if not all(on(v) for v in f.verts)], context='FACES')
            keep = {f.material_index for f in bm.faces}
        else:
            keep = {i for i, m in enumerate(me.materials) if m and m.name.startswith(prefixes)}
            bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.material_index not in keep], context='FACES')
        bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context='VERTS')
        bm.to_mesh(me)
        bm.free()
        for i in reversed(range(len(me.materials))):
            if i not in keep:
                me.materials.pop(index=i)
        if bpy.data.objects.get(out_name):
            bpy.data.objects.remove(bpy.data.objects[out_name])
        o = bpy.data.objects.new(out_name, me)
        for vg in mesh_o.vertex_groups:
            o.vertex_groups.new(name=vg.name)
        sc.collection.objects.link(o)
        arm = bpy.data.objects[target]
        o.parent = arm
        o.matrix_parent_inverse.identity()
        o.matrix_basis = rel
        o.modifiers.new("Armature", 'ARMATURE').object = arm
    finally:
        for x in [o for o in bpy.data.objects if o not in bo and o.name != out_name]:
            bpy.data.objects.remove(x)
        for a in [a for a in A if a not in ba]:
            A.remove(a)
        bpy.context.window.scene = sc
        bpy.data.scenes.remove(tmp)
        for m in [m for m in bpy.data.meshes if m.users == 0]:
            bpy.data.meshes.remove(m)
        for d in [d for d in bpy.data.armatures if d.users == 0]:
            bpy.data.armatures.remove(d)
        for m in [m for m in bpy.data.materials if m.users == 0]:
            bpy.data.materials.remove(m)
    used = {o.vertex_groups[g.group].name for v in o.data.vertices for g in v.groups if g.weight > 0}
    return {"verts": len(o.data.vertices), "bones": sorted(used), "dims": [round(x, 2) for x in o.dimensions]}
