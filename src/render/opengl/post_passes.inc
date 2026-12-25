// Included by backend.cpp after sky_passes.inc. What follows the scene, with the Vulkan renderer's shaders and in the
// Direct3D 12 module's order (render/d3d12/post_passes.inc): ambient occlusion, bloom, the tone mapping and the grade,
// then SMAA.

namespace tables {
#include <AreaTex.h>
#include <SearchTex.h>
} // namespace tables

GLuint Renderer::filter_program(const char* fragment, std::initializer_list<const char*> maps) {
    static constexpr char kWhole[] = "#version 330 core\n"
                                     "void main() {\n"
                                     "    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
                                     "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
                                     "}\n";
    const GLuint program = shared_program(kWhole, fragment);
    GLint unit = 0;
    for (const char* name : maps) gl.Uniform1i(gl.GetUniformLocation(program, name), unit++);
    return program;
}

void Renderer::bind_map(GLuint unit, GLuint texture) {
    gl.ActiveTexture(GL_TEXTURE0 + unit);
    gl.BindTexture(GL_TEXTURE_2D, texture);
    gl.ActiveTexture(GL_TEXTURE0);
}

// A target of one colour image, made again when its size changes.
void Renderer::image(Target& target, GLsizei w, GLsizei h, GLenum format) {
    if (target.fbo && target.width == w && target.height == h) return;
    if (!target.fbo) {
        gl.GenFramebuffers(1, &target.fbo);
        gl.GenTextures(1, &target.texture);
    }
    const bool counts = format == GL_R32UI, exact = counts || format == GL_R32F;
    const bool half = format == GL_RGBA16F;
    gl.BindTexture(GL_TEXTURE_2D, target.texture);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, exact ? GL_NEAREST : GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, exact ? GL_NEAREST : GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), w, h, 0,
                  counts ? GL_RED_INTEGER : exact ? GL_RED : format == GL_RG8 ? GL_RG : GL_RGBA,
                  counts ? GL_UNSIGNED_INT : exact || half ? GL_FLOAT : GL_UNSIGNED_BYTE, nullptr);
    gl.BindTexture(GL_TEXTURE_2D, 0);
    gl.BindFramebuffer(GL_FRAMEBUFFER, target.fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("Incomplete post target");
    target.width = w;
    target.height = h;
}

void Renderer::release_images() {
    for (auto& target : images) release(target);
    for (auto& target : cloud_views) release(target);
    cloud_history = false;
}

// One triangle over `to`, with the push block and the maps from unit 0. Whoever draws next sets its own state.
void Renderer::run_filter(GLuint program, const Target& to, const void* push, std::size_t bytes,
                          std::initializer_list<GLuint> maps, GLenum kind) {
    // A uniform buffer has to reach the block's end, which is rounded up to 16 bytes.
    std::array<std::byte, 160> block{};
    if (bytes) {
        std::memcpy(block.data(), push, bytes);
        stream(GL_UNIFORM_BUFFER, blocks[PushBlock], block.data(), (bytes + 15) & ~std::size_t{15});
        gl.BindBufferBase(GL_UNIFORM_BUFFER, PushBlock, blocks[PushBlock]);
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, to.fbo);
    gl.Viewport(0, 0, to.width, to.height);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_DEPTH_TEST);
    gl.DepthMask(GL_FALSE);
    if (program == filters[BloomUp] && program) {
        gl.Enable(GL_BLEND);
        gl.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE);
    } else {
        gl.Disable(GL_BLEND);
    }
    gl.UseProgram(program);
    gl.BindVertexArray(fullscreen_vao);
    GLenum unit = GL_TEXTURE0;
    for (const GLuint map : maps) {
        gl.ActiveTexture(unit++);
        gl.BindTexture(kind, map);
    }
    gl.DrawArrays(GL_TRIANGLES, 0, 3);
    // Nothing stays bound that a later pass may draw into.
    for (std::size_t i = maps.size(); i-- > 0;) {
        gl.ActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
        gl.BindTexture(kind, 0);
    }
}

