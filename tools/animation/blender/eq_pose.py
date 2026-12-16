# SPDX-License-Identifier: GPL-2.0-only
# Fit a retargeted clip's held arm to the game's own stance (exec'd after build_clips.py, which gives _curves and A).
#
#   eq_arm(base, out, native)      `base` copied as `out`, its right arm (clavicle to R_POINT, fingers, robe and
#                                  deltoid bones) taken from the game's own clip `native` (P01B: the B idle, the stance
#                                  after standing up), stretched over the clip's length.
#                                  phase: a fraction of the native cycle to start at (lines a walk's arm swing up
#                                  with the clip's steps).
#   wrist_like(act, stand, native) the right hand turned at every key by the same local turn that `stand` (a clip
#                                  made by hang_sword) gives `native`'s hand: a walk keeps its arm swing, its sword
#                                  lowered as much as the stand's.
#   hang_sword(act, aim=...)       the right hand turned at each key so R_POINT's +X (the weapon's head) points along
#                                  `aim`, a world direction (DAM faces +X, its right side is -Y, +Z up).
#   lower_swing(act, low, keep)    a walk's blade pitch squeezed: its lowest point put at `low` degrees, `keep` of
#                                  its swing above that kept (the stand's angle with a little swing).
#   step_swing(act, gain)          a swing added to a right arm held still (a combat-guard walk or run): the
#                                  upper arm turned at the shoulder, back as the right leg goes forward, by
#                                  `gain` times the thigh's swing.
#   narrow_stance(act, keep)       a lunge's back foot drawn in under the body (`keep` of its distance behind the
#                                  hips), the leg bending to reach it, the foot keeping its angle on the floor.
#   tail_from_game(act, target)    a tail (the Iksar's, the Vah Shir's) moved as in the game's own clip for the same
#                                  slot, its root keeping the game's angle to the hips.
#   tail_floor(act, target)        the tail's root turned up where its tip would go into the floor.
#   tail_lay(act, target)          a death's tail laid straight back from the hips, down to the floor at the tip.
#   robe_follow(act)               the robe's six chains (ROBEPOINT bones) turned with the thighs at every key, so a
#                                  skirt or robe moves with the legs instead of hanging still while they pass through.

import bpy, math
from mathutils import Vector

ARM_R = ["BICLAVR", "BIBICEPR", "FOFOREARMR", "FIHANDR", "FITHUMBR1", "FITHUMBR2", "FIFINGERR1", "FIFINGERR2",
         "R_POINT", "FOROBEARMR1", "FOROBEARMR2", "FOROBEARMR3", "FOROBEARMR4", "GAUNTR_POINT", "BIDELTR01",
         "BIDELTR02", "BIDELTR03", "SHOULDR_POINT"]


def eq_arm(base, out, native, target="DAM", phase=0.0):
    A = bpy.data.actions
    bones = {f'pose.bones["{target}{b}_TRACK"]' for b in ARM_R}
    if A.get(out):
        A.remove(A[out])
    N = A[native]
    nat = _curves(N)
    n0, n1 = N.frame_range
    C = A[base].copy()
    C.name = out
    C.use_fake_user = True
    cb = C.layers[0].strips[0].channelbags[0]
    keys = sorted({kp.co[0] for fc in cb.fcurves for kp in fc.keyframe_points})
    f0, f1 = keys[0], keys[-1]
    for fc in [fc for fc in cb.fcurves if fc.data_path.rsplit(".", 1)[0] in bones]:
        cb.fcurves.remove(fc)
    for (dp, i), nf in nat.items():
        if dp.rsplit(".", 1)[0] not in bones:
            continue
        fc = cb.fcurves.new(dp, index=i, group_name=dp.split('"')[1])
        for f in keys:
            u = ((f - f0) / (f1 - f0) + phase) % 1.0 if phase else (f - f0) / (f1 - f0)
            fc.keyframe_points.insert(f, nf.evaluate(n0 + u * (n1 - n0)), options={'FAST'})
        fc.update()
    return C


def tail_bones(target):
    """The rig's tail chain (the Iksar's and Vah Shir's), root first; empty for a rig without one."""
    o = bpy.data.objects[target]
    return [b.name for b in o.data.bones if "TAIL" in b.name]


def tail_from_game(act_name, target, native=None, hips="PEPELVIS", scene="DAM"):
    """The tail's turns in `act_name` taken from the game's own clip for the same slot (`<target>_<slot>`, the slot
    being the clip name's first part, C05 for C05_RPG_1H_Base_CCombo3), stretched over the clip's length; the stand
    (P01) where the rig has no clip for that slot. The tail's root keeps the angle to `hips` it has in the game's
    clip; the bones after it take the game's own turns. Returns the game clip used, or None for a rig without a tail.
    Why: the library rig has no tail, and a tail held still hangs from the chest through every lean, its tip in the
    floor in a lunge (the Iksar male's 0.45 below it). The root hangs from the chest too, and the library's clips bend
    the chest otherwise than the game's: with the game's turns alone, the walk's tip went 0.25 into the floor and a
    two-handed swing's 0.52."""
    A = bpy.data.actions
    tail = tail_bones(target)
    if not tail:
        return None
    if native is None:
        import re
        parts = act_name.split("_")  # "<prefix>_<slot>_RPG_...", or "<slot>_RPG_..." unprefixed
        slot = parts[0] if re.fullmatch(r"[A-Z]\d\d", parts[0]) else parts[1]
        native = f"{target}_{slot}"
        if native not in A:
            native = f"{target}_P01"
    N = A[native]
    nat = _curves(N)
    n0, n1 = N.frame_range
    act = A[act_name]
    cb = act.layers[0].strips[0].channelbags[0]
    keys = sorted({kp.co[0] for fc in cb.fcurves for kp in fc.keyframe_points})
    f0, f1 = keys[0], keys[-1]
    frames = [f0 + k for k in range(int(f1 - f0) + 1)] if f1 > f0 else [f0]
    paths = {f'pose.bones["{b}"].rotation_quaternion' for b in tail}
    for fc in [fc for fc in cb.fcurves if fc.data_path in paths]:
        cb.fcurves.remove(fc)
    def game_frame(f):
        return n0 + ((f - f0) / (f1 - f0) if f1 > f0 else 0.0) * (n1 - n0)

    for (dp, i), nf in nat.items():
        if dp not in paths:
            continue
        fc = cb.fcurves.new(dp, index=i, group_name=dp.split('"')[1])
        for f in frames:
            fc.keyframe_points.insert(f, nf.evaluate(game_frame(f)), options={'FAST'})
        fc.update()
    # the root against the hips: its pose in the game's clip at that moment, carried onto this clip's hips
    o = bpy.data.objects[target]
    hb = f"{target}{hips}_TRACK"
    if hb not in o.pose.bones:
        return native
    sc = bpy.data.scenes[scene]
    ad = o.animation_data
    keep = (ad.action, ad.action_slot, ad.use_nla, sc.frame_current)
    pb, hp = o.pose.bones[tail[0]], o.pose.bones[hb]
    rel = {}
    try:
        ad.use_nla = False
        ad.action = N
        ad.action_slot = N.slots[0]
        for f in frames:
            sc.frame_float = game_frame(f)
            rel[f] = hp.matrix.inverted() @ pb.matrix
        ad.action = act
        ad.action_slot = act.slots[0]
        root = f'pose.bones["{tail[0]}"].rotation_quaternion'
        fcs = [next(fc for fc in cb.fcurves if fc.data_path == root and fc.array_index == i) for i in range(4)]
        for k, f in enumerate(frames):
            sc.frame_set(int(f))
            m = o.convert_space(pose_bone=pb, matrix=hp.matrix @ rel[f], from_space='POSE', to_space='LOCAL')
            q = m.to_quaternion()
            if k and q.dot(prev) < 0:
                q.negate()
            prev = q
            for i in range(4):
                kp = fcs[i].keyframe_points[k]
                kp.co[1] = kp.handle_left[1] = kp.handle_right[1] = q[i]
        for fc in fcs:
            fc.update()
    finally:
        ad.action = keep[0]
        if keep[0] is not None and keep[1] is not None:
            ad.action_slot = keep[1]
        ad.use_nla = keep[2]
        sc.frame_set(keep[3])
    return native


