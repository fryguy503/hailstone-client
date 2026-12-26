// Included by backend.cpp after post_passes.inc. The zone (rhi::Zone), drawn as the Vulkan renderer's ZoneRenderer
// draws it and with its shaders (zone.vert, zone.frag, zone_depth, zone_shadow, zone_mirror): the host's runs, each one
// indexed, instanced draw with its push block. The opaque runs at their place in the scene's draws, the copies of the
// opaque scene where the translucent runs begin, then those; the casters into the sun's shadow map and the reflection
// before them. What OpenGL 3.3 and WebGL 2 lack is made up here:
// - no storage buffers: the light grid, the lamp constants and the motion rows are textures (light_grid.glsl);
// - no sampler arrays indexed by a number: each run's textures are bound to samplers of their own, and the shader picks
//   one by its slot (zone_textures.glsl);
// - no push constants, first instance or base vertex: each run's push block is a range of one uniform buffer, and the
//   instance attributes start at its first instance.

namespace {
// The units zone_t0..zone_t8, then the rest of the zone's samplers.
constexpr GLuint kZoneMaterials = 9, kZoneGridUnit = 9, kZoneFrameUnit = 10, kZoneShadowUnit = 11,
                 kZoneLampUnit = 12, kZoneColorUnit = 13, kZoneDepthUnit = 14, kZoneCloudUnit = 15;
constexpr std::uint32_t kZoneTexels = 2048; // across zone_grid and zone_frame (light_grid.glsl zone_texel)
} // namespace

void Renderer::prepare_zone_programs() {
    if (zone_programs[0].id) return;
    const std::string shared = HAILSTONE_SHARED_SHADER;
    const std::string lighting = HAILSTONE_LIGHTING_SHADER;
    const std::string vertex = HAILSTONE_SHARED_VERTEX;
    const std::string end = HAILSTONE_SHARED_VERTEX_END;
    std::string surface_text = shared + lighting;
    for (const char* part : kZONE_FRAG_PARTS) surface_text += part;
    const auto build = [&](ZoneProgram kind, const std::string& vs, const std::string& fs) {
        auto& program = zone_programs[kind];
        program.id = shared_program(vs.c_str(), fs.c_str());
        const GLuint scene_block = gl.GetUniformBlockIndex(program.id, "Scene");
        if (scene_block != GL_INVALID_INDEX) gl.UniformBlockBinding(program.id, scene_block, SceneBlock);
        program.slots = gl.GetUniformLocation(program.id, "zone_slots[0]");
        program.at = gl.GetUniformLocation(program.id, "zone_at");
        program.lamp_shadows_at = gl.GetUniformLocation(program.id, "lamp_shadows_at");
        program.coverage = gl.GetUniformLocation(program.id, "kAlphaToCoverage");
        program.scene_pass = gl.GetUniformLocation(program.id, "kScenePass");
        const auto unit = [&](const char* name, GLuint n) {
            gl.Uniform1i(gl.GetUniformLocation(program.id, name), static_cast<GLint>(n));
        };
        for (GLuint i = 0; i < kZoneMaterials; ++i) {
            const char name[] = {'z', 'o', 'n', 'e', '_', 't', static_cast<char>('0' + i), '\0'};
            unit(name, i);
        }
        unit("zone_grid", kZoneGridUnit);
        unit("zone_frame", kZoneFrameUnit);
        unit("shadow_map", kZoneShadowUnit);
        unit("point_map", kZoneLampUnit);
        unit("scene_color", kZoneColorUnit);
        unit("scene_depth", kZoneDepthUnit);
        unit("cloud_shade", kZoneCloudUnit);
    };
    const std::string main_vertex = vertex + lighting + HAILSTONE_ZONE_VERT_SHADER + end;
    // Varyings meet by name here: zone.frag reads zone.vert's v_uv as v_uv_in (its v_uv is that moved by the relief).
    build(ZoneScene, vertex + "#define v_uv v_uv_in\n" + lighting + HAILSTONE_ZONE_VERT_SHADER + end, surface_text);
    build(ZoneDepthPass, main_vertex, shared + lighting + HAILSTONE_ZONE_DEPTH_SHADER);
    build(ZoneCaster, vertex + lighting + HAILSTONE_ZONE_SHADOW_VERT_SHADER + end,
          shared + HAILSTONE_ZONE_SHADOW_FRAG_SHADER);
    // HAILSTONE_CLIP_Y_UP turns y once more against HAILSTONE_SHARED_VERTEX_END, so a face's rows lie as Vulkan's do.
    build(ZoneLamp, vertex + "#define HAILSTONE_CLIP_Y_UP\n" + lighting + HAILSTONE_ZONE_POINT_SHADOW_VERT_SHADER + end,
          shared + HAILSTONE_ZONE_POINT_SHADOW_FRAG_SHADER);
    build(ZoneMirror, vertex + HAILSTONE_ZONE_MIRROR_VERT_SHADER + end, shared + HAILSTONE_ZONE_MIRROR_FRAG_SHADER);

    GLint alignment = 1;
    gl.GetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
    zone_push_stride = (sizeof(ZoneRun::push) + static_cast<std::size_t>(alignment) - 1) /
                       static_cast<std::size_t>(alignment) * static_cast<std::size_t>(alignment);
    gl.GenVertexArrays(1, &zone_vao);
    gl.GenBuffers(1, &zone_pushes);
    gl.GenBuffers(1, &zone_scene);
    gl.GenBuffers(1, &zone_caster_scene);
    gl.BindVertexArray(zone_vao);
    for (GLuint i = 0; i < 16; ++i) {
        if (i == 7) continue;
        gl.EnableVertexAttribArray(i);
        if (i >= 8 && i <= 14) gl.VertexAttribDivisor(i, 1);
    }
    prepare_zone_maps();
}

