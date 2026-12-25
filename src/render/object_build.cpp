#include "render/object_build.h"

#include <algorithm>
#include <atomic>

#include "assets/mesh_tangents.h"
#include "assets/model.h"
#include "assets/texture_overrides.h"
#include "render/texture_prepare.h"

namespace hailstone::render {

ObjectGeometry build_object_geometry(const assets::Mesh& mesh) {
    ObjectGeometry out;
    out.vertices.reserve(mesh.vertices.size());
    std::vector<glm::vec3> positions, normals;
    std::vector<glm::vec2> uvs;
    positions.reserve(mesh.vertices.size());
    normals.reserve(mesh.vertices.size());
    uvs.reserve(mesh.vertices.size());
    for (const auto& v : mesh.vertices) {
        positions.push_back(v.position);
        normals.push_back(v.normal);
        uvs.push_back(v.uv);
    }
    out.bounds = bounding_sphere(positions);
    const auto tangents = assets::mesh_tangents(positions, normals, uvs, mesh.indices);
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const auto& v = mesh.vertices[i];
        out.vertices.push_back({v.position, v.normal, v.uv, assets::pack_tangent(tangents[i])});
    }
    out.flames = assets::mesh_flames(mesh);
    return out;
}

std::string object_texture_key(const std::string& name, const MaterialState& state) {
    return name + (state.masked_texture ? "#m" : "") + (state.alpha_unused() ? "#o" : "");
}

void ObjectTextureSource::decode(bool gpu_mips) {
    // Both WLD and equipment models expect a real BMP's bottom-origin rows exactly once.
    if (color) {
        if (environment) {
            if (bytes) image = assets::decode_environment_as_octahedral(*bytes);
            if (!image) error = "missing or invalid environment map";
        } else {
            // The alpha of a packed native map is its gloss, even on an opaque mesh.
            image = assets::decode_game_texture(
                name, bytes, {.palette_index0_transparent = masked, .wld_bmp_rows = true,
                              .reads_alpha = use != TextureUse::OpaqueColor}, &error);
        }
        if (image) {
            if (auto ready = prepare_texture_image(*image, use, gpu_mips)) {
                image = std::move(ready);
                use = TextureUse::Data;
            }
        }
    }
    if (maps && assets::texture_overrides().size()) {
        normal = assets::decode_texture_map(name, bytes, assets::TextureMap::Normal, true);
        roughness = assets::decode_texture_map(name, bytes, assets::TextureMap::Roughness, true);
    }
    bytes.reset();
}

void list_object_texture_sources(const assets::Mesh& mesh, ObjectTextureSlots& slots,
                                 std::vector<ObjectTextureSource>& out) {
    for (const auto& part : mesh.parts) {
        if (part.material >= mesh.materials.size()) continue;
        const auto& m = mesh.materials[part.material];
        if (m.blend == assets::BlendMode::Invisible || m.frames.empty()) continue;
        const auto state = material_state(m);
        for (std::size_t i = 0; i < m.frames.size(); ++i) {
            const auto& name = m.frames[i];
            const auto id = assets::texture_identity(name, m.item_archive);
            auto key = object_texture_key(id, state);
            const bool color = !slots.contains(key);
            const bool maps = i == 0 && !slots.contains(id + "#n");
            if (!color && !maps) continue;
            auto& s = out.emplace_back();
            s.name = name;
            s.key = std::move(key);
            s.masked = state.masked_texture;
            s.use = state.alpha_unused() ? TextureUse::OpaqueColor : TextureUse::Color;
            if (maps) {
                s.normal_key = id + "#n";
                s.roughness_key = id + "#r";
            }
            s.color = color;
            s.maps = maps;
            if (color) slots.emplace(s.key, 0);
            if (maps) {
                slots.emplace(s.normal_key, 0);
                slots.emplace(s.roughness_key, 0);
            }
        }
    }
    // Reserve all diffuse frames before optional equipment maps. Slots are keyed by archive and usage, but the reader
    // and texture pack still receive the original member name.
    for (const auto& part : mesh.parts) {
        if (part.material >= mesh.materials.size() || !part.index_count) continue;
        const auto& m = mesh.materials[part.material];
        for (bool environment : {false, true}) {
            auto key = object_surface_key(m, environment);
            if (key.empty() || slots.contains(key)) continue;
            auto& s = out.emplace_back();
            s.name = environment ? object_environment_name(m) : object_normal_name(m);
            s.key = std::move(key);
            s.color = true;
            s.environment = environment;
            s.use = environment ? TextureUse::Color : TextureUse::Data;
            slots.emplace(s.key, 0);
        }
    }
}