def tail_floor(act_name, target, floor=None, margin=0.02, passes=3, scene="DAM"):
    """The tail lifted out of the floor: at each key where a tail vertex is below `floor` + `margin`, the tail's root
    turned up about its own head, in the vertical plane through the lowest vertex, until that vertex is on it; other
    keys are untouched (the tail slides along the floor). floor: the lowest body vertex in the rig's own stand
    (`<target>_P01`, first frame). Run after tail_from_game; returns the largest lift, in degrees.
    Why: the library's sit puts the hips on the floor and its casts and swings lean further than the game's; the
    tail, carried from the game's clips, went up to 2 into the floor in a sit and 0.6 in a cast."""
    from mathutils import Matrix
    tail = tail_bones(target)
    if not tail:
        return 0.0
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    o = bpy.data.objects[target]
    me = bpy.data.objects[f"{target}_mesh"]
    gn = {g.index: g.name for g in me.vertex_groups}

    def top(v):
        return gn[max(v.groups, key=lambda g: g.weight).group] if v.groups else ""
    tv = [v.index for v in me.data.vertices if "TAIL" in top(v)]
    bv = [v.index for v in me.data.vertices if v.groups and "TAIL" not in top(v)]
    ad = o.animation_data
    keep = (ad.action, ad.action_slot, ad.use_nla, sc.frame_current)

    def verts(idx):
        dg = bpy.context.evaluated_depsgraph_get()
        e = me.evaluated_get(dg)
        m = e.to_mesh()
        W = me.matrix_world
        out = [W @ m.vertices[i].co for i in idx]
        e.to_mesh_clear()
        return out
    worst = 0.0
    try:
        ad.use_nla = False
        if floor is None:
            P = A[f"{target}_P01"]
            ad.action = P
            ad.action_slot = P.slots[0]
            sc.frame_set(int(P.frame_range[0]))
            floor = min(p.z for p in verts(bv))
        act = A[act_name]
        ad.action = act
        ad.action_slot = act.slots[0]
        cb = act.layers[0].strips[0].channelbags[0]
        root = f'pose.bones["{tail[0]}"].rotation_quaternion'
        fcs = [next(fc for fc in cb.fcurves if fc.data_path == root and fc.array_index == i) for i in range(4)]
        pb = o.pose.bones[tail[0]]
        W = o.matrix_world
        frames = [kp.co[0] for kp in fcs[0].keyframe_points]  # read first: fc.update() leaves the iterator stale
        for k, f in enumerate(frames):
            lift = 0.0
            for _ in range(passes):
                sc.frame_set(int(f))
                pts = verts(tv)
                low = min(pts, key=lambda p: p.z)
                if low.z >= floor + margin - 1e-4:
                    break
                r = W @ pb.head
                v = low - r
                h = Vector((v.x, v.y, 0.0))
                if h.length < 1e-4:
                    break
                R = v.length
                zt = floor + margin - r.z
                if zt / R >= 1.0:
                    zt = R * 0.999
                th = math.asin(zt / R) - math.atan2(v.z, h.length)
                axis = h.normalized().cross(Vector((0.0, 0.0, 1.0)))  # turning about it raises the far end
                Mw = Matrix.Translation(r) @ Matrix.Rotation(th, 4, axis) @ Matrix.Translation(-r)
                pose = W.inverted() @ Mw @ W @ pb.matrix
                q = o.convert_space(pose_bone=pb, matrix=pose, from_space='POSE', to_space='LOCAL').to_quaternion()
                if q.dot(pb.rotation_quaternion) < 0:
                    q.negate()
                for i in range(4):
                    kp = fcs[i].keyframe_points[k]
                    kp.co[1] = kp.handle_left[1] = kp.handle_right[1] = q[i]
                for fc in fcs:
                    fc.update()
                lift += abs(math.degrees(th))
            worst = max(worst, lift)
    finally:
        ad.action = keep[0]
        if keep[0] is not None and keep[1] is not None:
            ad.action_slot = keep[1]
        ad.use_nla = keep[2]
        sc.frame_set(keep[3])
    return round(worst, 1)


# tail_lay's settings per rig, over its defaults.
# - profile "hold" (the Vah Shir male): with the tail coming straight down from the hips his legs came through its
#   first bones on the death's last key; held near the hips' height and brought down toward the tip, they clear it.
TAIL_LAY = {"KEM": {"profile": "hold"}}


def tail_lay(act_name, target, start=0.6, floor=None, scene="DAM", ease=1.5, hips="PEPELVIS", profile=None):
    """A death's tail laid down to the floor by its last key: from `start` (a fraction of the clip) each tail bone,
    root first, is eased (smoothstep) toward its place on a straight tail that runs back from the hips (the way the
    rest pose's tail leaves `hips`, along the floor) and comes down gradually from the root to the floor at the tip:
    a joint's height over the floor is the root's times (1 - its share of the tail's length) ** `ease`, so the tip
    meets the floor softly; profile "hold" keeps it near the root's height first and brings it down toward the tip
    (1 - smoothstep of its share), clear of legs lying close behind the hips. TAIL_LAY gives a rig its own settings. Heights are to each bone's line, its tail's thickness above `floor` (the lowest body
    vertex in the rig's own stand, as tail_floor). Run after tail_from_game and tail_floor; returns the largest
    height of a tail joint off its place on the last key.
    Why: the game's death tails, carried onto the library's deaths, end curled up off the floor or through it; laid
    bone by bone, each keeping its own heading, the Vah Shir tails came out bent every way, and the root dropped
    steeply to the floor with the rest flat."""
    from mathutils import Matrix, Quaternion
    tail = tail_bones(target)
    if not tail:
        return None
    profile = profile or TAIL_LAY.get(target, {}).get("profile", "ease")

    def drop(t):  # the share of the root's height a joint keeps, `t` along the tail
        return 1.0 - t * t * (3.0 - 2.0 * t) if profile == "hold" else (1.0 - t) ** ease
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    o = bpy.data.objects[target]
    me = bpy.data.objects[f"{target}_mesh"]
    W = o.matrix_world
    Wi = W.inverted()
    bones = o.data.bones
    gn = {g.index: g.name for g in me.vertex_groups}

    def top(v):
        return gn[max(v.groups, key=lambda g: g.weight).group] if v.groups else ""
    # rest: each segment (head to the next head; the last to its vertices' far end) and its thickness
    rest_h = [bones[b].head_local.copy() for b in tail]
    tipv = [v.co.copy() for v in me.data.vertices if top(v) == tail[-1]]
    far = max(tipv, key=lambda p: (p - rest_h[-1]).length) if tipv else rest_h[-1] + (rest_h[-1] - rest_h[-2])
    rest_end = rest_h[1:] + [far]
    thick = []
    for i, b in enumerate(tail):
        a, e = rest_h[i], rest_end[i]
        ax = (e - a).normalized()
        ds = sorted(((p - a) - ax * (p - a).dot(ax)).length for v in me.data.vertices if top(v) == b for p in [v.co])
        thick.append(ds[int(len(ds) * 0.8)] if ds else 0.03)
    ad = o.animation_data
    keep = (ad.action, ad.action_slot, ad.use_nla, sc.frame_current)
    worst = 0.0
    try:
        ad.use_nla = False
        if floor is None:
            P = A[f"{target}_P01"]
            ad.action = P
            ad.action_slot = P.slots[0]
            sc.frame_set(int(P.frame_range[0]))
            dg = bpy.context.evaluated_depsgraph_get()
            e = me.evaluated_get(dg)
            m = e.to_mesh()
            floor = min((me.matrix_world @ v.co).z for v in m.vertices if "TAIL" not in top(me.data.vertices[v.index]))
            e.to_mesh_clear()
        act = A[act_name]
        ad.action = act
        ad.action_slot = act.slots[0]
        cb = act.layers[0].strips[0].channelbags[0]
        fcs = {b: [next(fc for fc in cb.fcurves if fc.data_path == f'pose.bones["{b}"].rotation_quaternion'
                        and fc.array_index == i) for i in range(4)] for b in tail}
        frames = [kp.co[0] for kp in fcs[tail[0]][0].keyframe_points]
        f0, f1 = frames[0], frames[-1]
        parent = o.pose.bones[tail[0]].parent
        rel = [bones[tail[0]].parent.matrix_local.inverted() @ bones[tail[0]].matrix_local] + \
              [bones[tail[i - 1]].matrix_local.inverted() @ bones[tail[i]].matrix_local for i in range(1, len(tail))]
        lens = [(rest_end[i] - rest_h[i]).length for i in range(len(tail))]
        total = sum(lens)
        reach = [sum(lens[:i + 1]) / total for i in range(len(tail))]  # each bone's end, as a share of the tail
        hp = o.pose.bones.get(f"{target}{hips}_TRACK")
        back_rest = far - rest_h[0]  # the rest tail's way out, root to tip
        for k, f in enumerate(frames):
            u = (f - f0) / (f1 - f0) if f1 > f0 else 1.0
            if u <= start:
                continue
            x = (u - start) / (1.0 - start)
            w = x * x * (3.0 - 2.0 * x)
            sc.frame_set(int(f), subframe=f - int(f))
            Mp = parent.matrix.copy()
            M = [o.pose.bones[b].matrix.copy() for b in tail]
            end = [M[i + 1].translation.copy() for i in range(len(tail) - 1)]
            end.append(M[-1] @ (bones[tail[-1]].matrix_local.inverted() @ far))
            head = None
            if hp is not None:
                turn = (hp.matrix @ bones[hp.name].matrix_local.inverted()).to_3x3()
                d = W.to_3x3() @ (turn @ back_rest)
                head = Vector((d.x, d.y, 0.0))
                head = head.normalized() if head.length > 1e-4 else None
            root_z = (W @ M[0].translation).z - floor - thick[0]
            for i in range(len(tail)):
                h = W @ M[i].translation
                seg = (W @ end[i]) - h
                L = seg.length
                hd = head
                if hd is None:
                    hd = Vector((seg.x, seg.y, 0.0))
                    if hd.length < 1e-4:
                        continue
                    hd.normalize()
                if L < 1e-5:
                    continue
                goal = floor + thick[i] + max(root_z, 0.0) * drop(reach[i])
                dz = max(-L, min(L, goal - h.z))
                want = hd * math.sqrt(max(L * L - dz * dz, 0.0)) + Vector((0.0, 0.0, dz))
                q = seg.rotation_difference(want)
                q = Quaternion().slerp(q, w) if w < 1.0 else q
                R = Matrix.Translation(h) @ q.to_matrix().to_4x4() @ Matrix.Translation(-h)
                Ra = Wi @ R @ W
                for j in range(i, len(tail)):
                    M[j] = Ra @ M[j]
                    end[j] = Ra @ end[j]
            for i, b in enumerate(tail):
                par = Mp if i == 0 else M[i - 1]
                qb = ((par @ rel[i]).inverted() @ M[i]).to_quaternion()
                if qb.dot(o.pose.bones[b].rotation_quaternion) < 0:
                    qb.negate()
                for c in range(4):
                    kp = fcs[b][c].keyframe_points[k]
                    kp.co[1] = kp.handle_left[1] = kp.handle_right[1] = qb[c]
            if k == len(frames) - 1:
                worst = max(abs((W @ end[i]).z - floor - thick[i] - max(root_z, 0.0) * drop(reach[i]))
                            for i in range(len(tail)))
        for b in tail:
            for fc in fcs[b]:
                fc.update()
    finally:
        ad.action = keep[0]
        if keep[0] is not None and keep[1] is not None:
            ad.action_slot = keep[1]
        ad.use_nla = keep[2]
        sc.frame_set(keep[3])
    return round(worst, 3)


