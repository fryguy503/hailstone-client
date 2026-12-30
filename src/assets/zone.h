#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "assets/flora.h"
#include "assets/model.h"
#include "assets/object_animation.h"
#include "assets/pfs.h"
#include "assets/regions.h"
#include "assets/spell_effects.h"

namespace hailstone { class GameDir; }

namespace hailstone::assets {

// A particle emitter standing in the zone: a placed object's particle node.
struct ParticleFixture {
    std::uint32_t definition = 0; // index into Zone::particle_definitions (>= 1)
    // The node's world matrix (placement x the skeleton's rest pose down to the
    // node): its translation is the emitter origin and its axes the owner
    // basis the emitter sprays along.
    glm::mat4 transform{1.0f};
    std::string name;
    std::int32_t lifetime_ms = 0;
};

// What a scene of Hailstone's own (assets/client_scene.h) says of its sky, light and fog, which the server says of a zone.
struct ZoneSceneLook {
    float hour = 12.0f; // the sky's hour, 1..25
    std::uint8_t sky = 1;
    glm::vec3 fog_color{200.0f / 255.0f};
    float fog_near = 150.0f, fog_far = 2500.0f;
    glm::vec3 key_light{1.0f}; // times the model's key light (game::char_select_key_light)
    float fog_density = 0.26f; // native world atmosphere
};

// Everything needed to draw a zone's static world.
struct Zone {
    std::string name;
    std::vector<Mesh> terrain;                       // zone geometry, usually one mesh per region
    std::unordered_map<std::string, Mesh> objects;   // actor name (upper case, as in the WLD) -> mesh
    // Authored collision volumes for switches, by actor name, in actor-local clockwise triangles.
    std::unordered_map<std::string, std::vector<glm::vec3>> object_collision_hulls;
    // WLD skeleton volumes replace the placed actor's render geometry for collision.
    std::unordered_map<std::string, std::vector<glm::vec3>> placement_collision_hulls;
    std::vector<Placement> placements;               // where the objects stand
    // The objects that play their own animation (assets/object_animation.h), by the same names as `objects`: their
    // meshes there are in the first key's pose, and the vertices the animation moves are listed here.
    std::unordered_map<std::string, ObjectAnimation> object_animations;
    // Replacement models (assets/model_overrides.h) drawn in place of the objects of the same name; the look only:
    // collision, picking and the rest keep `objects`.
    std::unordered_map<std::string, Mesh> draw_objects;
    // The terrain as drawn when its ground is smoothed (assets/ground_refine.h), or empty to draw `terrain`; the look
    // only. One mesh per terrain mesh, with its materials; draw_terrain_source[m][t] is the terrain triangle (index
    // / 3 in terrain[m]) that draw_terrain[m]'s triangle t was cut from.
    std::vector<Mesh> draw_terrain;
    std::vector<std::vector<std::uint32_t>> draw_terrain_source;
    // The smoothed ground again in coarser levels, for drawing it far away: levels 1 and 2 of draw_terrain's level 0.
    static constexpr std::size_t kCoarseGround = 2;
    struct GroundLevel {
        std::vector<std::uint32_t> indices; // into draw_terrain[m].vertices
        std::vector<std::uint32_t> source;  // per triangle, as draw_terrain_source
        std::vector<MeshPart> parts;        // the same parts as draw_terrain[m]'s, in the same order
    };
    std::vector<std::array<GroundLevel, kCoarseGround>> draw_terrain_levels; // per mesh
    // How far level 0 lies off each level, in units: the largest distance from a level 0 vertex to the level's surface
    // over the same terrain triangle. Per mesh, then per terrain triangle of terrain[m].
    std::vector<std::vector<std::array<float, kCoarseGround>>> draw_terrain_error;
    // The four above were freed once the load had read them (release_drawn_ground): reading the drawn ground is
    // then an error, never a silent return to `terrain`.
    bool draw_terrain_released = false;
    std::vector<PointLight> lights;
    // Particle emitters the placed objects carry (classic zones: 0x34 clouds on
    // skeleton nodes, assets/wld_particles.h): the definitions, the first of a
    // name winning as the DLL's named-resource reuse does, and one fixture per
    // particle node of each placement. Index 0 is an unused "None" record, as
    // in the EDD files, so emitter indices start at 1.
    std::vector<EmitterDefinition> particle_definitions;
    std::vector<ParticleFixture> particle_fixtures;
    // The zone WLD's 0x35 global ambient, byte / 255 (0 for EQG zones). The
    // original adds it into the region shaders' SpecialAmbient.
    glm::vec3 global_ambient{0.0f};
    glm::vec3 bounds_min{0.0f};
    glm::vec3 bounds_max{0.0f};
    // Water, lava, PvP, zone lines... from the zone WLD's BSP (assets/regions.h).
    ZoneRegions regions;
    // An EQG heightmap zone's radial flora (assets/flora.h; /showgrass): none elsewhere.
    ZoneFlora flora;
    // Loaded from <name>.eqg (load_eqg_zone), not from the classic <name>.s3d. For a revamped zone name with both
    // files this is what load_zone chose, which is_eqg_zone alone does not tell.
    bool from_eqg = false;
    bool native_world = false; // Open Hailstone zone package