// What the zone's and the objects' shaders read besides their own textures: the light grid and frame textures, the
// samplers, and a one-texel far shadow map to stand in where there is no sun or lamp shadow map.
void Renderer::prepare_zone_maps() {
    if (zone_no_shadow) return;
    prepare_shadow_samplers();
    gl.GenTextures(1, &zone_grid);
    gl.GenTextures(1, &zone_frame);
    const float far_depth = 1.0f;
    gl.GenTextures(1, &zone_no_shadow);
    gl.BindTexture(GL_TEXTURE_2D_ARRAY, zone_no_shadow);
    gl.TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT32F, 1, 1, 1, 0, GL_DEPTH_COMPONENT, GL_FLOAT, &far_depth);
    gl.BindTexture(GL_TEXTURE_2D_ARRAY, 0);
}

// A texture of uvec4 texels, `rows` rows of them, bound on the active unit.
void Renderer::zone_data_texture(GLuint texture, std::uint32_t rows) {
    gl.BindTexture(GL_TEXTURE_2D, texture);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32UI, static_cast<GLsizei>(kZoneTexels), static_cast<GLsizei>(rows), 0,
                  GL_RGBA_INTEGER, GL_UNSIGNED_INT, nullptr);
}

// The light grid's three buffers copied into zone_grid, each from a row of its own. Kept while the host's buffers are
// the same ones: it makes them again when the lights change. The zone and the objects each have their grid, usually
// the same buffers; each draws after checking that the texture holds its own. zone_at[3] is the zone's, set by
// prepare_zone.
void Renderer::upload_zone_grid(const Buffer (&grid)[3]) {
    const std::array<std::uint64_t, 3> ids{grid[0].id, grid[1].id, grid[2].id};
    if (ids == zone_grid_ids && zone_grid_made) return;
    zone_at[0] = zone_at[1] = zone_at[2] = 0;
    std::array<const Storage*, 3> parts{};
    std::array<std::uint32_t, 3> texels{}, rows{};
    std::uint32_t total = 0;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (!ids[i]) continue;
        parts[i] = &raw_buffer(ids[i]);
        texels[i] = static_cast<std::uint32_t>((parts[i]->count + 15) / 16);
        rows[i] = (texels[i] + kZoneTexels - 1) / kZoneTexels;
        zone_at[i] = total * kZoneTexels;
        total += rows[i];
    }
    if (total > static_cast<std::uint32_t>(texture_limit)) throw std::runtime_error("the zone's light grid is too large");
    gl.ActiveTexture(GL_TEXTURE0 + kZoneGridUnit);
    if (!total) {
        // No lights: a header with no cells.
        zone_data_texture(zone_grid, 1);
        const std::array<std::uint32_t, 8> none{};
        gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, none.data());
    } else {
        zone_data_texture(zone_grid, total);
        std::uint32_t row = 0;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (!parts[i] || !texels[i]) continue;
            gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, parts[i]->object);
            const std::uint32_t whole = texels[i] / kZoneTexels, rest = texels[i] % kZoneTexels;
            if (whole)
                gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, static_cast<GLint>(row), static_cast<GLsizei>(kZoneTexels),
                                 static_cast<GLsizei>(whole), GL_RGBA_INTEGER, GL_UNSIGNED_INT, nullptr);
            if (rest)
                gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, static_cast<GLint>(row + whole), static_cast<GLsizei>(rest), 1,
                                 GL_RGBA_INTEGER, GL_UNSIGNED_INT,
                                 reinterpret_cast<const void*>(std::uintptr_t{whole} * kZoneTexels * 16));
            row += rows[i];
        }
        gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }
    gl.ActiveTexture(GL_TEXTURE0);
    zone_grid_ids = ids;
    zone_grid_made = true;
}

