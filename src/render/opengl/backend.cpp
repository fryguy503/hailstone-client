#include "render/rhi.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_map>

#include "platform/renderer_module_gl.h"

namespace hailstone::render::opengl {
namespace {
using namespace rhi;

// The host requests a core profile before creating the SDL window. No GL library
// is linked into the client or module, including for GL 1.x entry points.
struct Functions {
#define GL_ENTRY(name) decltype(&gl##name) name = platform::RendererGLContext::procedure<decltype(&gl##name)>("gl" #name)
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
    GL_ENTRY(GetProgramiv);
    GL_ENTRY(GetProgramInfoLog);
    GL_ENTRY(UseProgram);
    GL_ENTRY(GetUniformLocation);
    GL_ENTRY(Uniform1i);
    GL_ENTRY(UniformMatrix4fv);
    GL_ENTRY(GenVertexArrays);
    GL_ENTRY(BindVertexArray);
    GL_ENTRY(EnableVertexAttribArray);
    GL_ENTRY(VertexAttribPointer);
    GL_ENTRY(GenBuffers);
    GL_ENTRY(BindBuffer);
    GL_ENTRY(BufferData);
    GL_ENTRY(DeleteBuffers);
    GL_ENTRY(GenTextures);
    GL_ENTRY(BindTexture);
    GL_ENTRY(TexParameteri);
    GL_ENTRY(TexImage2D);
    GL_ENTRY(DeleteTextures);
    GL_ENTRY(GenFramebuffers);
    GL_ENTRY(BindFramebuffer);
    GL_ENTRY(CheckFramebufferStatus);
    GL_ENTRY(GenRenderbuffers);
    GL_ENTRY(BindRenderbuffer);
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
    GL_ENTRY(DrawElementsBaseVertex);
    GL_ENTRY(ReadPixels);
#undef GL_ENTRY
};

// RHI uses clip-space depth [0, w]. OpenGL 3.3 clips against [-w, w].
constexpr char kVertex[] = R"(#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 tint;
layout(location = 3) in vec4 normalSky;
uniform mat4 transform;
uniform mat4 light;
out vec2 coordinates;
out vec4 colour;
void main() {
    vec4 clip = transform * vec4(position, 1.0);
    gl_Position = vec4(clip.xy, 2.0 * clip.z - clip.w, clip.w);
    coordinates = uv;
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

void report(Error& error, const char* message) {
    std::snprintf(error.text, sizeof(error.text), "OpenGL: %s", message);
}

struct Storage {
    GLuint object = 0;
    BufferKind kind{};
    std::uint64_t count = 0;
};

struct Renderer {
    // The context is private to this device. Destroying it last also releases
    // outstanding GL objects on partial initialisation or a lost device.
    platform::RendererGLContext context;
    Functions gl;
    Device device{this, upload_buffer, upload_texture, release_buffer, release_texture, submit};
    std::unordered_map<std::uint64_t, Storage> buffers;
    std::unordered_map<std::uint64_t, GLuint> textures;
    std::uint64_t next_id = 1;
    bool lost = false;
    GLint transform = -1, light = -1, cutout = -1;
    GLint texture_limit = 0, target_limit = 0;
    GLuint framebuffer = 0, colour = 0, depth = 0;
    GLsizei width = 0, height = 0;

    explicit Renderer(const DeviceOptions& options) : context(options.sdl_window, options.vsync != 0) {
        GLint major = 0, minor = 0, profile = 0;
        gl.GetIntegerv(GL_MAJOR_VERSION, &major);
        gl.GetIntegerv(GL_MINOR_VERSION, &minor);
        gl.GetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
        if (major < 3 || (major == 3 && minor < 3) || !(profile & GL_CONTEXT_CORE_PROFILE_BIT))
            throw std::runtime_error("Requires OpenGL 3.3 Core");
        gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &texture_limit);
        gl.GetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &target_limit);

        const GLuint program = gl.CreateProgram();
        attach(program, GL_VERTEX_SHADER, kVertex);
        attach(program, GL_FRAGMENT_SHADER, kFragment);
        gl.LinkProgram(program);
        GLint linked = GL_FALSE;
        gl.GetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[512]{};
            gl.GetProgramInfoLog(program, sizeof(log), nullptr, log);
            throw std::runtime_error(log);
        }
        gl.UseProgram(program);
        transform = gl.GetUniformLocation(program, "transform");
        light = gl.GetUniformLocation(program, "light");
        cutout = gl.GetUniformLocation(program, "cutout");
        gl.Uniform1i(gl.GetUniformLocation(program, "image"), 0);

        GLuint vao = 0;
        gl.GenVertexArrays(1, &vao);
        gl.BindVertexArray(vao);
        for (GLuint i = 0; i < 4; ++i) gl.EnableVertexAttribArray(i);
        gl.GenFramebuffers(1, &framebuffer);
        gl.GenRenderbuffers(1, &colour);
        gl.GenRenderbuffers(1, &depth);
        gl.Disable(GL_DITHER);
        gl.Disable(GL_FRAMEBUFFER_SRGB);
        gl.DepthFunc(GL_LEQUAL);
        if (gl.GetError() != GL_NO_ERROR) throw std::runtime_error("Could not initialise OpenGL render state");
    }

