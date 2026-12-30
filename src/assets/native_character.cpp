// The self-contained actor profile in docs/formats/characters.md. cgltf reads the
// graph. All numeric streams are tightly packed slices of the GLB's own BIN.
#include "assets/native_character.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>

#include <cgltf.h>

#include "assets/png_read.h"
#include "core/byte_io.h"

namespace hailstone::assets {
namespace {

void require(bool ok) {
    if (!ok) throw std::runtime_error("invalid native actor GLB");
}

glm::vec3 z_up(float x, float y, float z) {
    require(std::abs(x) < 100000 && std::abs(y) < 100000 && std::abs(z) < 100000);
    return {x, -z, y};
}

glm::vec3 vector3(ByteReader& stream) {
    const float x = stream.f32();
    const float y = stream.f32();
    const float z = stream.f32();
    return z_up(x, y, z);
}

struct Binary {
    std::span<const std::byte> bytes;
    std::span<const std::byte> view(const cgltf_buffer_view* v) const {
        require(v && !v->has_meshopt_compression && !v->stride && v->offset <= bytes.size() &&
                v->size <= bytes.size() - v->offset);
        return bytes.subspan(v->offset, v->size);
    }
    ByteReader stream(const cgltf_accessor* a, std::size_t count, cgltf_type type,
                      cgltf_component_type component = cgltf_component_type_r_32f) const {
        require(a && !a->is_sparse && !a->normalized && a->type == type && a->component_type == component &&
                a->count == count && !a->offset);
        const auto raw = view(a->buffer_view);
        require(raw.size() == count * cgltf_calc_size(type, component));
        return ByteReader(raw);
    }
};

void geometry(const Binary& bin, const cgltf_primitive& prim, CharacterModel& model) {
    require(prim.type == cgltf_primitive_type_triangles && !prim.targets_count && prim.indices &&
            prim.attributes_count == 5 && !prim.has_draco_mesh_compression);
    auto attribute = [&](cgltf_attribute_type type) {
        const auto* a = cgltf_find_accessor(&prim, type, 0);
        require(a != nullptr);
        return a;
    };
    const auto* pos = attribute(cgltf_attribute_type_position);
    const auto n = pos->count;
    require(n && n <= 250000);
    auto positions = bin.stream(pos, n, cgltf_type_vec3);
    auto normals = bin.stream(attribute(cgltf_attribute_type_normal), n, cgltf_type_vec3);
    auto uvs = bin.stream(attribute(cgltf_attribute_type_texcoord), n, cgltf_type_vec2);
    auto joints = bin.stream(attribute(cgltf_attribute_type_joints), n, cgltf_type_vec4, cgltf_component_type_r_16u);
    auto weights = bin.stream(attribute(cgltf_attribute_type_weights), n, cgltf_type_vec4);
    model.vertices.resize(n);
    for (auto& v : model.vertices) {
        v.position = vector3(positions);
        v.normal = vector3(normals);
        require(std::abs(glm::length(v.normal) - 1.0f) < 0.01f);
        v.uv.x = uvs.f32();
        v.uv.y = uvs.f32();
        require(std::isfinite(v.uv.x) && std::isfinite(v.uv.y));
        float sum = 0;
        for (int i = 0; i < 4; ++i) {
            v.bones[i] = joints.le<std::uint16_t>();
            v.weights[i] = weights.f32();
            require(v.bones[i] < model.bone_names.size() && v.weights[i] >= 0);
            sum += v.weights[i];
        }
        require(std::abs(sum - 1.0f) < 0.001f);
        v.weights /= sum;
        model.bounds_min = &v == model.vertices.data() ? v.position : glm::min(model.bounds_min, v.position);
        model.bounds_max = &v == model.vertices.data() ? v.position : glm::max(model.bounds_max, v.position);
    }
    const auto count = prim.indices->count;
    require(count && count <= 1500000 && count % 3 == 0);
    auto indices = bin.stream(prim.indices, count, cgltf_type_scalar, cgltf_component_type_r_32u);
    model.indices.resize(count);
    for (auto& i : model.indices) {
        i = indices.le<std::uint32_t>();
        require(i < n);
    }
    model.parts.push_back({0, static_cast<std::uint32_t>(count), 0});
}

void skeleton(const Binary& bin, const cgltf_data& file, CharacterModel& model) {
    const auto& skin = file.skins[0];
    const auto n = skin.joints_count;
    require(n && n <= 128 && file.nodes_count == n + 1 && skin.skeleton == file.nodes);
    const auto& actor = file.nodes[n];
    require(actor.mesh == file.meshes && actor.skin == &skin && !actor.parent && !actor.children_count &&
            !actor.has_matrix && !actor.has_scale && !actor.has_rotation && !actor.has_translation);
    auto inverse = bin.stream(skin.inverse_bind_matrices, n, cgltf_type_mat4);
    auto& rest = model.clips[""];
    rest.tracks.resize(n);
    std::vector<glm::vec3> origins(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto& node = file.nodes[i];
        require(skin.joints[i] == &node && node.name && std::string_view(node.name).size() <= 128 &&
                !node.has_matrix && !node.has_scale && !node.has_rotation && !node.mesh && !node.skin);
        require(i == 0 ? !node.parent : node.parent && node.parent < &node);
        const auto parent = node.parent ? static_cast<std::int32_t>(node.parent - file.nodes) : -1;
        model.parents.push_back(parent);
        model.order.push_back(static_cast<std::uint32_t>(i));
        model.bone_names.emplace_back(node.name);
        if (model.bone_names.back() == "HEAD_NAME") model.name_bone = static_cast<int>(i);
        BonePose pose;
        const auto* t = node.translation;
        pose.translation = z_up(t[0], t[1], t[2]);
        rest.tracks[i].push_back(pose);
        origins[i] = pose.translation;
        if (parent >= 0) origins[i] += origins[parent];
        // Bind transforms are translations. Check the matrix in glTF coordinates
        // before storing the equivalent inverse in the renderer's Z-up frame.
        const auto& p = origins[i];
        glm::mat4 bind(1.0f);
        bind[3] = {-p.x, -p.z, p.y, 1};
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                require(std::abs(inverse.f32() - bind[c][r]) < 0.001f);
        bind[3] = glm::vec4(-p, 1);
        model.inverse_bind.push_back(bind);
    }
}

void motion(const Binary& bin, const cgltf_data& file, CharacterModel& model) {
    const auto n = model.bone_names.size();
    std::size_t remaining = 500000;
    for (std::size_t a = 0; a < file.animations_count; ++a) {
        const auto& anim = file.animations[a];
        require(anim.name && *anim.name && std::string_view(anim.name).size() <= 64 &&
                anim.channels_count == 2 * n && anim.samplers_count == 2 * n);
        const auto* clock = anim.samplers[0].input;
        require(clock && clock->count >= 2 && clock->count <= 4096 && clock->count <= remaining / n);
        remaining -= n * clock->count;
        auto times = bin.stream(clock, clock->count, cgltf_type_scalar);
        auto [it, fresh] = model.clips.try_emplace(anim.name);
        require(fresh);
        auto& clip = it->second;
        clip.frame_count = static_cast<std::uint32_t>(clock->count);
        for (std::size_t k = 0; k < clock->count; ++k) {
            const float seconds = times.f32();
            require(seconds >= 0 && seconds <= 600);
            const auto ms = static_cast<std::uint32_t>(std::lround(seconds * 1000));
            require(k == 0 ? ms == 0 : ms > clip.frame_times_ms.back());
            clip.frame_times_ms.push_back(ms);
        }
        clip.frame_ms = clip.frame_times_ms[1];
        clip.duration_ms = clip.frame_times_ms.back();
        clip.tracks.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            auto channel = [&](std::size_t index, cgltf_animation_path_type path, cgltf_type type) {
                const auto& ch = anim.channels[index];
                require(ch.target_node == &file.nodes[i] && ch.target_path == path && ch.sampler &&
                        ch.sampler->input == clock && ch.sampler->interpolation == cgltf_interpolation_type_linear);
                return bin.stream(ch.sampler->output, clock->count, type);
            };
            auto positions = channel(2*i, cgltf_animation_path_type_translation, cgltf_type_vec3);
            auto rotations = channel(2*i+1, cgltf_animation_path_type_rotation, cgltf_type_vec4);
            clip.tracks[i].reserve(clock->count);
            for (std::size_t k = 0; k < clock->count; ++k) {
                BonePose pose;
                pose.translation = vector3(positions);
                const auto axis = vector3(rotations);
                pose.rotation = glm::quat(rotations.f32(), axis);
                require(std::abs(glm::length(pose.rotation) - 1.0f) < 0.001f);
                pose.rotation = glm::normalize(pose.rotation);
                clip.tracks[i].push_back(pose);
            }
        }
    }
}

} // namespace