const Storage& Renderer::raw_buffer(std::uint64_t id) const {
    const auto found = buffers.find(id);
    if (found == buffers.end() || found->second.kind != BufferKind::Raw)
        throw std::runtime_error("invalid or expired zone buffer");
    return found->second;
}

// This frame's blocks, textures and push blocks, before anything draws.
void Renderer::prepare_zone(const Frame& frame) {
    zone = nullptr;
    const Zone* z = frame.zone;
    if (!z || !z->run_count) return;
    prepare_zone_programs();
    GLint block_limit = 0;
    gl.GetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &block_limit);
    if (!z->scene || z->scene_bytes > static_cast<std::uint32_t>(block_limit) || !z->textures || !z->texture_count ||
        !z->runs)
        throw std::runtime_error("invalid zone");
    raw_buffer(z->vertices.id);
    raw_buffer(z->instances.id);
    const auto indices = buffers.find(z->indices.id);
    if (indices == buffers.end() || indices->second.kind != BufferKind::Index)
        throw std::runtime_error("invalid zone indices");
    const auto range = [&](const ZoneRange& r) { return std::uint64_t{r.first} + r.count <= z->run_count; };
    if (z->lamp_face_count > Zone::kMaxLampFaces ||
        (z->lamp_face_count && (!frame.effects || !frame.effects->lamp_size || !frame.effects->lamp_cubes)))
        throw std::runtime_error("invalid zone lamp faces");
    for (std::uint32_t i = 0; i < z->lamp_face_count; ++i) {
        const auto& f = z->lamp_faces[i];
        if (!range(f.runs) || f.cube >= frame.effects->lamp_cubes || f.face >= kLampFaces || f.clear > 1)
            throw std::runtime_error("invalid zone lamp face");
    }
    if (z->grid[0].id) {
        if (!z->lamp_shadows || !z->lamp_shadow_bytes || z->lamp_shadow_bytes % 4 || !z->lamp_constants ||
            !z->lamp_constant_bytes || z->lamp_constant_bytes % 16)
            throw std::runtime_error("invalid zone light grid");
    }

    stream(GL_UNIFORM_BUFFER, zone_scene, z->scene, z->scene_bytes);
    if (z->cascade_count) stream(GL_UNIFORM_BUFFER, zone_caster_scene, z->caster_scene, z->caster_scene_bytes);
    zone_push_bytes.resize(zone_push_stride * z->run_count);
    for (std::uint32_t i = 0; i < z->run_count; ++i)
        std::memcpy(zone_push_bytes.data() + i * zone_push_stride, z->runs[i].push, sizeof(ZoneRun::push));
    stream(GL_UNIFORM_BUFFER, zone_pushes, zone_push_bytes.data(), zone_push_bytes.size());

    upload_zone_grid(z->grid);
    // The lamp constants, the motion rows, then the lamp shadow entries, each at a whole texel.
    const auto round16 = [](std::size_t n) { return (n + 15) & ~std::size_t{15}; };
    const std::size_t constants = z->grid[0].id ? z->lamp_constant_bytes : 0;
    const std::size_t motions = z->motions ? z->motion_bytes : 0;
    const std::size_t shadows = z->grid[0].id ? z->lamp_shadow_bytes : 0;
    const std::size_t motions_at = round16(constants);
    const std::size_t shadows_at = motions_at + round16(motions);
    const std::size_t texels = (shadows_at + round16(shadows)) / 16;
    const auto rows = static_cast<std::uint32_t>(std::max<std::size_t>((texels + kZoneTexels - 1) / kZoneTexels, 1));
    if (rows > static_cast<std::uint32_t>(texture_limit)) throw std::runtime_error("the zone's frame data is too large");
    zone_frame_data.assign(std::size_t{rows} * kZoneTexels * 4, 0);
    auto* bytes = reinterpret_cast<std::byte*>(zone_frame_data.data());
    if (constants) std::memcpy(bytes, z->lamp_constants, constants);
    if (motions) std::memcpy(bytes + motions_at, z->motions, motions);
    if (shadows) std::memcpy(bytes + shadows_at, z->lamp_shadows, shadows);
    zone_at[3] = static_cast<std::uint32_t>(motions_at / 16);
    zone_lamp_shadows_at = static_cast<std::uint32_t>(shadows_at / 16);
    gl.ActiveTexture(GL_TEXTURE0 + kZoneFrameUnit);
    zone_data_texture(zone_frame, rows);
    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(kZoneTexels), static_cast<GLsizei>(rows),
                     GL_RGBA_INTEGER, GL_UNSIGNED_INT, zone_frame_data.data());
    gl.ActiveTexture(GL_TEXTURE0);
    zone = z;
}