def hang_sword(act_name, target="DAM", aim=(0.12, -0.05, -1.0), scene="DAM", pitch=None):
    """pitch: instead of `aim`, a function of the blade's pitch at a key (degrees, + up) giving the pitch wanted
    there; the blade keeps its heading."""
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    tr = ad.nla_tracks.get("chain")
    if tr:
        tr.mute = True
    act = A[act_name]
    ad.action = act
    ad.action_slot = act.slots[0]
    hb = f"{target}FIHANDR_TRACK"
    pb = D.pose.bones[hb]
    cv = _curves(act)
    dp = f'pose.bones["{hb}"].rotation_quaternion'
    keys = sorted({kp.co[0] for i in range(4) for kp in cv[(dp, i)].keyframe_points})
    W = D.matrix_world.to_3x3()
    aimv = Vector(aim).normalized()
    new = []
    for f in keys:
        sc.frame_set(int(f), subframe=f - int(f))
        Mp = D.matrix_world @ D.pose.bones[f"{target}R_POINT_TRACK"].matrix
        d = (Mp.to_3x3() @ Vector((1, 0, 0))).normalized()
        if pitch is not None:
            p = math.radians(pitch(math.degrees(math.asin(max(-1.0, min(1.0, d.z))))))
            h = Vector((d.x, d.y, 0.0)).normalized()
            aimv = (h * math.cos(p) + Vector((0, 0, math.sin(p)))).normalized()
        Ra = W.inverted() @ d.rotation_difference(aimv).to_matrix() @ W
        M = pb.matrix.to_3x3().normalized()
        q = pb.rotation_quaternion.copy() @ (M.inverted() @ Ra @ M).to_quaternion()
        q.normalize()
        new.append((f, q))
    for i in range(4):
        fc = cv[(dp, i)]
        fc.keyframe_points.clear()
        for f, q in new:
            fc.keyframe_points.insert(f, q[i], options={'FAST'})
        fc.update()
    if tr:
        tr.mute = False
    return len(new)


def match_shoulder(act_name, base, target="DAM", scene="DAM"):
    """The right clavicle of `act_name` taken back from `base` (the retargeted clip, whose shoulders mirror each
    other), the upper arm turned so it keeps its world angle at every key: the shoulder moves, the arm hangs as
    before; the joint is then put at the mirror of the left one. P01B rolls that clavicle forward, which looks warped beside the pack's shield shoulder."""
    from mathutils import Matrix
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    tr = ad.nla_tracks.get("chain")
    if tr:
        tr.mute = True
    act = A[act_name]
    ad.action = act
    ad.action_slot = act.slots[0]
    cv = _curves(act)
    clav = f'pose.bones["{target}BICLAVR_TRACK"]'
    bicep = f"{target}BIBICEPR_TRACK"
    pb = D.pose.bones[bicep]
    bq = f'pose.bones["{bicep}"].rotation_quaternion'
    keys = sorted({kp.co[0] for i in range(4) for kp in cv[(bq, i)].keyframe_points})
    want = []
    for f in keys:
        sc.frame_set(int(f), subframe=f - int(f))
        want.append(pb.matrix.to_quaternion())
    bc = _curves(A[base])
    for (dp, i), fc in cv.items():
        if dp.rsplit(".", 1)[0] == clav:
            src = bc[(dp, i)]
            fc.keyframe_points.clear()
            for kp in src.keyframe_points:
                fc.keyframe_points.insert(kp.co[0], kp.co[1], options={'FAST'})
            fc.update()
    # The shoulder joint put at the mirror of the left one (across the chest's Y: DAM faces +X), at every key.
    cpb = D.pose.bones[f"{target}BICLAVR_TRACK"]
    cq = f"{clav}.rotation_quaternion"
    ckeys = sorted({kp.co[0] for i in range(4) for kp in cv[(cq, i)].keyframe_points})
    W = D.matrix_world
    W3 = W.to_3x3()
    cnew = []
    for f in ckeys:
        sc.frame_set(int(f), subframe=f - int(f))
        w = lambda b: W @ D.pose.bones[f"{target}{b}_TRACK"].matrix.translation
        c, b, lb, ch = w("BICLAVR"), w("BIBICEPR"), w("BIBICEPL"), w("CHCHEST2")
        t = Vector((lb.x, 2 * ch.y - lb.y, lb.z))
        Ra = W3.inverted() @ (b - c).rotation_difference(t - c).to_matrix() @ W3
        M = cpb.matrix.to_3x3().normalized()
        q = cpb.rotation_quaternion.copy() @ (M.inverted() @ Ra @ M).to_quaternion()
        q.normalize()
        cnew.append((f, q))
    for i in range(4):
        fc = cv[(cq, i)]
        fc.keyframe_points.clear()
        for f, q in cnew:
            fc.keyframe_points.insert(f, q[i], options={'FAST'})
        fc.update()
    new = []
    for f, q in zip(keys, want):
        sc.frame_set(int(f), subframe=f - int(f))
        pb.matrix = Matrix.LocRotScale(pb.matrix.translation, q, pb.matrix.to_scale())
        new.append(pb.rotation_quaternion.copy())
    for i in range(4):
        fc = cv[(bq, i)]
        fc.keyframe_points.clear()
        for f, q in zip(keys, new):
            fc.keyframe_points.insert(f, q[i], options={'FAST'})
        fc.update()
    if tr:
        tr.mute = False
    return len(new)


def wrist_like(act_name, stand, native, target="DAM"):
    A = bpy.data.actions
    dp = f'pose.bones["{target}FIHANDR_TRACK"].rotation_quaternion'
    from mathutils import Quaternion
    def q_at(act, f):
        cv = _curves(A[act])
        return Quaternion([cv[(dp, i)].evaluate(f) for i in range(4)]).normalized()
    f = A[stand].frame_range[0]
    off = q_at(native, A[native].frame_range[0]).inverted() @ q_at(stand, f)
    cv = _curves(A[act_name])
    keys = sorted({kp.co[0] for i in range(4) for kp in cv[(dp, i)].keyframe_points})
    new = []
    for k in keys:
        q = q_at(act_name, k) @ off
        q.normalize()
        new.append((k, q))
    for i in range(4):
        fc = cv[(dp, i)]
        fc.keyframe_points.clear()
        for k, q in new:
            fc.keyframe_points.insert(k, q[i], options={'FAST'})
        fc.update()
    return off


def lower_swing(act_name, low=-37.0, keep=0.35, target="DAM", scene="DAM"):
    """Two passes: the pitches measured (by a no-op hang), then each key's pitch mapped onto low + keep * (p - min)."""
    seen = []
    hang_sword(act_name, target=target, scene=scene, pitch=lambda p: (seen.append(p), p)[1])
    pmin = min(seen)
    hang_sword(act_name, target=target, scene=scene, pitch=lambda p: low + keep * (p - pmin))
    return pmin, max(seen)


def step_swing(act_name, gain=0.25, target="DAM", scene="DAM", arm="BIBICEPR", leg="THTHIGHR", knee="CACALFR"):
    """A swing added to an arm held still (a combat-guard walk or run): at every key the upper arm is turned at the
    shoulder about the body's side-to-side axis by `gain` times the same-side thigh's swing away from its average,
    the other way round, so the arm goes back as that leg goes forward. 0.25 gives a +-27 degree leg swing a +-7
    degree arm swing. Returns the largest arm turn added, in degrees."""
    from mathutils import Matrix
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    act = A[act_name]
    keep = (ad.action, ad.action_slot if ad.action else None, ad.use_nla, sc.frame_current)
    ad.use_nla = False
    ad.action = act
    ad.action_slot = act.slots[0]
    ab, lb = f"{target}{arm}_TRACK", f"{target}{leg}_TRACK"
    pa, pl, pk = D.pose.bones[ab], D.pose.bones[lb], D.pose.bones[f"{target}{knee}_TRACK"]
    cv = _curves(act)
    dq = f'pose.bones["{ab}"].rotation_quaternion'
    keys = sorted({kp.co[0] for i in range(4) for kp in cv[(dq, i)].keyframe_points})

    def pitch(f):  # hip to knee, its forward lean (+X forward, down -Z), degrees; EQ bones' tails do not point
        sc.frame_set(int(f), subframe=f - int(f))  # along the limb, so the knee joint gives the direction
        d = (pk.head - pl.head).normalized()
        return math.degrees(math.atan2(d.x, -d.z))

    leg_p = [pitch(f) for f in keys]
    mid = sum(leg_p) / len(leg_p)
    new, worst = [], 0.0
    try:
        for f, lp in zip(keys, leg_p):
            sc.frame_set(int(f), subframe=f - int(f))
            th = math.radians(gain * (lp - mid))  # about +Y a hanging arm's hand goes back (-X)
            worst = max(worst, abs(math.degrees(th)))
            h = pa.head.copy()
            M = Matrix.Translation(h) @ Matrix.Rotation(th, 4, "Y") @ Matrix.Translation(-h) @ pa.matrix
            pa.matrix = M
            new.append((f, pa.rotation_quaternion.copy()))
        for i in range(4):
            fc = cv[(dq, i)]
            fc.keyframe_points.clear()
            for f, q in new:
                fc.keyframe_points.insert(f, q[i], options={'FAST'})
            fc.update()
    finally:
        ad.action = keep[0]
        if keep[0] is not None and keep[1] is not None:
            ad.action_slot = keep[1]
        ad.use_nla = keep[2]
        sc.frame_set(keep[3])
    return round(worst, 1)