NativeCharacter read_native_character(std::span<const std::byte> bytes, std::string_view code) {
    // Bound the JSON separately from the larger texture and vertex payloads.
    ByteReader header(bytes);
    require(bytes.size() <= 64 * 1024 * 1024 && header.fixed_string(4) == "glTF" &&
            header.le<std::uint32_t>() == 2 && header.le<std::uint32_t>() == bytes.size() &&
            header.le<std::uint32_t>() <= 2 * 1024 * 1024);
    cgltf_options options{};
    options.type = cgltf_file_type_glb;
    cgltf_data* raw = nullptr;
    require(cgltf_parse(&options, bytes.data(), bytes.size(), &raw) == cgltf_result_success);
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> file(raw, cgltf_free);
    require(file->buffers_count == 1 && !file->buffers[0].uri && file->bin &&
            file->buffers[0].size <= file->bin_size && file->meshes_count == 1 &&
            file->meshes[0].primitives_count == 1 && file->skins_count == 1 &&
            file->animations_count && file->animations_count <= 128 && !file->extensions_required_count &&
            file->images_count == 1 && file->materials_count == 1 && file->textures_count == 1);
    const auto& prim = file->meshes[0].primitives[0];
    const auto& img = file->images[0];
    require(prim.material == file->materials && prim.material->has_pbr_metallic_roughness &&
            prim.material->pbr_metallic_roughness.base_color_texture.texture == file->textures &&
            file->textures[0].image == &img && !img.uri && img.mime_type && std::string_view(img.mime_type) == "image/png");
    const Binary bin{{static_cast<const std::byte*>(file->bin), file->buffers[0].size}};
    const auto atlas = bin.view(img.buffer_view);
    require(is_png(atlas));
    NativeCharacter actor;
    auto& model = actor.model;
    model.code = code;
    model.eqg = true; // Shared bind-space, counter-clockwise skinning and actor scale.
    skeleton(bin, *file, model);
    geometry(bin, prim, model);
    motion(bin, *file, model);
    model.compact_animations();
    auto& mat = model.materials.emplace_back();
    mat.name = "atlas";
    std::string name(code);
    for (char& c : name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    mat.frames = {"hs_actor_" + name + ".png"};
    actor.atlas.assign(atlas.begin(), atlas.end());
    return actor;
}

} // namespace hailstone::assets
