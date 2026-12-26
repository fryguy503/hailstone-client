#include "assets/client_scene.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/gltf_mesh.h"
#include "core/addon_manifest.h"
#include "core/float_chars.h"
#include "core/game_dir.h"
#include "core/path_utf8.h"
#include "platform/paths.h"

namespace hailstone::assets {

namespace {

constexpr std::uint64_t kMaxSceneFile = 64u << 20;
constexpr std::size_t kMaxItems = 4096; // of each kind; past any scene
// Every triangle of the scene, each placed model's counted: the shipped scene has a small part of it. A scene.txt could
// otherwise place a large model thousands of times.
constexpr std::size_t kMaxSceneTriangles = 8u << 20;

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::vector<std::string_view> words_of(std::string_view line) {
    std::vector<std::string_view> out;
    for (std::size_t i = 0; i < line.size();) {
        const std::size_t a = line.find_first_not_of(" \t\r", i);
        if (a == std::string_view::npos || line[a] == '#') break;
        std::size_t b = line.find_first_of(" \t\r", a);
        if (b == std::string_view::npos) b = line.size();
        out.push_back(line.substr(a, b - a));
        i = b;
    }
    return out;
}

// Numbers from words[from] on, exactly `count` of them to the line's end.
bool numbers(const std::vector<std::string_view>& words, std::size_t from, float* out, std::size_t count) {
    if (words.size() != from + count) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const std::string_view w = words[from + i];
        const auto [end, ec] = float_from_chars(w.data(), w.data() + w.size(), out[i]);
        if (ec != std::errc() || end != w.data() + w.size() || !std::isfinite(out[i])) return false;
    }
    return true;
}

bool file_name(std::string_view s, std::string_view extension) {
    return s.size() > extension.size() && lower(s).ends_with(extension) && s.find_first_of("/\\:") == s.npos &&
           s.front() != '.';
}

std::string stem(std::string_view file) { return lower(file.substr(0, file.rfind('.'))); }

std::vector<std::byte> read_scene_file(const std::filesystem::path& folder, const std::string& file) {
    auto data = read_file(folder / file, kMaxSceneFile);
    if (!data) throw std::runtime_error("scene file " + file + " cannot be read");
    return std::move(*data);
}

Mesh read_model(const std::filesystem::path& folder, const std::string& file, const ClientSceneFile& scene,
                std::set<std::string>& textures) {
    const auto data = read_scene_file(folder, file);
    std::string error;
    auto model = read_glb(data, &error);
    if (!model) throw std::runtime_error("scene model " + file + ": " + error);
    Mesh mesh = std::move(model->mesh);
    mesh.name = stem(file);
    std::vector<bool> solid(mesh.materials.size(), true);
    for (std::size_t i = 0; i < mesh.materials.size(); ++i) {
        Material& m = mesh.materials[i];
        for (const auto& rule : scene.materials) {
            if (rule.name != m.name) continue;
            switch (rule.kind) {
            case ClientSceneFile::MaterialRule::Kind::Bump: m.effect.normal_map = rule.first; break;
            case ClientSceneFile::MaterialRule::Kind::Blend:
                m.eqg_shader = EqgShader::Terrain;
                m.effect.textures = {rule.first, rule.second};
                break;
            case ClientSceneFile::MaterialRule::Kind::Glow:
                m.eqg_shader = EqgShader::AddAlpha;
                m.blend = BlendMode::Additive;
                solid[i] = false;
                break;
            case ClientSceneFile::MaterialRule::Kind::Fall:
                m.eqg_shader = EqgShader::WaterFall;
                m.blend = BlendMode::Transparent50;
                m.effect.slide = rule.slide;
                solid[i] = false;
                break;
            case ClientSceneFile::MaterialRule::Kind::Passable: solid[i] = false; break;
            }
        }
        for (auto& frame : m.frames) {
            frame = lower(frame);
            textures.insert(frame);
        }
        textures.insert(m.effect.normal_map);
        textures.insert(m.effect.textures.begin(), m.effect.textures.end());
    }
    for (auto& part : mesh.parts) part.solid = solid[part.material]; // read_glb's index is within the materials
    return mesh;
}

// The game's flame mesh in small: crossed cards under the material name the modern lighting makes a fire of
// (flame_material_hue), the texture itself in the classic lighting. One unit wide and high.
Mesh flame_mesh(const std::string& texture) {
    Mesh mesh;
    mesh.name = "flame";
    mesh.front_ccw = true;
    Material m;
    m.name = "FIRE1_MDF";
    m.blend = BlendMode::Additive;
    m.two_sided = true;
    m.frames = {texture};
    mesh.materials.push_back(std::move(m));
    for (int card = 0; card < 2; ++card) {
        const glm::vec3 side = card ? glm::vec3(0.0f, 0.5f, 0.0f) : glm::vec3(0.5f, 0.0f, 0.0f);
        const glm::vec3 up(0.0f, 0.0f, 1.0f), normal = card ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        for (int k = 0; k < 4; ++k) {
            const bool right = k == 1 || k == 2, top = k >= 2;
            Vertex v;
            v.position = (right ? side : -side) + (top ? up : glm::vec3(0.0f));
            v.normal = normal;
            v.uv = {right ? 1.0f : 0.0f, top ? 0.0f : 1.0f};
            mesh.vertices.push_back(v);
        }
        for (std::uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) mesh.indices.push_back(base + k);
    }
    mesh.parts.push_back({.first_index = 0, .index_count = 12, .material = 0, .solid = false});
    return mesh;
}

void grow(Zone& zone, bool& any, const glm::vec3& p) {
    zone.bounds_min = any ? glm::min(zone.bounds_min, p) : p;
    zone.bounds_max = any ? glm::max(zone.bounds_max, p) : p;
    any = true;
}

} // namespace