def narrow_stance(act_name, keep=0.6, target="DAM", scene="DAM", ahead=False):
    """A lunge's back foot drawn in under the body: at every key, an ankle behind the hips (the two hip joints'
    middle) keeps only `keep` of its distance behind them, front to back; its height and its side-to-side place
    stay. The leg reaches it by bending (thigh and calf solved as two bones in the plane they already bend in), and
    the foot keeps its angle, so the toe stays on the floor where the ankle sets it. ahead=True draws a front foot in
    the same way. Returns the largest distance an ankle was moved."""
    from mathutils import Matrix
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    act = A[act_name]
    keep_state = (ad.action, ad.action_slot if ad.action else None, ad.use_nla, sc.frame_current)
    ad.use_nla = False
    ad.action = act
    ad.action_slot = act.slots[0]
    B = D.data.bones
    legs = [tuple(f"{target}{n}{s}_TRACK" for n in ("THTHIGH", "CACALF", "BOFOOT")) for s in ("L", "R")]
    cv = _curves(act)
    names = [n for leg in legs for n in leg]
    keys = sorted({kp.co[0] for (dp, i), fc in cv.items() if any(f'"{n}"' in dp for n in names)
                   for kp in fc.keyframe_points})

    def basis(bone, Pm, M):  # a pose matrix (armature space) as the bone's own transform under parent pose Pm
        b = B[bone]
        return (b.parent.matrix_local.inverted() @ b.matrix_local).inverted() @ Pm.inverted() @ M

    def swing(frm, to):  # the turn that takes direction frm onto direction to
        return frm.normalized().rotation_difference(to.normalized()).to_matrix().to_4x4()

    def about(p, R):  # R applied about point p
        return Matrix.Translation(p) @ R @ Matrix.Translation(-p)

    new = {n: [] for n in names}
    worst = 0.0
    try:
        for f in keys:
            sc.frame_set(int(f), subframe=f - int(f))
            pb = D.pose.bones
            mid_x = (pb[legs[0][0]].head.x + pb[legs[1][0]].head.x) / 2.0
            for th, ca, fo in legs:
                Th, Ca, Fo = pb[th].matrix.copy(), pb[ca].matrix.copy(), pb[fo].matrix.copy()
                H, K, Ak = Th.translation, Ca.translation, Fo.translation
                behind = Ak.x - mid_x
                if behind < 0 or ahead:
                    T = Ak.copy()
                    T.x = mid_x + keep * behind
                else:
                    T = Ak.copy()
                worst = max(worst, (T - Ak).length)
                l1, l2 = (K - H).length, (Ak - K).length
                d = min((T - H).length, l1 + l2 - 1e-4)
                u = (T - H).normalized()
                v = (K - H) - u * (K - H).dot(u)  # the knee's side of the hip-ankle line
                if v.length < 1e-6:
                    v = Vector((1.0, 0.0, 0.0)) - u * u.x
                v.normalize()
                a = (l1 * l1 - l2 * l2 + d * d) / (2.0 * d)
                h = math.sqrt(max(l1 * l1 - a * a, 0.0))
                K2 = H + u * a + v * h
                R1 = about(H, swing(K - H, K2 - H))
                Th2 = R1 @ Th
                Ca1 = R1 @ Ca
                A1 = (R1 @ Fo).translation
                Ca2 = about(K2, swing(A1 - K2, T - K2)) @ Ca1
                Fo2 = Matrix.Translation((Ca2 @ (Ca.inverted() @ Fo)).translation) @ Fo.to_3x3().to_4x4()
                Ch = pb[th].parent.matrix
                for n, Pm, M in ((th, Ch, Th2), (ca, Th2, Ca2), (fo, Ca2, Fo2)):
                    loc, q, _ = basis(n, Pm, M).decompose()
                    if new[n] and new[n][-1][2].dot(q) < 0:
                        q = -q
                    new[n].append((f, loc, q))
        cb = act.layers[0].strips[0].channelbags[0]
        for n in names:
            dp = f'pose.bones["{n}"].rotation_quaternion'
            for i in range(4):
                fc = cv.get((dp, i)) or cb.fcurves.new(dp, index=i, group_name=n)
                fc.keyframe_points.clear()
                for row in new[n]:
                    fc.keyframe_points.insert(row[0], row[2][i], options={'FAST'})
                fc.update()
    finally:
        ad.action = keep_state[0]
        if keep_state[0] is not None and keep_state[1] is not None:
            ad.action_slot = keep_state[1]
        ad.use_nla = keep_state[2]
        sc.frame_set(keep_state[3])
    return round(worst, 2)