// `range`'s runs with the zone's state set up, `kind` for all of them but the depth pre-pass's in the scene. The bound
// target, viewport and scissor are the caller's. Leaves the state the module's own draws expect.
void Renderer::draw_zone_runs(const ZoneRange& range, ZoneProgram kind) {
    if (!zone || !range.count || std::uint64_t{range.first} + range.count > zone->run_count) return;
    const Zone& z = *zone;
    upload_zone_grid(z.grid); // the objects may have left theirs there
    const Storage& vertices = raw_buffer(z.vertices.id);
    const Storage& instances = raw_buffer(z.instances.id);
    const Storage& indices = buffers.at(z.indices.id);
    const auto handle = [&](std::uint32_t slot) {
        const auto found = textures.find(z.textures[slot < z.texture_count ? slot : 0].id);
        return found == textures.end() ? GLuint{0} : found->second;
    };

    gl.BindVertexArray(zone_vao);
    gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices.object);
    gl.BindBuffer(GL_ARRAY_BUFFER, vertices.object);
    constexpr auto stride = static_cast<GLsizei>(Zone::kVertexBytes);
    const auto attribute = [&](GLuint at, GLint size, GLenum type, bool normalised, GLsizei step, std::size_t offset) {
        gl.VertexAttribPointer(at, size, type, normalised ? GL_TRUE : GL_FALSE, step,
                               reinterpret_cast<const void*>(offset));
    };
    attribute(0, 3, GL_FLOAT, false, stride, 0);         // position
    attribute(1, 2, GL_SHORT, true, stride, 12);         // normal, octahedral
    attribute(2, 2, GL_FLOAT, false, stride, 16);        // uv
    attribute(3, 4, GL_UNSIGNED_BYTE, true, stride, 24); // colour
    attribute(4, 2, GL_FLOAT, false, stride, 28);        // uv2
    attribute(5, 4, GL_UNSIGNED_BYTE, true, stride, 36); // colour2
    attribute(6, 4, GL_FLOAT, false, stride, 40);        // light or sway
    attribute(15, 4, GL_BYTE, true, stride, 56);         // tangent
    gl.BindBuffer(GL_ARRAY_BUFFER, instances.object);

    gl.BindBufferBase(GL_UNIFORM_BUFFER, SceneBlock, kind == ZoneCaster ? zone_caster_scene : zone_scene);
    const auto fixed = [&](GLuint unit, GLenum target, GLuint texture) {
        gl.ActiveTexture(GL_TEXTURE0 + unit);
        gl.BindTexture(target, texture);
    };
    fixed(kZoneGridUnit, GL_TEXTURE_2D, zone_grid);
    fixed(kZoneFrameUnit, GL_TEXTURE_2D, zone_frame);
    // The casters draw into the shadow map: nothing of it is bound for them.
    const bool lit = kind == ZoneScene && zone_shadow_map;
    fixed(kZoneShadowUnit, GL_TEXTURE_2D_ARRAY, lit ? zone_shadow_map : zone_no_shadow);
    gl.BindSampler(kZoneShadowUnit, shadow_sampler);
    const bool lamp_lit = kind == ZoneScene && lamp_map;
    fixed(kZoneLampUnit, GL_TEXTURE_2D_ARRAY, lamp_lit ? lamp_map : zone_no_shadow);
    gl.BindSampler(kZoneLampUnit, shadow_sampler);
    fixed(kZoneColorUnit, GL_TEXTURE_2D, zone_scene_color);
    fixed(kZoneDepthUnit, GL_TEXTURE_2D, zone_scene_depth);
    fixed(kZoneCloudUnit, GL_TEXTURE_2D, zone_clouds);

    std::array<GLuint, kZoneMaterials> bound{};
    bound.fill(~0u); // whatever another pass left on the units
    std::array<std::uint32_t, 12> slots{};
    std::int64_t first_instance = -1;
    ZoneProgram used = kZonePrograms;
    int covering = -1; // unknown for the program in use
    int staged = -1;   // its kScenePass, likewise
    for (std::uint32_t i = range.first; i < range.first + range.count; ++i) {
        const ZoneRun& run = z.runs[i];
        if (!run.index_count || !run.instance_count) continue;
        if (std::uint64_t{run.first_index} + run.index_count > indices.count ||
            (std::uint64_t{run.first_instance} + run.instance_count) * Zone::kInstanceBytes > instances.count)
            throw std::runtime_error("invalid zone run");
        const bool depth_only = run.pass == kZonePassDepth || run.pass == kZonePassDepthSolid;
        const ZoneProgram program = kind == ZoneScene && depth_only ? ZoneDepthPass : kind;
        if (program != used) {
            used = program;
            gl.UseProgram(zone_programs[program].id);
            gl.Uniform4uiv(zone_programs[program].at, 1, zone_at.data());
            if (zone_programs[program].lamp_shadows_at >= 0)
                gl.Uniform1ui(zone_programs[program].lamp_shadows_at, zone_lamp_shadows_at);
            slots.fill(~0u); // set again for this program
            covering = -1;
            staged = -1;
        }
        // zone.frag's ZonePush: tex, tex2 (slot 4, mode, flags, the maps), params (its w the height map's slot).
        std::array<std::uint32_t, 12> named{};
        std::copy_n(run.push, 4, named.begin());
        named[4] = run.push[4];
        named[5] = run.push[7] & 0xffffu;
        named[6] = run.push[7] >> 16;
        named[7] = static_cast<std::uint32_t>(std::bit_cast<float>(run.push[11]) + 0.5f);
        named[8] = z.mirror_slot;
        // zone_mirror.frag's: the draw's slot in plane_slot.y.
        if (kind == ZoneMirror) named[0] = static_cast<std::uint32_t>(std::bit_cast<float>(run.push[17]));
        // Only the colour pass reads all of them; the others' alpha test reads tex.x.
        const GLuint units = program == ZoneScene ? kZoneMaterials : 1;
        if (named != slots) {
            slots = named;
            gl.Uniform4uiv(zone_programs[program].slots, 3, slots.data());
        }
        for (GLuint k = 0; k < units; ++k) {
            const GLuint texture = k == 8 && z.mirror.count && kind == ZoneScene && zone_reflection ? zone_reflection
                                                                                                  : handle(named[k]);
            if (texture != bound[k]) fixed(k, GL_TEXTURE_2D, bound[k] = texture);
        }

        if (run.first_instance != first_instance) {
            first_instance = run.first_instance;
            const std::size_t at = std::size_t{run.first_instance} * Zone::kInstanceBytes;
            for (GLuint row = 0; row < 7; ++row)
                attribute(8 + row, 4, GL_FLOAT, false, static_cast<GLsizei>(Zone::kInstanceBytes), at + row * 16);
        }
        gl.BindBufferRange(GL_UNIFORM_BUFFER, PushBlock, zone_pushes, static_cast<GLintptr>(i * zone_push_stride),
                           static_cast<GLsizeiptr>(sizeof(ZoneRun::push)));
        // The sun's and lamps' casters are drawn from both sides, as Vulkan's (thin walls and cards).
        if (run.two_sided || kind == ZoneCaster || kind == ZoneLamp) {
            gl.Disable(GL_CULL_FACE);
        } else {
            gl.Enable(GL_CULL_FACE);
            // The picture is upside down for OpenGL (kVertex), which turns a triangle's winding round, and the water's
            // reflection turns it round once more.
            gl.FrontFace((run.front_ccw != 0) != (kind == ZoneMirror) ? GL_CW : GL_CCW);
        }
        const bool blended = kind == ZoneScene && (run.pass == 1 || run.pass == 2);
        const bool equal = kind == ZoneScene && (run.pass == kZonePassEqual || run.pass == kZonePassFetched);
        // The pre-pass too: it leaves the depth of the samples the colour pass covers.
        if (const int cover = kind == ZoneScene && !blended && multisample.samples > 1; cover != covering) {
            covering = cover;
            cover_alpha(zone_programs[program].coverage, cover != 0);
        }
        if (const int stage = blended ? static_cast<int>(run.pass) : 0; stage != staged) {
            staged = stage;
            gl.Uniform1i(zone_programs[program].scene_pass, stage);
        }
        gl.ColorMask(!(depth_only && kind == ZoneScene), !(depth_only && kind == ZoneScene),
                     !(depth_only && kind == ZoneScene), !(depth_only && kind == ZoneScene));
        gl.Enable(GL_DEPTH_TEST);
        gl.DepthFunc(equal ? GL_EQUAL : GL_LEQUAL);
        gl.DepthMask(blended || equal ? GL_FALSE : GL_TRUE);
        if (blended) {
            gl.Enable(GL_BLEND);
            // The scene's alpha is the AO's share (ao_share.glsl): both take from it what they cover, a layer of the
            // ground keeps what its base wrote.
            const GLenum kept = run.ground_overlay ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA;
            if (run.pass == 1) gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, kept);
            else gl.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, kept);
        } else {
            gl.Disable(GL_BLEND);
        }
        gl.DrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(run.index_count), GL_UNSIGNED_INT,
                                 reinterpret_cast<const void*>(std::uintptr_t{run.first_index} * sizeof(std::uint32_t)),
                                 static_cast<GLsizei>(run.instance_count));
    }
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    gl.Disable(GL_CULL_FACE);
    gl.DepthFunc(GL_LEQUAL);
    gl.BindSampler(kZoneShadowUnit, 0);
    gl.BindSampler(kZoneLampUnit, 0);
    // Nothing left bound that a later pass draws into.
    for (const GLuint unit : {kZoneColorUnit, kZoneDepthUnit, kZoneCloudUnit}) fixed(unit, GL_TEXTURE_2D, 0);
    fixed(kZoneShadowUnit, GL_TEXTURE_2D_ARRAY, 0);
    fixed(kZoneLampUnit, GL_TEXTURE_2D_ARRAY, 0);
    fixed(8, GL_TEXTURE_2D, 0);
    gl.ActiveTexture(GL_TEXTURE0);
}

