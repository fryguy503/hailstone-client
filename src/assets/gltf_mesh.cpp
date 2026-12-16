#include "assets/gltf_mesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <unordered_map>

#include <cgltf.h>

#include "assets/gltf_write.h"
#include "core/byte_io.h"
#include "core/float_chars.h"

namespace hailstone::assets {

namespace {

// Limits on what a replacement may hold: well past a detailed tree, short of what would stall a zone load.
constexpr std::size_t kMaxVertices = 1u << 20;
constexpr std::size_t kMaxIndices = 3u << 20;

// Primitives read under one transform from the same accessors share their vertices (load_gltf_mesh). Kept in a hash
// map: a file with many primitives would make a list's search quadratic.
struct ReadKey {
    std::array<const void*, 5> accessors;
    glm::mat4 world;
    // A NaN in the transform never equals itself, so such a primitive is never shared, as with ==.
    bool operator==(const ReadKey& o) const { return accessors == o.accessors && world == o.world; }
};

struct ReadKeyHash {
    std::size_t operator()(const ReadKey& k) const {
        std::uint64_t h = 1469598103934665603ull;
        auto mix = [&h](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; };
        for (const void* a : k.accessors) mix(reinterpret_cast<std::uintptr_t>(a));
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) {
                const float f = k.world[c][r] + 0.0f; // -0 as +0: they compare equal
                std::uint32_t bits = 0;
                std::memcpy(&bits, &f, sizeof bits);
                mix(bits);
            }
        return static_cast<std::size_t>(h);
    }
};

glm::vec3 from_gltf(const glm::vec3& v) { return {v.x, -v.z, v.y}; }
glm::vec3 to_gltf(const glm::vec3& v) { return {v.x, v.z, -v.y}; }

std::uint32_t pack_rgba(const float c[4]) {
    std::uint32_t out = 0;
    for (int i = 0; i < 4; ++i) {
        const float f = std::isfinite(c[i]) ? std::clamp(c[i], 0.0f, 1.0f) : 1.0f;
        out |= static_cast<std::uint32_t>(std::lround(f * 255.0f)) << (8 * i);
    }
    return out;
}

// The texture name an image stands for: its URI's file name, decoded.
std::string image_name(const cgltf_image* image) {
    if (!image || !image->uri || std::strncmp(image->uri, "data:", 5) == 0) return {};
    std::string uri(image->uri);
    std::vector<char> buf(uri.begin(), uri.end());
    buf.push_back('\0');
    cgltf_decode_uri(buf.data());
    std::string name(buf.data());
    if (auto slash = name.find_last_of("/\\"); slash != std::string::npos) name = name.substr(slash + 1);
    return name;
}

Material read_material(const cgltf_material* m, std::size_t index) {
    Material out;
    if (m && m->name) {
        // cgltf keeps a string's JSON escapes.
        std::vector<char> buf(m->name, m->name + std::strlen(m->name) + 1);
        cgltf_decode_string(buf.data());
        out.name = buf.data();
    } else {
        out.name = "gltf_material_" + std::to_string(index);
    }
    if (!m) {
        out.frames.push_back("");
        return out;
    }
    const cgltf_texture* tex = m->has_pbr_metallic_roughness ? m->pbr_metallic_roughness.base_color_texture.texture : nullptr;
    out.frames.push_back(tex ? image_name(tex->image) : std::string());
    switch (m->alpha_mode) {
    case cgltf_alpha_mode_mask: out.blend = BlendMode::Masked; break;
    case cgltf_alpha_mode_blend: out.blend = BlendMode::Transparent50; break;
    default: out.blend = BlendMode::Opaque; break;
    }
    out.two_sided = m->double_sided != 0;
    return out;
}

bool parse_sway_heights(const cgltf_data* data) {
    return data->asset.extras.data && std::string_view(data->asset.extras.data).find("\"hailstone_sway\"") != std::string_view::npos;
}

std::uint64_t parse_source_hash(const cgltf_data* data) {
    if (!data->asset.extras.data) return 0;
    std::string_view json(data->asset.extras.data);
    constexpr std::string_view kKey = "\"hailstone_source\"";
    auto at = json.find(kKey);
    if (at == std::string_view::npos) return 0;
    at = json.find('"', json.find(':', at + kKey.size()));
    if (at == std::string_view::npos || at + 17 > json.size()) return 0;
    std::uint64_t v = 0;
    for (std::size_t i = at + 1; i < at + 17; ++i) {
        const char c = json[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = v << 4 | static_cast<std::uint64_t>(d);
    }
    return v;
}

// A node's extras {"hailstone_lod": [near, far]}, or none.
std::optional<std::pair<float, float>> parse_lod(const cgltf_extras& extras) {
    if (!extras.data) return std::nullopt;
    std::string_view json(extras.data);
    constexpr std::string_view kKey = "\"hailstone_lod\"";
    auto at = json.find(kKey);
    if (at == std::string_view::npos) return std::nullopt;
    at = json.find('[', at + kKey.size());
    const auto end = at == std::string_view::npos ? at : json.find(']', at);
    if (end == std::string_view::npos) return std::nullopt;
    const std::string inner(json.substr(at + 1, end - at - 1));
    const auto comma = inner.find(',');
    if (comma == std::string::npos) return std::nullopt;
    auto value = [](std::string_view text) -> std::optional<float> {
        while (!text.empty() && (text.front() == ' ' || text.front() == '\n' || text.front() == '\t')) text.remove_prefix(1);
        float v = 0.0f;
        auto [ptr, ec] = float_from_chars(text.data(), text.data() + text.size(), v);
        if (ec != std::errc() || !std::isfinite(v) || v < 0.0f) return std::nullopt;
        (void)ptr;
        return v;
    };
    auto near = value(std::string_view(inner).substr(0, comma));
    auto far = value(std::string_view(inner).substr(comma + 1));
    if (!near || !far || *far <= *near) return std::nullopt;
    return std::pair{*near, *far};
}

struct DataFree {
    void operator()(cgltf_data* d) const { cgltf_free(d); }
};

bool fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return false;
}

} // namespace

