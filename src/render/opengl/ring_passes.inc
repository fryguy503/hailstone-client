// Included by backend.cpp after Renderer. The target rings (rhi::Rings), as the Vulkan renderer draws them
// (render/target_ring_renderer.cpp) and with its shaders: the world's depth is copied before the first character, and
// the rings project onto that copy after the opaque characters, the live depth hiding them behind what stands in front.

GLuint Renderer::shared_program(const char* vertex, const char* fragment) {
    const GLuint program = link(vertex, fragment).id;
    constexpr const char* names[kBlocks] = {"Push", "Lighting", "Frame", "Skyline", "Clouds", "Scene",
                                            "Instances", "ActorView"};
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

// The scene's draws, with what is drawn at a place among them: at one index the zone's opaque runs, the objects' opaque
// parts, the world's depth copied, the opaque characters, the rings, the flora, the objects' blended and additive
// parts, the blended and additive characters, the zone's translucent runs (after the copies of the opaque scene their
// water reads), then the particles (the Vulkan renderer's order). The scene may be drawn in parts (Pick), each of these
// in one part only: what is opaque in the Solid or All part, what is translucent in the Blended or All part, so that
// each comes once a frame.
Status Renderer::draw_scene(const Program& program, const Frame& frame, std::uint32_t begin, std::uint32_t end,
                            GLuint fbo, GLenum depth_format, GLuint shadow_depth, Error& error) {
    auto at = begin;
    const auto up_to = [&](std::uint32_t index) {
        const auto stop = std::clamp(index, at, end);
        const auto status = draw(program, frame, at, stop, view_w, view_h, error);
        at = stop;
        return status;
    };
    const bool opaque_part = pick == Pick::All || pick == Pick::Solid;
    const bool blended_part = pick == Pick::All || pick == Pick::Blended;
    const Zone* z = zone;
    const Objects* obj = objects;
    const Actors* act = actors;
    const Flora* flora = opaque_part && frame.flora && frame.flora->draw_count ? frame.flora : nullptr;
    const Rings* rings = opaque_part && frame.rings && frame.rings->count ? frame.rings : nullptr;
    // In the order they are drawn at one place.
    enum Step {
        ZoneOpaque, ObjectOpaque, RingDepth, ActorOpaque, RingDraw, FloraDraw,
        ObjectBlended, ActorBlended, ZoneBlended, ParticleDraw, kSteps
    };
    // No default member values: MSVC cannot fill an array of a local struct that has them.
    struct Entry {
        std::uint32_t when;
        Step step;
        std::uint32_t item;
    };
    std::array<Entry, kSteps + Particles::kMaxStreams> entries{};
    std::size_t count = 0;
    const auto add = [&](Step step, std::uint32_t at_draw, std::uint32_t not_before, std::uint32_t item = 0) {
        const std::uint32_t clamped = std::max(std::clamp(at_draw, begin, end), not_before);
        entries[count++] = {clamped, step, item};
        return clamped;
    };
    if (z && opaque_part) add(ZoneOpaque, z->opaque_at, begin);
    if (obj && opaque_part) add(ObjectOpaque, obj->opaque_at, begin);
    std::uint32_t ring_depth_at = begin;
    if (rings) ring_depth_at = add(RingDepth, rings->world_end, begin);
    std::uint32_t actors_opaque_at = begin;
    if (act && opaque_part) actors_opaque_at = add(ActorOpaque, act->opaque_at, ring_depth_at);
    std::uint32_t ring_draw_at = begin;
    if (rings) {
        // The flora may come first of the three only where the host says so, which it never does.
        ring_draw_at = add(RingDraw, rings->draw_at, std::max(ring_depth_at, actors_opaque_at));
    }
    if (flora) add(FloraDraw, flora->draw_at, rings ? ring_draw_at : begin);
    if (obj && blended_part) add(ObjectBlended, obj->translucent_at, begin);
    if (act && blended_part) add(ActorBlended, act->translucent_at, begin);
    if (z && blended_part) add(ZoneBlended, z->translucent_at, begin);
    if (particles && blended_part) {
        for (std::uint32_t i = 0; i < particles->stream_count; ++i)
            add(ParticleDraw, particles->streams[i].draw_at, begin, i);
    }
    std::stable_sort(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(count),
                     [](const Entry& a, const Entry& b) { return a.when < b.when; });
    for (std::size_t i = 0; i < count; ++i) {
        const Entry& entry = entries[i];
        if (auto s = up_to(entry.when); s != Status::Ok) return s;
        switch (entry.step) {
        case ZoneOpaque:
            draw_zone_runs(z->depth, ZoneScene);
            draw_zone_runs(z->opaque, ZoneScene);
            zone_done();
            break;
        case ObjectOpaque:
            draw_object_parts(obj->opaque, ObjectScene);
            zone_done();
            break;
        case RingDepth:
            if (auto s = snapshot_ring_depth(fbo, depth_format, error); s != Status::Ok) return s;
            break;
        case ActorOpaque:
            draw_actor_parts(act->opaque, ActorScene);
            zone_done();
            break;
        case RingDraw:
            draw_rings(*rings, frame.effects != nullptr);
            break;
        case ObjectBlended:
            draw_object_parts(obj->translucent, ObjectScene);
            zone_done();
            break;
        case ActorBlended:
            draw_actor_parts(act->translucent, ActorScene);
            zone_done();
            break;
        case ZoneBlended:
            // The water reads copies of the opaque scene (the classic scene has neither).
            if (frame.effects && z->water_copies && z->translucent.count) {
                if (auto s = copy_zone_scene(error); s != Status::Ok) return s;
            }
            draw_zone_runs(z->translucent, ZoneScene);
            zone_done();
            break;
        case FloraDraw:
            prepare_flora();
            draw_flora(*flora, shadow_depth);
            break;
        case ParticleDraw:
            if (auto s = draw_particles(entry.item, frame.effects != nullptr, frame.skip, error); s != Status::Ok)
                return s;
            break;
        case kSteps:
            break;
        }
    }
    return up_to(end);
}

Status Renderer::snapshot_ring_depth(GLuint fbo, GLenum format, Error& error) {
    auto& copy = ring_depth;
    if (copy.width != view_w || copy.height != view_h || ring_depth_format != format) {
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
        gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), view_w, view_h, 0, GL_DEPTH_COMPONENT,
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
        copy.width = view_w;
        copy.height = view_h;
        ring_depth_format = format;
    }
    gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, copy.fbo); // the scene's own stays the one read, resolved if multisampled
    gl.BlitFramebuffer(0, 0, view_w, view_h, 0, 0, view_w, view_h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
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
    // Sampling and writing a D24 value can round it one unit behind the same floor on Mesa.
    if (ring_depth_format == GL_DEPTH_COMPONENT24) push.camera_msaa[3] = 1.0f / 16777215.0f;
    const float range = std::max(rings.far_plane - rings.near_plane, 1e-3f);
    push.screen[0] = rings.near_plane / range;
    push.screen[1] = rings.far_plane * rings.near_plane / range;
    push.screen[2] = 1.0f / static_cast<float>(view_w);
    push.screen[3] = 1.0f / static_cast<float>(view_h);
    std::copy_n(rings.haze, 4, push.haze);
    std::copy_n(rings.forward, 3, push.forward);

    gl.UseProgram(ring_program);
    gl.BindVertexArray(ring_vao);
    stream(GL_ARRAY_BUFFER, ring_instances, drawn.data(), sizeof(Ring) * count);
    gl.BindTexture(GL_TEXTURE_2D, ring_depth.depth);
    gl.Enable(GL_DEPTH_TEST);
    gl.DepthMask(GL_FALSE);
    // Premultiplied: the ring tints what it lies on, and takes what it covers from the AO's share in the alpha.
    gl.Enable(GL_BLEND);
    gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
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
