#include "render/rhi.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "opengl/ao_shader.h"
#include "opengl/atmosphere_frag_shader.h"
#include "opengl/atmosphere_vert_shader.h"
#include "opengl/bloom_down_shader.h"
#include "opengl/bloom_up_shader.h"
#include "opengl/cloud_noise_shader.h"
#include "opengl/clouds_shader.h"
#include "opengl/flora_frag_shader.h"
#include "opengl/flora_vert_shader.h"
#include "opengl/lawn_frag_shader.h"
#include "opengl/lawn_vert_shader.h"
#include "opengl/lighting_shader.h"
#include "opengl/post_shader.h"
#include "opengl/reverse_shader.h"
#include "opengl/ring_frag_shader.h"
#include "opengl/ring_vert_shader.h"
#include "opengl/smaa_blend_shader.h"
#include "opengl/smaa_common_shader.h"
#include "opengl/smaa_edges_shader.h"
#include "opengl/smaa_weights_shader.h"
#include "opengl/surface_shader.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/html5_webgl.h>
#endif

#include "build_info.inc" // generated: this module's own stamp
#include "platform/opengl.h"

namespace hailstone::render::opengl {
namespace {
using namespace rhi;

#if defined(__EMSCRIPTEN__)
constexpr bool kWeb = true;
constexpr GLenum kContextLost = 0x9242; // CONTEXT_LOST_WEBGL
#else
constexpr bool kWeb = false;
constexpr GLenum kContextLost = GL_CONTEXT_LOST;
#define GL_APIENTRY APIENTRY
#endif
// EXT_texture_filter_anisotropic, which every desktop driver and browser has.
constexpr GLenum kMaxAnisotropy = 0x84FE, kMaxAnisotropyLimit = 0x84FF;

// The host requests a core profile before creating the SDL window. No GL library
// is linked into the client or module, including for GL 1.x entry points.
struct Functions {
#if defined(__EMSCRIPTEN__)
#define GL_ENTRY(name) decltype(&gl##name) name = &gl##name // the browser's: part of the program
#else
#define GL_ENTRY(name) decltype(&gl##name) name = platform::OpenGLContext::procedure<decltype(&gl##name)>("gl" #name)
#endif
    GL_ENTRY(GetIntegerv);
    GL_ENTRY(GetError);
    GL_ENTRY(CreateShader);
    GL_ENTRY(ShaderSource);
    GL_ENTRY(CompileShader);
    GL_ENTRY(GetShaderiv);
    GL_ENTRY(GetShaderInfoLog);
    GL_ENTRY(DeleteShader);
    GL_ENTRY(CreateProgram);
    GL_ENTRY(AttachShader);
    GL_ENTRY(LinkProgram);
    GL_ENTRY(DeleteProgram);
    GL_ENTRY(GetProgramiv);
    GL_ENTRY(GetProgramInfoLog);
    GL_ENTRY(UseProgram);
    GL_ENTRY(GetUniformLocation);
    GL_ENTRY(Uniform1i);
    GL_ENTRY(Uniform2i);
    GL_ENTRY(Uniform4fv);
    GL_ENTRY(UniformMatrix4fv);
    GL_ENTRY(GenVertexArrays);
    GL_ENTRY(BindVertexArray);
    GL_ENTRY(EnableVertexAttribArray);
    GL_ENTRY(VertexAttribPointer);
    GL_ENTRY(GenBuffers);
    GL_ENTRY(BindBuffer);
    GL_ENTRY(BufferData);
    GL_ENTRY(DeleteBuffers);
    GL_ENTRY(ActiveTexture);
    GL_ENTRY(GenTextures);
    GL_ENTRY(BindTexture);
    GL_ENTRY(TexParameteri);
    GL_ENTRY(TexImage2D);
    GL_ENTRY(TexImage3D);
    GL_ENTRY(FramebufferTextureLayer);
    GL_ENTRY(DeleteTextures);
    GL_ENTRY(GenFramebuffers);
    GL_ENTRY(BindFramebuffer);
    GL_ENTRY(DeleteFramebuffers);
    GL_ENTRY(FramebufferTexture2D);
#if defined(__EMSCRIPTEN__)
    GL_ENTRY(DrawBuffers);
    GL_ENTRY(DrawElements);
#else
    GL_ENTRY(DrawBuffer);
    GL_ENTRY(DrawElementsBaseVertex);
#endif
    GL_ENTRY(ReadBuffer);
    GL_ENTRY(CheckFramebufferStatus);
    GL_ENTRY(GenRenderbuffers);
    GL_ENTRY(BindRenderbuffer);
    GL_ENTRY(DeleteRenderbuffers);
    GL_ENTRY(RenderbufferStorage);
    GL_ENTRY(FramebufferRenderbuffer);
    GL_ENTRY(BlitFramebuffer);
    GL_ENTRY(Viewport);
    GL_ENTRY(Scissor);
    GL_ENTRY(Enable);
    GL_ENTRY(Disable);
    GL_ENTRY(ClearColor);
    GL_ENTRY(Clear);
    GL_ENTRY(DepthMask);
    GL_ENTRY(DepthFunc);
    GL_ENTRY(BlendFuncSeparate);
    GL_ENTRY(DrawArrays);
    GL_ENTRY(DrawArraysInstanced);
    GL_ENTRY(VertexAttribDivisor);
    GL_ENTRY(VertexAttribIPointer);
    GL_ENTRY(GetUniformBlockIndex);
    GL_ENTRY(UniformBlockBinding);
    GL_ENTRY(BindBufferBase);
    GL_ENTRY(GenSamplers);
    GL_ENTRY(BindSampler);
    GL_ENTRY(SamplerParameteri);
    GL_ENTRY(ReadPixels);
#undef GL_ENTRY
};

// RHI uses clip-space depth [0, w]. OpenGL 3.3 clips against [-w, w].
// Every pass draws upside down for OpenGL, whose first row is the bottom one. So each target holds its top row first,
// as with the other renderers, and the shared shaders need no flips. render() turns the picture over at the end.
constexpr char kVertex[] = R"(#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 tint;
layout(location = 3) in vec4 normalSky;
uniform mat4 transform;
uniform mat4 light;
uniform bool modern;
out vec2 coordinates;
out vec4 colour;
out vec3 worldPosition;
out vec4 normalAndSky;
flat out float surfaceKind;

void main() {
    vec4 clip = transform * vec4(position, 1.0);
    gl_Position = vec4(clip.x, -clip.y, 2.0 * clip.z - clip.w, clip.w);
    coordinates = uv;
    worldPosition = position;
    normalAndSky = normalSky;
    surfaceKind = modern ? light[3].w : 0.0;
    if (surfaceKind == 10.0 || surfaceKind == 26.0) {
        vec4 p = vec4(position, 1.0);
        vec3 n = normalAndSky.xyz;
        worldPosition = vec3(dot(light[0], p), dot(light[1], p), dot(light[2], p));
        normalAndSky.xyz = vec3(dot(light[0].xyz, n), dot(light[1].xyz, n), dot(light[2].xyz, n));
    }
    if (surfaceKind > 0.0) {
        colour = tint;
        return;
    }
    float n = dot(normalSky.xyz, vec3(light[0].w, light[1].w, light[2].w));
    vec3 sky = light[0].rgb + light[2].rgb * max(n, 0.0) + light[3].rgb * max(-n, 0.0);
    colour = vec4(clamp(tint.rgb + light[1].rgb + normalSky.w * sky, 0.0, 1.0), tint.a);
}
)";

constexpr char kFragment[] = R"(#version 330 core
in vec2 coordinates;
in vec4 colour;
uniform sampler2D image;
uniform bool cutout;
out vec4 result;
void main() {
    result = texture(image, coordinates) * colour;
    if (cutout && result.a < 0.5) discard;
}
)";

