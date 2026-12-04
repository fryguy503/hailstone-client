// mpqdump [--locale LOCALE] PATH [list | check | find NAME | extract NAME [OUT] | texture NAME [OUT.png] |
//                                  model NAME [OUT.glb]]
// Looks inside MPQ archives (assets/mpq/mpq.h, docs/m2-models.md "Looking inside"). PATH is one archive or an archive
// folder (searched as a pack's m2/assets.txt mpq is, assets/mpq/mpq_archive_set.h).
//   (nothing)      an archive: its format and table sizes; a folder: its archives in search order
//   list           the names the archives' own listfiles give
//   check          reads every listed file of every archive, and counts what is read and what is refused, by why
//   find NAME      which archive a name is read from
//   extract NAME   writes the file to OUT, or to its own name (without folders) here
//   texture NAME   decodes a texture (BLP, DDS ...): its format, and with OUT.png its first level as a PNG
//   model NAME     reads an M2 and its skin: its static mesh, what is left out, and how its faces wind; with
//                  OUT.glb the mesh as a binary glTF (textures named by file)

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/blp/blp.h"
#include "assets/gltf_mesh.h"
#include "assets/m2/m2.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/texture.h"
#include "core/path_utf8.h"
#include "core/png_write.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

int usage() {
    std::fprintf(stderr, "usage: mpqdump [--locale LOCALE] PATH\n"
                         "       [list | check | find NAME | extract NAME [OUT] | texture NAME [OUT.png] |\n"
                         "        model NAME [OUT.glb]]\n");
    return 2;
}

// Reads every name `a`'s listfile gives from `a` itself; prints a line of counts and each kind of refusal. Returns
// how many were refused.
std::size_t check(const MpqArchive& a, const std::string& label) {
    struct Why {
        std::size_t count = 0;
        std::string example;
    };
    std::map<std::string, Why> refused;
    std::size_t read = 0, deleted = 0, missing = 0, failed = 0;
    std::uint64_t bytes = 0;
    for (const std::string& name : a.listfile()) {
        switch (a.entry(name)) {
        case MpqArchive::Entry::Missing: ++missing; continue;
        case MpqArchive::Entry::Deleted: ++deleted; continue;
        case MpqArchive::Entry::Present: break;
        }
        try {
            if (const auto data = a.read(name)) {
                ++read;
                bytes += data->size();
            }
        } catch (const std::exception& e) {
            ++failed;
            // "<archive>: <name>: why" -> why
            std::string why = e.what();
            if (const auto at = why.find(name + ": "); at != std::string::npos) why.erase(0, at + name.size() + 2);
            Why& w = refused[why];
            if (w.count++ == 0) w.example = name;
        }
    }
    std::printf("%-40s  read %7zu (%llu MB)  deleted %5zu  not in archive %5zu  refused %5zu\n", label.c_str(), read,
                static_cast<unsigned long long>(bytes / (1024 * 1024)), deleted, missing, failed);
    for (const auto& [why, w] : refused)
        std::printf("    refused %zu: %s (e.g. %s)\n", w.count, why.c_str(), w.example.c_str());
    return failed;
}

void describe(const MpqArchive& a, const std::string& name) {
    std::printf("%-40s  version %u  sector %6u  hash table %7zu  blocks %7zu\n", name.c_str(),
                static_cast<unsigned>(a.format_version() + 1), static_cast<unsigned>(a.sector_size()),
                a.hash_table_size(), a.block_count());
}