void Renderer::release_lamp_map() {
    if (lamp_copy_fbo) gl.DeleteFramebuffers(1, &lamp_copy_fbo);
    if (lamp_fbo) gl.DeleteFramebuffers(1, &lamp_fbo);
    if (lamp_map) gl.DeleteTextures(1, &lamp_map);
    lamp_map = lamp_fbo = lamp_copy_fbo = 0;
    lamp_size = lamp_cubes = 0;
}

// The zone lights' shadow map (rhi::Effects::lamp_size): lamp_cubes cubes of six 16-bit depth faces, kept between
// frames. Refuses when too large, out of memory or incomplete, then goes on without lamp shadows.
void Renderer::lamp_targets(const Effects& fx) {
    std::uint64_t copied = 0;
    if (fx.lamp_copy_count > Effects::kMaxLampCopies || fx.lamp_cubes > 64)
        throw std::runtime_error("invalid lamp copies");
    for (std::uint32_t c = 0; c < fx.lamp_copy_count; ++c) {
        const auto& copy = fx.lamp_copies[c];
        if (copy.from >= fx.lamp_cubes || copy.to >= fx.lamp_cubes || copy.from == copy.to)
            throw std::runtime_error("invalid lamp copy");
        const auto cubes = (std::uint64_t{1} << copy.from) | (std::uint64_t{1} << copy.to);
        if (copied & cubes) throw std::runtime_error("invalid lamp copy");
        copied |= cubes;
    }
    if (!fx.lamp_size || !fx.lamp_cubes || (fx.lamp_size == lamp_size && fx.lamp_cubes == lamp_cubes)) return;
    if (fx.lamp_size == lamp_refused_size && fx.lamp_cubes == lamp_refused_cubes) return;
    release_lamp_map();
    const std::uint32_t layers = fx.lamp_cubes * kLampFaces;
    if (fx.lamp_size > static_cast<std::uint32_t>(texture_limit) ||
        layers > static_cast<std::uint32_t>(layer_limit)) {
        lamp_refused_size = fx.lamp_size;
        lamp_refused_cubes = fx.lamp_cubes;
        return;
    }
    // Clear any earlier error before testing whether this allocation fits.
    for (GLenum err = gl.GetError(); err != GL_NO_ERROR && err != kContextLost; err = gl.GetError()) {}
    gl.GenTextures(1, &lamp_map);
    gl.BindTexture(GL_TEXTURE_2D_ARRAY, lamp_map);
    gl.TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const auto face_size = static_cast<GLsizei>(fx.lamp_size);
    gl.TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT16, face_size, face_size, static_cast<GLsizei>(layers), 0,
                  GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);
    gl.BindTexture(GL_TEXTURE_2D_ARRAY, 0);
    const GLenum alloc_err = gl.GetError();
    if (alloc_err == GL_OUT_OF_MEMORY) {
        release_lamp_map();
        lamp_refused_size = fx.lamp_size;
        lamp_refused_cubes = fx.lamp_cubes;
        return;
    }
    if (alloc_err != GL_NO_ERROR) {
        release_lamp_map();
        throw std::runtime_error("Could not create lamp shadow map");
    }
    gl.GenFramebuffers(1, &lamp_fbo);
    gl.GenFramebuffers(1, &lamp_copy_fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, lamp_fbo);
    gl.FramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, lamp_map, 0, 0);
    depth_only_target();
    const GLenum fbo_status = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    if (fbo_status != GL_FRAMEBUFFER_COMPLETE) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        release_lamp_map();
        lamp_refused_size = fx.lamp_size;
        lamp_refused_cubes = fx.lamp_cubes;
        return;
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, lamp_copy_fbo);
    depth_only_target();
    gl.BindFramebuffer(GL_FRAMEBUFFER, lamp_fbo);
    gl.Viewport(0, 0, face_size, face_size);
    gl.Disable(GL_SCISSOR_TEST);
    gl.DepthMask(GL_TRUE);
    for (std::uint32_t layer = 0; layer < layers; ++layer) {
        gl.FramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, lamp_map, 0, static_cast<GLint>(layer));
        gl.Clear(GL_DEPTH_BUFFER_BIT);
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    lamp_size = fx.lamp_size;
    lamp_cubes = fx.lamp_cubes;
    lamp_refused_size = lamp_refused_cubes = 0;
}

