#pragma once

// The interface of a renderer module that takes the scene as one list of draws (Direct3D 12, OpenGL). The host works out the
// list (render/portable_*.h) and owns the window, paths and memory passed to a call. No STL containers, driver objects
// or exceptions cross the boundary. The module still belongs to one build (renderer_module.h).

#include <cstdint>
#include <type_traits>

namespace hailstone::render::rhi {

inline constexpr std::uint32_t kVersion = 9; // raised when a table or struct here changes shape
inline constexpr const char* kSymbol = "hailstone_draws";

enum class Status : std::uint32_t { Ok, Skip, DeviceLost, Failed };
struct Error {
    char text[508]{};
    // For failed calls returning a pointer or handle. submit reports its status directly.
    Status status = Status::Failed;
};
static_assert(sizeof(Error) == 512);
enum class BufferKind : std::uint32_t { Vertex, Index };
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
    std::int32_t extent[4];
    // AtmospherePush after its inverse matrix. Positive to_sun.w selects
    // the atmospheric sky even if volumetric clouds are switched off.
    float atmosphere[4][4];
};
static_assert(sizeof(CloudParams) == 288 && std::is_trivial_v<CloudParams>);

// The first 128 bytes match post.frag. A positive far plane (depth.w)
// supplies the full scene post pass and its reverse-Z depth coefficients.
struct PostParams {
    float exposure;
    std::uint32_t tonemap, flags, frame;
    float depth[4], grade[4], sun[4], sun_color[4], offset[4], mood[4];
    std::uint32_t zone_effects[4];
    float ao[4]; // Tangents of the half field of view, radius and intensity.
    std::uint32_t horizons;
};
static_assert(sizeof(PostParams) == 148 && std::is_trivial_v<PostParams>);

// Ordered passes over Frame::draws. Shadow and reflection are optional prefixes.
// The rest is the HDR scene up to the first Overlay, then display-space UI.
// All sampled targets have a top-left UV origin in the shared shader.
struct Effects {
    // [10..13] splits, texel sizes, view direction and biases. [52..63] are
    // three affine rows per cascade. shadow_size spans the 2x2 atlas.
    float data[64][4]{};
    std::uint32_t shadow_size = 0, shadow_count = 0, reflection_count = 0;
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
};

// The rings on the ground under the target, the raid's assist targets and the isometric markers
// (render/target_ring.h), drawn by the module with target_ring.vert and target_ring.frag. Like the Vulkan
// renderer's, they lie on a copy of the world's depth taken before the characters (reverse Z, sample zero, as
// rhi_reverse.frag makes it), and the live depth hides them behind characters and walls.
struct Ring {
    float feet[4];  // xyz the feet, w the radius
    float color[4]; // display colour and alpha, 0..1
    float shape[4]; // x the half width, y the spin, z the facing, w the height range round the feet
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
};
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
    // An index into Frame::draws: drawn before it (and after the rings at the same place); Frame::count after the last.
    std::uint32_t draw_at = 0;
};
static_assert(std::is_trivially_copyable_v<Flora>);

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
};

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
};
using Entry = const Backend* (*)() noexcept;
static_assert(std::is_standard_layout_v<Backend> && std::is_standard_layout_v<Device>);
static_assert(std::is_trivially_copyable_v<Frame> && std::is_trivially_copyable_v<Draw>);

} // namespace hailstone::render::rhi