constexpr char kShadowVertex[] = R"(#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 tint;
uniform mat4 transform;
out vec2 coordinates;
out float opacity;
void main() {
    vec4 clip = transform * vec4(position, 1.0);
    gl_Position = vec4(clip.x, -clip.y, 2.0 * clip.z - clip.w, clip.w);
    coordinates = uv;
    opacity = tint.a;
}
)";

constexpr char kShadowFragment[] = R"(#version 330 core
in vec2 coordinates;
in float opacity;
uniform sampler2D image;
uniform bool cutout;
void main() {
    if (cutout && texture(image, coordinates).a * opacity < 0.5) discard;
}
)";

#define HAILSTONE_SURFACE_FRAGMENT R"(
in vec2 coordinates;
in vec4 colour;
in vec3 worldPosition;
in vec4 normalAndSky;
flat in float surfaceKind;
uniform sampler2D image, shadowMap, mirrorMap;
uniform sampler2D cloudShade;
uniform bvec2 available;
uniform bool cutout;
uniform vec4 env[64];
uniform vec4 postSettings; // x: 1 with a cloud shade
out vec4 result;
#define HAILSTONE_CLOUD_SHADE
float readCloudShade(vec2 uv) { return textureLod(cloudShade, uv, 0.0).r; }
float readShadow(vec2 uv) { return available.x ? textureLod(shadowMap, uv, 0.0).r : 1.0; }
#define HAILSTONE_MIRROR_COVERAGE
vec4 readCoveredMirror(vec2 uv) { return available.y ? textureLod(mirrorMap, uv, 0.0) : vec4(0.0); }
vec3 readWaterAverage() { return textureLod(image, vec2(0.5), 14.0).rgb; }
#ifdef HAILSTONE_WATER_CAPTURE
// The water draws over a copy of the scene behind it (its colour and depth).
uniform sampler2D sceneMap, sceneDepth;
uniform mat4 transform;
vec3 readScene(vec2 uv) { return textureLod(sceneMap, uv, 0.0).rgb; }
float readOpaqueDepth(vec2 uv) { return textureLod(sceneDepth, uv, 0.0).r; }
vec4 waterClip(vec4 p) { return transform * p; }
#define dFdxFine dFdx
#define dFdyFine dFdy
#else
vec3 readScene(vec2 uv) { return vec3(0.0); }
#endif
)" HAILSTONE_SURFACE_SHADER R"(
void main() {
    // Open air in the mirror stays clear: the water shader supplies the reflected sky.
    if (surfaceKind == 23.0) {
        result = vec4(0.0);
        return;
    }
    vec4 sampled = texture(image, coordinates);
    if (cutout && sampled.a * colour.a < 0.5) discard;
    result = surfaceKind > 0.0 ? shadeSurface(sampled, colour, worldPosition, normalAndSky, surfaceKind)
                               : sampled * colour;
    if (surfaceKind > 16.0) result.a = 1.0;
}
)"
constexpr char kSurfaceFragment[] = "#version 330 core\n" HAILSTONE_SURFACE_FRAGMENT;
constexpr char kWaterFragment[] = "#version 330 core\n#define HAILSTONE_WATER_CAPTURE\n" HAILSTONE_SURFACE_FRAGMENT;

constexpr char kPostVertex[] = R"(#version 330 core
out vec2 coordinates;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    coordinates = p;
}
)";

constexpr char kPostFragment[] = R"(#version 330 core
in vec2 coordinates;
uniform sampler2D sceneMap, depthMap;
uniform vec4 env[64];
out vec4 result;
float readShadow(vec2 uv) { return texture(depthMap, uv).r; }
vec3 readMirror(vec2 uv) { return vec3(0.0); }
vec3 readWaterAverage() { return vec3(0.0); }
vec3 readScene(vec2 uv) { return texture(sceneMap, uv).rgb; }
)" HAILSTONE_SURFACE_SHADER R"(
void main() {
    result = vec4(finishScene(coordinates), 1.0);
}
)";

// The Vulkan renderer's own shaders for the flora, the lawn and the target ring (cmake/OpenGLShaders.cmake writes them
// for GLSL 3.30 and GLSL ES 3.00). Their clip space is the RHI's, so each vertex shader's main is called by one that
// turns it to this module's. The sky's scattering and the sun shafts are marched at each pixel, as with Direct3D 12: no
// table and no quarter-size pass here. No light shadow cubes either, so the plants look none up.
#define HAILSTONE_SHARED_SHADER                                                                                        \
    "#version 330 core\n#define HAILSTONE_OPENGL\n#define HAILSTONE_CONVENTIONAL_DEPTH\n"                              \
    "#define HAILSTONE_DISPLAY_CLASSIC\n#define HAILSTONE_SKY_MARCH_ONLY\n#define HAILSTONE_SHAFT_MARCH\n"             \
    "#define HAILSTONE_NO_LAMP_SHADOWS\n"
