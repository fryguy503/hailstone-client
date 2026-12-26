// Included by backend.cpp after sky_passes.inc. What follows the scene, with the Vulkan renderer's shaders and in the
// Direct3D 12 module's order (render/d3d12/post_passes.inc): ambient occlusion, bloom, the tone mapping and the grade,
// then SMAA, then FSR 1 up to the window's size.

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
    const bool half = format == GL_RGBA16F || format == GL_R16F;
    const bool single = exact || format == GL_R16F || format == GL_R8;
    gl.BindTexture(GL_TEXTURE_2D, target.texture);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, exact ? GL_NEAREST : GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, exact ? GL_NEAREST : GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), w, h, 0,
                  counts ? GL_RED_INTEGER : single ? GL_RED : format == GL_RG8 ? GL_RG : GL_RGBA,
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
    } else if (program == filters[HudComposite] && program) {
        gl.Enable(GL_BLEND);
        gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    } else if (program == filters[FogOver] && program) {
        gl.Enable(GL_BLEND);
        // The scene's alpha is the AO's share: the fog takes from it what it covers.
        gl.BlendFuncSeparate(GL_ONE, GL_SRC_ALPHA, GL_ZERO, GL_SRC_ALPHA);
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

// The first passes' programs and the one-texel maps, made once: by the scene's finish, and by the zone's copy of its
// opaque scene's depth (copy_zone_scene), whichever comes first.
void Renderer::prepare_post() {
    if (filters[Finish]) return;
    filters[DepthCopy] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_REVERSE_SHADER, {"scene_depth"});
    filters[Finish] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_POST_SHADER,
                                     {"scene", "ao_map", "depth_map", "bloom_map", "shafts_map"});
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

// Whether the finished picture goes through FSR 1 on its way to the window: scaled up from below its size, or only
// sharpened after the temporal upscaler, which this module has SMAA for.
bool Renderer::scene_filtered(const Effects& fx) const {
    return view_w != width || view_h != height || (fx.temporal && fx.sharpness > 0.0f);
}

// `source` (the scene's size, display values) into the window's buffer: EASU when smaller, then RCAS with the dither.
void Renderer::upscale_scene(const Effects& fx, GLuint source) {
    if (!filters[Rcas]) {
        // ffx_a.h names these builtins in helpers neither pass calls; GLSL 3.30 or ES 3.00 lack them.
        std::string easu = HAILSTONE_SHARED_FILTER
            "#define packHalf2x16(v) 0u\n"
            "#define bitfieldExtract(v, o, b) (((v) >> (o)) & ((1u << uint(b)) - 1u))\n"
            "#define bitfieldInsert(v, n, o, b) (((v) & ~((1u << uint(b)) - 1u)) | ((n) & ((1u << uint(b)) - 1u)))\n";
        std::string rcas = easu;
        for (const char* part : kFSR_EASU_PARTS) easu += part;
        for (const char* part : kFSR_RCAS_PARTS) rcas += part;
        filters[Easu] = filter_program(easu.c_str(), {"source"});
        filters[Rcas] = filter_program(rcas.c_str(), {"source"});
    }
    // fsr_easu.frag's and fsr_rcas.frag's push block. The flags: the result stays sRGB-encoded (2), with dither (4).
    struct {
        float sizes[4], offset[4], sharpness;
        std::uint32_t flags, frame, pad;
    } push{{static_cast<float>(view_w), static_cast<float>(view_h), static_cast<float>(width),
            static_cast<float>(height)},
           {}, fx.sharpness, fx.dither ? 6u : 2u, frames, 0};
    if (view_w != width || view_h != height) {
        image(images[Upscaled], width, height, GL_RGBA8);
        run_filter(filters[Easu], images[Upscaled], &push, sizeof(push), {source});
        source = images[Upscaled].texture;
    }
    run_filter(filters[Rcas], Target{framebuffer, 0, 0, width, height}, &push, sizeof(push), {source});
}

// The fog past the zone's edge over the scene (render/zone_fog.h): marched at half its size, then mixed in.
void Renderer::draw_zone_fog(const ZoneFog& fog, GLuint depth_map) {
    if (!filters[FogMarch]) {
        filters[FogMarch] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_ZONE_FOG_SHADER, {"depth_map", "field"});
        filters[FogOver] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_ZONE_FOG_UP_SHADER, {"depth_map", "fog"});
    }
    if (!fog_field || fog_revision != fog.revision) {
        if (!fog_field) gl.GenTextures(1, &fog_field);
        gl.BindTexture(GL_TEXTURE_2D, fog_field);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(fog.width), static_cast<GLsizei>(fog.height), 0,
                      GL_RGBA, GL_UNSIGNED_BYTE, fog.field);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        fog_revision = fog.revision;
    }
    image(images[FogHalf], (view_w + 1) / 2, (view_h + 1) / 2, GL_RGBA16F); // render::zone_fog_half_size
    run_filter(filters[FogMarch], images[FogHalf], fog.march, sizeof(fog.march), {depth_map, fog_field});
    run_filter(filters[FogOver], Target{scene.fbo, 0, 0, view_w, view_h}, fog.over, sizeof(fog.over),
               {depth_map, images[FogHalf].texture});
}

