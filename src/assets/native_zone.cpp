#include "assets/native_zone.h"

#include <algorithm>
#include <cmath>
#include <glm/gtc/matrix_transform.hpp>

#include "assets/gltf_mesh.h"
#include "core/byte_io.h"
#include "core/zip_read.h"

namespace hailstone::assets {
namespace {

using U32 = std::uint32_t;
using U8 = std::uint8_t;

void require(bool ok, std::string_view what) {
    if (!ok) throw std::runtime_error("Invalid native zone: " + std::string(what));
}

float number(ByteReader& r, float low = -100000, float high = 100000) {
    float f = r.f32();
    require(f >= low && f <= high, "number outside range");
    return f;
}

glm::vec3 position(ByteReader& r) {
    return {number(r), number(r), number(r)};
}

U32 count(ByteReader& r, U32 limit) {
    U32 n = r.le<U32>();
    require(n <= limit, "count outside range");
    return n;
}

struct Package {
    ZipReader zip;
    std::unordered_map<std::string, const ZipEntry*> files;
    ZoneLoadCancel cancel;
    Zone zone;

    void check() const {
        if (cancel && cancel()) throw ZoneLoadCancelled();
    }

    std::vector<std::byte> read(const std::string& key) {
        check();
        auto it = files.find(key);
        require(it != files.end(), key);
        std::vector<std::byte> data;
        data.reserve(it->second->size);
        bool ok = zip.extract(*it->second, [&](std::span<const std::byte> part) {
            check();
            data.insert(data.end(), part.begin(), part.end());
            return true;
        });
        require(ok, key);
        return data;
    }

    void open(const std::filesystem::path& path) {
        check();
        require(zip.open(path), "ZIP");
        require(zip.entries().size() <= 32768, "too many entries");
        std::uint64_t total = 0, pixels = 0;
        for (const auto& e : zip.entries()) {
            total += e.size;
            require(e.size <= 32 * 1024 * 1024 && total <= 512 * 1024 * 1024, "archive size");
            require(!e.is_directory() && e.name.size() <= 128 &&
                    e.name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_./-") == std::string::npos &&
                    files.emplace(e.name, &e).second, "entry name");
            if (!e.name.ends_with(".png")) continue;
            auto bytes = read(e.name);
            ByteReader png(bytes);
            require(png.be<std::uint64_t>() == 0x89504e470d0a1a0aULL && png.be<U32>() == 13 &&
                    png.be<U32>() == 0x49484452, "PNG header");
            U32 w = png.be<U32>(), h = png.be<U32>();
            require(w && h && w <= 4096 && h <= 4096, "PNG dimensions");
            pixels += w * h;
            require(pixels <= 128 * 1024 * 1024, "texture budget");
            zone.generated_files.emplace(e.name, std::move(bytes));
        }
    }

    std::string texture(std::string key) const {
        require(key.size() <= 128 && zone.generated_files.contains(key), "missing PNG");
        return key;
    }

