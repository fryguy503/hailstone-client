# SPDX-License-Identifier: GPL-2.0-only
# Export a pack's clips for one model as <out>/<CODE>.glb, run headless on a COPY of the work .blend (it deletes
# every other action and the rigs' NLA tracks, so the game's own clips never reach the file):
#
#   blender --background copy.blend --python export_pack.py -- CODE OUT_DIR CLIPS_JSON
#
# The DAM rig's clips are the actions named as in clips.json; another rig's are "<CODE>_<name>", exported under the
# plain name, which is what the model's manifest (<CODE>.ini) names. Settings are the proposal's
# (docs/research/animation-packs.md, "Blender export settings").

import json, os, struct, sys


def trim_glb(path, tol=1e-5):
    """The written file made smaller without changing what the client plays (src/assets/animation_packs.cpp): scale
    channels dropped (the reader ignores them); a channel that never changes dropped where it equals the bone's rest
    pose (a bone without a channel holds the node's rest) and cut to one key otherwise; every animation array packed
    into one buffer view, identical arrays shared. A clip in which nothing moves keeps one channel over its whole span,
    since the reader takes a clip's length from its channels' keys. Returns (bytes before, bytes after).
    Why: forced sampling keys every bone's rotation, translation and scale on every frame. In DAM's file 89% of the
    57,408 channels never changed, and the JSON describing them (10.6 MB) was more than twice the keys (4.6 MB)."""
    import numpy as np
    raw = open(path, "rb").read()
    jlen = struct.unpack_from("<I", raw, 12)[0]
    j = json.loads(raw[20:20 + jlen])
    bin0 = 20 + jlen + 8
    blen = struct.unpack_from("<I", raw, 20 + jlen)[0]
    old = raw[bin0:bin0 + blen]
    acc, views = j["accessors"], j["bufferViews"]
    width = {"SCALAR": 1, "VEC3": 3, "VEC4": 4}

    def array(i):
        a = acc[i]
        v = views[a["bufferView"]]
        if a["componentType"] != 5126 or v.get("byteStride"):
            raise SystemExit(f"{path}: accessor {i} is not packed float32")
        o = v.get("byteOffset", 0) + a.get("byteOffset", 0)
        return np.frombuffer(old, np.float32, a["count"] * width[a["type"]], o).reshape(a["count"], width[a["type"]])

    anim_acc = {i for an in j.get("animations", []) for s in an["samplers"] for i in (s["input"], s["output"])}
    new_bin = bytearray()

    def put(data):
        while len(new_bin) % 4:
            new_bin.append(0)
        at = len(new_bin)
        new_bin.extend(data)
        return at

    # Everything else (the skin's inverse bind matrices) keeps a view of its own.
    new_views, new_acc, acc_map, view_map = [], [], {}, {}
    for i, a in enumerate(acc):
        if i in anim_acc:
            continue
        vi = a["bufferView"]
        if vi not in view_map:
            v = dict(views[vi])
            o = v.get("byteOffset", 0)
            v["byteOffset"] = put(old[o:o + v["byteLength"]])
            view_map[vi] = len(new_views)
            new_views.append(v)
        b = dict(a)
        b["bufferView"] = view_map[vi]
        acc_map[i] = len(new_acc)
        new_acc.append(b)
    for key in ("skins", "meshes"):
        for item in j.get(key, []):
            if "inverseBindMatrices" in item:
                item["inverseBindMatrices"] = acc_map[item["inverseBindMatrices"]]
            for p in item.get("primitives", []):
                p["attributes"] = {k: acc_map[x] for k, x in p["attributes"].items()}
                if "indices" in p:
                    p["indices"] = acc_map[p["indices"]]
    # The animations' arrays, all in one view.
    anim_view = len(new_views)
    anim_start = None
    shared = {}

    def accessor(data, kind, is_input):
        data = np.ascontiguousarray(data, np.float32)
        key = (kind, data.tobytes())
        if key in shared:
            return shared[key]
        nonlocal anim_start
        at = put(key[1])
        if anim_start is None:
            anim_start = at
        a = {"bufferView": anim_view, "byteOffset": at, "componentType": 5126, "count": int(data.shape[0]),
             "type": kind}
        if is_input:  # glTF asks min and max of an animation's times
            a["min"], a["max"] = [float(data.min())], [float(data.max())]
        shared[key] = len(new_acc)
        new_acc.append(a)
        return shared[key]

    nodes = j["nodes"]
    for an in j.get("animations", []):
        chans, samps, full = [], [], False
        span = None
        for c in an["channels"]:
            s = an["samplers"][c["sampler"]]
            path_ = c["target"]["path"]
            times, values = array(s["input"]), array(s["output"])
            if span is None or times[-1, 0] - times[0, 0] > span[1] - span[0]:
                span = (float(times[0, 0]), float(times[-1, 0]), c, s)
            if path_ == "scale":
                continue
            if s.get("interpolation", "LINEAR") == "LINEAR" and np.allclose(values, values[0], atol=tol):
                rest = nodes[c["target"]["node"]].get(path_, [0.0, 0.0, 0.0, 1.0] if path_ == "rotation" else
                                                      [0.0, 0.0, 0.0])
                rest = np.array(rest, np.float32)
                if np.allclose(values[0], rest, atol=tol) or (path_ == "rotation" and
                                                               np.allclose(values[0], -rest, atol=tol)):
                    continue
                times, values = times[:1], values[:1]
            else:
                full = True
            samps.append({"input": accessor(times, "SCALAR", True),
                          "output": accessor(values, s_type(path_), False),
                          "interpolation": s.get("interpolation", "LINEAR")})
            chans.append({"sampler": len(samps) - 1, "target": dict(c["target"])})
        if not full and span is not None:
            # nothing moves: one channel keeps the clip's first and last time
            t0, t1, c, s = span
            path_ = c["target"]["path"] if c["target"]["path"] != "scale" else "rotation"
            node = c["target"]["node"]
            v = (array(s["output"])[:1] if c["target"]["path"] != "scale" else
                 np.array([nodes[node].get("rotation", [0.0, 0.0, 0.0, 1.0])], np.float32))
            samps.append({"input": accessor(np.array([[t0], [t1]], np.float32), "SCALAR", True),
                          "output": accessor(np.vstack([v, v]), s_type(path_), False), "interpolation": "LINEAR"})
            chans = [ch for ch in chans if ch["target"] != {"node": node, "path": path_}]
            chans.append({"sampler": len(samps) - 1, "target": {"node": node, "path": path_}})
        an["channels"], an["samplers"] = chans, samps
    if anim_start is not None:
        new_views.append({"buffer": 0, "byteOffset": anim_start, "byteLength": len(new_bin) - anim_start})
        for a in new_acc[len(new_acc) - len(shared):]:
            a["byteOffset"] -= anim_start
    while len(new_bin) % 4:
        new_bin.append(0)
    j["accessors"], j["bufferViews"] = new_acc, new_views
    j["buffers"] = [{"byteLength": len(new_bin)}]
    text = json.dumps(j, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    out = struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(text) + 8 + len(new_bin))
    out += struct.pack("<II", len(text), 0x4E4F534A) + text + struct.pack("<II", len(new_bin), 0x004E4942) + new_bin
    open(path, "wb").write(out)
    return len(raw), len(out)


