// Included by backend.cpp after zone_passes.inc. The particles (rhi::Particles), drawn as the Vulkan renderer's
// ParticleRenderer draws them and with its shaders (particle.vert, particle.frag): each stream at its place in the
// scene's draws, split into batches of at most eight textures so OpenGL 3.3 and WebGL 2 need no dynamic sampler array
// while keeping the host's back-to-front order.

namespace {
constexpr GLuint kParticleTextures = 8, kParticleDepthUnit = 8;
constexpr std::size_t kParticleTextureOffset = 36; // ParticleVertex::texture
constexpr std::uint32_t kParticleSlotMask = 0x0fffffffu;
} // namespace

void Renderer::prepare_particle_program() {
    if (particle_program) return;
    // Joined here: MSVC limits a whole literal to 64 KB.
    const std::string fragment =
        std::string(HAILSTONE_SHARED_SHADER) + HAILSTONE_LIGHTING_SHADER + HAILSTONE_PARTICLE_FRAG_SHADER;
    particle_program = shared_program(
        HAILSTONE_SHARED_VERTEX HAILSTONE_PARTICLE_VERT_SHADER HAILSTONE_SHARED_VERTEX_END, fragment.c_str());
    particle_slots = gl.GetUniformLocation(particle_program, "particle_slots[0]");
    const auto unit = [&](const char* name, GLuint n) {
        gl.Uniform1i(gl.GetUniformLocation(particle_program, name), static_cast<GLint>(n));
    };
    for (GLuint i = 0; i < kParticleTextures; ++i) {
        const char name[] = {'p', 'a', 'r', 't', 'i', 'c', 'l', 'e', '_', 't', static_cast<char>('0' + i), '\0'};
        unit(name, i);
    }
    unit("scene_depth", kParticleDepthUnit);
    prepare_shadow_samplers();

    gl.GenVertexArrays(1, &particle_vao);
    gl.GenBuffers(1, &particle_vertices);
    gl.BindVertexArray(particle_vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, particle_vertices);
    constexpr auto stride = static_cast<GLsizei>(Particles::kVertexBytes);
    for (GLuint i = 0; i < 6; ++i) gl.EnableVertexAttribArray(i);
    gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(0));
    gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(12));
    gl.VertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(20));
    gl.VertexAttribIPointer(3, 1, GL_UNSIGNED_INT, stride, reinterpret_cast<const void*>(kParticleTextureOffset));
    gl.VertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(40));
    gl.VertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(56));
    gl.BindVertexArray(geometry_vao);
}

void Renderer::prepare_particles(const Frame& frame) {
    particles = nullptr;
    const Particles* p = frame.particles;
    if (!p || !p->stream_count) return;
    const bool modern_scene = frame.effects != nullptr;
    if (p->stream_count > Particles::kMaxStreams || !p->vertices || !p->vertex_count ||
        p->vertex_count > Particles::kMaxVertices || !p->runs || !p->run_count || !p->textures || !p->texture_count ||
        p->texture_count > Particles::kMaxTextures)
        throw std::runtime_error("invalid particles");
    for (std::uint32_t i = 0; i < p->run_count; ++i) {
        const ParticleRun& r = p->runs[i];
        // The modern stream in the HDR scene, the classic quads in the classic one.
        if (r.pass > 2 || (r.pass == 0) != modern_scene || r.count % 3 ||
            std::uint64_t{r.first} + r.count > p->vertex_count)
            throw std::runtime_error("invalid particle run");
    }
    for (std::uint32_t i = 0; i < p->stream_count; ++i) {
        const ParticleStream& s = p->streams[i];
        if (s.draw_at > frame.count || std::uint64_t{s.first_run} + s.run_count > p->run_count)
            throw std::runtime_error("invalid particle stream");
    }
    for (std::uint32_t i = 0; i < p->texture_count; ++i) {
        if (textures.find(p->textures[i].id) == textures.end())
            throw std::runtime_error("invalid or expired particle texture");
    }
    prepare_particle_program();
    stream(GL_ARRAY_BUFFER, particle_vertices, p->vertices,
           std::size_t{p->vertex_count} * Particles::kVertexBytes);
    particles = p;
}