void forget_unfilled_object_textures(std::span<const ObjectTextureSource> sources, ObjectTextureSlots& slots) {
    // A file lookup or upload can fail after some keys were already reserved. Preserve successful uploads, but let a
    // later model request missing keys again. Rollback must not allocate.
    const auto erase = [&](const std::string& key) {
        auto it = slots.find(key);
        if (it != slots.end() && it->second == 0) slots.erase(it);
    };
    for (const auto& s : sources) {
        if (s.color) erase(s.key);
        if (s.maps) {
            erase(s.normal_key);
            erase(s.roughness_key);
        }
    }
}

std::vector<ObjectPart> build_object_parts(const assets::Mesh& mesh,
                                           const std::function<std::uint32_t(const std::string&)>& slot_for) {
    std::vector<ObjectPart> parts;
    for (const auto& p : mesh.parts) {
        if (p.material >= mesh.materials.size()) continue;
        const auto& m = mesh.materials[p.material];
        if (m.blend == assets::BlendMode::Invisible || m.frames.empty()) continue;
        ObjectPart part;
        part.first_index = p.first_index;
        part.index_count = p.index_count;
        const MaterialState st = material_state(m);
        // Every frame of an animated texture, not only the first: the doors and ground objects carry the classic
        // flames (ecommons' GRATE door, gequip's IT78 campfire), whose FIRE1_SPRITE steps fire1..fire4 at 200 ms.
        for (const auto& frame : m.frames)
            part.frames.push_back(slot_for(object_texture_key(assets::texture_identity(frame, m.item_archive), st)));
        part.texture = part.frames.front();
        const auto id = assets::texture_identity(m.frames.front(), m.item_archive);
        part.maps = slot_for(id + "#n") | (slot_for(id + "#r") << 16);
        if (st.lit && has_actor_surface(m.effect)) {
            const auto normal = slot_for(object_surface_key(m, false));
            const auto environment = slot_for(object_surface_key(m, true));
            part.surface = object_surface(m, normal, environment);
        }
        if (part.frames.size() > 1) part.frame_delay_ms = m.frame_delay_ms;
        part.two_sided = m.two_sided;
        part.pass = static_cast<ObjectPass>(st.pass);
        part.alpha_ref = st.alpha_ref;
        part.opacity = st.opacity;
        part.fog = st.fog;
        part.lit = st.lit;
        part.flame = assets::flame_material_hue(m) != assets::FlameHue::None;
        parts.push_back(std::move(part));
    }
    std::stable_sort(parts.begin(), parts.end(),
                     [](const ObjectPart& a, const ObjectPart& b) { return a.pass < b.pass; });
    return parts;
}

bool object_parts_cast(std::span<const ObjectPart> parts) {
    return std::any_of(parts.begin(), parts.end(),
                       [](const ObjectPart& p) { return p.pass == ObjectPass::Opaque && !p.flame; });
}

bool object_parts_blend(std::span<const ObjectPart> parts) {
    return std::any_of(parts.begin(), parts.end(), [](const ObjectPart& p) { return p.pass == ObjectPass::Blended; });
}

bool object_parts_cover(std::span<const ObjectPart> parts) {
    return std::any_of(parts.begin(), parts.end(), [](const ObjectPart& p) { return p.casts(true); });
}

void set_object_parts(ObjectModel& model, std::vector<ObjectPart> parts) {
    model.casts = object_parts_cast(parts);
    model.blends = object_parts_blend(parts);
    if (object_parts_cover(parts)) {
        // Model slots can be reused after a zone change, and vector growth moves their addresses.
        static std::atomic<std::uint64_t> next_cover_id{1};
        model.cover_id = next_cover_id.fetch_add(1, std::memory_order_relaxed);
    }
    model.parts = std::move(parts);
}

} // namespace hailstone::render
