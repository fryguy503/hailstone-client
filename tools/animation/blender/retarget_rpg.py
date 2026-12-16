# SPDX-License-Identifier: GPL-2.0-only
# Retarget a clip of the RPG Animations Pack (the source "Skeleton" rig) onto Hailstone's DAM, in Blender.
#
# Run inside dam.blend:  exec(open(path).read(), {"__file__": path}); retarget("SRC_Walk_F", "L01_RPG")
#
# Model-space retargeting through a shared pose: each mapped DAM bone takes the source bone's turn away from the
# source's T-pose (SRC_TPose), applied to the DAM bone's calibration pose, with the two rigs' facing told apart.
# The calibration pose is DAM's rest, except:
#   - the legs (thigh, calf) and arms (clavicle, upper arm, forearm, hand): turned so they point as the source's do
#     in its T-pose (DAM rests with its legs splayed and its arms about 17 degrees off);
#   - the feet and toes: as DAM stands in its own P01 (its rest points the feet down; the source's are flat), a
#     foot FOOT_HEADING_FROM names turned to the mirror of the other's heading (a stand that turns one foot out).
# The hips take the source's motion from its T-pose, scaled by the two rigs' hip heights. Bone lengths stay DAM's;
# bones without a partner hold the pose of DAM's own P01 (first frame) under their parents, as the game's clips
# pose them. Every DAM bone is keyed.
# The weapon points (where the game hangs held items, with no extra turn) follow the source's weapon bones: R_POINT
# weapon_r, L_POINT and SHIELD_POINT weapon_l. A point's world rotation is its source bone's, mapped by the axes of an
# EQ item on it onto the pack's item on the bone (FOLLOW in retarget), so the EQ item points and faces as the pack's
# does. A point stays where DAM's stand holds it under its parent (the hand; the forearm for SHIELD_POINT).

import json
import math
import os

import bpy
from mathutils import Matrix, Vector

import os as _os
# Where these scripts are (the bone map sits beside them) and the work folder (the .blend, clips.json, the
# manifest). Exec a script with {"__file__": its path}; without one, HAILSTONE_ANIM_TOOLS or the work folder.
TOOLS = _os.path.dirname(_os.path.abspath(globals()["__file__"])) if globals().get("__file__") else \
    _os.environ.get("HAILSTONE_ANIM_TOOLS", _os.path.expanduser("~/blender/dam"))
WORK = _os.environ.get("HAILSTONE_ANIM_WORK", _os.path.expanduser("~/blender/dam"))
MAP_FILE = os.path.join(TOOLS, "bone_map_rpg_pack.json")
ALIGN_TO_SOURCE = [("Left_UpperLeg", "Left_LowerLeg"), ("Left_LowerLeg", "Left_Foot"),
                   ("Right_UpperLeg", "Right_LowerLeg"), ("Right_LowerLeg", "Right_Foot"),
                   ("Left_Shoulder", "Left_UpperArm"), ("Left_UpperArm", "Left_LowerArm"),
                   ("Left_LowerArm", "Left_Hand"), ("Left_Hand", "Left_MiddleProximal"),
                   ("Right_Shoulder", "Right_UpperArm"), ("Right_UpperArm", "Right_LowerArm"),
                   ("Right_LowerArm", "Right_Hand"), ("Right_Hand", "Right_MiddleProximal")]