std::optional<ClientSceneFile> parse_client_scene(std::string_view text, std::string* error) {
    ClientSceneFile out;
    std::size_t line_number = 0;
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        const auto w = words_of(text.substr(0, end));
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        ++line_number;
        if (w.empty()) continue;
        float n[8] = {};
        bool ok = false;
        if (w[0] == "scene") {
            ok = w.size() == 2 && file_name(w[1], ".glb");
            ok = ok && std::find(out.scenes.begin(), out.scenes.end(), w[1]) == out.scenes.end();
            if (ok) out.scenes.emplace_back(w[1]);
        } else if (w[0] == "place") {
            ok = w.size() == 7 && file_name(w[1], ".glb") && numbers(w, 2, n, 5) && n[3] > 0.0f;
            if (ok) out.placed.push_back({std::string(w[1]), {n[0], n[1], n[2]}, n[3], n[4]});
        } else if (w[0] == "material" && w.size() >= 3) {
            using Kind = ClientSceneFile::MaterialRule::Kind;
            ClientSceneFile::MaterialRule rule;
            rule.name = w[1];
            if (w[2] == "bump") {
                rule.kind = Kind::Bump;
                ok = w.size() == 4 && file_name(w[3], ".dds");
                if (ok) rule.first = lower(w[3]);
            } else if (w[2] == "blend") {
                rule.kind = Kind::Blend;
                ok = w.size() == 5 && file_name(w[3], ".dds") && file_name(w[4], ".dds");
                if (ok) rule.first = lower(w[3]), rule.second = lower(w[4]);
            } else if (w[2] == "glow") {
                rule.kind = Kind::Glow;
                ok = w.size() == 3;
            } else if (w[2] == "fall") {
                rule.kind = Kind::Fall;
                ok = numbers(w, 3, n, 4);
                rule.slide = {n[0], n[1], n[2], n[3]};
            } else if (w[2] == "passable") {
                ok = w.size() == 3;
            }
            if (ok) out.materials.push_back(std::move(rule));
        } else if (w[0] == "flame") {
            ok = numbers(w, 1, n, 5) && n[3] > 0.0f && n[4] > 0.0f;
            if (ok) out.flames.push_back({{n[0], n[1], n[2]}, n[3], n[4]});
        } else if (w[0] == "flame_texture") {
            ok = w.size() == 2 && file_name(w[1], ".dds");
            if (ok) out.flame_texture = lower(w[1]);
        } else if (w[0] == "light") {
            ok = numbers(w, 1, n, 7) && n[6] > 0.0f;
            if (ok) out.lights.push_back({{n[0], n[1], n[2]}, {n[3], n[4], n[5]}, n[6]});
        } else if (w[0] == "key") {
            ok = numbers(w, 1, n, 3) && n[0] >= 0.0f && n[1] >= 0.0f && n[2] >= 0.0f;
            out.look.key_light = {n[0], n[1], n[2]};
        } else if (w[0] == "hour") {
            ok = numbers(w, 1, n, 1) && n[0] >= 1.0f && n[0] < 25.0f;
            out.look.hour = n[0];
        } else if (w[0] == "sky") {
            ok = numbers(w, 1, n, 1) && n[0] >= 0.0f && n[0] <= 255.0f && n[0] == std::floor(n[0]);
            if (ok) out.look.sky = static_cast<std::uint8_t>(n[0]);
        } else if (w[0] == "fog") {
            ok = numbers(w, 1, n, 5) && n[4] > n[3] && n[3] >= 0.0f;
            out.look.fog_color = glm::vec3(n[0], n[1], n[2]) / 255.0f;
            out.look.fog_near = n[3];
            out.look.fog_far = n[4];
        }
        if (ok && (out.placed.size() > kMaxItems || out.materials.size() > kMaxItems || out.flames.size() > kMaxItems ||
                   out.lights.size() > kMaxItems || out.scenes.size() > kMaxItems))
            ok = false;
        if (!ok) {
            if (error) *error = "line " + std::to_string(line_number) + " is not understood";
            return std::nullopt;
        }
    }
    if (out.scenes.empty() || (!out.flames.empty() && out.flame_texture.empty())) {
        if (error) *error = out.scenes.empty() ? "no scene line" : "flames without a flame_texture line";
        return std::nullopt;
    }
    return out;
}

