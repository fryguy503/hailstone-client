// Included by backend.cpp after ring_passes.inc. The flora and the lawn (rhi::Flora), drawn as the Vulkan renderer
// draws them (render/flora_renderer.cpp) and with its shaders: the host's instances, with the frame's lighting and the
// sun's shadow. One draw for each lawn level, and one for each picture's plants (flora.frag HAILSTONE_OPENGL).

// The picture sampler and the shadow comparison sampler, which the zone's passes use as well.
void Renderer::prepare_shadow_samplers() {
    if (picture_sampler) return;
    const auto set = [&](GLuint sampler, GLenum name, GLint value) { gl.SamplerParameteri(sampler, name, value); };
    gl.GenSamplers(1, &picture_sampler); // linear, mipmapped, clamped (FloraRenderer's)
    gl.GenSamplers(1, &shadow_sampler);  // one bilinear comparison (blade_shadow.glsl)
    for (const GLuint sampler : {picture_sampler, shadow_sampler}) {
        set(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        set(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        set(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    set(picture_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    set(shadow_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    set(shadow_sampler, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    set(shadow_sampler, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
}

void Renderer::prepare_flora() {
    if (flora_program) return;
    prepare_zone_maps();
    flora_program = shared_program(
        HAILSTONE_SHARED_VERTEX HAILSTONE_LIGHTING_SHADER HAILSTONE_FLORA_VERT_SHADER HAILSTONE_SHARED_VERTEX_END,
        HAILSTONE_SHARED_SHADER HAILSTONE_LIGHTING_SHADER HAILSTONE_FLORA_FRAG_SHADER);
    lawn_program = shared_program(
        HAILSTONE_SHARED_VERTEX HAILSTONE_LIGHTING_SHADER HAILSTONE_LAWN_VERT_SHADER HAILSTONE_SHARED_VERTEX_END,
        HAILSTONE_SHARED_SHADER HAILSTONE_LIGHTING_SHADER HAILSTONE_LAWN_FRAG_SHADER);
    for (const GLuint program : {flora_program, lawn_program}) {
        gl.UseProgram(program);
        gl.Uniform1i(gl.GetUniformLocation(program, "shadow_atlas"), kFloraShadowUnit);
        gl.Uniform1i(gl.GetUniformLocation(program, "point_map"), kFloraLampUnit);
    }
    gl.GenVertexArrays(1, &flora_vao);
    gl.GenBuffers(1, &plants);
    gl.GenBuffers(1, &flora_corners);
    gl.BindVertexArray(flora_vao);
    for (GLuint i = 0; i < 4; ++i) {
        gl.EnableVertexAttribArray(i);
        gl.VertexAttribDivisor(i, 1);
    }
}

void Renderer::draw_flora(const Flora& flora, GLuint shadow_depth) {
    constexpr std::size_t kStride = Flora::kPlantBytes, kFlags = 36; // render::FloraPlant
    const auto* source = static_cast<const std::byte*>(flora.plants);
    const auto picture_of = [&](std::uint32_t plant) {
        std::uint32_t flags = 0;
        std::memcpy(&flags, source + plant * kStride + kFlags, sizeof(flags));
        return std::min(flags & 0xffu, Flora::kMaxTextures - 1);
    };
    // The pictured plants, put in the order of their pictures: each draw's own range, in place.
    sorted_plants.assign(source, source + flora.plant_count * kStride);
    std::array<std::array<std::uint32_t, Flora::kMaxTextures + 1>, Flora::kMaxDraws> starts{};
    for (std::uint32_t i = 0; i < flora.draw_count; ++i) {
        const auto& d = flora.draws[i];
        if (d.lawn) continue;
        auto& start = starts[i];
        for (std::uint32_t k = 0; k < d.count; ++k) ++start[picture_of(d.first + k) + 1];
        for (std::uint32_t k = 0; k < Flora::kMaxTextures; ++k) start[k + 1] += start[k];
        auto next = start;
        for (std::uint32_t k = 0; k < d.count; ++k)
            std::memcpy(sorted_plants.data() + (d.first + next[picture_of(d.first + k)]++) * kStride,
                        source + (d.first + k) * kStride, kStride);
    }

    stream(GL_UNIFORM_BUFFER, blocks[LightingBlock], flora.lighting, flora.lighting_bytes);
    // FloraFrame::params.y: the cutout's coverage over this scene's samples (flora.frag).
    const auto* frame_source = static_cast<const std::byte*>(flora.frame);
    flora_frame_bytes.assign(frame_source, frame_source + flora.frame_bytes);
    if (flora_frame_bytes.size() >= 24) {
        const auto samples = flora.coverage ? static_cast<float>(multisample.samples) : 1.0f;
        std::memcpy(flora_frame_bytes.data() + 20, &samples, sizeof(samples));
    }
    stream(GL_UNIFORM_BUFFER, blocks[FrameBlock], flora_frame_bytes.data(), flora_frame_bytes.size());
    gl.BindBufferBase(GL_UNIFORM_BUFFER, LightingBlock, blocks[LightingBlock]);
    gl.BindBufferBase(GL_UNIFORM_BUFFER, FrameBlock, blocks[FrameBlock]);
    gl.BindVertexArray(flora_vao);
    stream(GL_ARRAY_BUFFER, plants, sorted_plants.data(), sorted_plants.size());
    // Bound to the vertex array: the tufts' corners (the indexed draws).
    if (flora.corner_count)
        stream(GL_ELEMENT_ARRAY_BUFFER, flora_corners, flora.corners, flora.corner_count * sizeof(std::uint16_t));

    // Opaque, writing depth.
    gl.Disable(GL_BLEND);
    gl.Enable(GL_DEPTH_TEST);
    gl.DepthMask(GL_TRUE);
    // The plants' cut edges over the samples (flora.frag), the lawn's alpha then 1. Only with coverage: without it the
    // alpha is the AO's share (ao_share.glsl).
    if (multisample.samples > 1 && flora.coverage) gl.Enable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    gl.ActiveTexture(GL_TEXTURE0 + kFloraShadowUnit);
    gl.BindTexture(GL_TEXTURE_2D_ARRAY, shadow_depth); // the sun's shadow map, one layer
    gl.BindSampler(kFloraShadowUnit, shadow_sampler);
    gl.ActiveTexture(GL_TEXTURE0 + kFloraLampUnit);
    gl.BindTexture(GL_TEXTURE_2D_ARRAY, lamp_map ? lamp_map : zone_no_shadow);
    gl.BindSampler(kFloraLampUnit, shadow_sampler);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindSampler(0, picture_sampler);

    // OpenGL 3.3 and WebGL have no first instance: the attributes start there instead.
    const auto instances = [&](std::uint32_t vertices, std::uint32_t first, std::uint32_t count, bool indexed = false) {
        const auto at = [&](std::size_t field) { return reinterpret_cast<const void*>(first * kStride + field); };
        constexpr auto stride = static_cast<GLsizei>(kStride);
        gl.VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, at(0));
        gl.VertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, at(16));
        gl.VertexAttribIPointer(2, 1, GL_UNSIGNED_INT, stride, at(32));
        gl.VertexAttribIPointer(3, 1, GL_UNSIGNED_INT, stride, at(kFlags));
        if (indexed)
            gl.DrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(vertices), GL_UNSIGNED_SHORT, nullptr,
                                     static_cast<GLsizei>(count));
        else
            gl.DrawArraysInstanced(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices), static_cast<GLsizei>(count));
    };
    float push[32];
    std::copy_n(flora.push, 32, push);
    for (std::uint32_t i = 0; i < flora.draw_count; ++i) {
        const auto& d = flora.draws[i];
        if (!d.count) continue;
        std::copy_n(d.lod, 4, push + 20); // FloraPush::lod
        stream(GL_UNIFORM_BUFFER, blocks[PushBlock], push, sizeof(push));
        gl.BindBufferBase(GL_UNIFORM_BUFFER, PushBlock, blocks[PushBlock]);
        gl.UseProgram(d.lawn ? lawn_program : flora_program);
        if (d.lawn) {
            instances(d.vertices, d.first, d.count, d.indexed != 0);
            continue;
        }
        for (std::uint32_t k = 0; k < flora.texture_count; ++k) {
            const auto first = starts[i][k], count = starts[i][k + 1] - first;
            const auto picture = textures.find(flora.textures[k].id);
            if (!count || picture == textures.end()) continue;
            gl.BindTexture(GL_TEXTURE_2D, picture->second);
            instances(d.vertices, d.first + first, count);
        }
    }
    gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    gl.BindTexture(GL_TEXTURE_2D, 0);
    gl.BindSampler(0, 0);
    gl.ActiveTexture(GL_TEXTURE0 + kFloraShadowUnit);
    gl.BindTexture(GL_TEXTURE_2D_ARRAY, 0);
    gl.BindSampler(kFloraShadowUnit, 0);
    gl.ActiveTexture(GL_TEXTURE0 + kFloraLampUnit);
    gl.BindTexture(GL_TEXTURE_2D_ARRAY, 0);
    gl.BindSampler(kFloraLampUnit, 0);
    gl.ActiveTexture(GL_TEXTURE0);
}