std::optional<GltfMesh> read_glb(std::span<const std::byte> bytes, std::string* error) {
    // glTF stores its numbers little-endian and cgltf reads them as the machine's: true of every platform built.
    cgltf_options options{};
    options.type = cgltf_file_type_glb;
    cgltf_data* raw = nullptr;
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &raw) != cgltf_result_success) {
        fail(error, "not a binary glTF file");
        return std::nullopt;
    }
    std::unique_ptr<cgltf_data, DataFree> data(raw);
    for (cgltf_size i = 0; i < data->buffers_count; ++i)
        if (data->buffers[i].uri) {
            fail(error, "a buffer outside the file");
            return std::nullopt;
        }
    // No path: nothing outside the file is read.
    if (cgltf_load_buffers(&options, data.get(), nullptr) != cgltf_result_success ||
        cgltf_validate(data.get()) != cgltf_result_success) {
        fail(error, "a damaged glTF file");
        return std::nullopt;
    }

    GltfMesh out;
    out.source_hash = parse_source_hash(data.get());
    Mesh& mesh = out.mesh;
    mesh.front_ccw = true;
    mesh.sway_heights = parse_sway_heights(data.get());
    for (cgltf_size i = 0; i < data->materials_count; ++i) mesh.materials.push_back(read_material(&data->materials[i], i));
    std::size_t default_material = std::numeric_limits<std::size_t>::max();

    const cgltf_scene* scene = data->scene ? data->scene : data->scenes_count ? &data->scenes[0] : nullptr;
    // Each node with its world transform, made top-down as the tree is walked: cgltf_node_transform_world walks the
    // parent chain for every node, quadratic in a deep chain.
    struct PlacedNode {
        const cgltf_node* node;
        glm::mat4 world;
    };
    std::vector<PlacedNode> nodes;
    std::unordered_map<ReadKey, std::size_t, ReadKeyHash> read_vertices;
    auto to_mat = [](const float m[16]) {
        glm::mat4 mat;
        std::memcpy(&mat[0][0], m, sizeof(float) * 16);
        return mat;
    };
    if (scene) {
        // In the file's order, depth first (a stack filled backwards).
        // A scene's nodes are roots; one that is not (against the spec) keeps its parents' transform, as before. Those
        // are made once each, remembered, so a scene listing every node of a deep chain stays linear too.
        std::unordered_map<const cgltf_node*, glm::mat4> ancestors;
        auto world_of = [&](const cgltf_node* node) {
            std::vector<const cgltf_node*> chain;
            glm::mat4 above(1.0f);
            for (const cgltf_node* p = node->parent; p; p = p->parent) {
                if (auto it = ancestors.find(p); it != ancestors.end()) {
                    above = it->second;
                    break;
                }
                chain.push_back(p);
            }
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                float m[16];
                cgltf_node_transform_local(*it, m);
                above = above * to_mat(m);
                ancestors.emplace(*it, above);
            }
            float m[16];
            cgltf_node_transform_local(node, m);
            return above * to_mat(m);
        };
        std::vector<PlacedNode> stack;
        for (cgltf_size i = scene->nodes_count; i-- > 0;) stack.push_back({scene->nodes[i], world_of(scene->nodes[i])});
        while (!stack.empty() && nodes.size() < 65536) {
            const PlacedNode n = stack.back();
            stack.pop_back();
            nodes.push_back(n);
            for (cgltf_size c = n.node->children_count; c-- > 0;) {
                float m[16];
                cgltf_node_transform_local(n.node->children[c], m);
                stack.push_back({n.node->children[c], n.world * to_mat(m)});
            }
        }
    }
    for (const auto& [node, world] : nodes) {
        if (!node->mesh) continue;
        const auto lod = parse_lod(node->extras);
        const glm::mat3 normal_world = glm::transpose(glm::inverse(glm::mat3(world)));
        for (cgltf_size pi = 0; pi < node->mesh->primitives_count; ++pi) {
            const cgltf_primitive& prim = node->mesh->primitives[pi];
            if (prim.type != cgltf_primitive_type_triangles) continue;
            const cgltf_accessor *pos = nullptr, *nrm = nullptr, *uv = nullptr, *uv2 = nullptr, *col = nullptr;
            for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
                const cgltf_attribute& at = prim.attributes[a];
                if (at.type == cgltf_attribute_type_position) pos = at.data;
                else if (at.type == cgltf_attribute_type_normal) nrm = at.data;
                else if (at.type == cgltf_attribute_type_texcoord && at.index == 0) uv = at.data;
                else if (at.type == cgltf_attribute_type_texcoord && at.index == 1) uv2 = at.data;
                else if (at.type == cgltf_attribute_type_color && at.index == 0) col = at.data;
            }
            if (!pos || pos->count == 0) continue;
            // Primitives that share their vertex data under the same transform (one part per material, one node per
            // level of detail) share the vertices.
            const std::array<const void*, 5> key{pos, nrm, uv, uv2, col};
            const auto [found, added] = read_vertices.try_emplace(ReadKey{key, world}, mesh.vertices.size());
            const std::size_t base = found->second;
            const bool shared = !added;
            const std::size_t count = prim.indices ? prim.indices->count : pos->count;
            if (mesh.vertices.size() + pos->count > kMaxVertices || mesh.indices.size() + count > kMaxIndices) {
                fail(error, "too many vertices");
                return std::nullopt;
            }
            for (cgltf_size v = 0; v < (shared ? 0 : pos->count); ++v) {
                Vertex vx;
                float f[4] = {0, 0, 0, 1};
                cgltf_accessor_read_float(pos, v, f, 3);
                vx.position = from_gltf(glm::vec3(world * glm::vec4(f[0], f[1], f[2], 1.0f)));
                if (nrm && cgltf_accessor_read_float(nrm, v, f, 3)) {
                    glm::vec3 n = normal_world * glm::vec3(f[0], f[1], f[2]);
                    vx.normal = glm::dot(n, n) > 0.0f ? from_gltf(glm::normalize(n)) : glm::vec3(0, 0, 1);
                }
                if (uv && cgltf_accessor_read_float(uv, v, f, 2)) vx.uv = {f[0], f[1]};
                if (uv2 && cgltf_accessor_read_float(uv2, v, f, 2)) vx.uv2 = {f[0], f[1]};
                if (col) {
                    float c[4] = {1, 1, 1, 1};
                    cgltf_accessor_read_float(col, v, c, cgltf_num_components(col->type) >= 4 ? 4 : 3);
                    vx.color = pack_rgba(c);
                }
                mesh.vertices.push_back(vx);
            }
            MeshPart part;
            part.first_index = static_cast<std::uint32_t>(mesh.indices.size());
            const std::size_t tris = count / 3 * 3;
            for (std::size_t k = 0; k < tris; ++k) {
                const std::size_t idx = prim.indices ? cgltf_accessor_read_index(prim.indices, k) : k;
                if (idx >= pos->count) {
                    fail(error, "an index past its vertices");
                    return std::nullopt;
                }
                mesh.indices.push_back(static_cast<std::uint32_t>(base + idx));
            }
            // A transform that mirrors turns the winding round.
            if (glm::determinant(glm::mat3(world)) < 0.0f)
                for (std::size_t k = part.first_index; k + 2 < mesh.indices.size(); k += 3)
                    std::swap(mesh.indices[k + 1], mesh.indices[k + 2]);
            part.index_count = static_cast<std::uint32_t>(tris);
            if (prim.material) {
                part.material = static_cast<std::uint32_t>(prim.material - data->materials);
            } else {
                if (default_material == std::numeric_limits<std::size_t>::max()) {
                    default_material = mesh.materials.size();
                    mesh.materials.push_back(read_material(nullptr, default_material));
                }
                part.material = static_cast<std::uint32_t>(default_material);
            }
            part.solid = false;
            if (lod) part.lod_near = lod->first, part.lod_far = lod->second;
            if (part.index_count) mesh.parts.push_back(part);
        }
    }
    if (mesh.parts.empty()) {
        fail(error, "no triangles");
        return std::nullopt;
    }
    return out;
}