#define HAILSTONE_SHARED_VERTEX HAILSTONE_SHARED_SHADER                                                                \
    "vec4 unpack_unorm4x8(uint v) {\n"                                                                                 \
    "    return vec4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;\n"                                 \
    "}\n#define main shared_main\n"
// A pass over the whole target. textureGather and findMSB came after GLSL 3.30: the four texels that meet at `uv`, and
// the highest set bit.
#define HAILSTONE_SHARED_FILTER HAILSTONE_SHARED_SHADER                                                                \
    "uvec4 gather_corner(usampler2D map, vec2 uv) {\n"                                                                 \
    "    ivec2 size = textureSize(map, 0);\n"                                                                          \
    "    ivec2 high = ivec2(floor(uv * vec2(size) + 0.5)), low = max(high - 1, 0);\n"                                  \
    "    high = min(high, size - 1);\n"                                                                                \
    "    return uvec4(texelFetch(map, ivec2(low.x, high.y), 0).r, texelFetch(map, high, 0).r,\n"                       \
    "                 texelFetch(map, ivec2(high.x, low.y), 0).r, texelFetch(map, low, 0).r);\n"                       \
    "}\n"                                                                                                              \
    "int find_msb(int v) {\n    int bit = -1;\n    for (; v > 0; v >>= 1) ++bit;\n    return bit;\n}\n"
#define HAILSTONE_SHARED_VERTEX_END                                                                                    \
    "\n#undef main\nvoid main() {\n    shared_main();\n    gl_Position.y = -gl_Position.y;\n"                            \
    "    gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;\n}\n"

void report(Error& error, const char* message) {
    std::snprintf(error.text, sizeof(error.text), "OpenGL: %s", message);
}

struct Storage {
    GLuint object = 0;
    BufferKind kind{};
    std::uint64_t count = 0;
};

struct Program {
    GLuint id = 0;
    GLint transform = -1, light = -1, cutout = -1, env = -1, available = -1, settings = -1;
};

// A shared shader's program: its uniform blocks are bound to the points below.
enum Block : GLuint { PushBlock, LightingBlock, FrameBlock, SkylineBlock, CloudsBlock, kBlocks };
constexpr GLuint kFloraShadowUnit = 3; // after the image, shadow and mirror units
constexpr GLuint kSceneUnit = 3, kSceneDepthUnit = 4, kCloudShadeUnit = 5; // the surface shaders' others

// Which of a range's draws draw() draws, when there is water: it goes between the solid scene and what is blended.
enum class Pick { All, Solid, Water, Blended };

// The whole-target passes after the scene (post_passes.inc) and the targets they draw.
enum Filter : unsigned { DepthCopy, Ambient, BloomDown, BloomUp, Finish, Edges, Weights, Mix, kFilters };
enum Image : unsigned { ReverseZ, Occlusion, Bloom0, Graded = Bloom0 + 6, EdgeMap, WeightMap, kImages };

struct Target {
    GLuint fbo = 0, texture = 0, depth = 0;
    GLsizei width = 0, height = 0;
};

struct Renderer {
    // The context is private to this device. Destroying it last also releases
    // outstanding GL objects on partial initialisation or a lost device.
    platform::OpenGLContext context;
    Functions gl;
    Device device{this, upload_buffer, upload_texture, release_buffer, release_texture, submit, upload_mips};
    std::unordered_map<std::uint64_t, Storage> buffers;
    std::unordered_map<std::uint64_t, GLuint> textures;
    std::uint64_t next_id = 1;
    bool lost = false;
    static constexpr unsigned kUncheckedFrames = 600;
    unsigned unchecked = kUncheckedFrames; // frames since check_often last read the errors; the first one reads them
    GLenum (GL_APIENTRY* reset_status)() = nullptr; // null: the driver cannot tell
    Program classic, caster, surface, water, post;
    Target shadow, mirror, scene, capture;
    Pick pick = Pick::All;
    bool sky_drawn = false, skyline_drawn = false; // the atmosphere stands in for the host's sky draws
    GLuint geometry_vao = 0, fullscreen_vao = 0;
    GLint texture_limit = 0, target_limit = 0;
    GLuint framebuffer = 0, colour = 0, depth = 0;
    GLint anisotropy = 1;
    // The flora and the rings (flora_passes.inc, ring_passes.inc), made when a frame first has them.
    GLuint flora_program = 0, lawn_program = 0, ring_program = 0;
    GLuint flora_vao = 0, ring_vao = 0, plants = 0, ring_instances = 0;
    std::array<GLuint, kBlocks> blocks{};
    GLuint picture_sampler = 0, shadow_sampler = 0;
    Target ring_depth; // the world's depth before its characters: only fbo and depth
    GLenum ring_depth_format = 0;
    std::vector<std::byte> sorted_plants;
    std::array<GLuint, kFilters> filters{};
    std::uint32_t smaa_preset = 0; // the one Edges and Weights are built for
    std::array<Target, kImages> images;
    GLuint area_map = 0, search_map = 0, blank = 0, blank_counts = 0, clear_sky = 0;
    std::uint32_t frames = 0;
    // The sky (sky_passes.inc).
    GLuint atmosphere = 0, cloud_march = 0, cloud_shade = 0;
    GLuint cloud_shape = 0, cloud_detail = 0;
    Target cloud_weather, cloud_shadow;
    std::array<Target, 2> cloud_views;
    unsigned cloud_view = 0; // the last one drawn
    bool cloud_history = false;
    GLsizei width = 0, height = 0;