Status Renderer::draw_particles(std::uint32_t stream_index, bool modern_scene, std::uint32_t skip, Error& error) {
    if (!particles || stream_index >= particles->stream_count || (skip & kSkipParticles)) return Status::Ok;
    const Particles& p = *particles;
    const ParticleStream& s = p.streams[stream_index];
    if (!s.run_count) return Status::Ok;

    // The modern stream fades against the opaque scene's reverse-Z depth copy (made here when the zone did not).
    if (modern_scene && !zone_scene_depth) {
        if (auto status = copy_zone_scene(error); status != Status::Ok) return status;
    }

    gl.UseProgram(particle_program);
    gl.BindVertexArray(particle_vao);
    stream(GL_UNIFORM_BUFFER, blocks[PushBlock], s.push, sizeof(s.push));
    gl.BindBufferBase(GL_UNIFORM_BUFFER, PushBlock, blocks[PushBlock]);

    gl.Disable(GL_CULL_FACE);
    gl.Enable(GL_DEPTH_TEST);
    gl.DepthFunc(GL_LEQUAL);
    gl.DepthMask(GL_FALSE);
    gl.Enable(GL_BLEND);

    for (GLuint k = 0; k < kParticleTextures; ++k) gl.BindSampler(k, picture_sampler);
    if (modern_scene) {
        gl.ActiveTexture(GL_TEXTURE0 + kParticleDepthUnit);
        gl.BindTexture(GL_TEXTURE_2D, zone_scene_depth);
    }

    const auto* bytes = static_cast<const std::byte*>(p.vertices);
    const auto handle = [&](std::uint32_t slot) {
        const auto it = textures.find(p.textures[slot < p.texture_count ? slot : 0].id);
        return it == textures.end() ? GLuint{0} : it->second;
    };

    std::array<GLuint, kParticleTextures> bound{};
    std::array<std::uint32_t, kParticleTextures> uploaded_slots{};
    uploaded_slots.fill(0xffffffffu);
    std::array<std::uint32_t, kParticleTextures> slots{};
    std::uint32_t active_pass = ~0u;

    const auto flush = [&](std::uint32_t first, std::uint32_t count, std::uint32_t slot_count) {
        for (std::uint32_t k = slot_count; k < kParticleTextures; ++k) slots[k] = 0xffffffffu;
        if (slots != uploaded_slots) {
            uploaded_slots = slots;
            gl.Uniform4uiv(particle_slots, 2, slots.data());
        }
        for (std::uint32_t k = 0; k < slot_count; ++k) {
            const GLuint tex = handle(slots[k]);
            if (tex != bound[k]) {
                gl.ActiveTexture(GL_TEXTURE0 + k);
                gl.BindTexture(GL_TEXTURE_2D, bound[k] = tex);
            }
        }
        gl.DrawArrays(GL_TRIANGLES, static_cast<GLint>(first), static_cast<GLsizei>(count));
    };

    for (std::uint32_t r = s.first_run; r < s.first_run + s.run_count; ++r) {
        const ParticleRun& run = p.runs[r];
        if (!run.count) continue;
        if (run.pass != active_pass) {
            active_pass = run.pass;
            const GLenum src = run.pass == 0 ? GL_ONE : GL_SRC_ALPHA;
            const GLenum dst = run.pass == 2 ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA;
            // The scene's alpha is the AO's share: the modern stream and the blended quads take what they cover.
            gl.BlendFuncSeparate(src, dst, GL_ZERO, run.pass == 2 ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
        }
        std::uint32_t batch_first = run.first;
        std::uint32_t slot_count = 0;
        const std::uint32_t run_end = run.first + run.count;
        for (std::uint32_t at = run.first; at < run_end;) {
            const std::uint32_t step = std::min<std::uint32_t>(6u, run_end - at);
            std::uint32_t word = 0;
            std::memcpy(&word, bytes + std::size_t{at} * Particles::kVertexBytes + kParticleTextureOffset, sizeof(word));
            const std::uint32_t slot = word & kParticleSlotMask;
            bool found = false;
            for (std::uint32_t k = 0; k < slot_count; ++k) {
                if (slots[k] == slot) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                if (slot_count == kParticleTextures) {
                    flush(batch_first, at - batch_first, slot_count);
                    batch_first = at;
                    slot_count = 0;
                }
                slots[slot_count++] = slot;
            }
            at += step;
        }
        if (run_end > batch_first) flush(batch_first, run_end - batch_first, slot_count);
    }

    for (GLuint k = 0; k < kParticleTextures; ++k) {
        gl.BindSampler(k, 0);
        if (bound[k]) {
            gl.ActiveTexture(GL_TEXTURE0 + k);
            gl.BindTexture(GL_TEXTURE_2D, 0);
        }
    }
    if (modern_scene) {
        gl.ActiveTexture(GL_TEXTURE0 + kParticleDepthUnit);
        gl.BindTexture(GL_TEXTURE_2D, 0);
    }
    gl.ActiveTexture(GL_TEXTURE0);
    zone_done();
    return Status::Ok;
}
