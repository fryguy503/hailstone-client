#pragma once

// rhi: the render hardware interface, the usual name for this layer. The interface of a renderer module that takes
// the scene as one list of draws (Direct3D 12, OpenGL). The host works out the list (render/portable_*.h) and owns
// the window, paths and memory passed to a call. No STL containers, driver objects or exceptions cross the boundary.
// The module still belongs to one build (renderer_module.h).

#include <cstdint>
#include <type_traits>

namespace hailstone::render::rhi {

inline constexpr std::uint32_t kVersion = 47; // raised when a table or struct here changes shape
inline constexpr const char* kSymbol = "hailstone_draws";

enum class Status : std::uint32_t { Ok, Skip, DeviceLost, Failed };
struct Error {
    char text[508]{};
    // For failed calls returning a pointer or handle. submit reports its status directly.
    Status status = Status::Failed;
};
static_assert(sizeof(Error) == 512);
// FrameVertex and FrameIndex are made again each frame (particles, the UI): the module may draw them from the memory it
// copied them to, with no copy of its own on the GPU. Like any buffer they stay valid until released. Raw is bytes the
// module's shaders read as they are (a multiple of four): a character mesh's vertices (render::ActorVertex,
// Actors::kVertexBytes each), the zone's light grid (Actors::grid).
enum class BufferKind : std::uint32_t { Vertex, Index, FrameVertex, FrameIndex, Raw };
// An image's pixels (Device::image): RGBA8, or a block format of 4x4 texels, each level rows of blocks, tightly packed
// (BC1 and BC4 eight bytes a block, the others sixteen). The values are assets::PixelFormat's.
enum class TextureFormat : std::uint32_t { RGBA8, BC1, BC2, BC3, BC4, BC5, BC7 };
enum class Blend : std::uint32_t { Opaque, Cutout, Alpha, Additive, Overlay };

struct DeviceOptions {
    void* sdl_window = nullptr;         // SDL_Window* for native window integration.
    // Levels 0 through 3 are debug, info, warning and error. Bytes are borrowed for the call.
    void (*log)(std::uint32_t level, const char* text, std::uint64_t length) = nullptr;
    std::uint32_t width = 0, height = 0;
    std::uint32_t vsync = 1, validation = 0;
};

struct Vertex {
    float x, y, z;
    float u, v;
    std::uint8_t r, g, b, a;
    // World-space unit normal and the sky contribution of a lit region vertex.
    float nx = 0, ny = 0, nz = 0, sky = 0;
};
static_assert(sizeof(Vertex) == 40);

struct Buffer { std::uint64_t id = 0; };
struct Texture { std::uint64_t id = 0; };

struct Draw {
    Buffer vertices, indices;
    Texture texture;
    std::uint32_t first_index = 0, index_count = 0;
    std::int32_t vertex_offset = 0;
    Blend blend = Blend::Opaque;
    std::uint32_t x = 0, y = 0, width = 0, height = 0; // Top-left scissor in target pixels, zero uses whole target.
    // Column-major, clip Y up, depth in [0, 1]. Vertex colour multiplies the sampled RGBA.
    float transform[16]{};
    // Four vec4s: ambient, special, bounce and directional. The first three
    // w components form the light direction. Zero leaves the tint unchanged.
    // HDR surface IDs in the last component (shaders/rhi_shared.glsl).
    // 0 classic, 1 unlit, 2 region, 3 water, 4 actor, 5 foliage, 6 emissive,
    // 7 sky, 9 lava, 10 local object, 11 flame, 12 bolt, 13 ridge, 14 smoke.
    // Reflected draws add 16. Local objects supply three affine rows in light[0..11].
    float light[16]{};
};
// First 224 bytes match clouds.comp. Both matrices are column-major with
// reversed depth (far = 0) and Y up. A zero extent disables the cloud march.
struct CloudParams {
    float inverse_view_proj[16], last_view_proj[16];
    float to_light[4], light[4], ambient[4], params[4], wind[4];
    // x, y the cloud image's size, z the cloud shadow map's side (0: none); w 1 where the frame may march the clouds
    // only where sky shows (render::cloud_mask_usable but the zone's pre-pass, which the module asks of its depth
    // runs): over the zone's depth pre-pass, as Vulkan's (shaders/cloud_mask.comp). clouds.comp reads x..z.
    std::int32_t extent[4];
    // AtmospherePush after its inverse matrix. Positive to_sun.w selects
    // the atmospheric sky even if volumetric clouds are switched off.
    float atmosphere[4][4];
};
static_assert(sizeof(CloudParams) == 288 && std::is_trivial_v<CloudParams>);
// The texels of its images a workgroup of clouds.comp covers (shaders/cloud_mask.glsl; tests/clouds_test.cpp).
inline constexpr std::uint32_t kCloudGroupWidth = 16, kCloudGroupHeight = 8;

// The first 128 bytes match post.frag. A positive far plane (depth.w)
// supplies the full scene post pass and its reverse-Z depth coefficients.
struct PostParams {
    float exposure;
    std::uint32_t tonemap, flags, frame;
    float depth[4], grade[4], sun[4], sun_color[4], offset[4], mood[4];
    std::uint32_t zone_effects[4];
    float ao[4]; // Tangents of the half field of view, radius and the view depth where the AO has faded out.
    std::uint32_t horizons;
};
static_assert(sizeof(PostParams) == 148 && std::is_trivial_v<PostParams>);

// A lamp cube's six faces copied whole into another cube of the lamp map (Effects::lamp_copies).
struct LampCopy {
    std::uint32_t from = 0, to = 0;
};

// Ordered passes over Frame::draws. Shadow and reflection are optional prefixes.
// The rest is the HDR scene up to the first Overlay, then display-space UI.
// All sampled targets have a top-left UV origin in the shared shader.
// The fog bank past an outdoor zone's edge (render/zone_fog.h), over the scene before the post passes read it: a pass
// at half its size with zone_fog.frag over the scene's depth (reverse Z) and the field, then zone_fog_up.frag's blend
// (the source added, the scene times its alpha). A module may leave it out.
struct ZoneFog {
    const std::uint32_t* field = nullptr; // width x height RGBA8 (R in the low byte), borrowed until submit returns
    std::uint32_t width = 0, height = 0;
    std::uint64_t revision = 0; // another number when the field changes, never 0
    float march[8][4]{};        // zone_fog.frag's push block (render::ZoneFogPush), rows running down the screen
    float over[4]{};            // zone_fog_up.frag's
};

struct Effects {
    // [10..13] splits, texel sizes, view direction and biases. [52..63] are
    // three affine rows per cascade. shadow_size spans the 2x2 atlas.
    float data[64][4]{};
    std::uint32_t shadow_size = 0, shadow_count = 0, reflection_count = 0;
    // The cascades kept from an earlier frame, a bit each (render/shadows.h ShadowCascadeCache): the module leaves
    // their quarters of the atlas as they are, neither cleared nor drawn into, and nothing is given to draw there.
    // Their rows in `data` are the views their maps were drawn with. Only for a module with kKeepsShadows.
    std::uint32_t shadow_keep = 0;
    // The zone lights' shadow map (render/point_shadows.h, docs/graphics.md "Light shadows"), by a module with
    // kDrawsLampShadows: `lamp_cubes` cubes of six square depth faces `lamp_size` texels a side (face f of cube c its
    // layer 6c + f), each texel a caster's distance from its light over the light's radius, 1 where none. The module
    // keeps it between frames, so a cube drawn once is read until the host draws it again (Zone::lamp_faces); one
    // made anew (another size or count, a new device) holds 1 everywhere, and the host knows when (Renderer::
    // shadow_epoch). The scene's shaders read it as SceneLighting's point shadow entries name the cubes. 0: none.
    // A frame's drawing into it, before the scene, in this order: the zone's faces that are cleared first
    // (Zone::lamp_faces), the copies (lamp_copies: a lamp's cached cube into its live one), then the faces drawn over
    // what they hold (the zone's without `clear`, Objects::lamp_faces, Actors::lamp_faces). Depth alone, nearest kept:
    // the order within each step does not matter.
    std::uint32_t lamp_size = 0, lamp_cubes = 0;
    static constexpr std::uint32_t kMaxLampCopies = 8;
    LampCopy lamp_copies[kMaxLampCopies]{};
    std::uint32_t lamp_copy_count = 0;
    // What the zone in play needs no longer (kLetGo*, render/sun_shadow_need.h module_let_go), set by the host while
    // the loading screen covers a zone change: the sun's atlas where the zone has neither a sun nor water, the copy of
    // the opaque colour (the water's) where it has no water. The module lets each go once, waiting for the GPU, unless
    // the frame still uses it, and makes it again when a frame needs it; 0 keeps both, as before.
    std::uint32_t let_go = 0;
    // While the loading screen covers a zone change, what later frames of the zone may draw that this one need not
    // (kWarm*, render/sun_shadow_need.h module_warm), so the module makes it now rather than in a frame of play: the
    // reflection's targets and pipelines where the zone has water to mirror; the sun's atlas (`warm_shadow_size` a
    // side, 2 x 2 tiles as shadow_size) and its casters' pipelines where the zone needs it; the lamps' shadow
    // pipelines; the zone light pass's target and pipelines. Each is made once and kept, as a frame that drew it
    // would. 0: nothing made ahead.
    std::uint32_t warm = 0, warm_shadow_size = 0;
    // Optional post passes. A backend without temporal support must ignore
    // jitter as well, so the draw list itself always remains unjittered.
    std::uint32_t smaa = 0; // 0 off, 1 low .. 4 ultra
    std::uint32_t temporal = 0, reset_history = 0, dither = 0;
    float render_scale = 1.0f, sharpness = 0.0f;
    float jitter[2]{}; // Scene pixels, positive right and down.
    float reprojection[16]{}; // Current clip to previous clip, column major.
    CloudParams clouds{};
    const float* skyline = nullptr; // Optional atmosphere horizon data borrowed until submit returns.
    PostParams post{};
    const ZoneFog* zone_fog = nullptr; // optional, borrowed until submit returns
};

inline constexpr std::uint32_t kLetGoSunAtlas = 1, kLetGoWaterCopy = 2;
inline constexpr std::uint32_t kWarmReflection = 1, kWarmSunAtlas = 2, kWarmLampShadows = 4, kWarmZoneLight = 8;

// The rings on the ground under the target, the raid's assist targets and the isometric markers
// (render/target_ring.h), drawn by the module with target_ring.vert and target_ring.frag. Like the Vulkan
// renderer's, they lie on a copy of the world's depth taken before the characters (reverse Z, sample zero, as
// rhi_reverse.frag makes it), and the live depth hides them behind characters and walls.
struct Ring {
    float feet[4];  // xyz the feet, w the radius
    float color[4]; // display colour and alpha, 0..1
    float shape[4]; // x the half width, y spin + 8 * pattern, z the facing, w the height range round the feet
    float cues[4];  // x the pulse, y the sweep, z the x-ray, w the glow
};
struct Rings {
    static constexpr std::uint32_t kMax = 8;
    float view_proj[16]{}; // as the scene draws' transform, unjittered
    float camera[4]{};     // xyz the eye
    float forward[4]{};    // xyz the eye's forward
    float haze[4]{};       // SceneLighting::haze; z 0: none
    float near_plane = 1.0f, far_plane = 1000.0f;
    // Indices into Frame::draws: the world's depth is copied before draw `world_end` (the first character's), and
    // the rings are drawn before draw `draw_at` (after the opaque characters, before what is blended). Either may be
    // Frame::count (after the last); the module draws them before water and before the first Overlay in any case.
    std::uint32_t world_end = 0, draw_at = 0;
    std::uint32_t count = 0;
    Ring rings[kMax]{};
};
static_assert(sizeof(Ring) == 64 && std::is_trivially_copyable_v<Rings>);

// The flora and the lawn (render/flora_selection.h), drawn by the module with flora.vert / flora.frag and lawn.vert /
// lawn.frag, as the Vulkan renderer draws them (render/flora_renderer.h): opaque, writing depth, after the opaque
// characters and the rings at the same place. The host chooses the plants (render::FloraSelection); the module draws.
struct FloraDraw {
    std::uint32_t lawn = 0;     // 0: the pictured plants (flora.vert); 1: a lawn step (lawn.vert)
    std::uint32_t vertices = 0; // each instance's
    std::uint32_t first = 0, count = 0; // instances
    float lod[4]{};             // the push block's lod for a lawn level (render::FloraPush)
    std::uint32_t indexed = 0;  // 1: `vertices` counts Flora::corners, drawn from the first
    float wide = 0.0f;          // a lawn draw's widest blade over its square's side (Flora::hide_covered)
    std::uint32_t number = 0;   // the host's own, given back in FloraCounts
};
struct FloraCounts;
struct Flora {
    static constexpr std::uint32_t kMaxTextures = 64, kMaxDraws = 10, kPlantBytes = 40;
    const void* lighting = nullptr; // render::SceneLighting (shaders/lighting.glsl's std430 layout)
    std::uint32_t lighting_bytes = 0;
    const void* frame = nullptr;    // render::FloraFrame; with `coverage`, the module puts its scene's sample count
    std::uint32_t frame_bytes = 0;  // in its params.y (bytes 20..23), for the cutout's coverage
    std::uint32_t coverage = 0;
    const void* plants = nullptr;   // render::FloraPlant, kPlantBytes each
    std::uint32_t plant_count = 0;
    float push[32]{};               // render::FloraPush; its lod is each draw's
    Texture textures[kMaxTextures]{}; // the pictures by slot (flora.frag's), slot 0 white
    std::uint32_t texture_count = 0;
    FloraDraw draws[kMaxDraws]{};
    std::uint32_t draw_count = 0;
    const std::uint16_t* corners = nullptr; // render::lawn_tuft_corners, for the indexed draws
    std::uint32_t corner_count = 0;
    // An index into Frame::draws: drawn before it (and after the rings at the same place); Frame::count after the last.
    std::uint32_t draw_at = 0;
    // 1: the lawn's squares that the scene's depth already hides are left out (render/lawn_cull.h). A module that cannot
    // draws them all.
    std::uint32_t hide_covered = 0;
    FloraCounts* counts = nullptr; // optional (FloraCounts), written by the module
};
static_assert(std::is_trivially_copyable_v<Flora>);
// What hide_covered left of each lawn draw, in the last frame read back (a few behind): the performance window. `count` 0
// where that frame tested none.
struct FloraCounts {
    struct Draw {
        std::uint32_t number = 0, vertices = 0, asked = 0, kept = 0; // FloraDraw's; the squares given, and drawn
    };
    std::uint32_t count = 0;
    Draw draws[Flora::kMaxDraws]{};
};

// The characters (render/actor_parts.h, render/portable_actors.h), skinned on the GPU and drawn by the module with the
// Vulkan renderer's actor shaders (actor.vert / actor.frag, actor_shadow.*, actor_mirror.*), as its ActorRenderer draws
// them: each part one draw with its push block, of a view's record. The host poses the bones and picks the parts and
// their order; the module draws. Everything is borrowed until submit returns.
struct ActorPart {
    Buffer vertices;            // BufferKind::Raw: render::ActorVertex, Actors::kVertexBytes each
    Buffer indices;             // BufferKind::Index
    std::uint32_t first_index = 0, index_count = 0;
    std::uint32_t push[8]{};    // render::ActorPush (actor_view.glsl's push block)
    std::uint32_t view = 0;     // its record in Actors::views
    // The pipeline: 0 opaque (depth written), 1 blended, 2 additive. The shadow and mirror ranges draw theirs.
    std::uint32_t pass = 0;
    std::uint32_t two_sided = 0; // the scene's: no culling; else the back faces culled
    std::uint32_t front_ccw = 0; // the front faces wound counter-clockwise (an EQG model's), else clockwise
};
struct ActorRange {
    std::uint32_t first = 0, count = 0; // into Actors::parts
};
// A sun cascade's casters, drawn with its view into the shadow atlas within its scissor (top-left atlas pixels), as the
// host draws the zone's casters there (Effects::shadow_size).
struct ActorCascade {
    ActorRange parts;
    std::uint32_t x = 0, y = 0, width = 0, height = 0;
};
// A face of a lamp's live cube (Effects::lamp_size): the characters in the light's reach on its side, drawn over what
// it holds with actor_point_shadow.vert / .frag (each part's view record the light's: its position and radius in
// fog_color, kPointShadowFaceScale in camera_pos.x; its push's tint the face, material.y the near distance).
struct ActorLampFace {
    ActorRange parts;
    std::uint32_t cube = 0, face = 0;
};
struct Actors {
    static constexpr std::uint32_t kVertexBytes = 68, kViewBytes = 112, kBoneBytes = 64;
    static constexpr std::uint32_t kMaxViews = 128, kMaxTextures = 4096, kMaxCascades = 4, kMaxBones = 65536;
    static constexpr std::uint32_t kMaxLampFaces = 6 * 16;
    const void* bones = nullptr;     // the frame's bone matrices (render::ActorPalette), kBoneBytes each
    std::uint32_t bone_bytes = 0;
    const void* lighting = nullptr;  // render::SceneLighting and the frame's surface table (render::ActorSurfaceTable)
    std::uint32_t lighting_bytes = 0;
    // Character Lamp Light's records (render/actor_lamps.h, kActorLampBufferBytes at most); null: none, the exact
    // pipelines (every lamp at every pixel).
    const void* lamps = nullptr;
    std::uint32_t lamp_bytes = 0;
    // The zone's light grid (render/light_grid.h, shaders/light_grid.glsl): its lights, cells and light numbers as
    // BufferKind::Raw, and this frame's shadow entry of each light (int32, -1 none) and lamp constants
    // (render::actor_lamp_constants). grid[0] 0: no grid (the shader then reads no lamps).
    Buffer grid[3]{};
    const void* lamp_shadows = nullptr;
    std::uint32_t lamp_shadow_bytes = 0;
    const void* lamp_constants = nullptr;
    std::uint32_t lamp_constant_bytes = 0;
    const void* views = nullptr;     // render::ActorView, kViewBytes each
    std::uint32_t view_count = 0;
    const Texture* textures = nullptr; // by slot (actor.frag's images); slot 0 drawn for a missing texture
    std::uint32_t texture_count = 0;
    const ActorPart* parts = nullptr;
    std::uint32_t part_count = 0;
    // The scene's parts: the opaque ones before Frame::draws[opaque_at], the blended and additive ones in their order
    // before draws[translucent_at] (Frame::count: after the last; the module draws them before water and the first
    // Overlay in any case). At one index: the rings' depth copy, the opaque parts, the rings, the flora, then the rest.
    ActorRange opaque, translucent;
    std::uint32_t opaque_at = 0, translucent_at = 0;
    // The sun's shadow (with Effects::shadow_size) and the reflection (with Frame::effects: drawn when any of the
    // world, the zone or the characters reflects), drawn with the shadow and mirror pipelines.
    ActorCascade cascades[kMaxCascades]{};
    std::uint32_t cascade_count = 0;
    ActorRange mirror;
    // The lamps' live cubes (with Effects::lamp_cubes).
    ActorLampFace lamp_faces[kMaxLampFaces]{};
    std::uint32_t lamp_face_count = 0;
};
static_assert(sizeof(ActorPart) == 72 && std::is_trivially_copyable_v<Actors>);

// The zone, drawn with the Vulkan renderer's zone shaders (shaders/zone.vert, zone.frag; zone_shadow.*, zone_mirror.*)
// by a module with kDrawsZone: its geometry as the host built it (render/zone_build.h) and the frame's runs as the
// host planned them (render/zone_draw_plan.h). A run is one indexed, instanced draw call.
struct ZoneRun {
    std::uint32_t first_index = 0, index_count = 0, first_instance = 0, instance_count = 1;
    // The push block: render::ZonePush (zone.frag's) for a scene run, render::zone_shadow_push's for a cascade's, the
    // mirror's (its view, plane and slot, daylight) for the reflection's.
    std::uint32_t push[32]{};
    std::uint32_t pass = 0; // the scene's pipeline: 0 opaque (depth written), 1 blended, 2 additive, or kZonePass*
    std::uint32_t two_sided = 0; // no culling; else the back faces culled
    std::uint32_t front_ccw = 0; // the front faces wound counter-clockwise (the EQG meshes'), else clockwise
    // A blended or additive layer of the ground over its own opaque base (render::zone_blended_ground): it keeps the
    // scene's alpha, the share of the pixel the AO may darken, which the base wrote.
    std::uint32_t ground_overlay = 0;
};
struct ZoneRange {
    std::uint32_t first = 0, count = 0; // into Zone::runs
};
// The depth pre-pass's runs (Zone::depth: zone_depth.frag, no colour; with no pixel shader where it would keep every
// pixel), and an opaque run over it (zone.frag testing depth equal, writing none). The zone's light pass
// (render/zone_light_pass.h, Zone::light): a light run (zone_light.frag, zone.frag's kLightOnly: its light without
// the sun's direct term into the light target, testing depth equal, at the coarse rate), and an opaque run over the
// pre-pass that reads it (zone.frag's kLightFetched, as kZonePassEqual otherwise). A module that drew no light pass
// this frame draws a kZonePassFetched run as kZonePassEqual.
inline constexpr std::uint32_t kZonePassDepth = 3, kZonePassDepthSolid = 4, kZonePassEqual = 5, kZonePassLight = 6,
                               kZonePassFetched = 7, kZonePasses = 8;
// A sun cascade's casters (zone_shadow.vert reads the cascade's matrix from the scene block, push tex2.w its number),
// drawn into the shadow atlas within its scissor (top-left atlas pixels), as Actors::cascades.
struct ZoneCascade {
    ZoneRange runs;
    std::uint32_t x = 0, y = 0, width = 0, height = 0;
};
// A face of a zone light's shadow cube (Effects::lamp_size, render/point_shadows.h): its runs (zone_point_shadow.vert
// / .frag, each run's push render::zone_point_shadow_push's: the face, the light and its radius) drawn into layer
// 6 * cube + face of the lamp map, cleared to 1 first with `clear` (a cached cube's), else over what it holds (a live
// cube's: an animated object's moving parts, Effects::lamp_size's order).
struct ZoneLampFace {
    ZoneRange runs;
    std::uint32_t cube = 0, face = 0;
    std::uint32_t clear = 1;
};
struct Zone {
    static constexpr std::uint32_t kVertexBytes = 60, kInstanceBytes = 112; // render::ZoneGpuVertex, ZoneGpuInstance
    static constexpr std::uint32_t kMaxTextures = 4096, kMaxCascades = 4, kMaxSceneBytes = 65536;
    static constexpr std::uint32_t kMaxLampFaces = 6 * 16;
    Buffer vertices;  // BufferKind::Raw, kVertexBytes each
    Buffer instances; // BufferKind::Raw, kInstanceBytes each: the identity first, then the instanced placements
    Buffer indices;   // BufferKind::Index
    // zone.vert / zone.frag's Scene block (std140: view_proj, fog colour, fog, camera, render::SceneLighting), a
    // multiple of 16 bytes.
    const void* scene = nullptr;
    std::uint32_t scene_bytes = 0;
    // The cascades' runs' Scene block, as `scene` but for the casters' matrices (shadow_view_proj each cascade's moved
    // into its quarter of the atlas, as the host's casters are drawn there; `scene` holds the atlas's lookups). Null
    // with no cascades.
    const void* caster_scene = nullptr;
    std::uint32_t caster_scene_bytes = 0;
    // The animated objects' motion rows (shaders/zone_motion.glsl: each motion's 3 x 4 rows now, then a frame ago);
    // null: none move.
    const void* motions = nullptr;
    std::uint32_t motion_bytes = 0;
    // The zone's light grid, as Actors::grid with its lamp shadows and constants.
    Buffer grid[3]{};
    const void* lamp_shadows = nullptr;
    std::uint32_t lamp_shadow_bytes = 0;
    const void* lamp_constants = nullptr;
    std::uint32_t lamp_constant_bytes = 0;
    // The ground's detail layers (render/ground_layers.h: render::GroundLayer, kGroundLayerBytes each, entry 0 none),
    // which the modern lighting's ground reads itself (zone.frag kGroundLayers, set in a run's push) as BufferKind::Raw;
    // 0: none (no run sets the flag).
    static constexpr std::uint32_t kGroundLayerBytes = 32;
    Buffer ground_layers;
    const Texture* textures = nullptr; // by slot (zone.frag's images), slot 0 white
    std::uint32_t texture_count = 0;
    const ZoneRun* runs = nullptr;
    std::uint32_t run_count = 0;
    // The scene's runs: the opaque ones before Frame::draws[opaque_at] (before the characters at the same index), the
    // translucent ones (the water first, then the blended and additive draws) before draws[translucent_at]. With
    // `water_copies` the water reads the copies of the opaque scene (zone.frag kWaterCopies, set in its push), which
    // the module makes before the translucent runs.
    ZoneRange opaque, translucent;
    std::uint32_t opaque_at = 0, translucent_at = 0;
    std::uint32_t water_copies = 0;
    // The depth pre-pass (render/zone_draw_plan.h zone_in_prepass_round): its runs (kZonePassDepthSolid ones first,
    // then kZonePassDepth) where the opaque runs would go, before draws[opaque_at]; the opaque runs it covers are
    // kZonePassEqual. With `colour_after_opaque` the opaque runs go after the characters' opaque parts instead (their
    // equal test fails where something nearer covers them), else at opaque_at after the depth.
    ZoneRange depth;
    std::uint32_t colour_after_opaque = 0;
    // The zone's light pass (kZonePassLight runs), by a device with kShadesCoarse, over the pre-pass with one sample:
    // drawn after the depth, right before the opaque runs, each fragment light_width x light_height pixels (1 or 2
    // each; 0 with no light runs). The opaque runs it lit are kZonePassFetched.
    ZoneRange light;
    std::uint32_t light_width = 0, light_height = 0;
    // The sun's shadow (with Effects::shadow_size) and the reflection (with Frame::effects).
    ZoneCascade cascades[kMaxCascades]{};
    std::uint32_t cascade_count = 0;
    ZoneRange mirror;
    // The slot zone.frag reads the reflection from (SceneLighting special_ambient.w): with mirror runs the module puts
    // the reflection it drew there in place of textures[mirror_slot]. 0: none.
    std::uint32_t mirror_slot = 0;
    // The zone lights' shadow cubes drawn this frame (with Effects::lamp_cubes), before the scene: the faces' runs
    // in Zone::runs.
    ZoneLampFace lamp_faces[kMaxLampFaces]{};
    std::uint32_t lamp_face_count = 0;
};
static_assert(sizeof(ZoneRun) == 160 && std::is_trivially_copyable_v<Zone>);

// The world's objects (doors, ground objects), drawn with the Vulkan renderer's object shaders (shaders/object.vert,
// object.frag; object_shadow.*, object_mirror.vert with dynamic_mirror.frag) by a module with kDrawsObjects: each
// model's geometry as the host built it (render/object_build.h) and the frame's parts as the host planned them
// (render/object_plan.h). A part is one indexed draw of one placed model.
struct ObjectPart {
    Buffer vertices; // BufferKind::Raw: render::ObjectVertex, Objects::kVertexBytes each
    Buffer indices;  // BufferKind::Index
    std::uint32_t first_index = 0, index_count = 0;
    // The push block (render::ObjectPush): object.frag's for a scene part, its instance a matrix in Objects::matrices;
    // a cascade's caster's (render::object_layer_push, its view_proj the cascade's moved into its quarter of the
    // atlas); the reflection's (its view, sky colour and the water's height).
    std::uint32_t push[32]{};
    std::uint32_t pass = 0;      // the scene's pipeline: 0 opaque (depth written), 1 blended, 2 additive
    std::uint32_t two_sided = 0; // no culling; else the back faces culled
    std::uint32_t front_ccw = 0; // the front faces wound counter-clockwise (the EQG meshes'), else clockwise
    std::uint32_t reserved = 0;
};
struct ObjectRange {
    std::uint32_t first = 0, count = 0; // into Objects::parts
};
// A sun cascade's casters, drawn into the shadow atlas within its scissor (top-left atlas pixels), as
// Actors::cascades.
struct ObjectCascade {
    ObjectRange parts;
    std::uint32_t x = 0, y = 0, width = 0, height = 0;
};
// A face of a lamp's live cube (Effects::lamp_size): the doors and objects in the light's reach on its side, drawn over
// what it holds with object_point_shadow.vert / .frag (each part's push: the light and its radius in fog_color,
// kPointShadowFaceScale, kPointShadowNear and the face in camera_pos, its alpha test in fog.z).
struct ObjectLampFace {
    ObjectRange parts;
    std::uint32_t cube = 0, face = 0;
};
struct Objects {
    static constexpr std::uint32_t kVertexBytes = 36, kMatrixBytes = 64;
    static constexpr std::uint32_t kMaxInstances = 8192, kMaxTextures = 4096, kMaxCascades = 4;
    static constexpr std::uint32_t kMaxLampFaces = 6 * 16;
    // ObjectPush's words: the slot of the texture (its low half; the native normal map's the high), the instance and
    // a texture pack's maps (normal map's slot low, roughness map's high).
    static constexpr std::uint32_t kPushTexture = 28, kPushInstance = 29, kPushMaps = 30;
    const void* matrices = nullptr; // the placed models' matrices (object.vert's models[]), kMatrixBytes each
    std::uint32_t matrix_bytes = 0;
    const void* lighting = nullptr; // render::SceneLighting (object.frag's), a multiple of 16 bytes
    std::uint32_t lighting_bytes = 0;
    // The zone's light grid, as Actors::grid with its lamp shadows and constants.
    Buffer grid[3]{};
    const void* lamp_shadows = nullptr;
    std::uint32_t lamp_shadow_bytes = 0;
    const void* lamp_constants = nullptr;
    std::uint32_t lamp_constant_bytes = 0;
    const Texture* textures = nullptr; // by slot (object.frag's images), slot 0 white
    std::uint32_t texture_count = 0;
    const ObjectPart* parts = nullptr;
    std::uint32_t part_count = 0;
    // The scene's parts, in the Vulkan renderer's order: the opaque ones before Frame::draws[opaque_at] (after the
    // zone's opaque runs and before the characters' opaque parts at the same index), the blended (back to front) and
    // additive ones before draws[translucent_at] (before the characters' translucent parts and the zone's
    // translucent runs at the same index).
    ObjectRange opaque, translucent;
    std::uint32_t opaque_at = 0, translucent_at = 0;
    // The sun's shadow (with Effects::shadow_size) and the reflection (with Frame::effects), drawn with the shadow and
    // mirror pipelines.
    ObjectCascade cascades[kMaxCascades]{};
    std::uint32_t cascade_count = 0;
    ObjectRange mirror;
    // The lamps' live cubes (with Effects::lamp_cubes).
    ObjectLampFace lamp_faces[kMaxLampFaces]{};
    std::uint32_t lamp_face_count = 0;
};
static_assert(sizeof(ObjectPart) == 168 && std::is_trivially_copyable_v<Objects>);

// The particles (render/particle_build.h), drawn by a module with kDrawsParticles with the Vulkan renderer's particle
// shaders (particle.vert, particle.frag) as its ParticleRenderer draws them: each of the host's particle layers one
// stream, its runs each one draw. The modern stream is one run (premultiplied, sorted back to front, soft against a
// reverse-Z copy of the opaque scene's depth); the classic quads run by emitter, blended or additive. Everything is
// borrowed until submit returns.
struct ParticleRun {
    std::uint32_t first = 0, count = 0; // vertices, six a quad
    std::uint32_t pass = 0;             // 0 the modern stream, 1 classic blended, 2 classic additive
};
struct ParticleStream {
    std::uint32_t first_run = 0, run_count = 0; // into Particles::runs
    // An index into Frame::draws: drawn before it (after what the other passes draw there); Frame::count after the last.
    std::uint32_t draw_at = 0;
    float push[24]{}; // render::ParticlePush: the view, the screen's depth terms, the switches
};
struct Particles {
    static constexpr std::uint32_t kVertexBytes = 72; // render::ParticleVertex
    static constexpr std::uint32_t kMaxStreams = 8, kMaxTextures = 4096, kMaxVertices = 8 * 6 * 20000;
    // Where a buffer of the vertices starts (grown_vertices).
    static constexpr std::uint32_t kFirstVertices = 6 * 1024;
    const void* vertices = nullptr; // every stream's, kVertexBytes each; a vertex's texture (bytes 36..39) names a slot
    std::uint32_t vertex_count = 0; // of `textures` in its low 28 bits
    const ParticleRun* runs = nullptr;
    std::uint32_t run_count = 0;
    const Texture* textures = nullptr; // by slot, each layer's at its own base (ParticleStreamScene::texture_base)
    std::uint32_t texture_count = 0;
    ParticleStream streams[kMaxStreams]{};
    std::uint32_t stream_count = 0;
};
static_assert(std::is_trivially_copyable_v<Particles>);
// What a buffer of `capacity` particle vertices grows to for `needed`: itself when it is enough, else doubled from
// Particles::kFirstVertices on, at most `most`. Both renderers' particle buffers grow so: Vulkan's for a stream
// (render/particle_build.h grown_particle_vertices), and the host's and a module's for a frame's streams, up to
// Particles::kMaxVertices.
constexpr std::uint32_t grown_vertices(std::uint32_t capacity, std::uint32_t needed, std::uint32_t most) {
    if (capacity >= needed) return capacity;
    std::uint32_t grown = capacity > Particles::kFirstVertices ? capacity : Particles::kFirstVertices;
    while (grown < needed && grown < most) grown = grown * 2 < most ? grown * 2 : most;
    return grown;
}

// The HUD kept as an image between its repaints, by a module with kCachesHud (as the Vulkan renderer's VkContext
// hud cache; app/hud_refresh.h decides when it repaints). Repaint: Frame::draws[first, first + count), overlays all,
// are drawn into the module's own image (cleared to nothing) instead of the window, and the image laid over the window
// at their place (premultiplied, hud_cache.frag); the overlays before `first` (the world's live overlays) are drawn
// under it, those after (the live foreground) over it. Reuse: no HUD draws (count 0); the image as last painted laid
// over at `first`. Direct: none of this, every overlay drawn as it is.
inline constexpr std::uint32_t kHudDirect = 0, kHudRepaint = 1, kHudReuse = 2;
struct Hud {
    std::uint32_t mode = kHudDirect;
    std::uint32_t first = 0, count = 0;
};

// Optional, for debugging (/debug_framedump): what the module can show of how it drew one frame, given back on submit's
// thread before submit returns (the module waits for the GPU for it). `line` one line of its log, without a newline;
// `image` a single-channel float image the module read back (a depth buffer, a copy of one), `height` rows of `pitch`
// floats, `width` of them used. A module that dumps nothing ignores it.
struct FrameDump {
    void* context = nullptr;
    void (*line)(void* context, const char* text, std::uint64_t size) = nullptr;
    void (*image)(void* context, const char* name, std::uint32_t width, std::uint32_t height, const float* rows,
                  std::uint32_t pitch) = nullptr;
};

// Optional (the performance window open): the module times this frame's passes on the GPU and fills this, before
// submit returns, with those of the last frame the GPU finished that was timed: each pass the GPU time since the one
// before it, in the order drawn (the first holds the frame's start and uploads), named as the Vulkan renderer's
// gpu_mark sections where the work is the same. `serial` changes with each frame read back; `count` 0 until one is.
// `cpu_ms`: the submitting thread's time recording each pass for that frame, between the same marks (the first from
// the recording's start, the last to the lists' execution): where "module record" (kTimingRecord) goes.
struct GpuPasses {
    static constexpr std::uint32_t kMax = 64, kNameBytes = 48; // a frame with every pass takes about 40
    std::uint64_t serial = 0;
    std::uint32_t count = 0;
    char names[kMax][kNameBytes]{}; // each ends with a zero
    float ms[kMax]{};
    float cpu_ms[kMax]{};
};

// Optional (with GpuPasses): the parts of this submit's prepare (kTimingPrepare), each named and in milliseconds, in the
// order they ran, written by the module before submit returns: where "module prepare" goes.
struct PrepareSteps {
    static constexpr std::uint32_t kMax = 16, kNameBytes = 24;
    std::uint32_t count = 0;
    char names[kMax][kNameBytes]{}; // each ends with a zero
    float ms[kMax]{};
};

// The host's read of a lamp cache (Frame::lamp_read; render/point_shadows.h point_shadow_occluder, Vulkan's
// VkContext::read_point_shadow), by a module with kDrawsLampShadows, one at a time. `ask` 1 asks for cube `cube` of the
// lamp map, `tag` to come back with it: the module copies its six faces after this frame's drawing into the map, when
// no read is in flight and this submit gave none back (then `taken` 1). Once the GPU has finished that frame, a later
// submit gives them back before it returns: `done` 1, `done_tag`, and `texels` the six faces in order, rows of `size`
// 16-bit unorm depths, valid until the next submit. The module clears the outputs at each submit.
struct LampRead {
    std::uint32_t ask = 0, cube = 0;
    std::uint64_t tag = 0;
    std::uint32_t taken = 0, done = 0;
    std::uint64_t done_tag = 0;
    std::uint32_t size = 0;
    const std::uint16_t* texels = nullptr;
};

struct Frame {
    std::uint32_t width = 0, height = 0;
    float clear[4]{0, 0, 0, 1};
    const Draw* draws = nullptr;
    std::uint32_t count = 0;
    // Optional synchronous screenshot, top-down RGBA8. Caller supplies width*height*4 bytes.
    std::uint8_t* capture = nullptr;
    const Effects* effects = nullptr; // null selects direct UNORM rendering
    std::uint32_t msaa = 1; // Requested scene samples. Backends may reduce to a supported count.
    const Rings* rings = nullptr; // optional, borrowed until submit returns; count 0 draws none
    const Flora* flora = nullptr; // optional, its buffers borrowed until submit returns; draw_count 0 draws none
    const Actors* actors = nullptr; // optional, borrowed until submit returns; part_count 0 draws none
    const Zone* zone = nullptr;     // optional, borrowed until submit returns; run_count 0 draws none
    const Objects* objects = nullptr; // optional, borrowed until submit returns; part_count 0 draws none
    const Particles* particles = nullptr; // optional, borrowed until submit returns; stream_count 0 draws none
    // Optional: the host's worker threads, for recording on several threads at once. parallel(parallel_context, count,
    // job, data) calls job(data, i) for every i below count, on the workers and the calling thread, and returns when
    // all have returned; a job must not throw. parallel_lanes: how many run at once (1: record on one thread).
    void (*parallel)(void* context, std::uint32_t count, void (*job)(void* data, std::uint32_t index),
                     void* data) = nullptr;
    void* parallel_context = nullptr;
    std::uint32_t parallel_lanes = 1;
    // Optional, kTimings floats: where submit spent the frame's time, in milliseconds (the host's performance window).
    float* timings = nullptr;
    Hud hud{}; // with kCachesHud
    const FrameDump* dump = nullptr; // optional (FrameDump), for one frame
    GpuPasses* gpu_passes = nullptr; // optional (GpuPasses), written by the module
    std::uint32_t skip = 0;          // kSkip* (/debug_gpu_skip): passes left out, to compare power; 0 for players
    LampRead* lamp_read = nullptr;   // optional (LampRead), written by the module
    PrepareSteps* prepare_steps = nullptr; // optional (PrepareSteps), written by the module
};
// Frame::skip's passes (temporary, for finding what costs the GPU's power): the characters in the scene, in the sun's
// shadows and in the reflection; the sky's atmosphere and its clouds' march; the zone's, objects', flora's and
// particles' scene passes; every sun shadow caster; the whole reflection. A module draws the rest as it would.
inline constexpr std::uint32_t kSkipActors = 1, kSkipActorShadows = 2, kSkipActorMirror = 4, kSkipSky = 8,
                               kSkipClouds = 16, kSkipZone = 32, kSkipObjects = 64, kSkipFlora = 128,
                               kSkipParticles = 256, kSkipShadows = 512, kSkipReflection = 1024;
// Frame::timings' entries: waiting for the GPU to finish the frame whose resources this one reuses; preparing (the
// targets, the passes' buffers, views and pipelines); recording the commands; executing and presenting; the GPU's time
// for the last frame it finished (0: not timed); the display refreshes each frame shown lately stayed on screen (1:
// a new frame every refresh, 2: each shown for two; 0: not known); the time since the last present returned (0 for
// the first): what a frame-rate overlay times.
inline constexpr std::uint32_t kTimingWait = 0, kTimingPrepare = 1, kTimingRecord = 2, kTimingPresent = 3,
                               kTimingGpu = 4, kTimingRefreshes = 5, kTimingInterval = 6, kTimings = 7;

// What a device holds (Device::memory), filled by the module. `heaps`: the process's use of the card's memory and of
// the system memory the card reads, and how much it may use, as the driver reports them (`from_driver` 1; 0: the
// module's own count, `budget` 0 where it knows none); `allocated` and `allocations` what the module's own heaps and
// resources hold in it (0 where it does not count them). `items`: named parts of what it holds, in bytes, as the
// module names them ("sun shadow atlas", "texture heaps reserved"), each name ending with a zero.
struct Memory {
    static constexpr std::uint32_t kMaxHeaps = 2, kMaxItems = 24, kNameBytes = 40;
    struct Heap {
        std::uint32_t device_local = 0; // 1: on the card
        std::uint32_t allocations = 0;
        std::uint64_t usage = 0, budget = 0, allocated = 0;
    };
    std::uint32_t from_driver = 0;
    std::uint32_t heap_count = 0, item_count = 0;
    Heap heaps[kMaxHeaps]{};
    char names[kMaxItems][kNameBytes]{};
    std::uint64_t bytes[kMaxItems]{};
};

// Uploads copy the supplied bytes before returning. A zero handle reports failure.
// On device loss set Error::status to DeviceLost so the host can replay live uploads.
// Draws use uint32 indices, bilinear repeat sampling, no culling, normal depth (less or equal).
// Opaque and Cutout (alpha threshold 0.5) write depth. Alpha and Additive test only.
// Sampled and target bytes use UNORM, without sRGB conversion. Every draw binds a texture.
// Additive contributes RGB * alpha. All blends composite alpha as src + dst * (1 - src).
// Overlay ignores depth. Alpha and Overlay use straight alpha. Release after submit is safe.
struct Device {
    void* self;
    Buffer (*buffer)(void*, BufferKind, const void*, std::uint64_t bytes, Error&);
    Texture (*texture)(void*, std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba, Error&);
    void (*release_buffer)(void*, Buffer);
    void (*release_texture)(void*, Texture);
    Status (*submit)(void*, const Frame&, Error&);
    // Optional full trilinear chain for world materials, RGBA8 level zero first.
    // Each dimension halves (floor), stopping at one. All data is borrowed.
    Texture (*mipped_texture)(void*, std::uint32_t width, std::uint32_t height,
                              const std::uint8_t* const* levels, std::uint32_t count, Error&) = nullptr;
    // Optional: an image as it is stored, `count` levels in `format` (TextureFormat), level zero first, each dimension
    // halving (floor) down to one; a block format's level zero is a multiple of four on both sides. The levels are
    // drawn as they are (their chain built by the host). Without it the host decodes a block format to RGBA8.
    Texture (*image)(void*, TextureFormat, std::uint32_t width, std::uint32_t height,
                     const std::uint8_t* const* levels, std::uint32_t count, Error&) = nullptr;
    // Optional: returns once the module can take another frame without running further ahead of the display than its
    // frame latency (a frame-latency waitable swap chain), asleep meanwhile. The host calls it before it builds the
    // frame, as Vulkan waits for its frame in flight and the swap chain's image; submit then does not block on the
    // display.
    void (*wait_frame)(void*) = nullptr;
    // What this device can do beyond what every one does (kShadesCoarse), set when it is made.
    std::uint32_t abilities = 0;
    // Optional: what the device holds now (Memory), for the host's performance window and /debug_perfdump. Any
    // time outside submit, on the thread that calls it.
    void (*memory)(void*, Memory&) = nullptr;
    // The largest sun atlas it takes (Effects::shadow_size, 2 x 2 cascades), set when it is made; 0: 4096, every
    // module's before.
    std::uint32_t shadow_atlas_max = 0;
};
// The device sets a draw's shading rate (Direct3D 12's variable-rate shading, tier 1), 2 x 1 and 2 x 2: the host may
// give it the zone's light pass (Zone::light).
inline constexpr std::uint32_t kShadesCoarse = 1;

// What the host opens the window for. It does so before the device exists.
enum class Surface : std::uint32_t { Native, OpenGL };

struct Backend {
    // The first three as in SceneApi, so that a refusal can say what it found.
    std::uint32_t version;
    const char* build; // HAILSTONE_BUILD_VERSION, compiled into the module itself
    const char* name;  // "dx12": the file is hailstone_<name>
    Device* (*create)(const DeviceOptions&, Error&);
    void (*destroy)(Device*);
    Surface surface;
    // What the module draws besides Frame::draws. Without kDrawsActors the host gives it the characters as draws,
    // skinned on the CPU (render/portable_actors.h), and never an rhi::Actors.
    std::uint32_t features = 0;
};
inline constexpr std::uint32_t kDrawsActors = 1;
// Without kDrawsZone the host gives it the zone as draws (render/portable_zone.h), and never an rhi::Zone.
inline constexpr std::uint32_t kDrawsZone = 2;
// Without kDrawsObjects the host gives it the world's objects as draws (render/portable_objects.h), and never an
// rhi::Objects.
inline constexpr std::uint32_t kDrawsObjects = 4;
// Without kDrawsParticles the host gives it the particles as draws (render/portable_particles.h), and never an
// rhi::Particles.
inline constexpr std::uint32_t kDrawsParticles = 16;
// The module keeps the HUD as an image between repaints (Frame::hud).
inline constexpr std::uint32_t kCachesHud = 32;
// The module keeps its shadow atlas between frames, so a frame may keep cascades in it (Effects::shadow_keep).
inline constexpr std::uint32_t kKeepsShadows = 8;
// The module keeps a shadow map for the zone's lights and draws the zone's casters into it (Effects::lamp_size,
// Zone::lamp_faces); the zone's, characters' and objects' shaders read it.
inline constexpr std::uint32_t kDrawsLampShadows = 64;
// The module draws a name plate's text (an Overlay draw with light[15] kPlateSurface) testing each pixel against the
// scene's depth, as the Vulkan renderer's name plates (app/nameplate_layer.h, shaders/plate_depth.frag): hidden
// wherever the scene is nearer. Without it the host decides each plate's sight itself and gives plain overlays.
inline constexpr std::uint32_t kDepthTestsPlates = 256;
// A name plate's text (with kDepthTestsPlates), in Draw::light, which [0..11] is plate_depth.frag's Plate block as
// it is: [0..3] the 3D view in the target's pixels (x, y, width, height), which the scene's depth covers; [4..5] its
// depth terms, a scene depth d (conventional, 1 far) at view depth [5] / (1 - d + [4]); [6] the plate's view depth and
// [7] how far it may lie behind a surface; [8] the alpha of its text where the scene is nearer (0: not drawn).
inline constexpr float kPlateSurface = 40.0f;
// The module's zone shaders read the ground's detail layers (Zone::ground_layers) themselves. Without it the host builds
// the layers it shows as draws and gives the module no ground_layers.
inline constexpr std::uint32_t kReadsGroundLayers = 128;
using Entry = const Backend* (*)() noexcept;
static_assert(std::is_standard_layout_v<Backend> && std::is_standard_layout_v<Device>);
static_assert(std::is_trivially_copyable_v<Frame> && std::is_trivially_copyable_v<Draw>);

} // namespace hailstone::render::rhi