int show_texture(const std::vector<std::byte>& data, const std::string& out) {
    std::printf("%s\n", describe_texture(data).c_str());
    std::string why;
    const auto image = decode_texture(data, {}, &why);
    if (!image) {
        std::fprintf(stderr, "mpqdump: %s\n", why.c_str());
        return 1;
    }
    std::printf("decoded: %ux%u, %zu levels\n", image->width, image->height, image->mips.size());
    if (out.empty()) return 0;
    const Image rgba = to_rgba8(*image);
    if (rgba.mips.empty() || !write_png_rgba(out, rgba.mips[0], rgba.width, rgba.height)) {
        std::fprintf(stderr, "mpqdump: cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("level 0 to %s\n", out.c_str());
    return 0;
}

// Of the triangles whose stored normals agree on a side, the share whose counter-clockwise winding faces that side.
double ccw_share(const Mesh& mesh) {
    std::size_t agree = 0, counted = 0;
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vertex& a = mesh.vertices[mesh.indices[i]];
        const Vertex& b = mesh.vertices[mesh.indices[i + 1]];
        const Vertex& c = mesh.vertices[mesh.indices[i + 2]];
        const glm::vec3 face = glm::cross(b.position - a.position, c.position - a.position);
        const float d = glm::dot(face, a.normal + b.normal + c.normal);
        if (d == 0.0f) continue;
        ++counted;
        if (d > 0.0f) ++agree;
    }
    return counted ? static_cast<double>(agree) / static_cast<double>(counted) : 0.0;
}

int show_model(const std::vector<std::byte>& m2, const std::optional<std::vector<std::byte>>& skin_bytes,
               const std::string& out) {
    std::string why;
    const auto model = read_m2(m2, &why);
    if (!model) {
        std::fprintf(stderr, "mpqdump: %s\n", why.c_str());
        return 1;
    }
    std::printf("M2 version %u \"%s\": %zu vertices, %zu textures, %zu materials, %u skins, flags 0x%x\n",
                model->version, model->name.c_str(), model->vertices.size(), model->textures.size(),
                model->materials.size(), model->skin_profiles, model->global_flags);
    for (const M2Texture& t : model->textures)
        std::printf("  texture type %u: %s\n", t.type,
                    t.file.empty() ? "(given by the game's tables)" : t.file.c_str());
    if (!model->animation_error.empty()) {
        std::printf("  animation not read: %s\n", model->animation_error.c_str());
    } else if (!model->sequences.empty() || !model->bones.empty()) {
        std::size_t in_model = 0, aliases = 0;
        for (const M2Sequence& s : model->sequences) {
            if (s.alias()) ++aliases;
            else if (s.in_model()) ++in_model;
        }
        std::printf("  animation: %zu bones, %zu sequences (%zu in the model, %zu in .anim files, %zu aliases), %zu "
                    "global sequences%s\n",
                    model->bones.size(), model->sequences.size(), in_model,
                    model->sequences.size() - in_model - aliases, aliases, model->global_loops.size(),
                    model->trimmed_tracks ? ", some tracks' times out of order (trimmed)" : "");
    }
    if (!model->particle_error.empty()) {
        std::printf("  particles not read: %s\n", model->particle_error.c_str());
    } else if (!model->particle_emitters.empty() || !model->ribbons.empty()) {
        std::printf("  particles: %zu emitters, %zu ribbons\n", model->particle_emitters.size(), model->ribbons.size());
        for (const M2ParticleEmitter& e : model->particle_emitters) {
            const char* kind = e.emitter_type == 1 ? "plane" : e.emitter_type == 2 ? "sphere"
                             : e.emitter_type == 3 ? "spline" : "point";
            const std::string texture = e.texture < model->textures.size() && !model->textures[e.texture].file.empty()
                                            ? model->textures[e.texture].file
                                            : "(given by the game's tables)";
            std::printf("    %s on bone %u, blend %u, flags 0x%x, %ux%u cells: %s\n", kind,
                        static_cast<unsigned>(e.bone), static_cast<unsigned>(e.blend), e.flags,
                        static_cast<unsigned>(e.rows), static_cast<unsigned>(e.cols), texture.c_str());
        }
    }
    if (!model->vertices.empty()) {
        // Where its rest pose lies, to choose an .m2ref's scale, turns and offset (an item's grip is the origin).
        glm::vec3 lo = model->vertices[0].position, hi = lo;
        for (const M2Vertex& v : model->vertices) {
            lo = glm::min(lo, v.position);
            hi = glm::max(hi, v.position);
        }
        std::printf("  bounds: x %.3f .. %.3f, y %.3f .. %.3f, z %.3f .. %.3f\n", lo.x, hi.x, lo.y, hi.y, lo.z,
                    hi.z);
    }

    if (!skin_bytes) {
        std::fprintf(stderr, "mpqdump: no skin file\n");
        return 1;
    }
    const auto skin = read_m2_skin(*skin_bytes, &why);
    if (!skin) {
        std::fprintf(stderr, "mpqdump: %s\n", why.c_str());
        return 1;
    }
    std::vector<std::string> skipped;
    const auto mesh = m2_static_mesh(*model, *skin, &skipped, &why);
    if (!mesh) {
        std::fprintf(stderr, "mpqdump: %s\n", why.c_str());
        return 1;
    }
    std::printf("mesh: %zu vertices, %zu triangles, %zu parts, %zu materials", mesh->vertices.size(),
                mesh->indices.size() / 3, mesh->parts.size(), mesh->materials.size());
    if (mesh->indices.empty())
        std::printf("; nothing drawn\n");
    else
        std::printf("; counter-clockwise faces their normals: %.1f%%\n", 100.0 * ccw_share(*mesh));
    for (const std::string& s : skipped) std::printf("  left out: %s\n", s.c_str());
    if (out.empty()) return 0;
    const auto glb = write_glb(*mesh);
    std::ofstream file(out, std::ios::binary);
    file.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    if (!file) {
        std::fprintf(stderr, "mpqdump: cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("%zu bytes to %s\n", glb.size(), out.c_str());
    return 0;
}

int write_file(const std::vector<std::byte>& data, const std::string& name, const std::string& out_arg) {
    std::string out = out_arg.empty() ? name : out_arg;
    if (out_arg.empty())
        if (const auto slash = out.find_last_of("\\/"); slash != std::string::npos) out.erase(0, slash + 1);
    std::ofstream file(out, std::ios::binary);
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!file) {
        std::fprintf(stderr, "mpqdump: cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("%zu bytes to %s\n", data.size(), out.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string_view> args(argv + 1, argv + argc);
    std::string locale;
    if (args.size() >= 2 && args[0] == "--locale") {
        locale = args[1];
        args.erase(args.begin(), args.begin() + 2);
    }
    if (args.empty()) return usage();
    const std::filesystem::path path{std::string(args[0])};
    const std::string_view command = args.size() > 1 ? args[1] : std::string_view{};
    const std::string name = args.size() > 2 ? std::string(args[2]) : std::string();
    const std::string out = args.size() > 3 ? std::string(args[3]) : std::string();
    if ((command == "find" || command == "extract" || command == "texture" || command == "model") && name.empty())
        return usage();
    register_blp_decoder();
    if (!command.empty() && command != "list" && command != "check" && command != "find" && command != "extract" &&
        command != "texture" && command != "model")
        return usage();

    try {
        std::error_code ec;
        if (std::filesystem::is_regular_file(path, ec)) {
            const MpqArchive a = MpqArchive::open(path);
            if (command.empty()) {
                describe(a, path_utf8(path.filename()));
                return 0;
            }
            if (command == "list") {
                for (const std::string& n : a.listfile()) std::printf("%s\n", n.c_str());
                return 0;
            }
            if (command == "check") return check(a, path_utf8(path.filename())) ? 1 : 0;
            if (command == "model")
                return show_model(a.read(name).value_or(std::vector<std::byte>{}), a.read(m2_skin_name(name)), out);
            const auto entry = a.entry(name);
            if (command == "find") {
                std::printf("%s\n", entry == MpqArchive::Entry::Present   ? "present"
                                    : entry == MpqArchive::Entry::Deleted ? "deleted (a delete marker)"
                                                                          : "missing");
                return entry == MpqArchive::Entry::Present ? 0 : 1;
            }
            const auto data = a.read(name);
            if (!data) {
                std::fprintf(stderr, "mpqdump: no file %s\n", name.c_str());
                return 1;
            }
            return command == "texture" ? show_texture(*data, out) : write_file(*data, name, out);
        }

        const auto set = MpqArchiveSet::open(path, locale);
        if (command.empty()) {
            std::printf("%s, locale %s, searched first to last:\n", path_utf8(set->data_folder()).c_str(),
                        set->locale().empty() ? "(none)" : set->locale().c_str());
            for (const auto& a : set->archives()) describe(a.mpq, a.name);
            return 0;
        }
        if (command == "list") {
            for (const std::string& n : set->listed_names()) std::printf("%s\n", n.c_str());
            return 0;
        }
        if (command == "check") {
            std::size_t failed = 0;
            for (const auto& a : set->archives()) failed += check(a.mpq, a.name);
            return failed ? 1 : 0;
        }
        if (command == "model")
            return show_model(set->read(name).value_or(std::vector<std::byte>{}), set->read(m2_skin_name(name)),
                              out);
        const auto* source = set->source(name);
        if (command == "find") {
            if (!source) {
                std::printf("not found (or hidden by a delete marker)\n");
                return 1;
            }
            std::printf("%s\n", source->name.c_str());
            return 0;
        }
        const auto data = set->read(name);
        if (!data) {
            std::fprintf(stderr, "mpqdump: no file %s\n", name.c_str());
            return 1;
        }
        return command == "texture" ? show_texture(*data, out) : write_file(*data, name, out);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mpqdump: %s\n", e.what());
        return 1;
    }
}