void Renderer::finish_scene(const Frame& frame, std::uint32_t smaa) {
    // post.frag's flags. The indirect light reads the depth and the scene, which it has here as well.
    constexpr std::uint32_t kAo = 8, kAoHalf = 64;
    const auto& p = frame.effects->post;
    if (!filters[Finish]) {
        filters[DepthCopy] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_REVERSE_SHADER, {"scene_depth"});
        filters[Finish] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_POST_SHADER,
                                         {"scene", "ao_map", "depth_map", "bloom_map"});
        const auto pixel = [&](GLuint& map, GLenum format, GLenum layout, GLenum type, const void* data) {
            gl.GenTextures(1, &map);
            gl.BindTexture(GL_TEXTURE_2D, map);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), 1, 1, 0, layout, type, data);
        };
        constexpr std::uint32_t none = 0;
        pixel(blank, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, &none);
        pixel(blank_counts, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &none);
    }
    ++frames;
    // The scene filters read reverse Z.
    image(images[ReverseZ], width, height, GL_R32F);
    run_filter(filters[DepthCopy], images[ReverseZ], nullptr, 0, {scene.depth});
    const GLuint depth_map = images[ReverseZ].texture;

    GLuint occlusion = blank_counts;
    if (p.flags & kAo) {
        if (!filters[Ambient])
            filters[Ambient] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_AO_SHADER, {"depth_map", "mip_map"});
        const bool half = (p.flags & kAoHalf) != 0;
        image(images[Occlusion], half ? (width + 1) / 2 : width, half ? (height + 1) / 2 : height, GL_R32UI);
        // Full-size depth at every radius (kAoMipBiasOff).
        const float push[12]{p.ao[0], p.ao[1], p.depth[0], p.depth[1],
                             p.ao[2], p.ao[3], 0.1f * static_cast<float>(height), p.horizons ? 1.0f : 0.0f,
                             16, 0, 0, half ? 1.0f : 0.0f};
        run_filter(filters[Ambient], images[Occlusion], push, sizeof(push), {depth_map, depth_map});
        occlusion = images[Occlusion].texture;
    }

    GLuint bloom = blank;
    if (p.grade[3] > 0.0f) {
        if (!filters[BloomDown]) {
            filters[BloomDown] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_BLOOM_DOWN_SHADER, {"source"});
            filters[BloomUp] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_BLOOM_UP_SHADER, {"source"});
        }
        constexpr unsigned kLevels = 6;
        const auto level_size = [](GLsizei size, unsigned level) { return std::max(1, size >> level); };
        for (unsigned i = 0; i < kLevels; ++i)
            image(images[Bloom0 + i], level_size(width, i + 1), level_size(height, i + 1), GL_RGBA16F);
        const auto step = [&](unsigned filter, unsigned from, unsigned to) { // sizes by level: 0 the scene
            struct { float texel[2], target[2]; std::uint32_t first; } push{};
            push.texel[0] = 1.0f / static_cast<float>(level_size(width, from));
            push.texel[1] = 1.0f / static_cast<float>(level_size(height, from));
            push.target[0] = 1.0f / static_cast<float>(level_size(width, to));
            push.target[1] = 1.0f / static_cast<float>(level_size(height, to));
            push.first = from == 0;
            run_filter(filters[filter], images[Bloom0 + to - 1], &push, sizeof(push),
                       {from ? images[Bloom0 + from - 1].texture : scene.texture});
        };
        for (unsigned i = 0; i < kLevels; ++i) step(BloomDown, i, i + 1);
        for (unsigned i = kLevels; i-- > 1;) step(BloomUp, i + 1, i);
        bloom = images[Bloom0].texture;
    }

    const Target output{framebuffer, 0, 0, width, height};
    if (smaa) image(images[Graded], width, height, GL_RGBA8);
    PostParams push = p;
    push.frame = frames;
    run_filter(filters[Finish], smaa ? images[Graded] : output, &push, offsetof(PostParams, ao),
               {scene.texture, occlusion, depth_map, bloom});
    if (!smaa) return;

    if (smaa_preset != smaa) {
#define HAILSTONE_SMAA_PASS(preset, pass)                                                                              \
    HAILSTONE_SHARED_FILTER "#define SMAA_PRESET_" preset "\n" HAILSTONE_SMAA_COMMON_SHADER pass
#define HAILSTONE_SMAA_PRESETS(pass)                                                                                   \
    {HAILSTONE_SMAA_PASS("LOW", pass), HAILSTONE_SMAA_PASS("MEDIUM", pass), HAILSTONE_SMAA_PASS("HIGH", pass),         \
     HAILSTONE_SMAA_PASS("ULTRA", pass)}
        static constexpr const char* edges[] = HAILSTONE_SMAA_PRESETS(HAILSTONE_SMAA_EDGES_SHADER);
        static constexpr const char* weights[] = HAILSTONE_SMAA_PRESETS(HAILSTONE_SMAA_WEIGHTS_SHADER);
        gl.DeleteProgram(filters[Edges]);
        gl.DeleteProgram(filters[Weights]);
        filters[Edges] = filter_program(edges[smaa - 1], {"color_tex"});
        filters[Weights] = filter_program(weights[smaa - 1], {"edges_tex", "area_tex", "search_tex"});
        smaa_preset = smaa;
    }
    if (!filters[Mix]) {
        filters[Mix] = filter_program(HAILSTONE_SMAA_PASS("HIGH", HAILSTONE_SMAA_BLEND_SHADER), {"color_tex", "blend_tex"});
        const auto table = [&](GLuint& map, GLenum format, GLenum layout, GLsizei w, GLsizei h, const void* data) {
            gl.GenTextures(1, &map);
            gl.BindTexture(GL_TEXTURE_2D, map);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), w, h, 0, layout, GL_UNSIGNED_BYTE, data);
        };
        table(area_map, GL_RG8, GL_RG, AREATEX_WIDTH, AREATEX_HEIGHT, tables::areaTexBytes);
        table(search_map, GL_R8, GL_RED, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, tables::searchTexBytes);
    }
    image(images[EdgeMap], width, height, GL_RG8);
    image(images[WeightMap], width, height, GL_RGBA8);
    struct { float metrics[4], offset[4]; std::uint32_t flags, pad[3]; } metrics{};
    metrics.metrics[0] = 1.0f / static_cast<float>(width);
    metrics.metrics[1] = 1.0f / static_cast<float>(height);
    metrics.metrics[2] = static_cast<float>(width);
    metrics.metrics[3] = static_cast<float>(height);
    // The blend is in display values (flags 0: read and written as they are). The other renderers read the picture as
    // sRGB here, which needs a second view of it that OpenGL 3.3 and WebGL do not have.
    gl.BindFramebuffer(GL_FRAMEBUFFER, images[EdgeMap].fbo); // a pixel without an edge is discarded
    gl.ClearColor(0, 0, 0, 0);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    run_filter(filters[Edges], images[EdgeMap], &metrics, sizeof(metrics), {images[Graded].texture});
    run_filter(filters[Weights], images[WeightMap], &metrics, sizeof(metrics),
               {images[EdgeMap].texture, area_map, search_map});
    run_filter(filters[Mix], output, &metrics, sizeof(metrics), {images[Graded].texture, images[WeightMap].texture});
}