def s_type(path_):
    return "VEC4" if path_ == "rotation" else "VEC3"


def main():
    import bpy
    code, out_dir, clips_json = sys.argv[sys.argv.index("--") + 1:][:3]
    names = [r["name"] for r in json.load(open(clips_json))["clips"]]
    A = bpy.data.actions
    want = {(n if code == "DAM" else f"{code}_{n}"): n for n in names}
    missing = [a for a in want if a not in A]
    if missing:
        raise SystemExit(f"missing actions: {missing[:10]}")
    for o in bpy.data.objects:
        if o.animation_data:
            for t in list(o.animation_data.nla_tracks):
                o.animation_data.nla_tracks.remove(t)
            o.animation_data.action = None
    for a in list(A):
        if a.name not in want:
            A.remove(a)
    for a in list(A):
        a.name = want[a.name] + "__tmp"
    for a in list(A):
        a.name = a.name[:-5]
    rig = bpy.data.objects[code]
    # Only the model's rig goes in: the library's rig, the other rigs, the body and the held items (the game's models)
    # stay out of the file.
    for o in list(bpy.data.objects):
        if o is not rig:
            bpy.data.objects.remove(o)
    scene = bpy.context.scene  # headless: the scene the file was saved in (DAM's holds DAM and ELM)
    if rig.name not in scene.objects:
        raise SystemExit(f"{code} is not in scene {scene.name}")
    # The exporter writes every scene, and a rig in two scenes (ELM is in DAM's and its own) would go in twice.
    for s in list(bpy.data.scenes):
        if s is not scene:
            bpy.data.scenes.remove(s)
    for o in scene.objects:
        o.select_set(False)
    rig.hide_set(False)
    rig.select_set(True)
    bpy.context.view_layer.objects.active = rig
    os.makedirs(out_dir, exist_ok=True)
    bpy.ops.export_scene.gltf(filepath=os.path.join(out_dir, f"{code}.glb"), export_format="GLB", use_selection=True,
                              export_yup=True, export_def_bones=False, export_animation_mode="ACTIONS",
                              export_force_sampling=True, export_frame_step=1, export_anim_single_armature=True)
    before, after = trim_glb(os.path.join(out_dir, f"{code}.glb"))
    print(f"EXPORTED {code}: {len(A)} clips, {before / 1e6:.1f} MB trimmed to {after / 1e6:.1f} MB")


if __name__ == "__main__" and "--" in sys.argv:
    main()