FLAT_FROM_P01 = ["DAMBOFOOTL_TRACK", "DAMTOTOEL_TRACK", "DAMBOFOOTR_TRACK", "DAMTOTOER_TRACK"]
# Rigs whose stand turns one foot out on its own (a pose, not how the foot walks): (the foot, the other one). That
# foot's calibration is turned about the vertical to the mirror of the other's heading; its tilt and roll stay the
# stand's. The female elves' P01 (dark, wood, high and half elf) turns the left foot 60 degrees out (the right 6), and
# every clip carried it. The ogre male's turns the left 38 degrees out (the right 2 in), the troll female's 28.
# Bones a rig keeps in its own game stand (under their parents) instead of taking the library's: the ogre male's hand
# bones rest 89 degrees from DAM's, and through the T-pose calibration (by direction, so the roll comes from the
# rest) his first thumb and finger joints came out a quarter turn rolled from where every other rig's sit, the thumb
# turned backwards. The whole thumb and finger are held: the second joints take the library's turn in the world,
# and under a held first joint they bent 77 degrees against it.
HOLD_FROM_STAND = {"OGM": tuple(f"{b}{s}{k}" for b in ("FITHUMB", "FIFINGER") for s in "LR" for k in "12")}
FOOT_HEADING_FROM = {"DAF": ("L", "R"), "ELF": ("L", "R"), "HIF": ("L", "R"), "HAF": ("L", "R"),
                     "OGM": ("L", "R"), "TRF": ("L", "R"), "DWF": ("L", "R"),
                     "DWM": ("R", "L"), "HOF": ("L", "R"), "GNF": ("L", "R"), "GNM": ("R", "L"),
                     "HUF": ("L", "R"), "ERF": ("L", "R"), "BAM": ("L", "R"),
                     "IKM": ("R", "L"), "KEM": ("L", "R"), "KEF": ("L", "R")}
# Rigs whose feet the stand turns out further than DAM's (after FOOT_HEADING_FROM): each foot's calibration turned
# in about the vertical by (left, right) degrees. The Iksar male's and the Vah Shir's built stands pointed the feet
# 29 to 46 degrees out (DAM's 11 and 21); turned in, they point about 15 out.
FOOT_TURN_IN = {"IKM": (18.0, 20.0), "KEM": (14.0, 17.0), "KEF": (29.0, 31.0)}


def _rot(m):
    return m.decompose()[1]


def _set_action(obj, act):
    ad = obj.animation_data or obj.animation_data_create()
    ad.action = act
    if act is not None and ad.action_slot is None and len(act.slots):
        ad.action_slot = act.slots[0]


def _flat(v):
    v = Vector((v.x, v.y, 0.0))
    return v.normalized()


def _item_frames(points, kind):
    """An item's axes from its vertices in its grip space, as rotation matrices (columns: the main axis, the cross
    axis, the face normal), one per way the item's symmetry leaves them open.
    blade: the main axis runs from the grip to the tip; the face normal (the thinnest axis) goes either way.
    shield: the face normal is the thinnest axis, toward the plate from the grip; the main axis is the longest
    across the face, either way round.
    bow: the main axis along the limbs, either way round; the cross axis the bow's back (string to grip)."""
    import numpy as np
    pts = np.array([tuple(p) for p in points])
    cen = pts.mean(axis=0)
    w, v = np.linalg.eigh((pts - cen).T @ (pts - cen))
    if kind == "blade":
        tip = pts[np.argmax(np.linalg.norm(pts, axis=1))]
        L = tip / np.linalg.norm(tip)
        flat = pts - np.outer(pts @ L, L)
        flat -= flat.mean(axis=0)
        w2, v2 = np.linalg.eigh(flat.T @ flat)
        N = v2[:, int(np.argmin(np.where(np.abs(v2.T @ L) > 0.9, np.inf, w2)))]
        N = N - (N @ L) * L
        N /= np.linalg.norm(N)
        mains, normals = [L], [N, -N]
    elif kind == "bow":
        # The main axis runs along the limbs (either way: which limb is up). The cross axis is the bow's back: from
        # the line between the two limb tips (where the string runs) to the grip, the item's origin, so the string
        # always faces the archer. As a shield (the thinnest axis alone), the string side was left open and a fit
        # could hold the bow backwards, string toward the target (the Dark Elf's C09, 2026-12-13).
        U = v[:, 2]
        t = (pts - cen) @ U
        tip_mid = (pts[np.argmax(t)] + pts[np.argmin(t)]) / 2.0
        B = -tip_mid - (-tip_mid @ U) * U
        B /= np.linalg.norm(B)
        out = []
        for M in (U, -U):
            N = np.cross(M, B)
            out.append(Matrix([list(M), list(B), list(N)]).transposed())
        return out
    else:
        N = v[:, 0]
        if N @ cen < 0:
            N = -N
        U = v[:, 2] - (v[:, 2] @ N) * N
        U /= np.linalg.norm(U)
        normals = [N] if abs(N @ cen) > 1e-3 * np.linalg.norm(pts, axis=1).max() else [N, -N]
        mains = [U, -U]
    out = []
    for M in mains:
        for N in normals:
            W = np.cross(N, M)
            out.append(Matrix([list(M), list(W), list(N)]).transposed())
    return out