def grip_from(act_name, target, ref_act, ref="DAM", scene="DAM", near=0.8, far=1.1, reach=0.95,
              clav_max=math.radians(30.0)):
    """A two-handed grip copied from `ref`'s clip: at every key, where `ref`'s left wrist is near its sword point
    (R_POINT, the right hand's item), `target`'s left wrist is moved to the same place on its own right hand, and its
    hand turned as `ref`'s is to its right hand (hand_frame: read from the bones' places, not their rest axes). The upper arm and forearm reach it by bending in the plane they already bend in
    (as narrow_stance's legs). Fully where `ref`'s wrist is within `near` of R_POINT, not at all
    past `far`, blended between, so a free left hand keeps the clip's own swing.
    Why: the arms copy the library rig's rotations, and the left hand lands on the hilt only on a body of DAM's
    build. The ogre female's shoulders are 1.64 apart (DAM's 1.15) and her forearm longer: her left hand closed on
    air in front of and below the grip; with the arm alone her elbow locked straight short of it, so the clavicle
    turns too (no more than `clav_max`) until the arm needs only `reach` of its length. Returns the largest distance a
    wrist was moved and the largest clavicle turn, in degrees."""
    from mathutils import Matrix
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    O, R = bpy.data.objects[target], bpy.data.objects[ref]
    act, ract = A[act_name], A[ref_act]
    arm = [f"{target}{n}L_TRACK" for n in ("BICLAV", "BIBICEP", "FOFOREARM", "FIHAND")]
    keep_state = []
    for o, a in ((O, act), (R, ract)):
        ad = o.animation_data
        keep_state.append((ad, ad.action, ad.action_slot if ad.action else None, ad.use_nla))
        ad.use_nla = False
        ad.action = a
        ad.action_slot = a.slots[0]
    frame0 = sc.frame_current
    B = O.data.bones

    def hand_frame(pbs, code, side, xf=None):
        """A hand as the body has it, whatever its bone's rest axes: the wrist, and the axes wrist-to-fingers, the
        thumb's side and their cross. (The ogre male's arm bones rest 89 degrees from DAM's, and a turn copied
        through the rest axes put his left thumb on the back of the hand.)"""
        pts = [pbs[f"{code}{n}{side}{k}_TRACK"].head for n, k in (("FIHAND", ""), ("FIFINGER", "1"), ("FITHUMB", "1"))]
        if xf is not None:
            pts = [xf @ p for p in pts]
        h, fi, th = pts
        a = (fi - h).normalized()
        t = th - h
        t = (t - a * t.dot(a)).normalized()
        return h, Matrix((a, t, a.cross(t))).transposed()
    cv = _curves(act)
    keys = sorted({kp.co[0] for (dp, i), fc in cv.items() if any(f'"{n}"' in dp for n in arm) for kp in fc.keyframe_points})

    def basis(bone, Pm, M):  # a pose matrix (armature space) as the bone's own transform under parent pose Pm
        b = B[bone]
        return (b.parent.matrix_local.inverted() @ b.matrix_local).inverted() @ Pm.inverted() @ M

    def swing(frm, to):
        return frm.normalized().rotation_difference(to.normalized()).to_matrix().to_4x4()

    def about(p, Rm):
        return Matrix.Translation(p) @ Rm @ Matrix.Translation(-p)

    new = {n: [] for n in arm}
    worst = clav = 0.0
    to_o = O.matrix_world.inverted() @ R.matrix_world  # ref's armature space into target's
    try:
        for f in keys:
            sc.frame_set(int(f), subframe=f - int(f))
            pr, po = R.pose.bones, O.pose.bones
            Rr, Hr = to_o @ pr[f"{ref}R_POINT_TRACK"].matrix, to_o @ pr[f"{ref}FIHANDL_TRACK"].matrix
            Ro = po[f"{target}R_POINT_TRACK"].matrix
            Cl, Bi, Fo, Hd = (po[n].matrix.copy() for n in arm)
            d_ref = (Hr.translation - Rr.translation).length
            w = min(max((far - d_ref) / (far - near), 0.0), 1.0)
            if w > 0.0:
                # ref's left hand as it sits on its right (the hand holding the item), onto target's right hand
                hr_r, Fr_r = hand_frame(pr, ref, "R", to_o)
                hl_r, Fl_r = hand_frame(pr, ref, "L", to_o)
                hr_o, Fr_o = hand_frame(po, target, "R")
                _, Fl_o = hand_frame(po, target, "L")
                T = hr_o + Fr_o @ (Fr_r.transposed() @ (hl_r - hr_r))
                F_t = Fr_o @ (Fr_r.transposed() @ Fl_r)
                Hd0 = Hd.copy()
                T = Hd.translation.lerp(T, w)
                worst = max(worst, (T - Hd.translation).length)
                l1, l2 = (Fo.translation - Bi.translation).length, (Hd.translation - Fo.translation).length
                # Out of reach (a wide-shouldered body's left shoulder is far from a grip on its right): the clavicle
                # brings the shoulder forward and in, a few degrees at a time, until the arm is at `reach` of its
                # length, and no more than `clav_max`.
                C = Cl.translation
                turned = 0.0
                while (T - Bi.translation).length > reach * (l1 + l2) and turned < clav_max:
                    ax = (Bi.translation - C).cross(T - C)
                    if ax.length < 1e-6:
                        break
                    Rc = about(C, Matrix.Rotation(math.radians(1.0), 4, ax.normalized()))
                    Cl, Bi, Fo, Hd = Rc @ Cl, Rc @ Bi, Rc @ Fo, Rc @ Hd
                    turned += math.radians(1.0)
                clav = max(clav, math.degrees(turned))
                S, E, W = Bi.translation, Fo.translation, Hd.translation
                d = min((T - S).length, l1 + l2 - 1e-4)
                u = (T - S).normalized()
                v = (E - S) - u * (E - S).dot(u)  # the elbow's side of the shoulder-wrist line
                if v.length < 1e-6:
                    v = Vector((0.0, 0.0, -1.0)) - u * -u.z
                v.normalize()
                a = (l1 * l1 - l2 * l2 + d * d) / (2.0 * d)
                h = math.sqrt(max(l1 * l1 - a * a, 0.0))
                E2 = S + u * a + v * h
                R1 = about(S, swing(E - S, E2 - S))
                Bi2, Fo1 = R1 @ Bi, R1 @ Fo
                W1 = (R1 @ Hd).translation
                Fo2 = about(E2, swing(W1 - E2, T - E2)) @ Fo1
                carried = Fo2 @ (Fo.inverted() @ Hd)  # the hand as the clavicle and arm turns took it
                q_c = carried.to_quaternion()
                F_c = (q_c @ Hd0.to_quaternion().inverted()).to_matrix() @ Fl_o
                q_t = (F_t @ F_c.transposed()).to_quaternion() @ q_c
                q_h = q_c.slerp(q_t, w)
                Hd2 = Matrix.Translation(carried.translation) @ q_h.to_matrix().to_4x4()
            else:
                Bi2, Fo2, Hd2 = Bi, Fo, Hd
            Pc = po[arm[0]].parent.matrix
            for n, Pm, M in ((arm[0], Pc, Cl), (arm[1], Cl, Bi2), (arm[2], Bi2, Fo2), (arm[3], Fo2, Hd2)):
                _, q, _ = basis(n, Pm, M).decompose()
                if new[n] and new[n][-1][1].dot(q) < 0:
                    q = -q
                new[n].append((f, q))
        cb = act.layers[0].strips[0].channelbags[0]
        for n in arm:
            dp = f'pose.bones["{n}"].rotation_quaternion'
            for i in range(4):
                fc = cv.get((dp, i)) or cb.fcurves.new(dp, index=i, group_name=n)
                fc.keyframe_points.clear()
                for row in new[n]:
                    fc.keyframe_points.insert(row[0], row[1][i], options={'FAST'})
                fc.update()
    finally:
        for ad, a, slot, nla in keep_state:
            ad.action = a
            if a is not None and slot is not None:
                ad.action_slot = slot
            ad.use_nla = nla
        sc.frame_set(frame0)
    return round(worst, 2), round(clav, 1)


# A turn added to a rig's shield in every clip, about SHIELD_POINT's own axis, degrees. The ogre male's hand and
# forearm are bulky for where the game hangs the shield: in the spear-and-shield combos, the block and the bash his
# hand came through the plate (up to 29 vertices, 0.25 deep; DAM's 12, 0.06), as it does in his own game attack
# (C05B). Turned 20 degrees about X, 6 and 0.08; clips where the hand stays clear are unchanged. The trolls' hands
# came through less, and the same turn suits them best (over the combos, block and bash: the troll female 57
# vertices where untilted was over 175, the male 23).
SHIELD_TILT = {"OGM": ("X", 20.0), "TRF": ("X", 20.0), "TRM": ("X", 20.0),
               **{c: ("X", 20.0) for c in ("DWF", "DWM", "HOF", "HOM", "GNF", "GNM")}}


def tilt_point(act_name, target, point="SHIELD_POINT", axis="X", degrees=0.0):
    """Every key of `point`'s rotation in `act_name` turned by `degrees` about the bone's own `axis`."""
    from mathutils import Quaternion
    act = bpy.data.actions[act_name]
    cv = _curves(act)
    dp = f'pose.bones["{target}{point}_TRACK"].rotation_quaternion'
    fcs = [cv.get((dp, i)) for i in range(4)]
    if not all(fcs):
        return 0
    R = Quaternion(Vector({"X": (1, 0, 0), "Y": (0, 1, 0), "Z": (0, 0, 1)}[axis]), math.radians(degrees))
    n = len(fcs[0].keyframe_points)
    for k in range(n):
        q = Quaternion([fcs[i].keyframe_points[k].co[1] for i in range(4)]) @ R
        for i in range(4):
            kp = fcs[i].keyframe_points[k]
            kp.co[1] = kp.handle_left[1] = kp.handle_right[1] = q[i]
    for fc in fcs:
        fc.update()
    return n


ARM_MIRROR = ["BICLAV{}", "BIBICEP{}", "FOFOREARM{}", "FIHAND{}", "FITHUMB{}1", "FITHUMB{}2", "FIFINGER{}1", "FIFINGER{}2"]


def mirror_arm(act_name, target="DAM", scene="DAM", to="L", phase=0.0, points=True):
    """The left arm of `act_name` made the mirror of its right arm, at every key: each pose reflected across the
    chest's centre plane (DAM's lateral axis is armature Y, the chest's local Z), each bone keeping its own rest
    axes. L_POINT takes R_POINT's mirror, so a left-hand item hangs as the right one does (a dual wielder's
    stand). The robe and deltoid bones keep the clip's own.
    to="R": the right arm made the mirror of the left instead. phase: the mirrored side read that fraction of the
    clip later (wrapping round; 0.5 in a walk or run puts the arms in opposition), placed against the chest as it is
    at the key being written. points=False: the hand's point (R_POINT / L_POINT) keeps its own place on the hand."""
    from mathutils import Matrix
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    tr = [(t, t.mute) for t in ad.nla_tracks]
    for t, _ in tr:
        t.mute = True
    act = A[act_name]
    ad.action = act
    ad.action_slot = act.slots[0]
    bone = lambda n, s: f"{target}{n.format(s)}_TRACK"
    src_side = "L" if to == "R" else "R"
    # (the side read, the side written)
    pairs = [(bone(n, src_side), bone(n, to)) for n in ARM_MIRROR]
    if points:
        pairs.append((f"{target}{src_side}_POINT_TRACK", f"{target}{to}_POINT_TRACK"))
    B = D.data.bones
    Xa = Matrix.Diagonal((1.0, -1.0, 1.0))
    corr = {l: (Xa @ B[r].matrix_local.to_3x3() @ Xa).inverted() @ B[l].matrix_local.to_3x3() for r, l in pairs}
    cv = _curves(act)
    keys = sorted({kp.co[0] for (dp, i), fc in cv.items() if any(f'"{r}"' in dp for r, _ in pairs)
                   for kp in fc.keyframe_points})
    chest = f"{target}CHCHEST2_TRACK"
    f0, f1 = act.frame_range
    span = f1 - f0
    want = []
    for f in keys:
        fs = f0 + ((f - f0 + phase * span) % span) if phase and span > 0 else f
        sc.frame_set(int(fs), subframe=fs - int(fs))
        C = D.pose.bones[chest].matrix
        n = C.to_3x3().col[2].normalized()
        c = C.translation
        Rf = Matrix.Identity(3) - 2.0 * Matrix([[n.x * n.x, n.x * n.y, n.x * n.z],
                                                 [n.y * n.x, n.y * n.y, n.y * n.z],
                                                 [n.z * n.x, n.z * n.y, n.z * n.z]])
        out = {}
        for r, l in pairs:
            M = D.pose.bones[r].matrix
            rot = Rf @ M.to_3x3() @ Xa @ corr[l]
            pos = c + Rf @ (M.translation - c)
            # kept against the chest, so a phase-shifted read lands on the chest of the key written
            out[l] = C.inverted() @ (Matrix.Translation(pos) @ rot.to_4x4())
        want.append(out)
    names = [l for _, l in pairs]
    new = {l: [] for l in names}
    for f, rel in zip(keys, want):
        sc.frame_set(int(f), subframe=f - int(f))
        C = D.pose.bones[chest].matrix.copy()
        out = {l: C @ m for l, m in rel.items()}
        for l in names:
            b = B[l]
            Pm = out[b.parent.name] if b.parent.name in out else D.pose.bones[b.parent.name].matrix
            basis = (b.parent.matrix_local.inverted() @ b.matrix_local).inverted() @ Pm.inverted() @ out[l]
            loc, q, _ = basis.decompose()
            if new[l] and new[l][-1][2].dot(q) < 0:
                q = -q
            new[l].append((f, loc, q))
    cb = act.layers[0].strips[0].channelbags[0]
    for l in names:
        dp = f'pose.bones["{l}"]'
        for prop, n, k in (("location", 3, 1), ("rotation_quaternion", 4, 2)):
            for i in range(n):
                fc = cv.get((f"{dp}.{prop}", i)) or cb.fcurves.new(f"{dp}.{prop}", index=i, group_name=l)
                fc.keyframe_points.clear()
                for row in new[l]:
                    fc.keyframe_points.insert(row[0], row[k][i], options={'FAST'})
                fc.update()
    for t, m in tr:
        t.mute = m
    return len(keys)


