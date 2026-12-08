// mpqdump [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] PATH
//         [list | check | find NAME | extract NAME [OUT] | texture NAME [OUT.png] | model NAME [OUT.glb]]
// Looks inside MPQ archives (assets/mpq/mpq.h, docs/m2-models.md "Looking inside"). PATH is one archive or an archive
// folder (searched as a pack's m2/assets.txt mpq is, assets/mpq/mpq_archive_set.h); with --casc, the local CASC install
// INSTALL is searched after the folder's archives (as a pack's casc is), and PATH may be - for the install alone.
// list and check cover the archives only (an install keeps no names to list).
//   (nothing)      an archive: its format and table sizes; a folder: its archives in search order
//   list           the names the archives' own listfiles give
//   check          reads every listed file of every archive, and counts what is read and what is refused, by why
//   find NAME      which archive a name is read from
//   extract NAME   writes the file to OUT, or to its own name (without folders) here
//   texture NAME   decodes a texture (BLP, DDS ...): its format, and with OUT.png its first level as a PNG
//   db2 NAME [N]   reads a DB2 table (WDC5): its rows, how each field is stored, and its first N rows (5), each
//                  field's elements as numbers (and as a string when an inline field's value points at one)
//   model NAME     reads an M2, its skin and its .anim files: its static mesh, what is left out, and how its faces
//                  wind; its parts (where each lies, which bones move it) and batches (texture, material, and the
//                  animations it is seen in: docs/m2-models.md "Looking inside"); with OUT.glb the mesh as a binary
//                  glTF (textures named by file)

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/blp/blp.h"
#include "assets/dbc/db2.h"
#include "assets/dbc/dbc.h"
#include "assets/file_ids.h"
#include "assets/gltf_mesh.h"
#include "assets/m2/m2.h"
#include "assets/m2/m2_creatures.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/texture.h"
#include "core/path_utf8.h"
#include "core/png_write.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