void Renderer::finish_scene(const Frame& frame, std::uint32_t smaa) {
    // post.frag's flags. The indirect light reads the depth and the scene, which it has here as well.
    constexpr std::uint32_t kAo = 8, kAoHalf = 64;
    const auto& p = frame.effects->post;
    prepare_post();
    ++frames;
    // The scene filters read reverse Z.
    image(images[ReverseZ], view_w, view_h, GL_R32F);
    run_filter(filters[DepthCopy], images[ReverseZ], nullptr, 0, {scene.depth});
    const GLuint depth_map = images[ReverseZ].texture;
    if (const auto* fog = frame.effects->zone_fog; fog && fog->field && fog->width && fog->height)
        draw_zone_fog(*fog, depth_map);

    GLuint occlusion = blank_counts;
    if (p.flags & kAo) {
        if (!filters[Ambient])
            filters[Ambient] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_AO_SHADER, {"depth_map", "mip_map"});
        const bool half = (p.flags & kAoHalf) != 0;
        const AoHalfExtent ao_size =
            ao_half_extent(static_cast<std::uint32_t>(view_w), static_cast<std::uint32_t>(view_h));
        image(images[Occlusion], half ? static_cast<GLsizei>(ao_size.width) : view_w,
              half ? static_cast<GLsizei>(ao_size.height) : view_h, GL_R32UI);
        // Full-size depth at every radius (kAoMipBiasOff).
        const float push[12]{p.ao[0], p.ao[1], p.depth[0], p.depth[1],
                             p.ao[2], p.ao[3], 0.1f * static_cast<float>(view_h), p.horizons ? 1.0f : 0.0f,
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
            image(images[Bloom0 + i], level_size(view_w, i + 1), level_size(view_h, i + 1), GL_RGBA16F);
        const auto step = [&](unsigned filter, unsigned from, unsigned to) { // sizes by level: 0 the scene
            struct { float texel[2], target[2]; std::uint32_t first; } push{};
            push.texel[0] = 1.0f / static_cast<float>(level_size(view_w, from));
            push.texel[1] = 1.0f / static_cast<float>(level_size(view_h, from));
            push.target[0] = 1.0f / static_cast<float>(level_size(view_w, to));
            push.target[1] = 1.0f / static_cast<float>(level_size(view_h, to));
            push.first = from == 0;
            run_filter(filters[filter], images[Bloom0 + to - 1], &push, sizeof(push),
                       {from ? images[Bloom0 + from - 1].texture : scene.texture});
        };
        for (unsigned i = 0; i < kLevels; ++i) step(BloomDown, i, i + 1);
        for (unsigned i = kLevels; i-- > 1;) step(BloomUp, i + 1, i);
        bloom = images[Bloom0].texture;
    }

    // The sun shafts at a quarter of the scene's size on each side, as VkContext::draw_sun_shafts.
    GLuint shafts = blank;
    if (render::sun_shafts_run(p.sun[2])) {
        if (!filters[SkyCover]) {
            filters[SkyCover] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_SKY_COVER_SHADER, {"depth_map"});
            filters[SunShafts] = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_SUN_SHAFTS_SHADER, {"cover"});
        }
        const auto side = [](GLsizei scene_side) {
            return static_cast<GLsizei>(render::shafts_side(static_cast<std::uint32_t>(scene_side)));
        };
        image(images[CoverMap], side(view_w), side(view_h), GL_R8);
        image(images[ShaftsMap], side(view_w), side(view_h), GL_R16F);
        const float sun[4]{p.sun[0], p.sun[1], static_cast<float>(view_w) / static_cast<float>(view_h), 0};
        run_filter(filters[SkyCover], images[CoverMap], nullptr, 0, {depth_map});
        run_filter(filters[SunShafts], images[ShaftsMap], sun, sizeof(sun), {images[CoverMap].texture});
        shafts = images[ShaftsMap].texture;
    }

    const Effects& fx = *frame.effects;
    const bool filtered = scene_filtered(fx);
    const Target output{framebuffer, 0, 0, width, height}; // the scene's size too, unless filtered
    if (smaa || filtered) image(images[Graded], view_w, view_h, GL_RGBA8);
    PostParams push = p;
    push.frame = frames;
    // A multisampled scene's alpha is coverage, not a share: a negative sun tells post.frag (render/contact_sun.h).
    if (multisample.samples > 1) push.sun_color[3] = -push.sun_color[3];
    if (filtered) push.flags &= ~4u; // the dither goes on after the upscale (upscale_scene)
    run_filter(filters[Finish], smaa || filtered ? images[Graded] : output, &push, offsetof(PostParams, ao),
               {scene.texture, occlusion, depth_map, bloom, shafts});
    if (!smaa) {
        if (filtered) upscale_scene(fx, images[Graded].texture);
        return;
    }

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
    image(images[EdgeMap], view_w, view_h, GL_RG8);
    image(images[WeightMap], view_w, view_h, GL_RGBA8);
    struct { float metrics[4], offset[4]; std::uint32_t flags, pad[3]; } metrics{};
    metrics.metrics[0] = 1.0f / static_cast<float>(view_w);
    metrics.metrics[1] = 1.0f / static_cast<float>(view_h);
    metrics.metrics[2] = static_cast<float>(view_w);
    metrics.metrics[3] = static_cast<float>(view_h);
    // The blend is in display values (flags 0: read and written as they are). The other renderers read the picture as
    // sRGB here, which needs a second view of it that OpenGL 3.3 and WebGL do not have.
    gl.BindFramebuffer(GL_FRAMEBUFFER, images[EdgeMap].fbo); // a pixel without an edge is discarded
    gl.ClearColor(0, 0, 0, 0);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    run_filter(filters[Edges], images[EdgeMap], &metrics, sizeof(metrics), {images[Graded].texture});
    run_filter(filters[Weights], images[WeightMap], &metrics, sizeof(metrics),
               {images[EdgeMap].texture, area_map, search_map});
    if (filtered) image(images[Blended], view_w, view_h, GL_RGBA8);
    run_filter(filters[Mix], filtered ? images[Blended] : output, &metrics, sizeof(metrics),
               {images[Graded].texture, images[WeightMap].texture});
    if (filtered) upscale_scene(fx, images[Blended].texture);
}