def aim_point(act_name, point="L_POINT", aim=(0.0, -1.0, -0.2), target="DAM", scene="DAM", ramp=None,
              item="_IT166_L"):
    """The held item turned on its point bone (the hand left as it is) so its head points along `aim` (world), at
    every key. The head is measured on the item (`target` + item: its farthest vertex from the point), since the
    left-hand items are not laid along their point's +X as the right hand's are. ramp: (start, end) as fractions of the clip; the turn grows from none at `start` to all of it at
    `end` (smoothstep), and holds after: a sit-down that ends with the item laid down. A dual wielder's seated
    pose lays its left sword across the lap this way."""
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    tr = [(t, t.mute) for t in ad.nla_tracks]
    for t in tr:
        t[0].mute = True
    act = A[act_name]
    ad.action = act
    ad.action_slot = act.slots[0]
    pn = f"{target}{point}_TRACK"
    pb = D.pose.bones[pn]
    cv = _curves(act)
    dp = f'pose.bones["{pn}"].rotation_quaternion'
    keys = sorted({kp.co[0] for i in range(4) for kp in cv[(dp, i)].keyframe_points})
    W = D.matrix_world.to_3x3()
    aimv = Vector(aim).normalized()
    k0, k1 = keys[0], keys[-1]
    sc.frame_set(int(k0), subframe=k0 - int(k0))
    it = bpy.data.objects[target + item]
    # a hidden object is not evaluated (its mesh would be a stale pose): shown while measured
    vis = (it.hide_get(), it.hide_viewport, it.animation_data.action if it.animation_data else None)
    if it.animation_data:
        it.animation_data.action = None
    it.hide_viewport = False
    it.hide_set(False)
    bpy.context.view_layer.update()
    ev = it.evaluated_get(bpy.context.evaluated_depsgraph_get())
    me = ev.to_mesh()
    Pw = D.matrix_world @ pb.matrix
    tip = max((ev.matrix_world @ v.co for v in me.vertices), key=lambda v: (v - Pw.translation).length)
    ev.to_mesh_clear()
    if it.animation_data:
        it.animation_data.action = vis[2]
    it.hide_viewport = vis[1]
    it.hide_set(vis[0])
    axis = (Pw.to_3x3().inverted() @ (tip - Pw.translation)).normalized()
    new = []
    for f in keys:
        sc.frame_set(int(f), subframe=f - int(f))
        d = ((D.matrix_world @ pb.matrix).to_3x3() @ axis).normalized()
        Ra = W.inverted() @ d.rotation_difference(aimv).to_matrix() @ W
        M = pb.matrix.to_3x3().normalized()
        off = (M.inverted() @ Ra @ M).to_quaternion()
        w = 1.0
        if ramp:
            u = (f - k0) / (k1 - k0) if k1 > k0 else 1.0
            u = min(1.0, max(0.0, (u - ramp[0]) / (ramp[1] - ramp[0])))
            w = u * u * (3 - 2 * u)
        from mathutils import Quaternion
        q = pb.rotation_quaternion.copy() @ Quaternion().slerp(off, w)
        q.normalize()
        new.append((f, q))
    for i in range(4):
        fc = cv[(dp, i)]
        fc.keyframe_points.clear()
        for f, q in new:
            fc.keyframe_points.insert(f, q[i], options={'FAST'})
        fc.update()
    for t, m in tr:
        t.mute = m
    return len(new)


def cancel_turn(act_name, target="DAM", scene="DAM", drift=True):
    """A turn-in-place clip made to step in place: the hips' turn about the vertical (against the first key) is
    taken back out at every key, so the body keeps facing ahead while the feet still step. The game turns the spawn
    itself (P03); the planted foot, turned back against that, stays put on the ground. drift: the hips' sideways
    drift from the first key taken out too (the up-down stays). Returns the largest turn removed, in degrees."""
    from mathutils import Matrix
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    act = A[act_name]
    ad.action = act
    ad.action_slot = act.slots[0]
    hb = f"{target}PEBIP01_TRACK"
    pb = D.pose.bones[hb]
    cv = _curves(act)
    dq = f'pose.bones["{hb}"].rotation_quaternion'
    dl = f'pose.bones["{hb}"].location'
    keys = sorted({kp.co[0] for i in range(4) for kp in cv[(dq, i)].keyframe_points})
    ref_axis = ref_pos = None
    prev = 0.0
    worst = 0.0
    new = []
    for f in keys:
        sc.frame_set(int(f), subframe=f - int(f))
        M = pb.matrix.copy()
        if ref_axis is None:
            # the hips' most level axis: its heading measures the turn
            ref_axis = min(range(3), key=lambda i: abs(M.col[i].z))
            ref_pos = M.translation.copy()
        a = M.col[ref_axis].xyz
        if ref_axis is not None and not new:
            base = math.atan2(a.y, a.x)
        yaw = math.atan2(a.y, a.x) - base
        yaw = prev + ((yaw - prev + math.pi) % (2 * math.pi) - math.pi)  # unwrapped
        prev = yaw
        worst = max(worst, abs(math.degrees(yaw)))
        R = Matrix.Rotation(-yaw, 4, "Z")
        pos = M.translation.copy()
        N = R @ M
        N.translation = Vector((ref_pos.x, ref_pos.y, pos.z)) if drift else pos
        pb.matrix = N
        new.append((f, pb.location.copy(), pb.rotation_quaternion.copy()))
    for i in range(4):
        fc = cv[(dq, i)]
        fc.keyframe_points.clear()
        for f, l, q in new:
            fc.keyframe_points.insert(f, q[i], options={'FAST'})
        fc.update()
    for i in range(3):
        fc = cv.get((dl, i))
        if fc is None:
            continue
        fc.keyframe_points.clear()
        for f, l, q in new:
            fc.keyframe_points.insert(f, l[i], options={'FAST'})
        fc.update()
    ad.action = None
    return round(worst, 1)


# The robe's six chains, each three ROBEPOINT bones under PETUNIC (top, middle, end): whether it hangs at the front
# or the back, its side (+1 left, -1 right, 0 the middle) and its bones. The females' (DAF, ELF, HIF, HAF) numbering;
# the males have their own (ROBE_CHAINS_MALE).
ROBE_CHAINS = {"ROBEPOINT06": ("front", 0, ("ROBEPOINT04", "ROBEPOINT05")),
               "ROBEPOINT07": ("front", 1, ("ROBEPOINT08", "ROBEPOINT09")),
               "ROBEPOINT16": ("front", -1, ("ROBEPOINT17", "ROBEPOINT18")),
               "ROBEPOINT01": ("back", 0, ("ROBEPOINT02", "ROBEPOINT03")),
               "ROBEPOINT10": ("back", 1, ("ROBEPOINT11", "ROBEPOINT12")),
               "ROBEPOINT13": ("back", -1, ("ROBEPOINT14", "ROBEPOINT15"))}


# The males (DAM, ELM, HIM, HAM) number theirs otherwise, read from their hierarchy and stand: 04 is a top (06 an end),
# the front-right chain is ROBEPOINT1, 2, 03 (no zero on the first two) and the back's middle is 16. Read through the
# females' table, the males' end bone 06 was turned as a top and their front-right panel swung through the right leg.
ROBE_CHAINS_MALE = {"ROBEPOINT04": ("front", 1, ("ROBEPOINT05", "ROBEPOINT06")),
                    "ROBEPOINT07": ("front", 0, ("ROBEPOINT08", "ROBEPOINT09")),
                    "ROBEPOINT1": ("front", -1, ("ROBEPOINT2", "ROBEPOINT03")),
                    "ROBEPOINT10": ("back", 1, ("ROBEPOINT11", "ROBEPOINT12")),
                    "ROBEPOINT13": ("back", -1, ("ROBEPOINT14", "ROBEPOINT15")),
                    "ROBEPOINT16": ("back", 0, ("ROBEPOINT17", "ROBEPOINT18"))}

# Rigs whose chains' places are read from their own stand (robe_roles) instead of a table: the ogre and troll males
# name their bones as the elf males do but hang them elsewhere (the ogre male's front-middle chain is at his front
# left), and the troll female has three chains down each side and none in the middle, so the females' table sent her
# right-side chains after the left knee.
ROBE_FROM_STAND = ("OGM", "TRF", "TRM")
# Places the stand reads wrong, set by hand: the ogre male's ROBEPOINT1 has its top near his middle but hangs to the
# front right; read as the middle panel it was drawn in toward his middle line, and his right thigh came through it.
ROBE_ROLE_FIX = {}