def _item_map(T, eq_item, eq_bone, pack_item, kind, S, sbone):
    """The rotations M (one per symmetry left open) taking the EQ item's axes in the Blender frame of its point bone
    onto the pack item's in its source bone's frame: the point's world rotation = the source bone's @ M. The pack
    item hangs from its bone as the pack's demo scene places it (Weapon Bone Example.unity), so its vertices are
    taken into the bone's frame through that placement."""
    # kind "<kind>_flip": the EQ item's main axis the other way round (half a turn about its face normal), for a model
    # that breaks the +X convention below.
    flip = kind.endswith("_flip")
    kind = kind[:-len("_flip")] if flip else kind
    to_bone = T.data.bones[eq_bone].matrix_local.inverted() @ eq_item.matrix_basis
    fe = _item_frames([to_bone @ v.co for v in eq_item.data.vertices], kind)[0]
    if kind == "blade" and fe.col[0][0] < 0:
        # EQ's weapon models put the head along the point's +X (swords, spears, staffs alike); the farthest vertex
        # from the grip finds the wrong end of an item held at its middle (a staff), so +X decides.
        fe = fe @ Matrix.Diagonal((-1.0, -1.0, 1.0))
    if flip:
        fe = fe @ Matrix.Diagonal((-1.0, -1.0, 1.0))
    # Through the rest pose: the pack item hangs from its own bone, which need not be `sbone` (L_POINT follows
    # weapon_l with the sword of weapon_r), and the two bones' current poses would make the map depend on whatever
    # the source rig last showed.
    pbone = pack_item.parent_bone or sbone
    in_parent = (S.matrix_world @ S.pose.bones[pbone].matrix).inverted() @ pack_item.matrix_world
    to_src = S.data.bones[sbone].matrix_local.inverted() @ S.data.bones[pbone].matrix_local @ in_parent
    return fe, [(fp @ fe.transposed()).to_quaternion()
                for fp in _item_frames([to_src @ v.co for v in pack_item.data.vertices], kind)]


# Turns put on a weapon point after it follows its source bone, in degrees, for every clip (retarget's
# weapon_adjust overrides them). In the item's own axes, applied in this order:
#   roll: about the blade's length (or a shield's long axis); positive brings the edge toward up-and-down
#   in:   swings the tip toward the body (positive) or away
#   up:   lifts the tip (positive) or lowers it
# Each sign is set on the clip's first frame, so positive means the same thing whatever the item's axes are.
WEAPON_ADJUST = {
    "R_POINT_TRACK": {"roll": 0.0, "in": 0.0, "up": 0.0},
    "L_POINT_TRACK": {"roll": 0.0, "in": 0.0, "up": 0.0},
    "SHIELD_POINT_TRACK": {"roll": 0.0, "in": 0.0, "up": 0.0},
}


# Per-clip posture: how much of the source's forward bend at the hips to take out (0 none, 1 all), by the
# retargeted action's name; retarget's straighten overrides it. The pack's characters bend forward at the hips
# (about 17 degrees walking, 9 standing, hips to head against the T-pose); the relaxed "Up" clips stand straighter.
CLIP_STRAIGHTEN = {
}
# Relaxed "Up" walks and stands (named <code>_RPG_<1H|2H>_Up..., code in STRAIGHTEN_CODES) not listed above take
# this; everything else keeps the source's lean: runs lean forward as running does, attacks as fighting does.
STRAIGHTEN_UP = 1.0
STRAIGHTEN_CODES = ("L01", "P01", "P03", "O01", "O02", "O03")
LEG_BONES = {"Left_UpperLeg", "Left_LowerLeg", "Left_Foot", "Left_Toes",
             "Right_UpperLeg", "Right_LowerLeg", "Right_Foot", "Right_Toes"}