    void objects(ByteReader& r) {
        std::vector<std::string> keys;
        for (U32 n = count(r, 4096); n; --n) {
            auto key = r.cstring();
            require(!key.empty() && key.size() <= 96 && key.find('/') == std::string::npos, "model name");
            std::string error;
            auto glb = read_glb(read(key + ".glb"), &error);
            require(glb.has_value(), key + ": " + error);
            auto& mesh = glb->mesh;
            for (auto& c : key) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            mesh.name = key;
            mesh.front_ccw = true;
            require(r.le<U32>() == mesh.parts.size(), "primitive count");
            for (auto& part : mesh.parts) {
                auto solid = r.le<U8>();
                require(solid <= 1, "collision flag");
                part.solid = solid != 0;
            }
            for (auto& m : mesh.materials) {
                require(m.frames.size() == 1, "model material");
                texture(m.frames.front());
                if (m.blend == BlendMode::Masked) m.eqg_shader = EqgShader::Alpha;
            }
            for (auto& v : mesh.vertices) {
                for (int i = 0; i < 3; ++i)
                    require(std::abs(v.position[i]) <= 100000 && std::isfinite(v.normal[i]), "vertex");
                require(std::isfinite(v.uv.x) && std::isfinite(v.uv.y), "UV");
                // Static lighting stores ambient exposure in the high byte.
                U32 c = v.color;
                v.color = (((c & 255) + ((c >> 8) & 255) + ((c >> 16) & 255) + 1) / 3) << 24;
            }
            require(zone.objects.emplace(key, std::move(mesh)).second, "duplicate model");
            keys.push_back(key);
        }

        std::uint64_t indices = 0, vertices = 0;
        for (U32 n = count(r, 400000); n; --n) {
            if (!(n % 1024)) check();
            const auto& key = keys.at(r.le<U32>());
            const auto& model = zone.objects.at(key);
            indices += model.indices.size();
            vertices += model.vertices.size();
            require(indices <= 135000000 && vertices <= 80000000, "placement budget");
            auto transform = glm::translate(glm::mat4(1), position(r));
            transform = glm::rotate(transform, glm::radians(number(r)), glm::vec3(0, 0, 1));
            zone.placements.push_back({key, glm::scale(transform, glm::vec3(number(r, .001f, 100)))});
        }
    }

    void regions(ByteReader& r) {
        std::vector<RegionBox> boxes;
        for (U32 n = count(r, 16384); n; --n) {
            auto id = r.le<U32>();
            require(id % 10 == 0, "exit number");
            RegionBox box;
            box.name = id ? "ATP_" + std::to_string(id / 10) : "AWT_water";
            box.center = position(r);
            box.extents = position(r) * .5f;
            require(glm::all(glm::greaterThan(box.extents, glm::vec3(0))), "volume size");
            boxes.push_back(box);
        }
        zone.regions = ZoneRegions::from_boxes(boxes);
        for (U32 n = count(r, 4096); n; --n) {
            zone.lights.push_back({position(r), position(r), number(r, .01f, 4096)});
        }
    }

    void layers(ByteReader& r, Mesh& mesh, U32 tile, U32 first, U32 size) {
        auto layers = r.le<U8>();
        require(layers && layers <= 4, "layer count");
        for (U32 i = 0; i < layers; ++i) {
            auto details = r.le<U8>();
            require(details && details <= 3, "detail count");
            float repeat = number(r, .01f, 4096);
            Material m;
            m.name = "__terrain_" + std::to_string(tile) + "_" + std::to_string(i);
            m.eqg_shader = EqgShader::TerrainTile;
            m.frames = {texture(m.name + "_c.png")};
            m.effect.textures = {details > 1 ? texture(m.name + "_m.png") : "", "", "", ""};
            for (U32 k = 1; k <= details; ++k) m.effect.textures[k] = texture(r.cstring());
            m.effect.detail_scale = glm::vec4(repeat, repeat, repeat, static_cast<float>(details));
            m.effect.overlay = i != 0;
            m.blend = i ? BlendMode::Transparent50 : BlendMode::Opaque;
            mesh.parts.push_back({first, size, static_cast<U32>(mesh.materials.size()), i == 0});
            mesh.materials.push_back(std::move(m));
        }
        require(r.empty(), "tile trailing data");
    }

