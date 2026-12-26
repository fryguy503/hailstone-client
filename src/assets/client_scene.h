#pragma once

// A scene behind character select and creation (docs/graphics.md "Character select scene"): a folder, loaded as a zone
// so that every renderer, the collision and a lost device's recovery treat it as one. Hailstone's own ships in
// scenes/select beside the binary; a scene add-on's, or one the player made, is in select-scenes/<name>/ in the data
// folder. The original's is the game folder's clz.
//
// The folder holds scene.txt, the .glb models it names (assets/gltf_mesh.h) and their .dds textures. scene.txt is a
// line per item, '#' comments, positions in the zone's frame (Z up):
//   scene <file.glb>                          geometry in world coordinates (at least one, each file once)
//   place <file.glb> <x y z> <scale> <turn>   a model placed, turned `turn` degrees about Z; its material names are
//                                             its own
//   material <name> bump <normal.dds>         a normal map
//   material <name> blend <second.dds> <mask.dds>
//                                             two textures weighed by the second UV set (EqgShader::Terrain), times
//                                             twice the mask
//   material <name> glow                      added at full brightness (EqgShader::AddAlpha), no collision
//   material <name> fall <u v> <u v>          falling water, its colour and its cover scrolling (UV a second), no
//                                             collision
//   material <name> passable                  no collision
//   flame <x y z> <width> <height>            a fire standing at a point, with <flame.dds> for the classic lighting
//   flame_texture <file.dds>
//   light <x y z> <r g b> <radius>
//   key <r g b>                               times game::char_select_key_light's colour (1 1 1: tuned for noon)
//   hour <h>                                  the scene's time of day, 1..25 (the sky's hours; 12 noon)
//   sky <n>                                   sky.s3d's sky
//   fog <r g b> <near> <far>                  bytes, then world units

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "assets/zone.h"

namespace hailstone::assets {

// The name load_zone takes for Hailstone's own scene behind character select (scenes/select); one of select-scenes/ is
// this, '_' and its folder's name in lower case. No server's zone has such a name.
inline constexpr std::string_view kSelectSceneZone = "hailstone_select";

// hailstone.ini display.select_scene: Hailstone's own scene (also when empty), the game folder's, or a folder of
// select-scenes/. No folder there may take the first two's names.
inline constexpr std::string_view kSelectSceneHailstone = "hailstone";
inline constexpr std::string_view kSelectSceneOriginal = "original";

struct ClientSceneFile {
    struct Placed {
        std::string model;
        glm::vec3 position{0.0f};
        float scale = 1.0f, turn = 0.0f;
    };
    struct MaterialRule {
        enum class Kind { Bump, Blend, Glow, Fall, Passable } kind = Kind::Passable;
        std::string name, first, second;
        glm::vec4 slide{0.0f};
    };
    struct Flame {
        glm::vec3 base{0.0f};
        float width = 1.0f, height = 2.0f;
    };
    std::vector<std::string> scenes;
    std::vector<Placed> placed;
    std::vector<MaterialRule> materials;
    std::vector<Flame> flames;
    std::string flame_texture;
    std::vector<PointLight> lights;
    ZoneSceneLook look;
};

// scene.txt's text; nullopt and `error` (with the line's number) when a line is not understood. A file name holds no
// folder.
std::optional<ClientSceneFile> parse_client_scene(std::string_view text, std::string* error = nullptr);

// The scene in `folder` as a zone called `name`. Throws std::runtime_error when a file is missing or malformed.
Zone load_client_scene(const std::filesystem::path& folder, std::string_view name, const ZoneLoadCancel& cancel = {});

// Whether a scene may have the name: an add-on's (core/addon_manifest.h addon_name_ok), and not one display.select_scene
// means something else by.
bool select_scene_name_ok(std::string_view name);
// The scenes of `folder` (select-scenes/), sorted: each folder of such a name that holds a scene.txt.
std::vector<std::string> select_scene_names(const std::filesystem::path& folder);
// The Options windows' choice: 0 Hailstone's, 1 the original's, then `names`; -1 a scene that is not there.
int select_scene_choice(std::string_view value, const std::vector<std::string>& names);
// display.select_scene for a choice; nullopt out of range.
std::optional<std::string> select_scene_value(int choice, const std::vector<std::string>& names);
// The zones to try for display.select_scene, first first: the chosen scene, Hailstone's own when `shipped` (an
// installation may lack it), and `original`, the game folder's.
std::vector<std::string> select_scene_zones(std::string_view value, const std::vector<std::string>& names, bool shipped,
                                            std::string_view original);
// The folder of the scene load_zone knows as `zone` (lower case), empty for any other zone. One of select-scenes/
// (`folder`) is found in any case.
std::filesystem::path select_scene_folder(std::string_view zone, const std::filesystem::path& folder);

// Whether scenes/select is there.
bool has_select_scene();

} // namespace hailstone::assets