int usage() {
    std::fprintf(stderr, "usage: mpqdump [--locale LOCALE] [--casc INSTALL [--casc-product NAME]] PATH\n"
                         "       [list | check | find NAME | extract NAME [OUT] | texture NAME [OUT.png] |\n"
                         "        model NAME [OUT.glb] | db2 NAME [N]]\n");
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

using ReadFile = std::function<std::optional<std::vector<std::byte>>(const std::string&)>;

// A sequence by its AnimationData name and variation ("Stand", "Stand 2"), else its id ("id 1").
std::string sequence_label(const M2Sequence& s, const AnimationTable& names) {
    const AnimationRow* row = names.row(s.id);
    std::string label = row ? row->name : "id " + std::to_string(s.id);
    if (s.variation) label += " " + std::to_string(s.variation);
    return label;
}

// Each part (skin section): its geoset, size, height and the bones that move it, most vertices first.
void show_parts(const M2Model& model, const M2Skin& skin) {
    std::printf("parts:\n");
    for (std::size_t i = 0; i < skin.sections.size(); ++i) {
        const M2Skin::Section& sec = skin.sections[i];
        std::map<std::uint32_t, std::size_t> bones;
        glm::vec3 lo(0.0f), hi(0.0f);
        bool first = true;
        for (std::uint32_t k = 0; k < sec.vertex_count; ++k) {
            const std::size_t local = std::size_t{sec.first_vertex} + k;
            if (local >= skin.vertices.size() || skin.vertices[local] >= model.vertices.size()) continue;
            const M2Vertex& v = model.vertices[skin.vertices[local]];
            lo = first ? v.position : glm::min(lo, v.position);
            hi = first ? v.position : glm::max(hi, v.position);
            first = false;
            for (std::size_t w = 0; w < 4; ++w)
                if (v.bone_weights[w]) ++bones[v.bone_indices[w]];
        }
        std::vector<std::pair<std::size_t, std::uint32_t>> most;
        for (const auto& [bone, count] : bones) most.emplace_back(count, bone);
        std::sort(most.begin(), most.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string list;
        for (std::size_t b = 0; b < most.size() && b < 6; ++b) {
            const std::uint32_t bone = most[b].second;
            list += (list.empty() ? "" : ", ") + std::to_string(bone);
            if (bone < model.bones.size() && model.bones[bone].parent < 0) list += " (a root)";
        }
        if (most.size() > 6) list += " and " + std::to_string(most.size() - 6) + " more";
        std::printf("  part %zu: geoset %u, %u vertices, z %.2f .. %.2f, bones %s\n", i, sec.id, sec.vertex_count,
                    static_cast<double>(lo.z), static_cast<double>(hi.z), list.empty() ? "none" : list.c_str());
    }
}

// Each batch: its part, texture, material, and the sequences it is seen in (m2_batch_seen).
void show_batches(const M2Model& model, const M2Skin& skin, const AnimationTable& names) {
    std::printf("batches (seen: alpha at least %g, under which the reference client draws none):\n",
                static_cast<double>(kM2UnseenAlpha));
    for (std::size_t i = 0; i < skin.batches.size(); ++i) {
        const M2Skin::Batch& b = skin.batches[i];
        std::string texture = "none";
        const bool looked_up = b.texture_combo < model.texture_lookup.size();
        const std::uint16_t t = looked_up ? model.texture_lookup[b.texture_combo] : 0;
        if (looked_up && t < model.textures.size()) {
            const M2Texture& tex = model.textures[t];
            texture = std::to_string(t) + (tex.file.empty() ? " (type " + std::to_string(tex.type) + ")" : "");
        }
        std::string material = std::to_string(b.material);
        if (b.material < model.materials.size()) {
            char m[48];
            const M2Material& mat = model.materials[b.material];
            std::snprintf(m, sizeof m, " (blend %u, flags 0x%x)", static_cast<unsigned>(mat.blend),
                          static_cast<unsigned>(mat.flags));
            material += m;
        }
        std::vector<std::string> seen, hidden;
        for (std::size_t q = 0; q < model.sequences.size(); ++q)
            (m2_batch_seen(model, b, q) ? seen : hidden).push_back(sequence_label(model.sequences[q], names));
        auto join = [](const std::vector<std::string>& v) {
            std::string out;
            for (const std::string& x : v) out += (out.empty() ? "" : ", ") + x;
            return out;
        };
        const std::string alpha = hidden.empty()                 ? "seen in every animation"
                                  : seen.empty()                 ? "seen in none"
                                  : seen.size() <= hidden.size() ? "seen only in " + join(seen)
                                                                 : "hidden in " + join(hidden);
        std::printf("  batch %zu: part %u, texture %s, material %s, layer %u; %s\n", i,
                    static_cast<unsigned>(b.section), texture.c_str(), material.c_str(),
                    static_cast<unsigned>(b.layer), alpha.c_str());
    }
}

int show_model(const std::string& name, const ReadFile& read, const std::string& out) {
    const auto m2 = read(name);
    if (!m2) {
        std::fprintf(stderr, "mpqdump: no file %s\n", name.c_str());
        return 1;
    }
    std::optional<std::vector<std::byte>> skin_bytes;
    for (const std::string& skin : m2_skin_names(name, *m2))
        if ((skin_bytes = read(skin))) break;
    std::string why;
    auto model = read_m2(*m2, &why, [&](std::uint32_t id) { return read(file_id_name(id, "skel")); });
    if (!model) {
        std::fprintf(stderr, "mpqdump: %s\n", why.c_str());
        return 1;
    }
    std::printf("M2 version %u \"%s\": %zu vertices, %zu textures, %zu materials, %u skins, flags 0x%x\n",
                model->version, model->name.c_str(), model->vertices.size(), model->textures.size(),
                model->materials.size(), model->skin_profiles, model->global_flags);
    if (model->chunked) {
        std::printf("  chunked (MD21): %zu skins and %zu .anim files by number", model->skin_files.size(),
                    model->anim_files.size());
        for (std::size_t i = 0; i < model->skeleton_files.size(); ++i)
            std::printf(i ? ", its parent fileid %u" : ", its skeleton fileid %u", model->skeleton_files[i]);
        if (model->skeleton_file && model->skeleton_files.empty())
            std::printf(", its skeleton fileid %u", model->skeleton_file);
        std::printf("%s\n", skin_bytes ? "" : "; its first skin is not found");
    }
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

    // The sequences kept in .anim files, for the batches' alpha.
    std::size_t anims_read = 0, anims_missing = 0;
    for (std::size_t q = 0; model->animation_error.empty() && q < model->sequences.size(); ++q) {
        const M2Sequence& s = model->sequences[q];
        if (s.alias() || s.in_model()) continue;
        const auto bytes = read(m2_anim_name(name, model->anim_files, s));
        if (bytes && read_m2_anim(*model, q, *bytes)) ++anims_read;
        else ++anims_missing;
    }
    if (anims_read || anims_missing)
        std::printf("  .anim files: %zu read, %zu missing or not read\n", anims_read, anims_missing);
    // AnimationData names the sequences, when the archives have it.
    AnimationTable names;
    if (const auto table = read("DBFilesClient\\AnimationData.dbc"))
        if (const auto dbc = read_dbc(*table); dbc && dbc->fields() >= 8) names = AnimationTable::from(*dbc);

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
    show_parts(*model, *skin);
    show_batches(*model, *skin, names);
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

int show_db2(const std::vector<std::byte>& data, const std::string& count) {
    std::string error;
    const auto t = read_db2(data, &error);
    if (!t) {
        std::fprintf(stderr, "mpqdump: %s\n", error.c_str());
        return 1;
    }
    std::printf("DB2 (WDC5): %u rows (%u left out, encrypted), %u fields, layout hash %08x\n", t->rows(),
                t->rows_left_out(), t->fields(), t->layout_hash());
    static constexpr const char* kKinds[] = {"inline", "bits", "default+exceptions", "pallet", "pallet array",
                                             "signed bits"};
    for (std::uint32_t f = 0; f < t->fields(); ++f) {
        const auto s = t->storage(f);
        std::printf("  field %u: %s, %u bits at bit %u, %u elements\n", f, s.kind < 6 ? kKinds[s.kind] : "?",
                    s.size_bits, s.offset_bits, t->elements(f));
    }
    const std::uint32_t n = count.empty() ? 5u : static_cast<std::uint32_t>(std::strtoul(count.c_str(), nullptr, 10));
    for (std::uint32_t row = 0; row < t->rows() && row < n; ++row) {
        std::printf("row %u: id %u, parent %u\n", row, t->id(row), t->parent(row));
        for (std::uint32_t f = 0; f < t->fields(); ++f) {
            std::printf("  %u:", f);
            for (std::uint32_t e = 0; e < t->elements(f); ++e) {
                std::printf(" %u", t->u32(row, f, e));
                if (t->storage(f).kind == 0) {
                    const std::string_view s = t->string(row, f, e);
                    if (!s.empty()) std::printf(" \"%.*s\"", static_cast<int>(s.size()), s.data());
                }
            }
            std::printf("\n");
        }
    }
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
    CascFolder casc;
    while (args.size() >= 2 && (args[0] == "--locale" || args[0] == "--casc" || args[0] == "--casc-product")) {
        if (args[0] == "--locale") locale = args[1];
        else if (args[0] == "--casc")
            casc.folder = std::filesystem::path{std::u8string(args[1].begin(), args[1].end())};
        else casc.product = args[1];
        args.erase(args.begin(), args.begin() + 2);
    }
    if (args.empty()) return usage();
    if (args[0] == "-" && casc.folder.empty()) return usage();
    const std::filesystem::path path{args[0] == "-" ? std::string() : std::string(args[0])};
    const std::string_view command = args.size() > 1 ? args[1] : std::string_view{};
    const std::string name = args.size() > 2 ? std::string(args[2]) : std::string();
    const std::string out = args.size() > 3 ? std::string(args[3]) : std::string();
    if ((command == "find" || command == "extract" || command == "texture" || command == "model" ||
         command == "db2") &&
        name.empty())
        return usage();
    register_blp_decoder();
    if (!command.empty() && command != "list" && command != "check" && command != "find" && command != "extract" &&
        command != "texture" && command != "model" && command != "db2")
        return usage();

    try {
        std::error_code ec;
        if (casc.folder.empty() && std::filesystem::is_regular_file(path, ec)) {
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
                return show_model(name, [&](const std::string& n) { return a.read(n); }, out);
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
            if (command == "db2") return show_db2(*data, out);
            return command == "texture" ? show_texture(*data, out) : write_file(*data, name, out);
        }

        const auto set = MpqArchiveSet::open(path, locale, casc);
        if (command.empty()) {
            std::printf("%s, locale %s, searched first to last:\n", path_utf8(set->data_folder()).c_str(),
                        set->locale().empty() ? "(none)" : set->locale().c_str());
            for (const auto& a : set->archives()) describe(a.mpq, a.name);
            if (set->casc()) std::printf("then the CASC install %s\n", path_utf8(set->casc()->folder()).c_str());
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
        if (command == "model") return show_model(name, [&](const std::string& n) { return set->read(n); }, out);
        const auto* source = set->source(name);
        if (command == "find") {
            if (!source && set->in_casc(name)) {
                std::printf("the CASC install\n");
                return 0;
            }
            if (!source) {
                std::printf("not found (or hidden by a delete marker)\n");
                return 1;
            }
            std::printf("%s\n", source->name.c_str());
            return 0;
        }
        const auto data = command == "db2" ? set->read_table(name) : set->read(name);
        if (!data) {
            std::fprintf(stderr, "mpqdump: no file %s\n", name.c_str());
            return 1;
        }
        if (command == "db2") return show_db2(*data, out);
        return command == "texture" ? show_texture(*data, out) : write_file(*data, name, out);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mpqdump: %s\n", e.what());
        return 1;
    }
}
