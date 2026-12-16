# SPDX-License-Identifier: GPL-2.0-only
# Play a retargeted clip on two rigs of a skeleton family (DAM and ELM by default; rigs=("DAF", "ELF") for the
# female elves) beside the source rig playing its source clip, in dam.blend's DAM scene. A rig's actions are
# `<RIG>_<clip>` (DAM's the plain clip name).
#
# Run inside dam.blend:  exec(open(path).read(), {"__file__": path}); show("L01_RPG_2H_Base")
#
# The held items shown follow the clip's style: a two-handed clip (2H in its name) holds no shield, a bow clip
# (BOW in its name) only the bow.
# show_chain([...]) plays several clips back to back, looping (an attack sequence, 1, 2, 3, 1, ...).

import bpy
import os as _os
# Where these scripts are (the bone map sits beside them) and the work folder (the .blend, clips.json, the
# manifest). Exec a script with {"__file__": its path}; without one, HAILSTONE_ANIM_TOOLS or the work folder.
TOOLS = _os.path.dirname(_os.path.abspath(globals()["__file__"])) if globals().get("__file__") else \
    _os.environ.get("HAILSTONE_ANIM_TOOLS", _os.path.expanduser("~/blender/dam"))
WORK = _os.environ.get("HAILSTONE_ANIM_WORK", _os.path.expanduser("~/blender/dam"))

# Retargeted action -> the source action it came from, read from the work folder's clips.json (the library's names
# stay out of the repository). Empty without one: show() then has nothing to play beside a clip.
SOURCES = {}
try:
    import json as _json
    _all = {_c["name"]: _c for _c in _json.load(open(_os.path.join(WORK, "clips.json")))["clips"]}
    for _n, _c in _all.items():
        # a clip made from another (`from`) shows that clip's source
        for _ in range(8):
            if "src_action" in _c or _c.get("from") not in _all:
                break
            _c = _all[_c["from"]]
        if "src_action" in _c:
            # a mirrored recipe plays the mirrored source (build_clips.mirror_action's `<src_action>_M`)
            SOURCES.setdefault(_n, _c["src_action"] + ("_M" if _c.get("mirror") else ""))
except (OSError, ValueError):
    pass
# The rigs in scene DAM, each beside the last (DAM at y 0, ELM +4, DAF +8, ELF +12; the source rig at -4).
RIGS = ("DAM", "ELM", "DAF", "ELF", "HIM", "HAM", "HIF", "HAF", "OGF", "OGM", "TRF", "TRM", "DWF", "DWM", "HOF", "HOM", "GNF", "GNM", "HUM", "HUF", "ERM", "ERF", "BAM", "BAF", "IKM", "IKF", "KEM", "KEF")
SHIELDS = [r + "_IT10533" for r in RIGS] + ["SRC_Shield"]


def _act(rig, clip):
    return clip if rig == "DAM" else f"{rig}_{clip}"


def _mute_chain(objs):
    for o in objs:
        if o.animation_data:
            for t in [t for t in o.animation_data.nla_tracks if t.name.startswith("chain")]:
                o.animation_data.nla_tracks.remove(t)


def _play():
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == 'VIEW_3D':
                with bpy.context.temp_override(window=win, area=area):
                    if not bpy.context.screen.is_animation_playing:
                        bpy.ops.screen.animation_play()
                    return bpy.context.screen.is_animation_playing
    return None


SWORDS = [r + "_IT166" for r in RIGS]
BOWS = [r + "_IT12324" for r in RIGS] + ["SRC_Bow"]
SPEARS = [r + "_IT10028" for r in RIGS]
CASTER = [r + n for r in RIGS for n in ("_IT10750", "_IT12431")]
OFFHAND = [r + "_IT166_L" for r in RIGS] + ["SRC_Sword_L"]   # dual wield (_DW): a second sword in the left hand


def _set_items(clips, rigs=("DAM", "ELM")):
    """What the clips hold, from their names:
    _BOW: the bow alone (the game empties the primary to shoot);
    _Magic: the caster's items (primary 10750, secondary 12431) instead of the sword and shield, but _Armed
            (a cast built for the sword and shield, for the melee classes);
    _SP: the spear instead of the sword (the source rig keeps the pack's sword: the pack has no spear), with the
         shield for _SPSH, without it for the two-handed _SP2;
    2H: the sword alone; anything else the sword and the shield."""
    show, held = _items_for(clips, rigs)
    _clear_item_keys()
    for n, s in show.items():
        o = bpy.data.objects.get(n)
        if o:
            o.hide_set(not s)
            o.hide_viewport = False
            o.hide_render = not s
    return held