    void attach(GLuint program, GLenum stage, const char* source) {
        const auto shader = gl.CreateShader(stage);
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
        const GLenum code = gl.GetError();
        if (code == GL_NO_ERROR) return Status::Ok;
        lost = code == GL_CONTEXT_LOST;
        std::snprintf(error.text, sizeof(error.text), "OpenGL error 0x%04x", code);
        error.status = lost ? Status::DeviceLost : Status::Failed;
        return error.status;
    }

    static Buffer upload_buffer(void* self, BufferKind kind, const void* data, std::uint64_t bytes, Error& error) {
        auto& r = *static_cast<Renderer*>(self);
        if (!r.activate(error)) return {};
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
            r.gl.BindBuffer(GL_ARRAY_BUFFER, item.object);
            r.gl.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(bytes), data, GL_STATIC_DRAW);
            if (r.check(error) == Status::Ok) return {id};
            release_buffer(self, {id});
        } catch (...) {
            report(error, "Could not allocate buffer record");
        }
        return {};
    }

    static Texture upload_texture(void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba, Error& error) {
        auto& r = *static_cast<Renderer*>(self);
        if (!r.activate(error)) return {};
        const auto limit = static_cast<std::uint32_t>(r.texture_limit);
        if (!rgba || !w || !h || w > limit || h > limit || std::uint64_t{w} * h > SIZE_MAX / 4) {
            report(error, "Invalid texture upload");
            return {};
        }
        const auto id = r.next_id++;
        try {
            auto& texture = r.textures[id];
            r.gl.GenTextures(1, &texture);
            r.gl.BindTexture(GL_TEXTURE_2D, texture);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
            r.gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0,
                            GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            if (r.check(error) == Status::Ok) return {id};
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

    void set_blend(Blend blend) {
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

    void bind_vertices(GLuint object) {
        gl.BindBuffer(GL_ARRAY_BUFFER, object);
        gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
        gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, u)));
        gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, r)));
        gl.VertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, nx)));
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
        gl.Viewport(0, 0, width, height);
        gl.Disable(GL_SCISSOR_TEST);
        gl.DepthMask(GL_TRUE);
        gl.ClearColor(frame.clear[0], frame.clear[1], frame.clear[2], frame.clear[3]);
        gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        GLuint vertices = 0, indices = 0, texture = 0;
        const Draw* previous = nullptr;
        bool clipped = false;
        for (std::uint32_t i = 0; i < frame.count; ++i) {
            const Draw& d = frame.draws[i];
            if (!d.index_count) continue;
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
                if (d.x >= frame.width || d.y >= frame.height) continue;
                const auto w = std::min(d.width, frame.width - d.x);
                const auto h = std::min(d.height, frame.height - d.y);
                if (!clipped) gl.Enable(GL_SCISSOR_TEST);
                clipped = true;
                gl.Scissor(static_cast<GLint>(d.x), static_cast<GLint>(frame.height - d.y - h),
                           static_cast<GLsizei>(w), static_cast<GLsizei>(h));
            } else if (clipped) {
                gl.Disable(GL_SCISSOR_TEST);
                clipped = false;
            }
            if (!previous || d.blend != previous->blend) set_blend(d.blend);
            if (vertices != vb->second.object) bind_vertices(vertices = vb->second.object);
            if (indices != ib->second.object) gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices = ib->second.object);
            if (texture != tex->second) gl.BindTexture(GL_TEXTURE_2D, texture = tex->second);
            if (!previous || std::memcmp(previous->transform, d.transform, sizeof(d.transform)))
                gl.UniformMatrix4fv(transform, 1, GL_FALSE, d.transform);
            if (!previous || std::memcmp(previous->light, d.light, sizeof(d.light)))
                gl.UniformMatrix4fv(light, 1, GL_FALSE, d.light);
            const auto offset = static_cast<std::uintptr_t>(d.first_index) * sizeof(std::uint32_t);
            gl.DrawElementsBaseVertex(GL_TRIANGLES, static_cast<GLsizei>(d.index_count), GL_UNSIGNED_INT,
                                      reinterpret_cast<const void*>(offset), d.vertex_offset);
            previous = &d;
        }
        if (clipped) gl.Disable(GL_SCISSOR_TEST);
        if (frame.capture) {
            gl.ReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, frame.capture);
            if (const auto status = check(error); status != Status::Ok) return status;
            const auto row = std::size_t{frame.width} * 4;
            for (std::size_t y = 0; y < frame.height / 2; ++y) {
                auto* top = frame.capture + y * row;
                std::swap_ranges(top, top + row, frame.capture + (frame.height - 1 - y) * row);
            }
        }
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        gl.BlitFramebuffer(0, 0, width, height, 0, 0, window_w, window_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        if (const auto status = check(error); status != Status::Ok) return status;
        if (!context.present()) {
            if (const auto status = check(error); status != Status::Ok) return status;
            report(error, context.error());
            return Status::Failed;
        }
        return Status::Ok;
    }

    static Status submit(void* self, const Frame& frame, Error& error) {
        return static_cast<Renderer*>(self)->render(frame, error);
    }
};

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

const Backend backend{kAbi, sizeof(Backend), "opengl", create, destroy, Surface::OpenGL};
} // namespace
} // namespace hailstone::render::opengl

extern "C"
#if defined(_WIN32)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const hailstone::render::rhi::Backend* hailstone_renderer_v1() {
    return &hailstone::render::opengl::backend;
}