Zone load_client_scene(const std::filesystem::path& folder, std::string_view name, const ZoneLoadCancel& cancel) {
    const auto check = [&] {
        if (cancel && cancel()) throw ZoneLoadCancelled();
    };
    const auto text = read_scene_file(folder, "scene.txt");
    std::string error;
    const auto scene = parse_client_scene({reinterpret_cast<const char*>(text.data()), text.size()}, &error);
    if (!scene) throw std::runtime_error("scene.txt: " + error);

    Zone zone;
    zone.name = lower(name);
    zone.from_eqg = true; // none of the classic zones' ground and texture treatment
    zone.look = scene->look;
    std::set<std::string> textures;
    std::size_t triangles = 0;
    const auto count = [&](const Mesh& mesh) {
        triangles += mesh.indices.size() / 3;
        if (triangles > kMaxSceneTriangles) throw std::runtime_error("the scene has too many triangles");
    };
    for (const auto& file : scene->scenes) {
        check();
        zone.terrain.push_back(read_model(folder, file, *scene, textures));
        count(zone.terrain.back());
    }
    for (const auto& p : scene->placed) {
        std::string actor = stem(p.model);
        for (char& c : actor) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (!zone.objects.contains(actor)) {
            check();
            zone.objects.emplace(actor, read_model(folder, p.model, *scene, textures));
        }
        count(zone.objects.at(actor));
        glm::mat4 t = glm::translate(glm::mat4(1.0f), p.position);
        t = glm::rotate(t, glm::radians(p.turn), glm::vec3(0.0f, 0.0f, 1.0f));
        zone.placements.push_back({std::move(actor), glm::scale(t, glm::vec3(p.scale)), {}});
    }
    if (!scene->flames.empty()) {
        textures.insert(scene->flame_texture);
        zone.objects.emplace("HAILSTONE_FLAME", flame_mesh(scene->flame_texture));
        for (const auto& f : scene->flames)
            zone.placements.push_back({"HAILSTONE_FLAME",
                                       glm::scale(glm::translate(glm::mat4(1.0f), f.base),
                                                  glm::vec3(f.width, f.width, f.height)),
                                       {}});
    }
    zone.lights = scene->lights;
    for (const auto& file : textures) {
        if (file.empty()) continue;
        check();
        if (!file_name(file, ".dds")) throw std::runtime_error("scene texture " + file + " is not a .dds file");
        zone.generated_files.emplace(file, read_scene_file(folder, file));
    }
    bool any = false;
    for (const auto& mesh : zone.terrain)
        for (const auto& v : mesh.vertices) grow(zone, any, v.position);
    return zone;
}

bool select_scene_name_ok(std::string_view name) {
    const std::string low = lower(name);
    return addon_name_ok(name) && low != kSelectSceneHailstone && low != kSelectSceneOriginal;
}

std::vector<std::string> select_scene_names(const std::filesystem::path& folder) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = path_utf8(it->path().filename());
        std::error_code file_error;
        if (select_scene_name_ok(name) && std::filesystem::is_regular_file(it->path() / "scene.txt", file_error))
            out.push_back(std::move(name));
    }
    std::sort(out.begin(), out.end());
    return out;
}

int select_scene_choice(std::string_view value, const std::vector<std::string>& names) {
    const std::string low = lower(value);
    if (low.empty() || low == kSelectSceneHailstone) return 0;
    if (low == kSelectSceneOriginal) return 1;
    for (std::size_t i = 0; i < names.size(); ++i)
        if (lower(names[i]) == low) return static_cast<int>(i) + 2;
    return -1;
}

std::optional<std::string> select_scene_value(int choice, const std::vector<std::string>& names) {
    if (choice == 0) return std::string(kSelectSceneHailstone);
    if (choice == 1) return std::string(kSelectSceneOriginal);
    if (choice < 0 || static_cast<std::size_t>(choice) - 2 >= names.size()) return std::nullopt;
    return names[static_cast<std::size_t>(choice) - 2];
}

std::vector<std::string> select_scene_zones(std::string_view value, const std::vector<std::string>& names, bool shipped,
                                            std::string_view original) {
    std::vector<std::string> out;
    const int choice = select_scene_choice(value, names);
    if (choice >= 2)
        out.push_back(std::string(kSelectSceneZone) + "_" + lower(names[static_cast<std::size_t>(choice) - 2]));
    if (choice != 1 && shipped) out.emplace_back(kSelectSceneZone);
    out.emplace_back(original);
    return out;
}

std::filesystem::path select_scene_folder(std::string_view zone, const std::filesystem::path& folder) {
    if (zone == kSelectSceneZone) return platform::scenes_dir() / "select";
    if (!zone.starts_with(kSelectSceneZone) || zone[kSelectSceneZone.size()] != '_') return {};
    const std::string_view wanted = zone.substr(kSelectSceneZone.size() + 1);
    for (const auto& name : select_scene_names(folder))
        if (lower(name) == wanted) return folder / path_from_utf8(name);
    return {};
}

bool has_select_scene() {
    std::error_code ec;
    return std::filesystem::is_regular_file(platform::scenes_dir() / "select" / "scene.txt", ec);
}

} // namespace hailstone::assets