def _items_for(clips, rigs=("DAM", "ELM")):
    bow = any("_BOW" in c for c in clips)
    cast = any("_Magic" in c and "_Armed" not in c for c in clips)
    dw = any("_DW" in c for c in clips)
    spear = any("_SP" in c and "_DW" not in c for c in clips)   # a dual wielder's thrusts hold swords
    two = any("2H" in c or "_SP2" in c for c in clips)
    bare = any("_None" in c for c in clips)   # empty hands (style none)
    shield = not bow and not two and not cast and not dw and (not spear or any("_SPSH" in c for c in clips))
    show = {n: not bow and not spear and not cast for n in SWORDS}
    show["SRC_Sword"] = not bow
    show.update({n: shield for n in SHIELDS})
    show.update({n: bow for n in BOWS})
    show.update({n: spear for n in SPEARS})
    show.update({n: cast for n in CASTER})
    show.update({n: dw for n in OFFHAND})
    if bare:
        show = {n: False for n in show}
    # the items of rigs not playing stay hidden
    show.update({n: False for n in show if n[:3] in RIGS and n[:3] not in rigs})
    held = "nothing" if bare else "bow" if bow else ("spear" if spear else ("caster's items" if cast else ("two swords" if dw else "sword")))
    return show, held + (" and shield" if shield and not bare else "")


def _clear_item_keys():
    for n in SWORDS + ["SRC_Sword"] + SHIELDS + BOWS + SPEARS + CASTER + OFFHAND:
        o = bpy.data.objects.get(n)
        if o and o.animation_data and o.animation_data.action and \
                o.animation_data.action.name.startswith("_items_"):
            a = o.animation_data.action
            o.animation_data.action = None
            bpy.data.actions.remove(a)


def _key_items(clips, starts, rigs=("DAM", "ELM")):
    """Per clip of a chain, what it holds: the items' visibility keyed (constant) at each clip's start."""
    _clear_item_keys()
    per = [_items_for([c], rigs)[0] for c in clips]
    for n in per[0]:
        o = bpy.data.objects.get(n)
        if not o:
            continue
        o.hide_set(False)
        for s, t in zip(per, starts):
            o.hide_viewport = o.hide_render = not s[n]
            o.keyframe_insert("hide_viewport", frame=t)
            o.keyframe_insert("hide_render", frame=t)
        a = o.animation_data.action
        a.name = "_items_" + n
        for layer in a.layers:
            for strip in layer.strips:
                for cb in strip.channelbags:
                    for fc in cb.fcurves:
                        for kp in fc.keyframe_points:
                            kp.interpolation = 'CONSTANT'


def _labels(clips, starts, end, scene="DAM", elm_clips=None, rigs=("DAM", "ELM")):
    """The clip's name in text above DAM's head (facing +X, as DAM does), one per clip of a chain, each shown only
    while its clip plays (visibility keyed, constant). Objects "_label_NN"; made again on every show.
    elm_clips: ELM plays other clips (show_chain's compare): their names go above ELM's head too ("_label_eNN").
    rigs: the pair playing; the labels go above them."""
    import math
    sc = bpy.data.scenes[scene]
    for o in [o for o in bpy.data.objects if o.name.startswith("_label_")]:
        cu = o.data
        bpy.data.objects.remove(o)
        if cu and cu.users == 0:
            bpy.data.curves.remove(cu)
    for a in [a for a in bpy.data.actions if a.name.startswith("_labelvis_")]:
        bpy.data.actions.remove(a)
    bounds = list(starts) + [end]
    d = bpy.data.objects[rigs[0]].matrix_world.translation
    sets = [("", clips, (d.x, d.y, d.z + 3.5))]
    if elm_clips:
        e = bpy.data.objects[rigs[1]].matrix_world.translation
        # higher than DAM's: long names side by side run into each other seen from the front
        sets.append(("e", elm_clips, (e.x, e.y, e.z + 4.3)))
    for tag, names, where in sets:
        _label_set(sc, tag, names, bounds, where)