    // Set only on a scene of Hailstone's own.
    std::optional<ZoneSceneLook> look;

    // The archives the zone came from, searched in order for texture files.
    std::vector<std::shared_ptr<const PfsArchive>> archives;
    // Textures made by the loader (baked heightmap tiles), looked up before
    // the archives; keys are lower case.
    std::unordered_map<std::string, std::vector<std::byte>> generated_files;
    std::optional<std::vector<std::byte>> read_file(std::string_view name) const;
};

// A load's coarse cancel check, asked before the load and between its files and big steps (a background load whose
// result is no longer wanted). True stops the load with ZoneLoadCancelled.
using ZoneLoadCancel = std::function<bool()>;
struct ZoneLoadCancelled : std::runtime_error {
    ZoneLoadCancelled() : std::runtime_error("zone load cancelled") {}
};

// Loads a classic (S3D/WLD) zone: <name>.s3d (terrain, objects.wld placements,
// lights.wld) and <name>_obj.s3d (object meshes), plus _obj2 when present.
// Throws std::runtime_error when the zone's archives are missing or malformed.
Zone load_classic_zone(const GameDir& game, std::string_view name, const ZoneLoadCancel& cancel = {});

// Loads an EQG zone: <name>.eqg with its binary (EQGZ) or heightmap (EQTZP)
// zone declaration (assets/eqg.h, docs/formats/eqg.md). Throws
// std::runtime_error when the archive or its declaration is missing or malformed.
Zone load_eqg_zone(const GameDir& game, std::string_view name, const ZoneLoadCancel& cancel = {});

// True when the zone loads as EQG: the original tries <name>.EQG first and
// falls back to <name>.s3d (CDisplay::StartWorldDisplay @0x49b200). A change:
// in a live asset folder, arena, bazaar, highpasshold, lavastorm and nektulos
// load as S3D when there is one, since the live .eqg of that name is a
// revamped zone. In a RoF2 folder they keep the original's rule unless the
// .s3d comes from the server's assets or the classic folder.
bool is_eqg_zone(const GameDir& game, std::string_view name);
// arena, bazaar, highpasshold, lavastorm, nektulos: zones the live client revamped under the RoF2 name. With a live
// asset folder and no .s3d of theirs, load_zone refuses the live .eqg unless the server's own files have it or the
// RevampedZoneTest passes. With both files (arena, nektulos), load_zone keeps the .eqg when the test passes and loads
// the .s3d otherwise.
bool is_revamped_zone_name(std::string_view name);

// Asked with a live folder's revamped .eqg zone, loaded: true when it is the zone the server runs
// (game/revamped_zone.h tests the server's safe point against its floor), and load_zone returns it. False: refused
// when there is no .s3d, the .s3d loaded instead when there is one. Empty: as false, without loading the .eqg (no
// word from the server: a neighbour zone loaded ahead, the viewers). Whatever the test keeps (safe_point_test's
// collision mesh) is the .eqg's: the caller keeps it only when the returned zone is from_eqg.
using RevampedZoneTest = std::function<bool(const Zone&)>;
// Whether load_zone's result for `name` depends on that test, so on what the server says of the zone.
bool zone_needs_safe_point(const GameDir& game, std::string_view name);

// The zone as the original picks it: EQG when <name>.eqg exists, else classic (with is_eqg_zone's and
// is_revamped_zone_name's changes, and the RevampedZoneTest's choice between a revamped zone's two files).
Zone load_zone(const GameDir& game, std::string_view name, const ZoneLoadCancel& cancel = {},
               const RevampedZoneTest& revamped_test = {});

} // namespace hailstone::assets