# Per-clip turns, by the retargeted action's name, used when retarget is given no weapon_adjust of its own; they
# go over WEAPON_ADJUST. Record a clip here once its weapon is reviewed, so a rebake keeps it.
CLIP_WEAPON_ADJUST = {
    "L01_RPG_1H_Base": {"R_POINT_TRACK": {"roll": 30.0, "in": 4.3}},
}


def _adjust_turn(q0, fe, adj, left):
    """The local turn (point space) for `adj` {roll, in, up} given the point's world rotation q0 on the clip's
    first frame, its item's axes fe and the body's left (world). Each sign is chosen there to mean what it says."""
    import numpy as np
    from mathutils import Quaternion, Vector
    L, W, N = (Vector(fe.col[i]) for i in range(3))
    up_w = Vector((0.0, 0.0, 1.0))
    turn = Quaternion()

    def world(v, t):
        return (q0 @ t) @ v

    def edge_off(t):
        l, w = world(L, t), world(W, t)
        u = up_w - up_w.dot(l) * l
        return abs(w.dot(u.normalized())) if u.length > 1e-6 else 1.0

    def inward(t):
        return world(L, t).dot(left)

    for key, axis, better in (("roll", L, lambda t: edge_off(t)), ("in", W, inward),
                              ("up", N, lambda t: world(L, t).z)):
        deg = float(adj.get(key, 0.0))
        if deg == 0.0:
            continue
        cands = [turn @ Quaternion(axis, math.radians(sgn * abs(deg))) for sgn in (1, -1)]
        pick = max(cands, key=better) if deg > 0 else min(cands, key=better)
        turn = pick
    return turn