def _label_set(sc, tag, clips, bounds, where):
    import math
    for i, c in enumerate(clips):
        cu = bpy.data.curves.new(f"_label_{tag}{i:02d}", 'FONT')
        cu.body = c
        cu.align_x = 'CENTER'
        cu.size = 0.45
        o = bpy.data.objects.new(f"_label_{tag}{i:02d}", cu)
        sc.collection.objects.link(o)
        o.location = where
        o.rotation_euler = (math.pi / 2, 0.0, math.pi / 2)
        if len(clips) > 1:
            for fr, hidden in ((0, True), (bounds[i], False), (bounds[i + 1], True)):
                o.hide_viewport = o.hide_render = hidden
                o.keyframe_insert("hide_viewport", frame=fr)
                o.keyframe_insert("hide_render", frame=fr)
            a = o.animation_data.action
            a.name = f"_labelvis_{tag}{i:02d}"
            for layer in a.layers:
                for strip in layer.strips:
                    for cb in strip.channelbags:
                        for fc in cb.fcurves:
                            for kp in fc.keyframe_points:
                                kp.interpolation = 'CONSTANT'
        # a label must not stay hidden by a key left on frame 0 when its clip starts there
        if len(clips) > 1 and bounds[i] <= 0:
            o.hide_viewport = o.hide_render = False


def show_chain(clips, play=True, speeds=None, blend=False, reverse=(), elm_clips=None, rigs=("DAM", "ELM")):
    """DAM and ELM play `clips` one after another as NLA strips, the source rig its sources at the same times; the
    scene loops over the whole run. `speeds`: a playback rate per clip (1.5 plays it in two-thirds of the time).
    blend: cross-fade each change of clip as the game does (175 ms into a stand or idle fidget, else 100 ms); the
    next clip then starts that much before the last one ends. A clip repeated back to back plays on without one.
    A dict {clip: ms} sets the fade into those clips (a manifest's blend_ms); the others keep the game's.
    reverse: indexes into `clips` played backward (P02 played backward is the stand-up).
    elm_clips: a compare: ELM plays these instead (ELM_<name>, one per clip of `clips`, the same lengths, e.g. the
    originals of DAM's variants), each name above its own rig's head.
    rigs: the two rigs that play (("DAF", "ELF"): the female elves); the others stand at rest."""
    speeds = list(speeds) if speeds else [1.0] * len(clips)
    fps = bpy.data.scenes["DAM"].render.fps
    ms = blend if isinstance(blend, dict) else {}
    fades = [0.0] + [ms.get(c, 175 if c[:3] in ("P01", "O01") else 100) / 1000.0 * fps if (blend and c != p) else 0.0
                     for p, c in zip(clips, clips[1:])]
    A = bpy.data.actions
    sc = bpy.data.scenes["DAM"]
    bpy.context.window.scene = sc
    D, E, S = bpy.data.objects[rigs[0]], bpy.data.objects[rigs[1]], sc.objects["Skeleton"]
    _mute_chain([bpy.data.objects[r] for r in RIGS if bpy.data.objects.get(r)])
    starts, at = [], 1.0
    for c, sp, fd in zip(clips, speeds, fades):
        at -= fd
        starts.append(at)
        a = A[_act(rigs[0], c)]
        # the next clip starts one key after this one's last
        nkeys = max(len(fc.keyframe_points) for fc in a.layers[0].strips[0].channelbags[0].fcurves)
        step = (a.frame_range[1] - a.frame_range[0]) / max(nkeys - 1, 1)
        at += (a.frame_range[1] - a.frame_range[0] + step) / sp
    for o, rig in ((D, rigs[0]), (E, rigs[1])):
        ad = o.animation_data or o.animation_data_create()
        ad.action = None
        ad.use_nla = True
        # A fade needs the two clips on two tracks: a clip on the upper one ("chain_b") fades in over the lower
        # one's and out into the next. The track changes with each change of clip.
        tracks = [ad.nla_tracks.new()]
        tracks[0].name = "chain"
        if any(fades):
            tracks.append(ad.nla_tracks.new(prev=tracks[0]))
            tracks[1].name = "chain_b"
        ti = 0
        for i, (c, t, sp) in enumerate(zip(clips, starts, speeds)):
            if i and c != clips[i - 1] and len(tracks) > 1:
                ti ^= 1
            act = A[_act(rig, elm_clips[i] if (elm_clips and o is E) else c)]
            # made far along the track, scaled, then moved into place, so it never overlaps its neighbour
            st = tracks[ti].strips.new(c, 100000 + 1000 * i, act)
            st.scale = 1.0 / sp
            st.frame_start_ui = t
            if st.action_slot is None and len(act.slots):
                st.action_slot = act.slots[0]
            st.use_reverse = i in reverse
            if len(tracks) > 1:
                # the lower track's clips may hold (the upper one covers them); an upper clip holds only up to a
                # repeat of itself, or it would cover the clip it fades out into
                last = i + 1 == len(clips) or clips[i + 1] == c
                st.extrapolation = 'HOLD_FORWARD' if ti == 0 or last else 'NOTHING'
                if ti == 1:
                    st.blend_in = fades[i]
                    st.blend_out = fades[i + 1] if i + 1 < len(clips) else 0.0
            else:
                st.extrapolation = 'HOLD_FORWARD'
    tr = S.animation_data.nla_tracks["side_by_side"]
    for s in list(tr.strips):
        tr.strips.remove(s)
    for i, (c, t, sp) in enumerate(zip(clips, starts, speeds)):
        src = A[SOURCES[c]]
        st = tr.strips.new(c, 100000 + 1000 * i, src)
        st.scale = sc.render.fps / 30.0 / sp
        st.frame_start_ui = t
        if st.action_slot is None and len(src.slots):
            st.action_slot = src.slots[0]
        st.use_reverse = i in reverse
        st.extrapolation = 'HOLD_FORWARD'
    if len({str(_items_for([c], rigs)[0]) for c in clips}) > 1:
        _key_items(clips, starts, rigs)
    else:
        _set_items(clips, rigs)
    _labels(clips, starts, at, elm_clips=elm_clips, rigs=rigs)
    sc.frame_start, sc.frame_end = 1, int(at)
    sc.frame_set(1)
    bpy.ops.wm.save_mainfile()
    return {"clips": clips, "speeds": speeds, "starts": [round(t, 2) for t in starts],
            "frames": [sc.frame_start, sc.frame_end],
            "playing": _play() if play else None}


