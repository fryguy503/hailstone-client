// Included by backend.cpp after flora_passes.inc. The modern sky and its volumetric clouds, with the Vulkan renderer's
// shaders (atmosphere.frag, clouds.comp, cloud_noise.comp). The two compute shaders are drawn instead, an image at a
// time (their HAILSTONE_OPENGL parts).

void Renderer::draw_clouds(const Effects& fx) {
    const auto w = std::min(fx.clouds.extent[0], texture_limit), h = std::min(fx.clouds.extent[1], texture_limit);
    if (!cloud_march) {
        cloud_march = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_CLOUDS_SHADER, {});
        cloud_shade = filter_program(HAILSTONE_SHARED_FILTER "#define HAILSTONE_CLOUD_SHADE_IMAGE\n" HAILSTONE_CLOUDS_SHADER, {});
        for (const GLuint program : {cloud_march, cloud_shade}) {
            gl.UseProgram(program);
            constexpr const char* names[] = {"u_shape", "u_detail", "u_weather", "u_history"};
            for (GLint i = 0; i < 4; ++i) gl.Uniform1i(gl.GetUniformLocation(program, names[i]), i);
        }
        // The noise, once.
        const GLuint noise = filter_program(HAILSTONE_SHARED_FILTER HAILSTONE_CLOUD_NOISE_SHADER, {});
        const auto volume = [&](GLuint& map, GLsizei side, std::uint32_t mode) {
            gl.GenTextures(1, &map);
            gl.BindTexture(GL_TEXTURE_3D, map);
            gl.TexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl.TexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, side, side, side, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            gl.BindTexture(GL_TEXTURE_3D, 0);
            Target layer{0, 0, 0, side, side};
            gl.GenFramebuffers(1, &layer.fbo);
            for (GLsizei z = 0; z < side; ++z) {
                gl.BindFramebuffer(GL_FRAMEBUFFER, layer.fbo);
                gl.FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, map, 0, z);
                const std::uint32_t push[2]{mode, static_cast<std::uint32_t>(z)};
                run_filter(noise, layer, push, sizeof(push), {});
            }
            gl.DeleteFramebuffers(1, &layer.fbo);
        };
        volume(cloud_shape, 128, 0);
        volume(cloud_detail, 32, 1);
        image(cloud_weather, 512, 512, GL_RGBA8);
        const std::uint32_t push[2]{2, 0};
        run_filter(noise, cloud_weather, push, sizeof(push), {});
        gl.BindTexture(GL_TEXTURE_2D, cloud_weather.texture); // it tiles
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        gl.DeleteProgram(noise);
    }
    for (auto& view : cloud_views) {
        if (view.width != w || view.height != h) cloud_history = false;
        image(view, w, h, GL_RGBA16F);
    }
    auto params = fx.clouds;
    params.extent[0] = w;
    params.extent[1] = h;
    if (!cloud_history || fx.reset_history) params.wind[3] = 1.0f;
    stream(GL_UNIFORM_BUFFER, blocks[CloudsBlock], &params, offsetof(CloudParams, atmosphere));
    gl.BindBufferBase(GL_UNIFORM_BUFFER, CloudsBlock, blocks[CloudsBlock]);
    const auto march = [&](GLuint program, const Target& to) {
        for (GLuint unit = 0; unit < 2; ++unit) {
            gl.ActiveTexture(GL_TEXTURE0 + unit);
            gl.BindTexture(GL_TEXTURE_3D, unit ? cloud_detail : cloud_shape);
        }
        bind_map(2, cloud_weather.texture);
        bind_map(3, cloud_views[cloud_view].texture);
        run_filter(program, to, nullptr, 0, {});
        bind_map(3, 0);
        bind_map(2, 0);
        for (GLuint unit = 2; unit-- > 0;) {
            gl.ActiveTexture(GL_TEXTURE0 + unit);
            gl.BindTexture(GL_TEXTURE_3D, 0);
        }
    };
    if (const auto side = std::min(params.extent[2], 128); side > 0) {
        image(cloud_shadow, side, side, GL_RGBA16F);
        march(cloud_shade, cloud_shadow);
    }
    march(cloud_march, cloud_views[cloud_view ^ 1u]);
    cloud_view ^= 1u;
    cloud_history = true;
}

// Over the whole scene target, before anything else in it.
void Renderer::draw_sky(const Effects& fx) {
    if (!atmosphere) {
        atmosphere = shared_program(HAILSTONE_SHARED_VERTEX HAILSTONE_ATMOSPHERE_VERT_SHADER HAILSTONE_SHARED_VERTEX_END,
                                    HAILSTONE_SHARED_SHADER HAILSTONE_ATMOSPHERE_FRAG_SHADER);
        constexpr std::uint8_t clear[]{0, 0, 0, 255};
        gl.GenTextures(1, &clear_sky);
        gl.BindTexture(GL_TEXTURE_2D, clear_sky);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, clear);
        gl.BindTexture(GL_TEXTURE_2D, 0);
    }
    static constexpr std::array<float, (18 + 2 + 768) * 4> kNoSkyline{}; // atmosphere.frag's Skyline
    stream(GL_UNIFORM_BUFFER, blocks[SkylineBlock], fx.skyline ? fx.skyline : kNoSkyline.data(), sizeof(kNoSkyline));
    gl.BindBufferBase(GL_UNIFORM_BUFFER, SkylineBlock, blocks[SkylineBlock]);
    float push[32];
    std::copy_n(fx.clouds.inverse_view_proj, 16, push);
    std::copy_n(fx.clouds.atmosphere[0], 16, push + 16);
    run_filter(atmosphere, Target{scene_draw, 0, 0, view_w, view_h}, push, sizeof(push), {cloud_history ? cloud_views[cloud_view].texture : clear_sky});
}