def retarget(src_action, out_name, drop_repeated_last=True, scene="DAM", source="Skeleton", target="DAM",
             frame_count=None, frame_ms=None, time_map=None, weapon_follow=True, weapon_adjust=None, straighten=None,
             src_frames=None, ground_lift=None, ground_mode="clip", items=None, no_follow=(), rules_name=None):
    """frame_count and frame_ms: resample the whole clip onto that many keys that far apart (a game clip's shape,
    such as C01's 21 x 50 ms), its first and last source frames on the first and last keys; else every source frame
    is a key at the source's own rate. time_map, with them: [(source frame, fraction of the clip), ...] from the
    first frame at 0 to the last at 1, linear between, to give one part of the clip more time than another."""
    MAP = json.load(open(MAP_FILE))["map"]
    # The map names DAM's bones; another rig of the same family names them with its own code (ELM's for DAM's).
    MAP = {k: target + v[3:] if v.startswith("DAM") else v for k, v in MAP.items()}
    # kept in the map for the hand's calibration (it aims at the middle finger), held in the stand when baked
    hold_bones = {target + b + "_TRACK" for b in HOLD_FROM_STAND.get(target, ())}
    # rules_name: the clip name the per-clip rules (straightening, CLIP_WEAPON_ADJUST) go by, when out_name carries
    # another rig's prefix (build_family's <code>_<clip>).
    rules_name = rules_name or out_name
    A = bpy.data.actions
    sc = bpy.data.scenes[scene]
    S, T = sc.objects[source], sc.objects[target]
    src_fps = bpy.data.scenes["SRC_TPose"].render.fps
    bpy.context.window.scene = sc

    # ---- the source: its T-pose and the clip's frames, world matrices of the mapped bones ----
    sad = S.animation_data
    use_nla = sad.use_nla
    sad.use_nla = False

    # The weapon points follow the source's weapon bones. Each is calibrated by a reference pair: the EQ item on
    # the point (exported with chrdump --primary / --secondary) and the pack's item on the source bone.
    #   (point, source bone, EQ item object, the bone it is on, pack item object, kind)
    FOLLOW = [("R_POINT_TRACK", "weapon_r", target + "_IT166", "R_POINT_TRACK", "SRC_Sword", "blade"),
              ("L_POINT_TRACK", "weapon_l", target + "_IT166_L", "L_POINT_TRACK", "SRC_Sword", "blade"),
              ("SHIELD_POINT_TRACK", "weapon_l", target + "_IT10533", "SHIELD_POINT_TRACK", "SRC_Shield", "shield")]
    # items: {point: [EQ item suffix, pack item, kind]} swaps a point's reference pair for a clip that holds
    # something else there (a bow on L_POINT: ["_IT12324", "SRC_Bow", "bow"]).
    for point, (eq_suffix, pack, kind) in (items or {}).items():
        FOLLOW = [(p, sb, target + eq_suffix, p, pack, kind) if p == point else (p, sb, e, on, pk, k)
                  for p, sb, e, on, pk, k in FOLLOW]
    # no_follow: points left to the target's own pose (a shield strapped to the forearm, as the game's clips hold
    # it) in a clip whose source hand moves freely, where following it would turn the item through the hand.
    FOLLOW = [f for f in FOLLOW if f[0] not in no_follow]
    follows = []
    if weapon_follow:
        for point, sbone, eq, eq_on, pack, kind in FOLLOW:
            if (target + point) in T.data.bones and sbone in S.pose.bones and bpy.data.objects.get(eq) and \
                    bpy.data.objects.get(pack):
                follows.append((target + point, sbone, bpy.data.objects[eq], target + eq_on, bpy.data.objects[pack],
                                kind))
    extra = sorted({f[1] for f in follows})
    # Hidden objects are not evaluated: an item the viewer (show_clip.py) has hidden, or keyed hidden, keeps a stale
    # mesh and its calibration comes out wrong (the dual-wield left sword was 1.7 off after a non-DW clip was shown).
    # Show every reference item while baking, its visibility keys set aside; put both back at the end.
    shown = []
    for f in follows:
        for o in (f[2], f[4]):
            if any(o is x[0] for x in shown):
                continue
            ad_o = o.animation_data
            shown.append((o, o.hide_get(), o.hide_viewport, ad_o.action if ad_o else None,
                          ad_o.action_slot if ad_o and ad_o.action else None))
            if ad_o:
                ad_o.action = None
            o.hide_set(False)
            o.hide_viewport = False
    bpy.context.view_layer.update()

    def sample(f):
        sc.frame_set(int(math.floor(f)), subframe=f - math.floor(f))
        return {n: (S.matrix_world @ S.pose.bones[n].matrix).copy() for n in list(MAP) + extra}

    _set_action(S, A["SRC_TPose"])
    s0 = sample(1)
    s_face = _flat((S.matrix_world @ S.pose.bones["Left_Eye"].head + S.matrix_world @ S.pose.bones["Right_Eye"].head) / 2
                   - S.matrix_world @ S.pose.bones["Head"].head)
    clip = A[src_action]
    _set_action(S, clip)
    first, last = int(round(clip.frame_range[0])), int(round(clip.frame_range[1]))
    if src_frames:  # a window of the source clip, (first, last) inclusive
        first, last = max(first, int(src_frames[0])), min(last, int(src_frames[1]))
    resample = frame_count is not None and frame_ms is not None
    if resample:
        points = time_map or [(first, 0.0), (last, 1.0)]

        def source_frame(u):
            for (f0, u0), (f1, u1) in zip(points, points[1:]):
                if u <= u1 or (f1, u1) == points[-1]:
                    return f0 + (f1 - f0) * ((u - u0) / (u1 - u0) if u1 > u0 else 0.0)
            return points[-1][0]

        frames = [sample(source_frame(k / max(frame_count - 1, 1))) for k in range(frame_count)]
    else:
        frames = [sample(f) for f in range(first, last + 1)]
    dropped = False
    if drop_repeated_last and not resample and len(frames) > 1:
        worst = max(_rot(frames[0][n]).rotation_difference(_rot(frames[-1][n])).angle for n in MAP)
        if math.degrees(worst) < 1.0:
            frames, dropped = frames[:-1], True
    # The source's forward bend at the hips, against its T-pose: hips to head in its facing's upright plane.
    def lean(fr):
        v = fr["Head"].translation - fr["Hips"].translation
        return math.atan2(v.dot(s_face), v.z)
    bend = sum(lean(fr) for fr in frames) / len(frames) - lean(s0)
    _set_action(S, None)
    sad.use_nla = use_nla

    # ---- DAM's calibration pose ----
    bones = T.data.bones
    order = []

    def visit(b):
        order.append(b.name)
        for c in b.children:
            visit(c)

    for b in bones:
        if b.parent is None:
            visit(b)
    Tmw = T.matrix_world.copy()
    Tmw_inv = Tmw.inverted()
    t0 = {n: Tmw @ bones[n].matrix_local for n in order}
    t_face = _flat(t0[f"{target}FANOSE_TRACK"].translation - t0[f"{target}HEHEAD_TRACK"].translation)

    # The turn from the source's facing to DAM's, about the vertical.
    angle = math.atan2(s_face.x * t_face.y - s_face.y * t_face.x, s_face.dot(t_face))
    F = Matrix.Rotation(angle, 4, 'Z')
    qF, qF_inv = F.to_quaternion(), F.to_quaternion().inverted()

    calib = {n: _rot(t0[n]) for n in order}
    for a, b in ALIGN_TO_SOURCE:
        ds = (F.to_3x3() @ (s0[b].translation - s0[a].translation)).normalized()
        dt = (t0[MAP[b]].translation - t0[MAP[a]].translation).normalized()
        calib[MAP[a]] = dt.rotation_difference(ds) @ calib[MAP[a]]
    keep = T.animation_data.action if T.animation_data else None
    p01 = A["P01"] if target == "DAM" else A[f"{target}_P01"]  # the target's own stand (ELM's is ELM_P01)
    _set_action(T, p01)
    sc.frame_set(int(p01.frame_range[0]))
    for n in [target + b[3:] for b in FLAT_FROM_P01]:
        calib[n] = _rot(Tmw @ T.pose.bones[n].matrix)
    if target in FOOT_HEADING_FROM:
        from mathutils import Quaternion as _Q
        fix, ref = FOOT_HEADING_FROM[target]

        def _heading(side):  # ankle to toe, about the vertical
            d = Tmw @ T.pose.bones[f"{target}TOTOE{side}_TRACK"].head - Tmw @ T.pose.bones[f"{target}BOFOOT{side}_TRACK"].head
            return math.atan2(d.y, d.x)
        face = math.atan2(t_face.y, t_face.x)
        turn = (2.0 * face - _heading(ref)) - _heading(fix)
        turn = (turn + math.pi) % (2.0 * math.pi) - math.pi
        yaw = _Q((0.0, 0.0, 1.0), turn)
        for b in ("BOFOOT", "TOTOE"):
            calib[f"{target}{b}{fix}_TRACK"] = yaw @ calib[f"{target}{b}{fix}_TRACK"]
    if target in FOOT_TURN_IN:
        from mathutils import Quaternion as _Q
        for side, deg in zip("LR", FOOT_TURN_IN[target]):
            # in: the left foot turns clockwise seen from above (toward the right), the right foot the other way
            yaw = _Q((0.0, 0.0, 1.0), math.radians(-deg if side == "L" else deg))
            for b in ("BOFOOT", "TOTOE"):
                calib[f"{target}{b}{side}_TRACK"] = yaw @ calib[f"{target}{b}{side}_TRACK"]
    # Bones without a partner hold the game's stand under their parents, not the rest pose: DAM's rest turns some
    # of them far from how every game clip poses them (HEAD_POINT 120 degrees, the deltoids up to 57, the robe
    # points, the knees).
    p01_local = {}
    for pb in T.pose.bones:
        if pb.parent is not None:
            p01_local[pb.name] = (pb.parent.matrix.inverted() @ pb.matrix).copy()
    # HOLD_FROM_STAND's bones take the game's holding stand (P01B, the take a Luclin model plays holding anything),
    # its hands closed on a grip: in P01's open hand the ogre male's fingers went through his shield.
    take = A.get(f"{target}_P01B")
    if hold_bones and take:
        _set_action(T, take)
        sc.frame_set(int(take.frame_range[0]))
        for n in hold_bones:
            pb = T.pose.bones[n]
            p01_local[n] = (pb.parent.matrix.inverted() @ pb.matrix).copy()
    _set_action(T, keep)

    src_hip = s0["Hips"].translation.z - min(s0["Left_Foot"].translation.z, s0["Right_Foot"].translation.z)
    dam_hip = t0[f"{target}PEBIP01_TRACK"].translation.z - min(t0[f"{target}BOFOOTL_TRACK"].translation.z,
                                                         t0[f"{target}BOFOOTR_TRACK"].translation.z)
    ratio = dam_hip / src_hip
    inv_map = {v: k for k, v in MAP.items()}

    lift = 0.0  # the ground correction, found after a first pass
    # ground_mode="each": a correction per key, so the mesh's lowest point is on the ground on every key. For clips
    # that go down to the floor (a death, a fall to the knees): lying down, DAM's body is not as deep as the
    # source's, so one correction for the clip floats the stand or sinks the corpse.
    lift_keys = None
    key_at = [0]

    # Straightening: the upper body (the hips and everything mapped above them, not the legs) turned back about the
    # body's left-right axis by a share of the clip's mean forward bend. The hips keep their place; the ground pass
    # below sets the height.
    if straighten is None:
        straighten = CLIP_STRAIGHTEN.get(
            rules_name, STRAIGHTEN_UP if "_Up" in rules_name and rules_name.startswith(STRAIGHTEN_CODES) else 0.0)
    from mathutils import Quaternion
    straight_q = Quaternion(Vector((0.0, 0.0, 1.0)).cross(t_face).normalized(), -straighten * bend) \
        if straighten else Quaternion()

    weapon_q = {}  # point -> (source bone, M), set below

    def target_world(frame):
        world = {}
        for n in order:
            b = bones[n]
            base = t0[n].copy() if b.parent is None else world[b.parent.name] @ (t0[b.parent.name].inverted() @ t0[n])
            src = None if n in hold_bones else inv_map.get(n)
            if n in weapon_q:
                sbone, m = weapon_q[n]
                loc, _, scl = (world[b.parent.name] @ p01_local[n]).decompose()
                world[n] = Matrix.LocRotScale(loc, straight_q @ qF @ _rot(frame[sbone]) @ m, scl)
                continue
            if src is None:
                world[n] = base if b.parent is None else world[b.parent.name] @ p01_local[n]
                continue
            D = _rot(frame[src]) @ _rot(s0[src]).inverted()
            q = (qF @ D @ qF_inv) @ calib[n]
            if src not in LEG_BONES:
                q = straight_q @ q
            loc, _, scl = base.decompose()
            if src == "Hips":
                loc = t0[n].translation + (F.to_3x3() @ (frame["Hips"].translation - s0["Hips"].translation)) * ratio
                loc.z -= lift if lift_keys is None else lift_keys[key_at[0]]
            world[n] = Matrix.LocRotScale(loc, q, scl)
        return world

    # Of each point's maps (its item's symmetry left open), the one nearer how DAM's own stand holds the item on the
    # first frame, so the item turns no more than the source asks.
    left = Vector((0.0, 0.0, 1.0)).cross(t_face).normalized()
    adjust_all = {k: dict(v) for k, v in WEAPON_ADJUST.items()}
    if weapon_adjust is None:
        weapon_adjust = CLIP_WEAPON_ADJUST.get(rules_name)
    for k, v in (weapon_adjust or {}).items():
        adjust_all.setdefault(k, {}).update(v)
    for point, sbone, eq, eq_on, pack, kind in follows:
        held = _rot(target_world(frames[0])[point])
        fe, options = _item_map(T, eq, eq_on, pack, kind, S, sbone)
        m = min(options, key=lambda m: held.rotation_difference(qF @ _rot(frames[0][sbone]) @ m).angle)
        adj = adjust_all.get(point[len(target):], {})
        if any(float(x) for x in adj.values()):
            # The body's left is +left for the right hand's "in" and the other way for the left hand's.
            side = left if point.endswith("R_POINT_TRACK") else -left
            m = m @ _adjust_turn(qF @ _rot(frames[0][sbone]) @ m, fe, adj, side)
        weapon_q[point] = (sbone, m)

    # ---- bake ----
    mesh = next((o for o in sc.objects if o.type == 'MESH' and any(
        md.type == 'ARMATURE' and md.object == T for md in o.modifiers)), None)

    # Only vertices the retarget moves stand on the ground: each one's strongest bone must be a mapped one. A bone
    # the map does not drive keeps the game's stand (DAM's robe points), so seated its robe hangs straight down
    # below the hips, and grounding on it lifted DAM's whole body 0.85 off the floor in the sits.
    driven = set(MAP.values())
    ground_verts = None
    if mesh:
        names = {g.index: g.name for g in mesh.vertex_groups}
        ground_verts = [v.index for v in mesh.data.vertices
                        if v.groups and names.get(max(v.groups, key=lambda g: g.weight).group) in driven]

    def lowest_vertex():
        dg = bpy.context.evaluated_depsgraph_get()
        ev = mesh.evaluated_get(dg)
        m = ev.to_mesh()
        vs = m.vertices
        z = min((mesh.matrix_world @ vs[i].co).z for i in ground_verts) if ground_verts else \
            min((mesh.matrix_world @ v.co).z for v in vs)
        ev.to_mesh_clear()
        return z

    # The ground: the lowest vertex of the target's mesh in the game's own stand (its P01's first frame), where the
    # game stands the model. Its rest pose points the feet down: grounding on the rest's toes sank every clip 0.7
    # into the game's floor (DAM: rest -3.717, P01 -3.021).
    keep = T.animation_data.action
    _set_action(T, p01)
    sc.frame_set(int(p01.frame_range[0]))
    ground = lowest_vertex() if mesh else None
    _set_action(T, keep)

    old = A.get(out_name)
    if old:
        A.remove(old)
    act = A.new(out_name)
    act.use_fake_user = True
    _set_action(T, act)
    step = sc.render.fps / src_fps if not resample else sc.render.fps * frame_ms / 1000.0

    def bake():
        prev = {}
        for i, frame in enumerate(frames):
            key_at[0] = i
            world = target_world(frame)
            arm = {n: Tmw_inv @ world[n] for n in order}
            at = 1.0 + i * step
            for n in order:
                b, pb = bones[n], T.pose.bones[n]
                if b.parent is None:
                    basis = b.matrix_local.inverted() @ arm[n]
                else:
                    basis = (b.matrix_local.inverted() @ b.parent.matrix_local) @ arm[b.parent.name].inverted() @ arm[n]
                loc, q, scl = basis.decompose()
                if n in prev and prev[n].dot(q) < 0:
                    q.negate()
                prev[n] = q
                pb.rotation_mode = 'QUATERNION'
                pb.location, pb.rotation_quaternion, pb.scale = loc, q, scl
                pb.keyframe_insert("location", frame=at, group=n)
                pb.keyframe_insert("rotation_quaternion", frame=at, group=n)

    # Bake, find how far the soles are off the ground over the clip, and bake again with the hips moved by that.
    # (The calibration pose's legs and feet are not DAM's rest, so the source's hip height does not land its feet.)
    if ground_lift is not None:  # given (pieces of one clip baked apart share one ground)
        lift = ground_lift
    bake()
    if mesh is not None and ground_lift is None:
        lowest = None
        for i in range(len(frames)):
            x = 1.0 + i * step
            sc.frame_set(int(math.floor(x)), subframe=x - math.floor(x))
            z = lowest_vertex()
            lowest = z if lowest is None else min(lowest, z)
            if ground_mode == "each":
                lift_keys = (lift_keys or []) + [z - ground]
        lift = lowest - ground
        bake()
    sc.frame_set(1)
    for o, hid, hvp, act_o, slot_o in shown:
        if act_o is not None:
            o.animation_data.action = act_o
            if slot_o is not None:
                o.animation_data.action_slot = slot_o
        o.hide_viewport = hvp
        o.hide_set(hid)
    return {"action": out_name, "keys": len(frames), "dropped_repeated_last": dropped,
            "facing_turn_deg": round(math.degrees(angle), 1), "hip_ratio": round(ratio, 3),
            "ground_lift": round(lift, 3), "bend_deg": round(math.degrees(bend), 1), "straighten": straighten, "weapon_follow": sorted(k[len(target):] for k in weapon_q),
            "seconds": round(len(frames) * (frame_ms / 1000.0 if resample else 1.0 / src_fps), 3)}