def show(clip, play=True, rigs=("DAM", "ELM")):
    A = bpy.data.actions
    sc = bpy.data.scenes["DAM"]
    bpy.context.window.scene = sc
    D, E, S = bpy.data.objects[rigs[0]], bpy.data.objects[rigs[1]], sc.objects["Skeleton"]
    _mute_chain([bpy.data.objects[r] for r in RIGS if bpy.data.objects.get(r)])
    for o, name in ((D, _act(rigs[0], clip)), (E, _act(rigs[1], clip))):
        ad = o.animation_data or o.animation_data_create()
        ad.action = A[name]
        if ad.action_slot is None and len(A[name].slots):
            ad.action_slot = A[name].slots[0]
    src = A[SOURCES[clip]]
    tr = S.animation_data.nla_tracks["side_by_side"]
    for s in list(tr.strips):
        tr.strips.remove(s)
    st = tr.strips.new("source", 1, src)
    st.scale = sc.render.fps / 30.0
    if st.action_slot is None and len(src.slots):
        st.action_slot = src.slots[0]
    st.extrapolation = 'HOLD'
    held = _set_items([clip], rigs)
    end = A[_act(rigs[0], clip)].frame_range[1]
    _labels([clip], [1.0], end, rigs=rigs)
    sc.frame_start, sc.frame_end = 1, int(round(end))
    sc.frame_set(1)
    bpy.ops.wm.save_mainfile()
    playing = None
    if play:
        for win in bpy.context.window_manager.windows:
            for area in win.screen.areas:
                if area.type == 'VIEW_3D':
                    with bpy.context.temp_override(window=win, area=area):
                        if not bpy.context.screen.is_animation_playing:
                            bpy.ops.screen.animation_play()
                        playing = bpy.context.screen.is_animation_playing
                    break
            if playing is not None:
                break
    return {"clip": clip, "source": SOURCES[clip], "held": held, "frames": [sc.frame_start, sc.frame_end],
            "playing": playing}
