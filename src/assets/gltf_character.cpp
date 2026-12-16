#include "assets/gltf_character.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

#include <glm/gtc/quaternion.hpp>

#include "assets/gltf_write.h"
#include "core/byte_io.h"

namespace hailstone::assets {

namespace {

using gltf_write::json_string;
using gltf_write::num;
using gltf_write::uri_encode;

// EQ's Z-up frame to glTF's Y-up one: glTF (x, y, z) is EQ (x, -z, y) (assets/gltf_mesh.h), a quarter turn about x.
const glm::mat3 kToGltf(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));

constexpr int kArrayBuffer = 34962, kElementArrayBuffer = 34963;
constexpr int kFloat = 5126, kUnsignedShort = 5123, kUnsignedInt = 5125;

// The pose `f` of bone `b` in `clip`: a one-key track holds, a shorter track wraps (docs/formats/characters.md
// "Frame time"), a bone the clip has no keys for holds its rest pose.
BonePose clip_pose(const AnimationClip& clip, std::size_t b, std::size_t f, const BonePose& rest) {
    if (b >= clip.tracks.size() || clip.tracks[b].empty()) return rest;
    const AnimationTrack& keys = clip.tracks[b];
    return keys.size() == 1 ? keys.front() : keys[f % keys.size()];
}

bool scaled(const glm::vec3& s) {
    return std::abs(s.x - 1.0f) > 1e-6f || std::abs(s.y - 1.0f) > 1e-6f || std::abs(s.z - 1.0f) > 1e-6f;
}

struct Writer {
    ByteWriter bin;
    std::string views, accessors;
    int view_count = 0, accessor_count = 0;

    int view(std::size_t offset, std::size_t length, int target) {
        if (!views.empty()) views += ',';
        views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) + ",\"byteLength\":" + std::to_string(length);
        if (target) views += ",\"target\":" + std::to_string(target);
        views += '}';
        return view_count++;
    }
    int accessor(int view_index, std::size_t offset, int component, std::size_t count, const char* type,
                 const std::string& bounds = {}) {
        if (!accessors.empty()) accessors += ',';
        accessors += "{\"bufferView\":" + std::to_string(view_index) + ",\"byteOffset\":" + std::to_string(offset) +
                     ",\"componentType\":" + std::to_string(component) + ",\"count\":" + std::to_string(count) +
                     ",\"type\":\"" + type + "\"" + bounds + "}";
        return accessor_count++;
    }
};

std::string vec_bounds(const float* lo, const float* hi, int n) {
    std::string s = ",\"min\":[";
    for (int i = 0; i < n; ++i) s += (i ? "," : "") + num(lo[i]);
    s += "],\"max\":[";
    for (int i = 0; i < n; ++i) s += (i ? "," : "") + num(hi[i]);
    return s + "]";
}

} // namespace

