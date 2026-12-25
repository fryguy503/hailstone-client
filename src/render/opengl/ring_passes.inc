// Included by backend.cpp after Renderer. The target rings (rhi::Rings), as the Vulkan renderer draws them
// (render/target_ring_renderer.cpp) and with its shaders: the world's depth is copied before the first character, and
// the rings project onto that copy after the opaque characters, the live depth hiding them behind what stands in front.

GLuint Renderer::shared_program(const char* vertex, const char* fragment) {
    const GLuint program = link(vertex, fragment).id;
    constexpr const char* names[kBlocks] = {"Push", "Lighting", "Frame", "Skyline", "Clouds"};
    for (GLuint i = 0; i < kBlocks; ++i) {
        const GLuint index = gl.GetUniformBlockIndex(program, names[i]);
        if (index != GL_INVALID_INDEX) gl.UniformBlockBinding(program, index, i);
    }
    if (!blocks[0]) gl.GenBuffers(kBlocks, blocks.data());
    return program;
}

// A buffer written whole each time: the driver keeps the old bytes for the draws that still read them.
void Renderer::stream(GLenum slot, GLuint buffer, const void* data, std::size_t bytes) {
    gl.BindBuffer(slot, buffer);
    gl.BufferData(slot, static_cast<GLsizeiptr>(bytes), data, GL_STREAM_DRAW);
}

// The scene's draws, with what is drawn at a place among them: the world's depth copied, the rings, then the flora
// (the Vulkan renderer's order).
Status Renderer::draw_scene(const Program& program, const Frame& frame, std::uint32_t begin, std::uint32_t end,
                            GLuint fbo, GLenum depth_format, GLuint shadow_depth, Error& error) {
    auto at = begin;
    const auto up_to = [&](std::uint32_t index) {
        const auto stop = std::clamp(index, at, end);
        const auto status = draw(program, frame, at, stop, width, height, error);
        at = stop;
        return status;
    };
    const Flora* flora = frame.flora && frame.flora->draw_count ? frame.flora : nullptr;
    if (const Rings* rings = frame.rings; rings && rings->count) {
        // The flora may come first of the three only where the host says so, which it never does.
        if (auto s = up_to(rings->world_end); s != Status::Ok) return s;
        if (auto s = snapshot_ring_depth(fbo, depth_format, error); s != Status::Ok) return s;
        if (auto s = up_to(rings->draw_at); s != Status::Ok) return s;
        draw_rings(*rings, frame.effects != nullptr);
    }
    if (flora) {
        if (auto s = up_to(flora->draw_at); s != Status::Ok) return s;
        prepare_flora();
        draw_flora(*flora, shadow_depth);
    }
    return up_to(end);
}

Status Renderer::snapshot_ring_depth(GLuint fbo, GLenum format, Error& error) {
    auto& copy = ring_depth;
    if (copy.width != width || copy.height != height || ring_depth_format != format) {
        if (!copy.fbo) {
            gl.GenFramebuffers(1, &copy.fbo);
            gl.GenTextures(1, &copy.depth);
        }
        copy.width = copy.height = 0;
        gl.BindTexture(GL_TEXTURE_2D, copy.depth);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), width, height, 0, GL_DEPTH_COMPONENT,
                      format == GL_DEPTH_COMPONENT32F ? GL_FLOAT : GL_UNSIGNED_INT, nullptr);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, copy.fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, copy.depth, 0);
        depth_only_target();
        const auto complete = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        if (const auto status = check(error); status != Status::Ok) return status;
        if (complete != GL_FRAMEBUFFER_COMPLETE) {
            report(error, "Incomplete ring depth copy");
            return Status::Failed;
        }
        copy.width = width;
        copy.height = height;
        ring_depth_format = format;
    }
    gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, copy.fbo); // the scene's own stays the one read
    gl.BlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    return Status::Ok;
}

void Renderer::draw_rings(const Rings& rings, bool modern) {
    if (!ring_program) {
        ring_program = shared_program(HAILSTONE_SHARED_VERTEX HAILSTONE_RING_VERT_SHADER HAILSTONE_SHARED_VERTEX_END,
                                      HAILSTONE_SHARED_SHADER HAILSTONE_RING_FRAG_SHADER);
        gl.GenVertexArrays(1, &ring_vao);
        gl.GenBuffers(1, &ring_instances);
        gl.BindVertexArray(ring_vao);
        gl.BindBuffer(GL_ARRAY_BUFFER, ring_instances);
        constexpr std::size_t fields[] = {offsetof(Ring, feet), offsetof(Ring, color), offsetof(Ring, shape),
                                          offsetof(Ring, cues)};
        for (GLuint i = 0; i < 4; ++i) {
            gl.EnableVertexAttribArray(i);
            gl.VertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(Ring), reinterpret_cast<const void*>(fields[i]));
            gl.VertexAttribDivisor(i, 1);
        }
    }
    const auto count = std::min(rings.count, Rings::kMax);
    std::array<Ring, Rings::kMax> drawn;
    bool xray = false;
    for (std::uint32_t i = 0; i < count; ++i) {
        drawn[i] = rings.rings[i];
        xray = xray || drawn[i].cues[2] > 0.0f;
        if (modern) continue;
        // The classic scene stores display values as they are, so a ring there is given the colour whose linear value
        // (target_ring.frag's to_linear) is its display colour.
        for (int k = 0; k < 3; ++k) {
            const float c = std::clamp(drawn[i].color[k], 0.0f, 1.0f);
            drawn[i].color[k] = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
        }
    }
    // target_ring.vert / target_ring.frag's push block (render/target_ring_renderer.cpp's Push).
    struct {
        float view_proj[16], camera_msaa[4], screen[4], haze[4], forward[4];
    } push{};
    static_assert(sizeof(push) == 128);
    std::copy_n(rings.view_proj, 16, push.view_proj);
    std::copy_n(rings.camera, 3, push.camera_msaa);
    const float range = std::max(rings.far_plane - rings.near_plane, 1e-3f);
    push.screen[0] = rings.near_plane / range;
    push.screen[1] = rings.far_plane * rings.near_plane / range;
    push.screen[2] = 1.0f / static_cast<float>(width);
    push.screen[3] = 1.0f / static_cast<float>(height);
    std::copy_n(rings.haze, 4, push.haze);
    std::copy_n(rings.forward, 3, push.forward);

    gl.UseProgram(ring_program);
    gl.BindVertexArray(ring_vao);
    stream(GL_ARRAY_BUFFER, ring_instances, drawn.data(), sizeof(Ring) * count);
    gl.BindTexture(GL_TEXTURE_2D, ring_depth.depth);
    gl.Enable(GL_DEPTH_TEST);
    gl.DepthMask(GL_FALSE);
    // Premultiplied: the ring tints what it lies on.
    gl.Enable(GL_BLEND);
    gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    for (int hidden = 0; hidden <= (xray ? 1 : 0); ++hidden) { // then the faint pass over what hides it
        push.forward[3] = hidden ? 1.0f : 0.0f;
        stream(GL_UNIFORM_BUFFER, blocks[PushBlock], &push, sizeof(push));
        gl.BindBufferBase(GL_UNIFORM_BUFFER, PushBlock, blocks[PushBlock]);
        gl.DepthFunc(hidden ? GL_GREATER : GL_LEQUAL);
        gl.DrawArraysInstanced(GL_TRIANGLES, 0, 36, static_cast<GLsizei>(count)); // a box round each ring
    }
    gl.DepthFunc(GL_LEQUAL);
    gl.BindTexture(GL_TEXTURE_2D, 0);
}