def _stand_axes(D, target):
    """Forward and left, in armature space, for the rig posed in its stand: +X and +Y (the rigs face +X), or for a
    rig whose ROBE_TUNING says hips_facing, square to the line between its hip joints. The ogre male's stand turns
    his hips 34 degrees off +X (the others 11 to 14): taken as +X, his robe's front, back and sides were misread, and
    the knee-ahead test that decides which panels follow a knee went wrong as he bent."""
    from mathutils import Vector
    if ROBE_TUNING.get(target, {}).get("hips_facing"):
        pb = D.pose.bones
        left = pb[f"{target}THTHIGHL_TRACK"].head - pb[f"{target}THTHIGHR_TRACK"].head
        left.z = 0.0
        left.normalize()
        return left.cross(Vector((0.0, 0.0, 1.0))).normalized(), left
    return Vector((1.0, 0.0, 0.0)), Vector((0.0, 1.0, 0.0))


def robe_roles(target, scene="DAM", middle=0.35):
    """Each robe chain's place, from where its top bone sits around the others in the rig's game stand (P01, first
    frame): front or back of their middle, and left (+1), right (-1) or the middle (0) when within `middle` of the
    widest one's distance to the side. Returns {top: (face, side, (middle bone, end bone))}, as ROBE_CHAINS; the
    middle and end bones are the top's chain of ROBEPOINT children."""
    from mathutils import Vector
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    keep = (ad.action, ad.action_slot if ad.action else None, ad.use_nla, sc.frame_current)
    tops = [b for b in D.data.bones if "ROBEPOINT" in b.name and b.parent and b.parent.name == f"{target}PETUNIC_TRACK"]
    try:
        ad.use_nla = False
        stand = bpy.data.actions["P01" if target == "DAM" else f"{target}_P01"]
        ad.action = stand
        ad.action_slot = stand.slots[0]
        sc.frame_set(int(stand.frame_range[0]))
        W = D.matrix_world
        fwd, left = (W.to_3x3() @ v for v in _stand_axes(D, target))
        pos = {b.name: W @ D.pose.bones[b.name].head for b in tops}
    finally:
        ad.action = keep[0]
        if keep[0] is not None and keep[1] is not None:
            ad.action_slot = keep[1]
        ad.use_nla = keep[2]
        sc.frame_set(keep[3])
    centre = sum(pos.values(), Vector()) / max(len(pos), 1)
    wide = max((abs((p - centre).dot(left)) for p in pos.values()), default=1.0) or 1.0
    roles = {}
    for b in tops:
        rel = pos[b.name] - centre
        face = "front" if rel.dot(fwd) >= 0.0 else "back"
        y = rel.dot(left) / wide
        side = 1 if y > middle else (-1 if y < -middle else 0)
        chain, c = [], b
        while c.children and len(chain) < 2:
            c = next((k for k in c.children if "ROBEPOINT" in k.name), None)
            if c is None:
                break
            chain.append(c.name[len(target):-len("_TRACK")])
        if len(chain) == 2:
            top = b.name[len(target):-len("_TRACK")]
            face, side = ROBE_ROLE_FIX.get(target, {}).get(top, (face, side))
            roles[top] = (face, side, tuple(chain))
    return roles


# robe_follow's settings per rig, over its defaults.
# - shin (HIF): its robe hangs far below the knee. With the top bones alone following the knees, a lunge's trailing
#   calf came out through the back panels' lower half (ROBEPOINT12, 15).
# - flare 10 (the ogre male): his skirt is six stiff flaps on thick thighs; flared 10 degrees out, the legs' clipping
#   through it in a walk, run, stand and two combos fell from 100 vertices to 4 (5 degrees: 37).
# - flare, shin, own and middle (the halfling female): her outfit's skirt hangs from the robe chains over short legs
#   that lunge far; following the knees further (own 1.7, middle 1.4, from 1.15 and 1.0), the legs through it in a
#   2H lunge fell from 361 to 24 (own 2.0 worse again; a larger clear or shin made it worse); flare 15 then took
#   four clips from 95 to 68 (20: the lunge rose to 120, a leg under the hem). A tuck (the hem brought back in) let
#   more through at every size tried (5 degrees: 68 to 111), so no rig uses one. The dwarf and gnome females'
#   outfits have no skirt on them (nothing skinned to a ROBEPOINT bone).
# - back_trail 0 and flare 15 (the Erudite male): his hips came through his skirt's back panels; over a walk, two
#   combos and a stand, back 534 (back_trail 0.5) to 114 (0), then with the flare (10, 15, 20) to 6, 0, 0; the legs
#   through it 1,468 at back_trail 0 to 397, 162, 73. 15 as the halfling female's, the hem not yet a hoop.
# - back_trail 0, flare 15, own 1.7 and middle 1.4 (the Erudite female): the same clips, back, front and legs through
#   her skirt 60, 17 and 1,011 as built; back_trail 0 alone 13, 17, 284; with flare 10 or 15, 0 back and 217 or 239
#   in all; with the halfling female's own and middle too, 186 (flare 10) or 173 (flare 15, kept).
# - back_trail 0 and flare 5 (the barbarian male): his kilt the same way; over the same clips, back, front and legs
#   through it 351, 131 and 78 as built; back_trail 0 alone 76, 162, 38; with flare 10, 15 or 20, 11, 3 or 0 in all.
#   15 flared the kilt far too wide to the eye; at 9 the clips let 5, 3 and 6 through, at 5 (kept) 20, 26 and 17, no
#   frame more than 6.
# - back_trail 0 and flare 5 (the barbarian female): her kilt to match his; back, front and legs through it 0, 15
#   and 23 as built, 0, 24 and 11 with these.
# - back_trail 0 (the males): the pack's stances keep the knees bent forward of the game's stand, so a back panel
#   taking half of that (`trail`) hung under the body, its hem at the hips or in front of them where the game's hangs
#   0.4 to 0.6 behind, and the back was open in every clip.
ROBE_TUNING = {"HIF": {"shin": 0.6},
               "DAM": {"back_trail": 0.0}, "ELM": {"back_trail": 0.0},
               "HIM": {"back_trail": 0.0}, "HAM": {"back_trail": 0.0},
               "OGM": {"back_trail": 0.0, "hips_facing": True, "flare": 10.0}, "TRM": {"back_trail": 0.0},
               "DWM": {"back_trail": 0.0}, "HOM": {"back_trail": 0.0}, "GNM": {"back_trail": 0.0},
               "HOF": {"flare": 15.0, "shin": 0.6, "own": 1.7, "middle": 1.4},
               "ERM": {"back_trail": 0.0, "flare": 15.0},
               "ERF": {"back_trail": 0.0, "flare": 15.0, "own": 1.7, "middle": 1.4},
               "BAM": {"back_trail": 0.0, "flare": 5.0},
               "BAF": {"back_trail": 0.0, "flare": 5.0}}