    void terrain(U32 nx, U32 ny, U32 q, glm::vec2 origin, float step, float level, const std::string& normal) {
        Mesh ground, water;
        ground.name = "ground";
        ground.front_ccw = ground.heightmap_terrain = water.front_ccw = true;
        U32 side = q + 1;
        ground.vertices.reserve(nx * ny * side * side);
        ground.indices.reserve(nx * ny * q * q * 6);
        for (U32 tile = 0; tile < nx * ny; ++tile) {
            auto bytes = read("tiles/" + std::to_string(tile) + ".bin");
            ByteReader r(bytes);
            auto base = static_cast<U32>(ground.vertices.size());
            auto first = static_cast<U32>(ground.indices.size());
            bool wet = false;
            for (U32 y = 0; y <= q; ++y) {
                for (U32 x = 0; x <= q; ++x) {
                    Vertex v;
                    glm::vec2 xy = origin + glm::vec2(tile % nx * q + x, tile / nx * q + y) * step;
                    v.position = glm::vec3(xy, number(r));
                    wet |= v.position.z < level;
                    float dx = number(r), dy = number(r);
                    v.normal = glm::normalize(glm::vec3(-dx, -dy, 1));
                    v.color = 0xff000000;
                    v.uv2 = glm::vec2(x, y) / static_cast<float>(q);
                    v.uv = (v.uv2 * 63.f + .5f) / 64.f;
                    ground.vertices.push_back(v);
                    if (x == q || y == q) continue;
                    U32 a = base + y * side + x, b = a + side;
                    ground.indices.insert(ground.indices.end(), {a, a+1, b+1, a, b+1, b});
                }
            }
            for (U32 i = 0; i < side * side; ++i) {
                U32 red = r.le<U8>(), green = r.le<U8>(), blue = r.le<U8>();
                ground.vertices[base + i].color2 = red | (green << 8) | (blue << 16) | 0xff000000;
            }
            layers(r, ground, tile, first, 6 * q * q);
            if (!wet || normal.empty()) continue;
            U32 a = static_cast<U32>(water.vertices.size());
            for (U32 offset : {0u, q, q * side + q, q * side}) {
                Vertex v;
                v.position = ground.vertices[base + offset].position;
                v.position.z = level;
                v.normal = {0, 0, 1};
                v.uv = glm::vec2(v.position) / 256.f;
                v.color = 0xff000000;
                water.vertices.push_back(v);
            }
            water.indices.insert(water.indices.end(), {a, a+1, a+2, a, a+2, a+3});
        }
        zone.terrain.push_back(std::move(ground));
        if (water.indices.empty()) return;
        Material m;
        m.name = water.name = "water";
        m.blend = BlendMode::Transparent50;
        m.eqg_shader = EqgShader::Water;
        m.two_sided = true;
        m.frames = {normal};
        m.effect.textures = {normal, ""};
        m.effect.water_color1 = {.19f,.36f,.32f,1};
        m.effect.water_color2 = {.32f,.48f,.43f,1};
        m.effect.reflection_color = {.65f,.78f,.83f,1};
        m.effect.fresnel_bias = .08f;
        m.effect.fresnel_power = 4;
        m.effect.reflection_amount = .5f;
        water.materials.push_back(std::move(m));
        water.parts.push_back({0, static_cast<U32>(water.indices.size()), 0, false});
        zone.terrain.push_back(std::move(water));
    }
};
} // namespace

Zone load_native_zone(const std::filesystem::path& path, std::string_view name, const ZoneLoadCancel& cancel) {
    Package p;
    p.cancel = cancel;
    p.open(path);
    auto bytes = p.read("world.bin");
    ByteReader r(bytes);
    require(r.le<U32>() == 0x4e5a5348 && r.le<U32>() == 1 && r.cstring() == name, "world header");
    p.zone.name = name;
    p.zone.native_world = true;
    U32 nx = count(r, 256), ny = count(r, 256), q = count(r, 128);
    require(nx && ny && q && nx * ny <= 4096 && nx * ny * (q+1) * (q+1) <= 4000000, "grid");
    glm::vec2 origin{number(r), number(r)};
    float step = number(r, .01f, 1024), level = number(r);
    require(static_cast<float>(std::max(nx, ny) * q) * step <= 200000, "world size");
    auto& look = p.zone.look.emplace();
    look.sky = r.le<U8>();
    require(look.sky <= 1, "sky");
    look.fog_color = glm::vec3{r.le<U8>(), r.le<U8>(), r.le<U8>()} / 255.f;
    look.fog_near = number(r, 0);
    look.fog_far = number(r, look.fog_near + .01f);
    look.fog_density = number(r, 0, 1);
    auto normal = r.cstring();
    if (!normal.empty()) p.texture(normal);
    p.objects(r);
    p.regions(r);
    require(r.empty(), "world trailing data");
    p.terrain(nx, ny, q, origin, step, level, normal);
    return std::move(p.zone);
}

} // namespace hailstone::assets