std::vector<std::byte> write_character_glb(const CharacterModel& model, const CharacterMesh& mesh,
                                           std::span<const std::string> image_uris) {
    const std::size_t n = model.bone_names.size();
    const glm::quat to_gltf_q = glm::quat_cast(kToGltf);
    const glm::mat4 to_gltf_m(kToGltf);

    // The rest pose: the "" clip's first frame, a bone it has no keys for at the identity.
    std::vector<BonePose> rest(n);
    if (const auto it = model.clips.find(""); it != model.clips.end())
        for (std::size_t b = 0; b < n; ++b) rest[b] = clip_pose(it->second, b, 0, BonePose{});
    std::vector<glm::mat4> rest_model;
    model.compose(rest, rest_model);
    rest_model.resize(n, glm::mat4(1.0f));

    // A bone's local pose in the file: a root's takes the turn to Y up, every other bone's is EQ's own.
    auto file_pose = [&](std::size_t b, BonePose p) {
        if (model.parents[b] < 0) {
            p.translation = kToGltf * p.translation;
            p.rotation = to_gltf_q * p.rotation;
        }
        p.rotation = glm::normalize(p.rotation);
        return p;
    };

    // Each bone's bind pose in the file's model space.
    const bool eqg_bind = model.eqg && model.inverse_bind.size() == n;
    std::vector<glm::mat4> bind(n);
    for (std::size_t b = 0; b < n; ++b)
        bind[b] = to_gltf_m * (eqg_bind ? glm::inverse(model.inverse_bind[b]) : rest_model[b]);

    Writer w;

    // ---- the mesh: the triangles whose vertices hang only from the model's own bones ----
    auto own_bones = [&](const SkinnedVertex& v) {
        for (int k = 0; k < 4; ++k)
            if ((k == 0 || v.weights[k] > 0.0f) && v.bones[static_cast<std::size_t>(k)] >= n) return false;
        return true;
    };
    std::vector<std::uint32_t> remap(mesh.vertices.size(), std::numeric_limits<std::uint32_t>::max());
    std::vector<std::uint32_t> kept;  // source vertex of each written one
    std::vector<std::uint32_t> tris;  // written indices, counter-clockwise from the front
    struct Prim {
        std::size_t first = 0, count = 0;
        std::uint32_t material = 0;
    };
    std::vector<Prim> prims;
    for (const auto& part : mesh.parts) {
        if (part.material < mesh.materials.size() && mesh.materials[part.material].blend == BlendMode::Invisible)
            continue;
        Prim prim{tris.size(), 0, part.material};
        for (std::uint32_t k = 0; k + 2 < part.index_count; k += 3) {
            const std::size_t at = std::size_t(part.first_index) + k;
            if (at + 2 >= mesh.indices.size()) break;
            std::uint32_t t[3] = {mesh.indices[at], mesh.indices[at + 1], mesh.indices[at + 2]};
            bool ok = true;
            for (std::uint32_t i : t) ok = ok && i < mesh.vertices.size() && own_bones(mesh.vertices[i]);
            if (!ok) continue;
            // WLD triangles are clockwise from the front; EQG ones counter-clockwise (assets/model.h front_ccw).
            if (!model.eqg) std::swap(t[1], t[2]);
            for (std::uint32_t i : t) {
                if (remap[i] == std::numeric_limits<std::uint32_t>::max()) {
                    remap[i] = static_cast<std::uint32_t>(kept.size());
                    kept.push_back(i);
                }
                tris.push_back(remap[i]);
            }
            prim.count += 3;
        }
        if (prim.count) prims.push_back(prim);
    }

    std::string mesh_json;
    if (!kept.empty()) {
        float lo[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                       std::numeric_limits<float>::max()};
        float hi[3] = {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
                       std::numeric_limits<float>::lowest()};
        const std::size_t positions_at = w.bin.size();
        std::vector<glm::vec3> normals;
        normals.reserve(kept.size());
        for (std::uint32_t i : kept) {
            const SkinnedVertex& v = mesh.vertices[i];
            glm::vec3 p, nrm;
            if (eqg_bind) {
                p = kToGltf * v.position;
                nrm = kToGltf * v.normal;
            } else {
                const glm::mat4& m = bind[v.bones[0]];
                p = glm::vec3(m * glm::vec4(v.position, 1.0f));
                nrm = glm::mat3(m) * v.normal;
            }
            const float len = glm::length(nrm);
            normals.push_back(std::isfinite(len) && len > 1e-12f ? nrm / len : glm::vec3(0.0f, 1.0f, 0.0f));
            for (int c = 0; c < 3; ++c) lo[c] = std::min(lo[c], p[c]), hi[c] = std::max(hi[c], p[c]);
            w.bin.f32(p.x), w.bin.f32(p.y), w.bin.f32(p.z);
        }
        const std::size_t normals_at = w.bin.size();
        for (const auto& nrm : normals) w.bin.f32(nrm.x), w.bin.f32(nrm.y), w.bin.f32(nrm.z);
        const std::size_t uvs_at = w.bin.size();
        for (std::uint32_t i : kept) w.bin.f32(mesh.vertices[i].uv.x), w.bin.f32(mesh.vertices[i].uv.y);
        const std::size_t joints_at = w.bin.size();
        std::vector<glm::vec4> weights;
        weights.reserve(kept.size());
        for (std::uint32_t i : kept) {
            const SkinnedVertex& v = mesh.vertices[i];
            glm::vec4 wt = eqg_bind ? glm::max(v.weights, glm::vec4(0.0f)) : glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
            const float sum = wt.x + wt.y + wt.z + wt.w;
            wt = std::isfinite(sum) && sum > 0.0f ? wt / sum : glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
            weights.push_back(wt);
            for (int k = 0; k < 4; ++k)
                w.bin.le(static_cast<std::uint16_t>(wt[k] > 0.0f || k == 0 ? v.bones[static_cast<std::size_t>(k)] : 0));
        }
        const std::size_t weights_at = w.bin.size();
        for (const auto& wt : weights) w.bin.f32(wt.x), w.bin.f32(wt.y), w.bin.f32(wt.z), w.bin.f32(wt.w);
        const std::size_t indices_at = w.bin.size();
        for (std::uint32_t i : tris) w.bin.le(i);
        const std::size_t end = w.bin.size();

        const std::size_t count = kept.size();
        const int pos = w.accessor(w.view(positions_at, normals_at - positions_at, kArrayBuffer), 0, kFloat, count,
                                   "VEC3", vec_bounds(lo, hi, 3));
        const int nor = w.accessor(w.view(normals_at, uvs_at - normals_at, kArrayBuffer), 0, kFloat, count, "VEC3");
        const int uv = w.accessor(w.view(uvs_at, joints_at - uvs_at, kArrayBuffer), 0, kFloat, count, "VEC2");
        const int jnt = w.accessor(w.view(joints_at, weights_at - joints_at, kArrayBuffer), 0, kUnsignedShort, count,
                                   "VEC4");
        const int wgt = w.accessor(w.view(weights_at, indices_at - weights_at, kArrayBuffer), 0, kFloat, count, "VEC4");
        const int index_view = w.view(indices_at, end - indices_at, kElementArrayBuffer);
        const std::string attributes = "{\"POSITION\":" + std::to_string(pos) + ",\"NORMAL\":" + std::to_string(nor) +
                                       ",\"TEXCOORD_0\":" + std::to_string(uv) + ",\"JOINTS_0\":" +
                                       std::to_string(jnt) + ",\"WEIGHTS_0\":" + std::to_string(wgt) + "}";
        mesh_json = "{\"name\":";
        json_string(mesh_json, model.code);
        mesh_json += ",\"primitives\":[";
        for (std::size_t p = 0; p < prims.size(); ++p) {
            const int idx = w.accessor(index_view, prims[p].first * 4, kUnsignedInt, prims[p].count, "SCALAR");
            mesh_json += std::string(p ? "," : "") + "{\"attributes\":" + attributes + ",\"indices\":" +
                         std::to_string(idx);
            if (prims[p].material < mesh.materials.size())
                mesh_json += ",\"material\":" + std::to_string(prims[p].material);
            mesh_json += "}";
        }
        mesh_json += "]}";
    }

    // ---- the inverse bind matrices and the animations, in one view ----
    const std::size_t data_at = w.bin.size();
    // The view's index is known only at the end; accessors name it by this placeholder, replaced then.
    const std::string data_view_mark = "\"bufferView\":@DATA@";
    auto data_accessor = [&](std::size_t offset, std::size_t count, const char* type, const std::string& bounds = {}) {
        if (!w.accessors.empty()) w.accessors += ',';
        w.accessors += "{" + data_view_mark + ",\"byteOffset\":" + std::to_string(offset - data_at) +
                       ",\"componentType\":" + std::to_string(kFloat) + ",\"count\":" + std::to_string(count) +
                       ",\"type\":\"" + type + "\"" + bounds + "}";
        return w.accessor_count++;
    };

    int inverse_binds = -1;
    if (n) {
        const std::size_t at = w.bin.size();
        for (std::size_t b = 0; b < n; ++b) {
            const glm::mat4 inv = glm::inverse(bind[b]);
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) w.bin.f32(inv[c][r]);
        }
        inverse_binds = data_accessor(at, n, "MAT4");
    }

    // Bones with a scale channel: those some pose scales.
    std::vector<bool> has_scale(n, false);
    for (std::size_t b = 0; b < n; ++b) has_scale[b] = scaled(rest[b].scale);
    for (const auto& [code, clip] : model.clips)
        for (std::size_t b = 0; b < n && b < clip.tracks.size(); ++b)
            if (!has_scale[b])
                for (std::size_t k = 0; k < clip.tracks[b].size(); ++k)
                    if (scaled(clip.tracks[b][k].scale)) {
                        has_scale[b] = true;
                        break;
                    }

    int time_zero = -1; // the one key of a channel that does not change
    auto single_time = [&]() {
        if (time_zero < 0) {
            const std::size_t at = w.bin.size();
            w.bin.f32(0.0f);
            const float z = 0.0f;
            time_zero = data_accessor(at, 1, "SCALAR", vec_bounds(&z, &z, 1));
        }
        return time_zero;
    };

    std::string animations;
    auto add_animation = [&](const std::string& name, const std::string& body) {
        if (!animations.empty()) animations += ',';
        animations += "{\"name\":";
        json_string(animations, name);
        animations += body + "}";
    };
    std::vector<BonePose> poses;
    for (const auto& [code, clip] : model.clips) {
        if (code.empty()) continue;
        const std::size_t frames = std::max<std::uint32_t>(clip.frame_count, 1);
        const std::size_t times_at = w.bin.size();
        float first = 0.0f, last = 0.0f;
        for (std::size_t f = 0; f < frames; ++f) {
            const std::uint32_t ms = f < clip.frame_times_ms.size() ? clip.frame_times_ms[f]
                                                                     : static_cast<std::uint32_t>(f) * clip.frame_ms;
            const float t = static_cast<float>(ms) / AnimationClip::kMsPerSecond;
            if (f == 0) first = t;
            last = t;
            w.bin.f32(t);
        }
        const int times = data_accessor(times_at, frames, "SCALAR", vec_bounds(&first, &last, 1));

        std::string samplers, channels;
        int sampler = 0;
        auto channel = [&](std::size_t b, const char* path, int input, int output) {
            if (!samplers.empty()) samplers += ',', channels += ',';
            samplers += "{\"input\":" + std::to_string(input) + ",\"output\":" + std::to_string(output) +
                        ",\"interpolation\":\"LINEAR\"}";
            channels += "{\"sampler\":" + std::to_string(sampler++) + ",\"target\":{\"node\":" + std::to_string(b) +
                        ",\"path\":\"" + path + "\"}}";
        };
        for (std::size_t b = 0; b < n; ++b) {
            poses.resize(frames);
            for (std::size_t f = 0; f < frames; ++f) {
                poses[f] = file_pose(b, clip_pose(clip, b, f, rest[b]));
                // Keep each rotation on the same side as the one before, so that no importer turns the long way.
                if (f && glm::dot(poses[f].rotation, poses[f - 1].rotation) < 0.0f)
                    poses[f].rotation = -poses[f].rotation;
            }
            auto constant = [&](auto get) {
                for (std::size_t f = 1; f < frames; ++f)
                    if (get(poses[f]) != get(poses[0])) return false;
                return true;
            };
            auto rot = [](const BonePose& p) { return p.rotation; };
            auto tra = [](const BonePose& p) { return p.translation; };
            auto sca = [](const BonePose& p) { return p.scale; };

            const bool rot_still = constant(rot);
            std::size_t at = w.bin.size();
            for (std::size_t f = 0; f < (rot_still ? 1 : frames); ++f) {
                const glm::quat& q = poses[f].rotation;
                w.bin.f32(q.x), w.bin.f32(q.y), w.bin.f32(q.z), w.bin.f32(q.w);
            }
            channel(b, "rotation", rot_still ? single_time() : times,
                    data_accessor(at, rot_still ? 1 : frames, "VEC4"));

            const bool tra_still = constant(tra);
            at = w.bin.size();
            for (std::size_t f = 0; f < (tra_still ? 1 : frames); ++f) {
                const glm::vec3& t = poses[f].translation;
                w.bin.f32(t.x), w.bin.f32(t.y), w.bin.f32(t.z);
            }
            channel(b, "translation", tra_still ? single_time() : times,
                    data_accessor(at, tra_still ? 1 : frames, "VEC3"));

            if (has_scale[b]) {
                const bool sca_still = constant(sca);
                at = w.bin.size();
                for (std::size_t f = 0; f < (sca_still ? 1 : frames); ++f) {
                    const glm::vec3& s = poses[f].scale;
                    w.bin.f32(s.x), w.bin.f32(s.y), w.bin.f32(s.z);
                }
                channel(b, "scale", sca_still ? single_time() : times,
                        data_accessor(at, sca_still ? 1 : frames, "VEC3"));
            }
        }
        if (samplers.empty()) continue;
        const std::string body = ",\"samplers\":[" + samplers + "],\"channels\":[" + channels +
                                 "],\"extras\":{\"hailstone_frame_ms\":" + std::to_string(clip.frame_ms) +
                                 ",\"hailstone_borrowed\":" + (clip.borrowed ? "true" : "false") + "}";
        add_animation(code, body);
        // An EQG model's classic codes for this clip, over the same keys.
        for (const auto& [alias, target] : model.clip_aliases)
            if (target == code && !model.clips.contains(alias)) add_animation(alias, body);
    }
    const std::size_t data_end = w.bin.size();
    if (data_end > data_at) {
        const int data_view = w.view(data_at, data_end - data_at, 0);
        const std::string mark = data_view_mark;
        const std::string real = "\"bufferView\":" + std::to_string(data_view);
        for (std::size_t p = w.accessors.find(mark); p != std::string::npos; p = w.accessors.find(mark, p + real.size()))
            w.accessors.replace(p, mark.size(), real);
    }

    // ---- materials ----
    std::string materials, textures, images;
    int texture_count = 0;
    for (std::size_t i = 0; i < mesh.materials.size(); ++i) {
        const Material& m = mesh.materials[i];
        if (i) materials += ',';
        materials += "{\"name\":";
        json_string(materials, m.name);
        materials += ",\"pbrMetallicRoughness\":{";
        if (i < image_uris.size() && !image_uris[i].empty()) {
            if (texture_count) textures += ',', images += ',';
            images += "{\"uri\":";
            json_string(images, uri_encode(image_uris[i]));
            images += '}';
            textures += "{\"source\":" + std::to_string(texture_count) + "}";
            materials += "\"baseColorTexture\":{\"index\":" + std::to_string(texture_count++) + "},";
        }
        if (i < mesh.tints.size() && (mesh.tints[i] >> 24) != 0) {
            const std::uint32_t c = mesh.tints[i];
            materials += "\"baseColorFactor\":[" + num(static_cast<float>((c >> 16) & 0xff) / 255.0f) + "," +
                         num(static_cast<float>((c >> 8) & 0xff) / 255.0f) + "," +
                         num(static_cast<float>(c & 0xff) / 255.0f) + ",1],";
        }
        materials += "\"metallicFactor\":0,\"roughnessFactor\":1}";
        if (m.blend == BlendMode::Masked) materials += ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5";
        else if (m.blend != BlendMode::Opaque) materials += ",\"alphaMode\":\"BLEND\"";
        if (m.two_sided) materials += ",\"doubleSided\":true";
        materials += '}';
    }

    // ---- nodes: the bones in order, then the mesh ----
    std::vector<std::vector<std::size_t>> children(n);
    std::string roots;
    for (std::size_t b = 0; b < n; ++b) {
        const std::int32_t p = model.parents[b];
        if (p >= 0 && static_cast<std::size_t>(p) < n) children[static_cast<std::size_t>(p)].push_back(b);
        else roots += (roots.empty() ? "" : ",") + std::to_string(b);
    }
    std::string nodes;
    for (std::size_t b = 0; b < n; ++b) {
        const BonePose p = file_pose(b, rest[b]);
        if (b) nodes += ',';
        nodes += "{\"name\":";
        json_string(nodes, model.bone_names[b]);
        nodes += ",\"translation\":[" + num(p.translation.x) + "," + num(p.translation.y) + "," + num(p.translation.z) +
                 "],\"rotation\":[" + num(p.rotation.x) + "," + num(p.rotation.y) + "," + num(p.rotation.z) + "," +
                 num(p.rotation.w) + "]";
        if (scaled(p.scale)) nodes += ",\"scale\":[" + num(p.scale.x) + "," + num(p.scale.y) + "," + num(p.scale.z) + "]";
        if (!children[b].empty()) {
            nodes += ",\"children\":[";
            for (std::size_t c = 0; c < children[b].size(); ++c)
                nodes += (c ? "," : "") + std::to_string(children[b][c]);
            nodes += "]";
        }
        nodes += "}";
    }
    if (!mesh_json.empty()) {
        if (n) nodes += ',';
        nodes += "{\"name\":";
        json_string(nodes, model.code);
        nodes += ",\"mesh\":0";
        if (inverse_binds >= 0) nodes += ",\"skin\":0";
        nodes += "}";
        roots += (roots.empty() ? "" : ",") + std::to_string(n);
    }

    std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Hailstone chrdump\",\"extras\":{"
                       "\"hailstone_character\":";
    json_string(json, model.code);
    json += ",\"hailstone_source\":";
    json_string(json, model.source);
    json += "}},\"scene\":0,\"scenes\":[{\"nodes\":[" + roots + "]}],\"nodes\":[" + nodes + "]";
    if (!mesh_json.empty()) json += ",\"meshes\":[" + mesh_json + "]";
    if (inverse_binds >= 0 && !mesh_json.empty()) {
        json += ",\"skins\":[{\"name\":";
        json_string(json, model.code);
        json += ",\"inverseBindMatrices\":" + std::to_string(inverse_binds) + ",\"joints\":[";
        for (std::size_t b = 0; b < n; ++b) json += (b ? "," : "") + std::to_string(b);
        json += "]}]";
    }
    if (!animations.empty()) json += ",\"animations\":[" + animations + "]";
    if (!materials.empty()) json += ",\"materials\":[" + materials + "]";
    if (texture_count) json += ",\"textures\":[" + textures + "],\"images\":[" + images + "]";
    if (w.bin.size()) json += ",\"buffers\":[{\"byteLength\":" + std::to_string(w.bin.size()) + "}]";
    if (!w.views.empty()) json += ",\"bufferViews\":[" + w.views + "]";
    if (!w.accessors.empty()) json += ",\"accessors\":[" + w.accessors + "]";
    json += "}";
    return gltf_write::glb(std::move(json), w.bin.take());
}

} // namespace hailstone::assets