def robe_follow(act_name, target="DAM", scene="DAM", own=None, other=0.2, middle=None, trail=0.5, clear=0.4,
                limit=math.radians(100.0), hang=math.radians(45.0), centre=0.5,
                lap=math.radians(10.0), shin=None, back_trail=None, flare=None, tuck=None):
    """The robe chains moved with the legs, as cloth hangs. The retarget has no source for the ROBEPOINT bones, so
    they hold the game stand's pose under the hips and the legs swing through the robe.

    At every key, under PETUNIC, each chain's top bone is set to its stand pose (the rig's game P01, first frame,
    as the retarget's), turned about its head toward a point `clear` outside each knee (off the thigh, on the
    chain's side of it). It takes `own` of its side's knee's turn and `other` of the other's; a middle chain takes
    `middle` of each, its point drawn `centre` of the way to the body's middle line (fully centred, a middle panel
    let the run's leading knee through its edge; not centred, it swung into the gap between a sit's knees), and
    then no more than `lap` above level. The larger turn of the two is kept, no more than `limit`: adding both
    turned a middle chain 170 degrees in a sit, where both knees come up together. A front chain takes only `trail` of a knee
    swinging back (the leg leaves it), a back chain only `trail` of one swinging forward.

    The chain's middle bone then hangs: once it points more than `hang` off straight down it is turned toward down,
    all the way when level, so a lap's robe falls off the knees instead of jutting past them. Its end bone keeps
    its keys. Overwrites the top and middle bones' rotations, so running it again gives the same clip. Returns the
    largest top turn, in degrees. `back_trail`: a back chain's share of a knee swinging forward instead of `trail`.
    Both default to the rig's ROBE_TUNING, else no shin and `trail`. `flare` (radians; ROBE_TUNING's in degrees):
    every panel turned that far out from the body about its top, after it follows the knees; `tuck` (radians;
    ROBE_TUNING's in degrees) turns its middle bone back in by that much, so the flare is at the hips more than the
    hem. `shin` also turns the middle bone, before it hangs,
    toward a point `clear` outside each ankle, as the top toward the knee and with the same weights (a long robe
    whose lower half the shins pass through). (The game's own robe keys are not a function of the legs: a fit of them on the
    thighs over all 203 DAF clips misses by as much as they move, so this follows the legs instead of copying.)"""
    from mathutils import Matrix, Quaternion, Vector
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    D = bpy.data.objects[target]
    ad = D.animation_data
    keep = (ad.action, ad.action_slot if ad.action else None, ad.use_nla, sc.frame_current)
    pb = D.pose.bones
    if f"{target}PETUNIC_TRACK" not in pb:  # no robe chains at all (the Vah Shir male)
        return None
    tunic = pb[f"{target}PETUNIC_TRACK"]
    bone = lambda n: pb[f"{target}{n}_TRACK"]
    if target in ROBE_FROM_STAND:
        chains = robe_roles(target, scene)
    else:
        table = ROBE_CHAINS_MALE if f"{target}ROBEPOINT1_TRACK" in pb else ROBE_CHAINS
        chains = {c: v for c, v in table.items() if f"{target}{c}_TRACK" in pb}
    if not chains:
        return None
    down_arm = (D.matrix_world.to_3x3().inverted() @ Vector((0.0, 0.0, -1.0))).normalized()

    tuning = ROBE_TUNING.get(target, {})
    shin = tuning.get("shin", 0.0) if shin is None else shin
    own = tuning.get("own", 1.15) if own is None else own
    middle = tuning.get("middle", 1.0) if middle is None else middle
    back_trail = tuning.get("back_trail", trail) if back_trail is None else back_trail
    flare = math.radians(tuning.get("flare", 0.0)) if flare is None else flare
    tuck = math.radians(tuning.get("tuck", 0.0)) if tuck is None else tuck

    def legs():  # hip, knee and ankle joints under PETUNIC (EQ bones' tails do not point along the limb)
        inv = tunic.matrix.inverted()
        return {s: (inv @ bone(f"THTHIGH{s}").head, inv @ bone(f"CACALF{s}").head, inv @ bone(f"BOFOOT{s}").head)
                for s in "LR"}

    def aim(c, s, lg, left):  # the point chain c's top bone turns toward for knee s
        hip, knee = lg[s][0], lg[s][1]
        top = rest[c][0].translation
        axis = (knee - hip).normalized()
        off = (top - hip) - axis * (top - hip).dot(axis)
        p = knee + (off.normalized() * clear if off.length > 1e-6 else Vector())
        v = p - top
        if chains[c][1] == 0:
            v = v - left * (v.dot(left) * centre)
        return v

    def aim_shin(c, s, lg, mh, left):  # the point chain c's middle bone (its head at mh) turns toward for ankle s
        knee, ankle = lg[s][1], lg[s][2]
        axis = (ankle - knee).normalized()
        off = (mh - knee) - axis * (mh - knee).dot(axis)
        v = ankle + (off.normalized() * clear if off.length > 1e-6 else Vector()) - mh
        if chains[c][1] == 0:
            v = v - left * (v.dot(left) * centre)
        return v

    ad.use_nla = False
    try:
        stand = A["P01"] if target == "DAM" else A[f"{target}_P01"]  # DAM's game clips have no prefix
        ad.action = stand
        ad.action_slot = stand.slots[0]
        sc.frame_set(int(stand.frame_range[0]))
        inv0 = tunic.matrix.inverted()
        t3 = inv0.to_3x3()
        f_arm, l_arm = _stand_axes(D, target)  # the rig faces +X, its left is +Y (or as its hips face)
        fwd = (t3 @ f_arm).normalized()
        left = (t3 @ l_arm).normalized()
        rest = {}  # chain -> (top under PETUNIC, middle under top, end under middle)
        for c, (_, _, (mid, end)) in chains.items():
            pt, pm, pe = bone(c), bone(mid), bone(end)
            rest[c] = (inv0 @ pt.matrix, pt.matrix.inverted() @ pm.matrix, pm.matrix.inverted() @ pe.matrix)
        lg0 = legs()
        rest_aim = {(c, s): aim(c, s, lg0, left) for c in chains for s in "LR"}
        rest_shin = {(c, s): aim_shin(c, s, lg0, (rest[c][0] @ rest[c][1]).translation, left)
                     for c in chains for s in "LR"}

        act = A[act_name]
        ad.action = act
        ad.action_slot = act.slots[0]
        cv = _curves(act)
        path = lambda n: f'pose.bones["{target}{n}_TRACK"].rotation_quaternion'
        first = path(next(iter(chains)))
        keys = sorted({kp.co[0] for i in range(4) if (first, i) in cv for kp in cv[(first, i)].keyframe_points})
        new = {}
        worst = 0.0
        for f in keys:
            sc.frame_set(int(f), subframe=f - int(f))
            lg = legs()
            T = tunic.matrix
            down = (T.to_3x3().inverted() @ down_arm).normalized()
            for c, (face, side, (mid, end)) in chains.items():
                top_rest, m_loc, e_loc = rest[c]
                h = top_rest.translation
                q = Quaternion()
                for s, sgn in (("L", 1), ("R", -1)):
                    w = middle if side == 0 else (own if side == sgn else other)
                    ahead = (lg[s][1] - lg0[s][1]).dot(fwd) > 0.0
                    if ahead != (face == "front"):
                        w *= trail if face == "front" else back_trail
                    ax, ang = rest_aim[(c, s)].rotation_difference(aim(c, s, lg, left)).to_axis_angle()
                    if ang * w > q.angle:
                        q = Quaternion(ax, min(ang * w, limit))
                worst = max(worst, math.degrees(q.angle))
                top = Matrix.Translation(h) @ q.to_matrix().to_4x4() @ Matrix.Translation(-h) @ top_rest
                m = top @ m_loc
                if flare > 0.0:
                    # flared: the panel turned about its top, its lower edge out from the body's middle (between the
                    # hip joints), so a leg has room before it reaches it
                    hips = (lg["L"][0] + lg["R"][0]) / 2.0
                    out = h - hips
                    out = out + down * out.dot(down)  # level
                    v = m.translation - h
                    ax = v.cross(out)
                    if ax.length > 1e-6:
                        R = Quaternion(ax.normalized(), flare).to_matrix().to_4x4()
                        top = Matrix.Translation(h) @ R @ Matrix.Translation(-h) @ top
                        m = top @ m_loc
                        if tuck > 0.0:
                            # tucked: the panel's lower half turned back in about the middle bone's head, so the
                            # flare stands out at the hips and less at the hem
                            mh = m.translation.copy()
                            R = Quaternion(ax.normalized(), -tuck).to_matrix().to_4x4()
                            m = Matrix.Translation(mh) @ R @ Matrix.Translation(-mh) @ m
                if side == 0:
                    # a middle panel lies over the lap, no more than `lap` above level (in a cross-legged sit the
                    # knees are level with its top: following them it stood out across the lap; 15 degrees below
                    # level, the crossed shins came up through it; 10 above halves that)
                    v = m.translation - h  # level is the world's: a seated pelvis leans back
                    flat = v + down * v.dot(down)
                    lift = math.atan2(-v.dot(down), flat.length) - lap
                    if lift > 0.0 and flat.length > 1e-6:
                        ax = flat.cross(-down).normalized()  # turning about it by -lift lowers v
                        R = Quaternion(ax, -lift).to_matrix().to_4x4()
                        top = Matrix.Translation(h) @ R @ Matrix.Translation(-h) @ top
                        m = top @ m_loc
                if shin > 0.0:
                    mh = m.translation.copy()
                    turned = (top @ top_rest.inverted()).to_3x3()  # the top's turn, carried to the middle's aim
                    q2 = Quaternion()
                    for s, sgn in (("L", 1), ("R", -1)):
                        w = middle if side == 0 else (own if side == sgn else other)
                        if ((lg[s][2] - lg0[s][2]).dot(fwd) > 0.0) != (face == "front"):
                            w *= trail if face == "front" else back_trail
                        ax, ang = (turned @ rest_shin[(c, s)]).rotation_difference(
                            aim_shin(c, s, lg, mh, left)).to_axis_angle()
                        if ang * w * shin > q2.angle:
                            q2 = Quaternion(ax, min(ang * w * shin, limit))
                    m = Matrix.Translation(mh) @ q2.to_matrix().to_4x4() @ Matrix.Translation(-mh) @ m
                d = (m @ e_loc).translation - m.translation
                off = d.angle(down) if d.length > 1e-6 else 0.0
                g = min(max((off - hang) / (math.pi / 2 - hang), 0.0), 1.0)
                if g > 0.0:
                    ax, ang = d.rotation_difference(down).to_axis_angle()
                    hp = m.translation.copy()
                    m = Matrix.Translation(hp) @ Quaternion(ax, ang * g).to_matrix().to_4x4() @ \
                        Matrix.Translation(-hp) @ m
                for n, par, arm in ((c, None, T @ top), (mid, T @ top, T @ m)):
                    b = bone(n).bone
                    if par is None:
                        par, pl = T, b.parent.matrix_local
                    else:
                        pl = b.parent.matrix_local
                    rq = ((b.matrix_local.inverted() @ pl) @ par.inverted() @ arm).to_quaternion()
                    seq = new.setdefault(n, [])
                    if seq and seq[-1][1].dot(rq) < 0:
                        rq.negate()
                    seq.append((f, rq))
        for n, seq in new.items():
            for i in range(4):
                fc = cv.get((path(n), i))
                if fc is None:
                    bag = act.layers[0].strips[0].channelbags[0]
                    fc = bag.fcurves.new(path(n), index=i, group_name=f"{target}{n}_TRACK")
                fc.keyframe_points.clear()
                for f, q in seq:
                    fc.keyframe_points.insert(f, q[i], options={'FAST'})
                fc.update()
    finally:
        ad.action = keep[0]
        if keep[0] is not None and keep[1] is not None:
            ad.action_slot = keep[1]
        ad.use_nla = keep[2]
        sc.frame_set(keep[3])
    return round(worst, 1)