// The lights' shadow cubes (rhi::Effects::lamp_size's order), before the sun's shadow pass: the zone's faces cleared
// first, the cube copies, then the faces drawn over what they hold (the zone's moving parts, the objects, the
// characters).
void Renderer::draw_lamps(const Effects& fx) {
    if (!lamp_map) return;
    const bool zone_faces = zone && zone->lamp_face_count;
    const bool object_faces = objects && objects->lamp_face_count;
    const bool actor_faces = actors && actors->lamp_face_count;
    const std::uint32_t copies = std::min(fx.lamp_copy_count, Effects::kMaxLampCopies);
    if (!zone_faces && !object_faces && !actor_faces && !copies) return;

    const auto face_size = static_cast<GLsizei>(lamp_size);
    gl.BindFramebuffer(GL_FRAMEBUFFER, lamp_fbo);
    gl.Viewport(0, 0, face_size, face_size);
    gl.Disable(GL_SCISSOR_TEST);
    const auto face_target = [&](std::uint32_t cube, std::uint32_t face) {
        gl.FramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, lamp_map, 0,
                                   static_cast<GLint>(cube * kLampFaces + face));
    };
    const auto zone_round = [&](bool cleared) {
        if (!zone_faces) return;
        for (std::uint32_t i = 0; i < zone->lamp_face_count; ++i) {
            const auto& f = zone->lamp_faces[i];
            if ((f.clear != 0) != cleared || f.cube >= lamp_cubes) continue;
            face_target(f.cube, f.face);
            if (cleared) {
                gl.DepthMask(GL_TRUE);
                gl.Clear(GL_DEPTH_BUFFER_BIT);
            }
            if (f.runs.count) draw_zone_runs(f.runs, ZoneLamp);
        }
    };
    zone_round(true);

    if (copies) {
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, lamp_copy_fbo);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, lamp_fbo);
        for (std::uint32_t c = 0; c < copies; ++c) {
            const auto& copy = fx.lamp_copies[c];
            if (copy.from >= lamp_cubes || copy.to >= lamp_cubes) continue;
            for (std::uint32_t f = 0; f < kLampFaces; ++f) {
                gl.FramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, lamp_map, 0,
                                           static_cast<GLint>(copy.from * kLampFaces + f));
                gl.FramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, lamp_map, 0,
                                           static_cast<GLint>(copy.to * kLampFaces + f));
                gl.BlitFramebuffer(0, 0, face_size, face_size, 0, 0, face_size, face_size, GL_DEPTH_BUFFER_BIT,
                                   GL_NEAREST);
            }
        }
        gl.BindFramebuffer(GL_FRAMEBUFFER, lamp_fbo);
    }

    zone_round(false);

    if (object_faces) {
        for (std::uint32_t i = 0; i < objects->lamp_face_count; ++i) {
            const auto& f = objects->lamp_faces[i];
            if (f.cube >= lamp_cubes || !f.parts.count) continue;
            face_target(f.cube, f.face);
            draw_object_parts(f.parts, ObjectLamp);
        }
    }

    if (actor_faces) {
        for (std::uint32_t i = 0; i < actors->lamp_face_count; ++i) {
            const auto& f = actors->lamp_faces[i];
            if (f.cube >= lamp_cubes || !f.parts.count) continue;
            face_target(f.cube, f.face);
            draw_actor_parts(f.parts, ActorLamp);
        }
    }

    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    zone_done();
}

