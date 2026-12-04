#pragma once

// Replacement models (docs/graphics.md, "Model overrides"): binary glTF files in the texture pack's models/ folder,
// models/<zone>/<actor>.glb (TREE1_ACTORDEF or TREE1, any case), each drawn in place of the zone object of that name.
// The look only: collision, picking, ladders and the ambient probe keep the game's mesh (Zone::objects), so where a
// player can walk does not change. Not the original's.
//
// A file that names the mesh it was made for (asset.extras.hailstone_source, object_mesh_hash) is used only on that
// mesh; one without (made by hand) is used on any object of its name in that zone. Its textures are named by file
// (assets/gltf_mesh.h) and found as replacement textures are, a zone's subfolder first. A placement's baked light (one
// colour per vertex of the game's mesh) is averaged and multiplies the model's own vertex colours.
//
// An extension (core/extensions.h, docs/extensions.md) may read files of other kinds there: register_model_loader
// names the file extension it reads, and models/<zone>/<actor>.<extension> is then a replacement as a .glb is.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "assets/zone.h"

namespace hailstone::assets {

// What a model loader returns: the mesh in the zone's frame (as read_glb gives it), and the object_mesh_hash of the
// mesh it was made for, or 0 for any mesh of its name.
struct LoadedModel {
    Mesh mesh;
    std::uint64_t source_hash = 0;
};
// Reads the file at `path`; nullopt with *error set refuses it, and the game's mesh is drawn.
using ModelLoader = std::optional<LoadedModel> (*)(const std::filesystem::path& path, std::string* error);

// Adds a loader for files ending in `extension` (".m2ref", say; matched in any case). False when it is not a
// dot and 1 to 15 letters, digits or underscores, is ".glb" or taken already, `loader` is null, or 8 are registered.
// A folder indexed before is indexed again at the next zone, so the loader may come after the first load.
bool register_model_loader(std::string_view extension, ModelLoader loader);
std::size_t model_loader_count();
// For tests that add one of their own: drops those after the first `count` (no zone may load meanwhile).
void truncate_model_loaders_for_tests(std::size_t count);

class ModelOverrides {
public:
    // Indexes the .glb files, and those of the registered loaders, under `folder`/models/<zone>/; an empty or
    // missing folder turns them off.
    void set_folder(const std::filesystem::path& folder);
    const std::filesystem::path& folder() const { return folder_; }
    std::size_t size() const { return files_.size(); }
    // How many loaders were registered when the folder was indexed.
    std::size_t indexed_loaders() const { return indexed_loaders_; }
    // The file for the object `actor` (as in the WLD, e.g. TREE1_ACTORDEF) in `zone`, or null.
    const std::filesystem::path* find(std::string_view zone, std::string_view actor) const;

private:
    std::filesystem::path folder_;
    std::unordered_map<std::string, std::filesystem::path> files_; // "<zone>/<actor>", lower case
    std::size_t indexed_loaders_ = 0;
};

// The process's model overrides, indexed from the texture pack folder (texture_overrides().folder()) when it changes.
ModelOverrides& model_overrides();

// Puts the replacements for `zone`'s objects into Zone::draw_objects (from the texture pack's folder); how many.
std::size_t apply_model_overrides(Zone& zone);

} // namespace hailstone::assets