    explicit Renderer(const DeviceOptions& options) : context(options.sdl_window, options.vsync != 0) {
#if defined(__EMSCRIPTEN__)
        GLint major = 0;
        gl.GetIntegerv(GL_MAJOR_VERSION, &major);
        if (major < 3) throw std::runtime_error("Requires WebGL 2");
#else
        GLint major = 0, minor = 0, profile = 0;
        gl.GetIntegerv(GL_MAJOR_VERSION, &major);
        gl.GetIntegerv(GL_MINOR_VERSION, &minor);
        gl.GetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
        if (major < 3 || (major == 3 && minor < 3) || !(profile & GL_CONTEXT_CORE_PROFILE_BIT))
            throw std::runtime_error("Requires OpenGL 3.3 Core");
        if (platform::OpenGLContext::extension("GL_ARB_robustness"))
            reset_status = platform::OpenGLContext::procedure<PFNGLGETGRAPHICSRESETSTATUSARBPROC>("glGetGraphicsResetStatusARB");
        gl.Disable(GL_FRAMEBUFFER_SRGB);
#endif
        gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &texture_limit);
        gl.GetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &target_limit);
        if (platform::OpenGLContext::extension("GL_EXT_texture_filter_anisotropic")) {
            gl.GetIntegerv(kMaxAnisotropyLimit, &anisotropy);
            anisotropy = std::clamp(anisotropy, 1, 8); // the other renderers' most
        }

        classic = link(kVertex, kFragment);
        caster = link(kShadowVertex, kShadowFragment);
        surface = link(kVertex, kSurfaceFragment);
        gl.Uniform1i(gl.GetUniformLocation(surface.id, "modern"), 1);
        gl.Uniform1i(gl.GetUniformLocation(surface.id, "shadowMap"), 1);
        gl.Uniform1i(gl.GetUniformLocation(surface.id, "mirrorMap"), 2);
        gl.Uniform1i(gl.GetUniformLocation(surface.id, "cloudShade"), kCloudShadeUnit);
        post = link(kPostVertex, kPostFragment);
        gl.Uniform1i(gl.GetUniformLocation(post.id, "depthMap"), 1);

        gl.GenVertexArrays(1, &fullscreen_vao);
        gl.GenVertexArrays(1, &geometry_vao);
        gl.BindVertexArray(geometry_vao);
        for (GLuint i = 0; i < 4; ++i) gl.EnableVertexAttribArray(i);
        gl.GenFramebuffers(1, &framebuffer);
        gl.GenRenderbuffers(1, &colour);
        gl.GenRenderbuffers(1, &depth);
        gl.Disable(GL_DITHER);
        gl.DepthFunc(GL_LEQUAL);
        if (gl.GetError() != GL_NO_ERROR) throw std::runtime_error("Could not initialise OpenGL render state");
    }

    Program link(const char* vertex, const char* fragment) {
        const GLuint program = gl.CreateProgram();
        attach(program, GL_VERTEX_SHADER, vertex);
        attach(program, GL_FRAGMENT_SHADER, fragment);
        gl.LinkProgram(program);
        GLint linked = GL_FALSE;
        gl.GetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[512]{};
            gl.GetProgramInfoLog(program, sizeof(log), nullptr, log);
            throw std::runtime_error(log);
        }
        gl.UseProgram(program);
        // Image and sceneMap use the default sampler unit zero.
        return {program, gl.GetUniformLocation(program, "transform"), gl.GetUniformLocation(program, "light"),
                gl.GetUniformLocation(program, "cutout"), gl.GetUniformLocation(program, "env[0]"),
                gl.GetUniformLocation(program, "available"), gl.GetUniformLocation(program, "postSettings")};
    }

    void attach(GLuint program, GLenum stage, const char* source) {
        const auto shader = gl.CreateShader(stage);
        std::string text = source;
        if constexpr (kWeb) // the same shaders pass as GLSL ES 3.00, which wants its precisions named
            text.replace(0, text.find('\n'), "#version 300 es\nprecision highp float;\nprecision highp int;\n"
                                             "precision highp sampler2D;\nprecision highp sampler3D;\n"
                                             "precision highp usampler2D;\nprecision highp sampler2DShadow;\n"
                                             "precision highp sampler2DArray;\nprecision highp sampler2DArrayShadow;");
        source = text.c_str();
        gl.ShaderSource(shader, 1, &source, nullptr);
        gl.CompileShader(shader);
        GLint compiled = GL_FALSE;
        gl.GetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            char log[512]{};
            gl.GetShaderInfoLog(shader, sizeof(log), nullptr, log);
            throw std::runtime_error(log);
        }
        gl.AttachShader(program, shader);
        gl.DeleteShader(shader);
    }

    bool activate(Error& error) {
        error = {};
        if (!lost && context.current()) return true;
        report(error, lost ? "Context lost" : context.error());
        lost = true;
        error.status = Status::DeviceLost;
        return false;
    }

    Status check(Error& error) {
        // GL may hold several errors: one left behind would fail the next call. A lost context may answer with its own
        // error for ever, so the reading stops there.
        const GLenum first = gl.GetError();
        GLenum last = first;
        while (last != GL_NO_ERROR && last != kContextLost) last = gl.GetError();
        const GLenum reset = reset_status ? reset_status() : GL_NO_ERROR;
        lost = last == kContextLost || reset != GL_NO_ERROR;
        if (first == GL_NO_ERROR && !lost) return Status::Ok;
        if (first == GL_NO_ERROR) std::snprintf(error.text, sizeof(error.text), "OpenGL context reset 0x%04x", reset);
        else std::snprintf(error.text, sizeof(error.text), "OpenGL error 0x%04x", first);
        error.status = lost ? Status::DeviceLost : Status::Failed;
        return error.status;
    }

    // For what happens in every frame. In a browser glGetError waits until the graphics process has drawn all it was
    // given, so the program and the card would take turns. Only the loss of the context is asked each time there, which
    // costs nothing; any other error waits in GL's queue for the next frame that looks.
    Status check_often(Error& error) {
#if defined(__EMSCRIPTEN__)
        if (!emscripten_is_webgl_context_lost(emscripten_webgl_get_current_context()) && unchecked < kUncheckedFrames)
            return Status::Ok;
        unchecked = 0;
#endif
        return check(error);
    }

    static Buffer upload_buffer(void* self, BufferKind kind, const void* data, std::uint64_t bytes, Error& error) {
        auto& r = *static_cast<Renderer*>(self);
        if (!r.activate(error)) return {};
        // A frame's buffer (FrameVertex, FrameIndex) is an ordinary one here, only hinted as streamed.
        const bool frame = kind == BufferKind::FrameVertex || kind == BufferKind::FrameIndex;
        if (kind == BufferKind::FrameVertex) kind = BufferKind::Vertex;
        if (kind == BufferKind::FrameIndex) kind = BufferKind::Index;
        const auto stride = kind == BufferKind::Vertex ? sizeof(Vertex) : sizeof(std::uint32_t);
        if ((kind != BufferKind::Vertex && kind != BufferKind::Index) || !data || !bytes || bytes % stride ||
            bytes > static_cast<std::uint64_t>(std::numeric_limits<GLsizeiptr>::max())) {
            report(error, "Invalid buffer upload");
            return {};
        }
        const auto id = r.next_id++;
        try {
            auto& item = r.buffers[id];
            item.kind = kind;
            item.count = bytes / stride;
            r.gl.GenBuffers(1, &item.object);
            // WebGL keeps a buffer to the kind it was first bound as. An index binding belongs to the vertex array.
            GLenum slot = GL_ARRAY_BUFFER;
            if constexpr (kWeb) {
                if (kind == BufferKind::Index) slot = GL_ELEMENT_ARRAY_BUFFER;
            }
            if (slot == GL_ELEMENT_ARRAY_BUFFER) r.gl.BindVertexArray(0);
            r.gl.BindBuffer(slot, item.object);
            r.gl.BufferData(slot, static_cast<GLsizeiptr>(bytes), data,
                            frame ? GL_STREAM_DRAW : GL_STATIC_DRAW);
            if (r.check_often(error) == Status::Ok) return {id};
            release_buffer(self, {id});
        } catch (...) {
            report(error, "Could not allocate buffer record");
        }
        return {};
    }

    static Texture upload_texture(void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba, Error& error) {
        return upload_mips(self, w, h, &rgba, 1, error);
    }

    static Texture upload_mips(void* self, std::uint32_t w, std::uint32_t h,
                               const std::uint8_t* const* levels, std::uint32_t count, Error& error) {
        auto& r = *static_cast<Renderer*>(self);
        if (!r.activate(error)) return {};
        const auto limit = static_cast<std::uint32_t>(r.texture_limit);
        if (!levels || !count || !w || !h || w > limit || h > limit || std::uint64_t{w} * h > SIZE_MAX / 4 ||
            count > static_cast<std::uint32_t>(std::bit_width(std::max(w, h))) ||
            std::any_of(levels, levels + count, [](const auto* pixels) { return !pixels; })) {
            report(error, "Invalid texture upload");
            return {};
        }
        const auto id = r.next_id++;
        try {
            auto& texture = r.textures[id];
            r.gl.GenTextures(1, &texture);
            r.gl.BindTexture(GL_TEXTURE_2D, texture);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(count - 1));
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, count > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            // Ground seen at a slant stays sharp, as the other renderers' does.
            if (count > 1 && r.anisotropy > 1) r.gl.TexParameteri(GL_TEXTURE_2D, kMaxAnisotropy, r.anisotropy);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
            for (std::uint32_t i = 0; i < count; ++i) {
                r.gl.TexImage2D(GL_TEXTURE_2D, static_cast<GLint>(i), GL_RGBA8,
                                static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA, GL_UNSIGNED_BYTE, levels[i]);
                w = std::max(1u, w / 2);
                h = std::max(1u, h / 2);
            }
            if (r.check_often(error) == Status::Ok) return {id};
            release_texture(self, {id});
        } catch (...) {
            report(error, "Could not allocate texture record");
        }
        return {};
    }

    static void release_buffer(void* self, Buffer handle) {
        auto& r = *static_cast<Renderer*>(self);
        const auto it = r.buffers.find(handle.id);
        if (it == r.buffers.end()) return;
        if (!r.lost && r.context.current()) r.gl.DeleteBuffers(1, &it->second.object);
        r.buffers.erase(it);
    }

    static void release_texture(void* self, Texture handle) {
        auto& r = *static_cast<Renderer*>(self);
        const auto it = r.textures.find(handle.id);
        if (it == r.textures.end()) return;
        if (!r.lost && r.context.current()) r.gl.DeleteTextures(1, &it->second);
        r.textures.erase(it);
    }

    // Keep capture independent of the window system's alpha, colour format and pixel density.
    Status target(const Frame& frame, Error& error) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        const auto w = static_cast<GLsizei>(frame.width), h = static_cast<GLsizei>(frame.height);
        if (w == width && h == height) return Status::Ok;
        width = height = 0;
        const auto allocate = [&](GLuint object, GLenum format, GLenum attachment) {
            gl.BindRenderbuffer(GL_RENDERBUFFER, object);
            gl.RenderbufferStorage(GL_RENDERBUFFER, format, w, h);
            gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, attachment, GL_RENDERBUFFER, object);
        };
        allocate(colour, GL_RGBA8, GL_COLOR_ATTACHMENT0);
        allocate(depth, GL_DEPTH_COMPONENT24, GL_DEPTH_ATTACHMENT);
        const auto complete = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
        if (const auto status = check(error); status != Status::Ok) return status;
        if (complete != GL_FRAMEBUFFER_COMPLETE) {
            report(error, "Incomplete framebuffer");
            return Status::Failed;
        }
        width = w;
        height = h;
        return Status::Ok;
    }

    void release(Target& pass) {
        if (!pass.fbo) return;
        gl.DeleteFramebuffers(1, &pass.fbo);
        gl.DeleteTextures(1, &pass.texture);
        if (pass.depth) gl.DeleteTextures(1, &pass.depth);
        pass = {};
    }

    // The bound framebuffer has no colour.
    void depth_only_target() {
#if defined(__EMSCRIPTEN__)
        const GLenum none = GL_NONE;
        gl.DrawBuffers(1, &none);
#else
        gl.DrawBuffer(GL_NONE);
#endif
        gl.ReadBuffer(GL_NONE);
    }

    // The post pass reuses the shadow sampler slot for scene depth.
    Status begin_pass(Target& pass, GLsizei w, GLsizei h, bool depth_only, Error& error) {
        if (!pass.fbo) {
            gl.GenFramebuffers(1, &pass.fbo);
            gl.GenTextures(1, &pass.texture);
            if (!depth_only) gl.GenTextures(1, &pass.depth);
        }
        gl.BindFramebuffer(GL_FRAMEBUFFER, pass.fbo);
        if (pass.width != w || pass.height != h) {
            pass.width = pass.height = 0;
            gl.BindTexture(GL_TEXTURE_2D, pass.texture);
            const GLint filter = depth_only ? GL_NEAREST : GL_LINEAR;
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            gl.TexImage2D(GL_TEXTURE_2D, 0, depth_only ? GL_DEPTH_COMPONENT32F : GL_RGBA16F, w, h, 0,
                          depth_only ? GL_DEPTH_COMPONENT : GL_RGBA, GL_FLOAT, nullptr);
            gl.BindTexture(GL_TEXTURE_2D, 0);
            gl.FramebufferTexture2D(GL_FRAMEBUFFER, depth_only ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0,
                                    GL_TEXTURE_2D, pass.texture, 0);
            if (depth_only) {
                depth_only_target();
            } else {
                gl.BindTexture(GL_TEXTURE_2D, pass.depth);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
                gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, pass.depth, 0);
            }
            const auto complete = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
            if (const auto status = check(error); status != Status::Ok) return status;
            if (complete != GL_FRAMEBUFFER_COMPLETE) {
                report(error, depth_only ? "Incomplete shadow map" : "Incomplete HDR framebuffer");
                return Status::Failed;
            }
            pass.width = w;
            pass.height = h;
        }
        gl.Viewport(0, 0, w, h);
        gl.Disable(GL_SCISSOR_TEST);
        gl.DepthMask(GL_TRUE);
        gl.Clear(depth_only ? GL_DEPTH_BUFFER_BIT : GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
        return Status::Ok;
    }

    void set_blend(Blend blend, GLint cutout) {
        const bool write = blend == Blend::Opaque || blend == Blend::Cutout;
        gl.Uniform1i(cutout, blend == Blend::Cutout);
        gl.DepthMask(write ? GL_TRUE : GL_FALSE);
        if (blend == Blend::Overlay) gl.Disable(GL_DEPTH_TEST);
        else gl.Enable(GL_DEPTH_TEST);
        if (write) {
            gl.Disable(GL_BLEND);
        } else {
            gl.Enable(GL_BLEND);
            gl.BlendFuncSeparate(GL_SRC_ALPHA, blend == Blend::Additive ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA,
                                 GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }
    }

    void bind_vertices(GLuint object, std::int32_t first = 0) {
        gl.BindBuffer(GL_ARRAY_BUFFER, object);
        const auto at = [first](std::size_t field) {
            return reinterpret_cast<const void*>(static_cast<std::intptr_t>(first) * static_cast<std::intptr_t>(sizeof(Vertex)) +
                                                 static_cast<std::intptr_t>(field));
        };
        gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(0));
        gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, u)));
        gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), at(offsetof(Vertex, r)));
        gl.VertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, nx)));
    }

    bool left_out(const Draw& d) const {
        const float kind = d.light[15];
        if ((sky_drawn && kind == 7.0f) || (skyline_drawn && kind == 13.0f)) return true;
        if (pick == Pick::All) return false;
        if (kind == 3.0f) return pick != Pick::Water;
        const bool solid = d.blend == Blend::Opaque || d.blend == Blend::Cutout || kind == 7.0f || kind == 8.0f;
        return pick != (solid ? Pick::Solid : Pick::Blended);
    }

    Status draw(const Program& program, const Frame& frame, std::uint32_t begin, std::uint32_t end,
                GLsizei pass_width, GLsizei pass_height, Error& error) {
        if (begin == end) return Status::Ok;
        gl.UseProgram(program.id);
        gl.BindVertexArray(geometry_vao);
        const auto extent_x = static_cast<std::uint32_t>(pass_width), extent_y = static_cast<std::uint32_t>(pass_height);
        GLuint vertices = 0, indices = 0, texture = 0;
        std::int32_t first_vertex = 0;
        const Draw* previous = nullptr;
        bool clipped = false;
        for (std::uint32_t i = begin; i < end; ++i) {
            const Draw& d = frame.draws[i];
            if (!d.index_count || left_out(d)) continue;
            const auto vb = buffers.find(d.vertices.id), ib = buffers.find(d.indices.id);
            const auto tex = textures.find(d.texture.id);
            if (vb == buffers.end() || vb->second.kind != BufferKind::Vertex ||
                ib == buffers.end() || ib->second.kind != BufferKind::Index || tex == textures.end() ||
                std::uint64_t{d.first_index} + d.index_count > ib->second.count ||
                d.index_count > static_cast<std::uint32_t>(std::numeric_limits<GLsizei>::max()) ||
                d.blend > Blend::Overlay) {
                report(error, "Invalid draw or released resource");
                return Status::Failed;
            }
            if (d.width && d.height) {
                if (d.x >= extent_x || d.y >= extent_y) continue;
                const auto w = std::min(d.width, extent_x - d.x);
                const auto h = std::min(d.height, extent_y - d.y);
                if (!clipped) gl.Enable(GL_SCISSOR_TEST);
                clipped = true;
                gl.Scissor(static_cast<GLint>(d.x), static_cast<GLint>(d.y),
                           static_cast<GLsizei>(w), static_cast<GLsizei>(h));
            } else if (clipped) {
                gl.Disable(GL_SCISSOR_TEST);
                clipped = false;
            }
            if (!previous || d.blend != previous->blend) set_blend(d.blend, program.cutout);
            // The water composites its own background, and leaves the depth to what is blended after it.
            if (pick == Pick::Water) gl.Disable(GL_BLEND), gl.DepthMask(GL_FALSE);
            // WebGL has no base vertex: the attributes start there instead.
            const std::int32_t first = kWeb ? d.vertex_offset : 0;
            if (vertices != vb->second.object || first != first_vertex)
                bind_vertices(vertices = vb->second.object, first_vertex = first);
            if (indices != ib->second.object) gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices = ib->second.object);
            if (texture != tex->second) gl.BindTexture(GL_TEXTURE_2D, texture = tex->second);
            if (!previous || std::memcmp(previous->transform, d.transform, sizeof(d.transform)))
                gl.UniformMatrix4fv(program.transform, 1, GL_FALSE, d.transform);
            if (program.light >= 0 && (!previous || std::memcmp(previous->light, d.light, sizeof(d.light))))
                gl.UniformMatrix4fv(program.light, 1, GL_FALSE, d.light);
            const auto offset = static_cast<std::uintptr_t>(d.first_index) * sizeof(std::uint32_t);
#if defined(__EMSCRIPTEN__)
            gl.DrawElements(GL_TRIANGLES, static_cast<GLsizei>(d.index_count), GL_UNSIGNED_INT,
                            reinterpret_cast<const void*>(offset));
#else
            gl.DrawElementsBaseVertex(GL_TRIANGLES, static_cast<GLsizei>(d.index_count), GL_UNSIGNED_INT,
                                      reinterpret_cast<const void*>(offset), d.vertex_offset);
#endif
            previous = &d;
        }
        if (clipped) gl.Disable(GL_SCISSOR_TEST);
        return Status::Ok;
    }

    GLuint shared_program(const char* vertex, const char* fragment);
    void stream(GLenum slot, GLuint buffer, const void* data, std::size_t bytes);
    void prepare_flora();
    void draw_flora(const Flora& flora, GLuint shadow_depth);
    Status snapshot_ring_depth(GLuint fbo, GLenum format, Error& error);
    void draw_rings(const Rings& rings, bool modern);
    Status draw_scene(const Program& program, const Frame& frame, std::uint32_t begin, std::uint32_t end, GLuint fbo,
                      GLenum depth_format, GLuint shadow_depth, Error& error);

    // The draws from `begin` that come before the first Overlay.
    static std::uint32_t overlays(const Frame& frame, std::uint32_t begin) {
        while (begin < frame.count && frame.draws[begin].blend != Blend::Overlay) ++begin;
        return begin;
    }

    GLuint filter_program(const char* fragment, std::initializer_list<const char*> maps);
    void image(Target& target, GLsizei w, GLsizei h, GLenum format);
    void release_images();
    void run_filter(GLuint program, const Target& to, const void* push, std::size_t bytes,
                    std::initializer_list<GLuint> maps, GLenum kind = GL_TEXTURE_2D);
    void draw_clouds(const Effects& fx);
    void draw_sky(const Effects& fx);
    void finish_scene(const Frame& frame, std::uint32_t smaa);
    void bind_map(GLuint unit, GLuint texture);

    void sample_auxiliary(GLuint shadow_depth, GLuint reflection) {
        gl.ActiveTexture(GL_TEXTURE1);
        gl.BindTexture(GL_TEXTURE_2D, shadow_depth);
        gl.ActiveTexture(GL_TEXTURE2);
        gl.BindTexture(GL_TEXTURE_2D, reflection);
        gl.ActiveTexture(GL_TEXTURE0);
    }

    Status modern(const Frame& frame, const Effects& fx, Error& error) {
        const auto limit = static_cast<std::uint32_t>(texture_limit);
        if (frame.width > limit || frame.height > limit ||
            std::uint64_t{fx.shadow_count} + fx.reflection_count > frame.count ||
            (fx.shadow_count && (!fx.shadow_size || fx.shadow_size > limit))) {
            report(error, "Invalid effect pass dimensions or draw count");
            return Status::Failed;
        }
        const auto scene_start = fx.shadow_count + fx.reflection_count;
        const auto overlay_start = overlays(frame, scene_start);
        const auto* c = frame.clear;
        gl.ClearColor(c[0] * c[0], c[1] * c[1], c[2] * c[2], c[3]);
        // A texture is never bound for sampling while its pass is active. The
        // optional maps can disappear for one frame without losing storage.
        sample_auxiliary(0, 0);
        if (fx.shadow_count) {
            const auto size = static_cast<GLsizei>(fx.shadow_size);
            if (auto s = begin_pass(shadow, size, size, true, error); s != Status::Ok) return s;
            if (auto s = draw(caster, frame, 0, fx.shadow_count, size, size, error); s != Status::Ok) return s;
        }
        const auto vectors = static_cast<GLsizei>(std::size(fx.data));
        // The projection terms the water and the full post passes rebuild depth from: previews can omit them.
        const bool full_post = fx.post.depth[3] > 0.0f;
        const bool wet = fx.data[48][1] < 0.0f && std::any_of(frame.draws + scene_start, frame.draws + overlay_start,
                                                              [](const Draw& d) { return d.light[15] == 3.0f; });
        // SMAA stands in for the MSAA and TAA this module does not have.
        const bool smooth = fx.data[9][1] > 0.0f || fx.temporal;
        const std::uint32_t smaa = !full_post ? 0u : fx.smaa ? std::min(fx.smaa, 4u) : smooth ? 3u : 0u;
        if (fx.clouds.atmosphere[0][3] > 0.0f && fx.clouds.extent[0] > 0 && fx.clouds.extent[1] > 0) draw_clouds(fx);
        else cloud_history = false;
        const bool shaded = cloud_history && fx.clouds.extent[2] > 0;
        const auto begin_surface = [&](const Program& program, bool shadowed, bool mirrored) {
            gl.UseProgram(program.id);
            gl.Uniform4fv(program.env, vectors, fx.data[0]);
            const float settings[4]{shaded ? 1.0f : 0.0f, 0, 0, 0};
            gl.Uniform4fv(program.settings, 1, settings);
            gl.Uniform2i(program.available, shadowed, mirrored);
        };
        bind_map(kCloudShadeUnit, shaded ? cloud_shadow.texture : 0);
        const GLuint shadow_depth = fx.shadow_count ? shadow.texture : 0;
        begin_surface(surface, shadow_depth != 0, false);
        if (fx.reflection_count) {
            const auto w = std::max(1, width / 2), h = std::max(1, height / 2);
            if (auto s = begin_pass(mirror, w, h, false, error); s != Status::Ok) return s;
            sample_auxiliary(shadow_depth, 0);
            if (auto s = draw(surface, frame, fx.shadow_count, scene_start, w, h, error); s != Status::Ok) return s;
        }
        if (auto s = begin_pass(scene, width, height, false, error); s != Status::Ok) return s;
        if (fx.clouds.atmosphere[0][3] > 0.0f) {
            draw_sky(fx);
            sky_drawn = true;
            skyline_drawn = fx.skyline != nullptr;
        }
        const GLuint reflection = fx.reflection_count ? mirror.texture : 0;
        sample_auxiliary(shadow_depth, reflection);
        begin_surface(surface, shadow_depth != 0, reflection != 0);
        const auto scene_pass = [&](Pick part) {
            pick = part;
            return draw_scene(surface, frame, scene_start, overlay_start, scene.fbo, GL_DEPTH_COMPONENT32F, shadow_depth,
                              error);
        };
        auto drawn = scene_pass(wet ? Pick::Solid : Pick::All);
        if (drawn == Status::Ok && wet) {
            if (!water.id) {
                water = link(kVertex, kWaterFragment);
                const auto unit = [&](const char* name, GLuint n) {
                    gl.Uniform1i(gl.GetUniformLocation(water.id, name), static_cast<GLint>(n));
                };
                unit("modern", 1);
                unit("shadowMap", 1);
                unit("mirrorMap", 2);
                unit("sceneMap", kSceneUnit);
                unit("sceneDepth", kSceneDepthUnit);
                unit("cloudShade", kCloudShadeUnit);
            }
            if (auto s = begin_pass(capture, width, height, false, error); s != Status::Ok) return s;
            gl.BindFramebuffer(GL_READ_FRAMEBUFFER, scene.fbo);
            gl.BlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT,
                               GL_NEAREST);
            gl.BindFramebuffer(GL_FRAMEBUFFER, scene.fbo);
            sample_auxiliary(shadow_depth, reflection);
            bind_map(kSceneUnit, capture.texture);
            bind_map(kSceneDepthUnit, capture.depth);
            begin_surface(water, shadow_depth != 0, reflection != 0);
            pick = Pick::Water;
            drawn = draw(water, frame, scene_start, overlay_start, width, height, error);
            bind_map(kSceneUnit, 0);
            bind_map(kSceneDepthUnit, 0);
            pick = Pick::Blended;
            if (drawn == Status::Ok) drawn = draw(surface, frame, scene_start, overlay_start, width, height, error);
        }
        pick = Pick::All;
        sky_drawn = skyline_drawn = false;
        if (drawn != Status::Ok) return drawn;
        bind_map(kCloudShadeUnit, 0);
        if (full_post) {
            sample_auxiliary(0, 0);
            finish_scene(frame, smaa);
            gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            gl.Viewport(0, 0, width, height);
            return draw(classic, frame, overlay_start, frame.count, width, height, error);
        }
        sample_auxiliary(0, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl.Viewport(0, 0, width, height);
        gl.Disable(GL_DEPTH_TEST);
        gl.Disable(GL_BLEND);
        gl.DepthMask(GL_FALSE);
        gl.UseProgram(post.id);
        gl.Uniform4fv(post.env, vectors, fx.data[0]);
        sample_auxiliary(scene.depth, 0);
        gl.BindTexture(GL_TEXTURE_2D, scene.texture);
        gl.BindVertexArray(fullscreen_vao);
        gl.DrawArrays(GL_TRIANGLES, 0, 3);
        sample_auxiliary(0, 0);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        return draw(classic, frame, overlay_start, frame.count, width, height, error);
    }

    Status render(const Frame& frame, Error& error) {
        if (!activate(error)) return Status::DeviceLost;
        if (!frame.width || !frame.height) return Status::Skip;
        int window_w = 0, window_h = 0;
        if (!context.size(window_w, window_h)) {
            report(error, context.error());
            return Status::Failed;
        }
        if (window_w <= 0 || window_h <= 0) return Status::Skip;
        const auto limit = static_cast<std::uint32_t>(target_limit);
        if ((frame.count && !frame.draws) || frame.width > limit || frame.height > limit ||
            std::uint64_t{frame.width} * frame.height > SIZE_MAX / 4) {
            report(error, "Invalid frame");
            return Status::Failed;
        }
        if (const auto status = target(frame, error); status != Status::Ok) return status;
        if (frame.effects) {
            if (auto s = modern(frame, *frame.effects, error); s != Status::Ok) return s;
        } else {
            release(scene);
            release(mirror);
            release(capture);
            release_images();
            release(shadow);
            gl.Viewport(0, 0, width, height);
            gl.Disable(GL_SCISSOR_TEST);
            gl.DepthMask(GL_TRUE);
            gl.ClearColor(frame.clear[0], frame.clear[1], frame.clear[2], frame.clear[3]);
            gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            const auto overlay_start = overlays(frame, 0);
            if (auto s = draw_scene(classic, frame, 0, overlay_start, framebuffer, GL_DEPTH_COMPONENT24, 0, error);
                s != Status::Ok) return s;
            if (auto s = draw(classic, frame, overlay_start, frame.count, width, height, error); s != Status::Ok) return s;
        }
        if (frame.capture) {
            gl.ReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, frame.capture);
            if (const auto status = check(error); status != Status::Ok) return status;
        }
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        gl.BlitFramebuffer(0, 0, width, height, 0, window_h, window_w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        ++unchecked;
        if (const auto status = check_often(error); status != Status::Ok) return status;
        if (!context.present()) {
            if (const auto status = check(error); status != Status::Ok) return status;
            report(error, context.error());
            return Status::Failed;
        }
        return Status::Ok;
    }

    static Status submit(void* self, const Frame& frame, Error& error) {
        try {
            return static_cast<Renderer*>(self)->render(frame, error);
        } catch (const std::exception& e) { // a pass's shaders or targets, made when it first runs
            report(error, e.what());
        }
        return error.status = Status::Failed;
    }
};

#include "ring_passes.inc"
#include "flora_passes.inc"
#include "sky_passes.inc"
#include "post_passes.inc"

Device* create(const DeviceOptions& options, Error& error) {
    error = {};
    try {
        auto* renderer = new Renderer(options);
        return &renderer->device;
    } catch (const std::exception& e) {
        report(error, e.what());
    } catch (...) {
        report(error, "Device creation failed");
    }
    return nullptr;
}

void destroy(Device* device) {
    if (device) delete static_cast<Renderer*>(device->self);
}

constexpr Backend kBackend{kVersion, HAILSTONE_BUILD_VERSION, "opengl", create, destroy,
                           kWeb ? Surface::Native : Surface::OpenGL}; // the web's canvas is not the window's
} // namespace
} // namespace hailstone::render::opengl

extern "C"
#if defined(_WIN32)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const hailstone::render::rhi::Backend* hailstone_draws() noexcept {
    return &hailstone::render::opengl::kBackend;
}