// The sun's casters, each cascade within its scissor (zone_shadow.vert takes its matrix from the Scene block, moved
// into its quarter of the map by the host), into the bound shadow map.
void Renderer::draw_zone_shadows() {
    if (!zone || !zone->cascade_count) return;
    gl.Enable(GL_SCISSOR_TEST);
    for (std::uint32_t i = 0; i < std::min(zone->cascade_count, Zone::kMaxCascades); ++i) {
        const auto& c = zone->cascades[i];
        if (!c.runs.count || !c.width || !c.height) continue;
        gl.Scissor(static_cast<GLint>(c.x), static_cast<GLint>(c.y), static_cast<GLsizei>(c.width),
                   static_cast<GLsizei>(c.height));
        draw_zone_runs(c.runs, ZoneCaster);
    }
    gl.Disable(GL_SCISSOR_TEST);
}

// The copies of the opaque scene the water reads, before the translucent runs: its colour and depth into `capture`,
// and the depth as reverse Z (rhi_reverse.frag), as zone.frag reads Vulkan's.
Status Renderer::copy_zone_scene(Error& error) {
    if (auto s = begin_pass(capture, view_w, view_h, false, error); s != Status::Ok) return s;
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, scene_draw); // resolves a multisampled scene
    gl.BlitFramebuffer(0, 0, view_w, view_h, 0, 0, view_w, view_h, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT,
                       GL_NEAREST);
    prepare_post();
    image(images[ReverseZ], view_w, view_h, GL_R32F);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_BLEND);
    gl.DepthMask(GL_FALSE);
    run_filter(filters[DepthCopy], images[ReverseZ], nullptr, 0, {capture.depth});
    zone_scene_color = capture.texture;
    zone_scene_depth = images[ReverseZ].texture;
    gl.BindFramebuffer(GL_FRAMEBUFFER, scene_draw);
    gl.Viewport(0, 0, view_w, view_h);
    gl.DepthMask(GL_TRUE);
    return Status::Ok;
}