using gltf_write::json_string;
using gltf_write::num;
using gltf_write::uri_encode;

std::vector<std::byte> write_glb(const Mesh& mesh, std::uint64_t source_hash) {
    ByteWriter bin;
    const std::size_t n = mesh.vertices.size();
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
    for (const auto& v : mesh.vertices) {
        const glm::vec3 p = to_gltf(v.position);
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
        bin.f32(p.x), bin.f32(p.y), bin.f32(p.z);
    }
    const std::size_t normals_at = bin.size();
    for (const auto& v : mesh.vertices) {
        const glm::vec3 p = to_gltf(v.normal);
        bin.f32(p.x), bin.f32(p.y), bin.f32(p.z);
    }
    const std::size_t uvs_at = bin.size();
    for (const auto& v : mesh.vertices) bin.f32(v.uv.x), bin.f32(v.uv.y);
    const std::size_t colors_at = bin.size();
    for (const auto& v : mesh.vertices) bin.le(v.color);
    const std::size_t uv2s_at = bin.size();
    if (mesh.sway_heights)
        for (const auto& v : mesh.vertices) bin.f32(v.uv2.x), bin.f32(v.uv2.y);
    const std::size_t vertex_bytes = bin.size();

    std::string views, accessors;
    auto view = [&](std::size_t offset, std::size_t length, int target) {
        if (!views.empty()) views += ',';
        views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) + ",\"byteLength\":" + std::to_string(length) +
                 ",\"target\":" + std::to_string(target) + "}";
    };
    view(0, normals_at, 34962);
    view(normals_at, uvs_at - normals_at, 34962);
    view(uvs_at, colors_at - uvs_at, 34962);
    view(colors_at, uv2s_at - colors_at, 34962);
    if (mesh.sway_heights) view(uv2s_at, vertex_bytes - uv2s_at, 34962);
    const std::string count = std::to_string(n);
    accessors = "{\"bufferView\":0,\"componentType\":5126,\"count\":" + count + ",\"type\":\"VEC3\",\"min\":[" + num(lo.x) +
                "," + num(lo.y) + "," + num(lo.z) + "],\"max\":[" + num(hi.x) + "," + num(hi.y) + "," + num(hi.z) + "]}";
    accessors += ",{\"bufferView\":1,\"componentType\":5126,\"count\":" + count + ",\"type\":\"VEC3\"}";
    accessors += ",{\"bufferView\":2,\"componentType\":5126,\"count\":" + count + ",\"type\":\"VEC2\"}";
    accessors += ",{\"bufferView\":3,\"componentType\":5121,\"normalized\":true,\"count\":" + count + ",\"type\":\"VEC4\"}";
    if (mesh.sway_heights) accessors += ",{\"bufferView\":4,\"componentType\":5126,\"count\":" + count + ",\"type\":\"VEC2\"}";
    int next_view = mesh.sway_heights ? 5 : 4, next_accessor = next_view;
    const std::string attributes = mesh.sway_heights
        ? "{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2,\"COLOR_0\":3,\"TEXCOORD_1\":4}"
        : "{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2,\"COLOR_0\":3}";
    // One glTF mesh and node a level-of-detail band, its parts' primitives in it.
    std::vector<std::pair<float, float>> bands;
    for (const auto& part : mesh.parts)
        if (std::find(bands.begin(), bands.end(), std::pair{part.lod_near, part.lod_far}) == bands.end())
            bands.emplace_back(part.lod_near, part.lod_far);
    std::vector<std::string> band_prims(bands.size());
    for (const auto& part : mesh.parts) {
        auto& prims = band_prims[std::size_t(std::find(bands.begin(), bands.end(), std::pair{part.lod_near, part.lod_far}) - bands.begin())];
        const std::size_t at = bin.size();
        for (std::uint32_t k = 0; k + 2 < part.index_count; k += 3) {
            const std::uint32_t* t = &mesh.indices[part.first_index + k];
            bin.le(t[0]);
            bin.le(mesh.front_ccw ? t[1] : t[2]);
            bin.le(mesh.front_ccw ? t[2] : t[1]);
        }
        view(at, bin.size() - at, 34963);
        accessors += ",{\"bufferView\":" + std::to_string(next_view++) + ",\"componentType\":5125,\"count\":" +
                     std::to_string(part.index_count / 3 * 3) + ",\"type\":\"SCALAR\"}";
        if (!prims.empty()) prims += ',';
        prims += "{\"attributes\":" + attributes + ",\"indices\":" +
                 std::to_string(next_accessor++) + ",\"material\":" + std::to_string(part.material) + "}";
    }

    std::string materials, textures, images;
    for (std::size_t i = 0; i < mesh.materials.size(); ++i) {
        const Material& m = mesh.materials[i];
        if (i) materials += ',', textures += ',', images += ',';
        images += "{\"uri\":";
        json_string(images, uri_encode(m.frames.empty() ? std::string() : m.frames[0]));
        images += '}';
        textures += "{\"source\":" + std::to_string(i) + "}";
        materials += "{\"name\":";
        json_string(materials, m.name);
        materials += ",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":" + std::to_string(i) +
                     "},\"metallicFactor\":0,\"roughnessFactor\":1}";
        if (m.blend == BlendMode::Masked) materials += ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5";
        else if (m.blend != BlendMode::Opaque) materials += ",\"alphaMode\":\"BLEND\"";
        if (m.two_sided) materials += ",\"doubleSided\":true";
        materials += '}';
    }

    char hash[17];
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(source_hash));
    std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Hailstone\"";
    if (source_hash || mesh.sway_heights) {
        json += ",\"extras\":{";
        if (source_hash) json += "\"hailstone_source\":\"" + std::string(hash) + "\"";
        if (mesh.sway_heights) json += std::string(source_hash ? "," : "") + "\"hailstone_sway\":1";
        json += "}";
    }
    json += "},\"scene\":0,\"scenes\":[{\"nodes\":[";
    for (std::size_t b = 0; b < bands.size(); ++b) json += (b ? "," : "") + std::to_string(b);
    json += "]}],\"nodes\":[";
    for (std::size_t b = 0; b < bands.size(); ++b) {
        json += std::string(b ? "," : "") + "{\"mesh\":" + std::to_string(b) + ",\"name\":";
        json_string(json, bands.size() > 1 ? mesh.name + " lod" + std::to_string(b) : mesh.name);
        if (bands[b].second > 0.0f) json += ",\"extras\":{\"hailstone_lod\":[" + num(bands[b].first) + "," + num(bands[b].second) + "]}";
        json += "}";
    }
    json += "],\"meshes\":[";
    for (std::size_t b = 0; b < bands.size(); ++b) json += std::string(b ? "," : "") + "{\"primitives\":[" + band_prims[b] + "]}";
    json += "]";
    if (!materials.empty())
        json += ",\"materials\":[" + materials + "],\"textures\":[" + textures + "],\"images\":[" + images + "]";
    json += ",\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}]";
    json += ",\"bufferViews\":[" + views + "],\"accessors\":[" + accessors + "]}";
    return gltf_write::glb(std::move(json), bin.take());
}

std::uint64_t object_mesh_hash(const Mesh& mesh) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    auto feed = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            h ^= (v >> (8 * i)) & 0xff;
            h *= 0x100000001b3ull;
        }
    };
    auto bits = [](float f) {
        std::uint32_t b;
        std::memcpy(&b, &f, sizeof b);
        return b;
    };
    feed(static_cast<std::uint32_t>(mesh.vertices.size()));
    for (const auto& v : mesh.vertices) feed(bits(v.position.x)), feed(bits(v.position.y)), feed(bits(v.position.z));
    feed(static_cast<std::uint32_t>(mesh.indices.size()));
    for (std::uint32_t i : mesh.indices) feed(i);
    return h;
}

} // namespace hailstone::assets
