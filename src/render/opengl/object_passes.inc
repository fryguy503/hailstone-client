// Included by backend.cpp after zone_passes.inc. The world's objects (rhi::Objects: doors and ground objects), drawn
// as the Vulkan renderer's ObjectRenderer draws them and with its shaders (object.vert, object.frag, object_shadow.*,
// object_mirror.vert with dynamic_mirror.frag): the scene's opaque and translucent parts, the sun's casters and the
// reflection. What OpenGL 3.3 and WebGL 2 lack is made up here:
// - no storage buffers: each part's model matrix is bound in the Instances uniform block beside its push block, and the
//   light grid and lamp constants are textures (light_grid.glsl), sharing the zone's grid units;
// - no sampler arrays indexed by a number: each part's textures are bound by role to object_t0..object_t4
//   (object_textures.glsl);
// - no push constants: all parts' push blocks and matrices live in one uniform buffer, bound per draw with
//   BindBufferRange.

namespace {
constexpr GLuint kObjectTextures = 5; // object_t0..object_t4: base, native, pack normal, pack roughness, environment
} // namespace

void Renderer::prepare_object_programs() {
    if (object_programs[0].id) return;
    const std::string shared = HAILSTONE_SHARED_SHADER;
    const std::string lighting = HAILSTONE_LIGHTING_SHADER;
    const std::string vertex = HAILSTONE_SHARED_VERTEX;
    const std::string end = HAILSTONE_SHARED_VERTEX_END;
    std::string fragment_text = shared + lighting;
    for (const char* part : kOBJECT_FRAG_PARTS) fragment_text += part;
    const auto build = [&](ObjectProgram kind, const std::string& vs, const std::string& fs) {
        auto& program = object_programs[kind];
        program.id = shared_program(vs.c_str(), fs.c_str());
        program.at = gl.GetUniformLocation(program.id, "zone_at");
        program.lamp_shadows_at = gl.GetUniformLocation(program.id, "lamp_shadows_at");
        program.coverage = gl.GetUniformLocation(program.id, "kAlphaToCoverage");
        program.scene_pass = gl.GetUniformLocation(program.id, "kScenePass");
        const auto unit = [&](const char* name, GLuint n) {
            gl.Uniform1i(gl.GetUniformLocation(program.id, name), static_cast<GLint>(n));
        };
        for (GLuint i = 0; i < kObjectTextures; ++i) {
            const char name[] = {'o', 'b', 'j', 'e', 'c', 't', '_', 't', static_cast<char>('0' + i), '\0'};
            unit(name, i);
        }
        unit("zone_grid", kZoneGridUnit);
        unit("zone_frame", kZoneFrameUnit);
        unit("shadow_map", kZoneShadowUnit);
        unit("point_map", kZoneLampUnit);
    };
    build(ObjectScene, vertex + HAILSTONE_OBJECT_VERT_SHADER + end, fragment_text);
    build(ObjectCaster, vertex + HAILSTONE_OBJECT_SHADOW_VERT_SHADER + end, shared + HAILSTONE_OBJECT_SHADOW_FRAG_SHADER);
    // HAILSTONE_CLIP_Y_UP turns y once more against HAILSTONE_SHARED_VERTEX_END, so a face's rows lie as Vulkan's do.
    build(ObjectLamp,
          vertex + "#define HAILSTONE_CLIP_Y_UP\n" + lighting + HAILSTONE_OBJECT_POINT_SHADOW_VERT_SHADER + end,
          shared + HAILSTONE_OBJECT_POINT_SHADOW_FRAG_SHADER);
    build(ObjectMirror, vertex + HAILSTONE_OBJECT_MIRROR_VERT_SHADER + end, shared + HAILSTONE_OBJECT_MIRROR_FRAG_SHADER);

    GLint alignment = 1;
    gl.GetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
    const auto align = static_cast<std::size_t>(std::max(alignment, 1));
    const auto round_up = [align](std::size_t size) { return (size + align - 1) / align * align; };
    object_push_stride = round_up(sizeof(ObjectPart::push));
    object_matrix_stride = round_up(Objects::kMatrixBytes);

    gl.GenVertexArrays(1, &object_vao);
    gl.GenBuffers(1, &object_pushes);
    gl.GenBuffers(1, &object_lighting);
    gl.GenTextures(1, &object_frame);
    gl.BindVertexArray(object_vao);
    for (const GLuint at : {0u, 1u, 2u, 4u}) gl.EnableVertexAttribArray(at);
    prepare_zone_maps();
}

// This frame's lighting, push blocks, model matrices and lamp constants, before anything draws.
void Renderer::prepare_objects(const Frame& frame) {
    objects = nullptr;
    const Objects* o = frame.objects;
    if (!o || !o->part_count) return;
    prepare_object_programs();
    GLint block_limit = 0;
    gl.GetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &block_limit);
    const auto range = [&](const ObjectRange& r) { return std::uint64_t{r.first} + r.count <= o->part_count; };
    if (!o->parts || !o->matrices || !o->matrix_bytes || o->matrix_bytes % Objects::kMatrixBytes ||
        o->matrix_bytes > std::uint64_t{Objects::kMatrixBytes} * Objects::kMaxInstances || !o->lighting ||
        !o->lighting_bytes || o->lighting_bytes % 16 || o->lighting_bytes > static_cast<std::uint32_t>(block_limit) ||
        !o->textures || !o->texture_count || o->texture_count > Objects::kMaxTextures || o->opaque_at > frame.count ||
        o->translucent_at > frame.count || o->opaque_at > o->translucent_at || !range(o->opaque) ||
        !range(o->translucent) || !range(o->mirror) || o->cascade_count > Objects::kMaxCascades ||
        (o->mirror.count && !frame.effects) || (o->cascade_count && (!frame.effects || !frame.effects->shadow_size)))
        throw std::runtime_error("invalid objects");
    for (std::uint32_t i = 0; i < o->cascade_count; ++i) {
        const auto& c = o->cascades[i];
        if (!range(c.parts) || std::uint64_t{c.x} + c.width > frame.effects->shadow_size ||
            std::uint64_t{c.y} + c.height > frame.effects->shadow_size)
            throw std::runtime_error("invalid object cascade");
    }
    if (o->lamp_face_count > Objects::kMaxLampFaces ||
        (o->lamp_face_count && (!frame.effects || !frame.effects->lamp_size || !frame.effects->lamp_cubes)))
        throw std::runtime_error("invalid object lamp faces");
    for (std::uint32_t i = 0; i < o->lamp_face_count; ++i) {
        const auto& f = o->lamp_faces[i];
        if (!range(f.parts) || f.cube >= frame.effects->lamp_cubes || f.face >= kLampFaces)
            throw std::runtime_error("invalid object lamp face");
    }
    const std::uint32_t matrices = o->matrix_bytes / Objects::kMatrixBytes;
    for (std::uint32_t i = 0; i < o->part_count; ++i) {
        const auto& part = o->parts[i];
        const auto vb = buffers.find(part.vertices.id);
        const auto ib = buffers.find(part.indices.id);
        if (vb == buffers.end() || vb->second.kind != BufferKind::Raw ||
            ib == buffers.end() || ib->second.kind != BufferKind::Index)
            throw std::runtime_error("invalid or expired object buffer");
        if (part.pass > 2 || part.two_sided > 1 || part.front_ccw > 1 || !vb->second.count ||
            vb->second.count % Objects::kVertexBytes || part.push[Objects::kPushInstance] >= matrices ||
            std::uint64_t{part.first_index} + part.index_count > ib->second.count)
            throw std::runtime_error("invalid object part");
    }
    for (std::uint32_t i = 0; i < o->texture_count; ++i) {
        if (textures.find(o->textures[i].id) == textures.end())
            throw std::runtime_error("invalid or expired object texture");
    }
    if (o->grid[0].id) {
        for (const auto& g : o->grid) raw_buffer(g.id);
        if (!o->lamp_shadows || !o->lamp_shadow_bytes || o->lamp_shadow_bytes % 4 || !o->lamp_constants ||
            !o->lamp_constant_bytes || o->lamp_constant_bytes % 16)
            throw std::runtime_error("invalid object light grid");
    }

    stream(GL_UNIFORM_BUFFER, object_lighting, o->lighting, o->lighting_bytes);
    const std::size_t part_stride = object_push_stride + object_matrix_stride;
    object_push_bytes.resize(part_stride * o->part_count);
    const auto* matrix_bytes = static_cast<const std::byte*>(o->matrices);
    for (std::uint32_t i = 0; i < o->part_count; ++i) {
        std::byte* at = object_push_bytes.data() + i * part_stride;
        std::memcpy(at, o->parts[i].push, sizeof(ObjectPart::push));
        std::memcpy(at + object_push_stride,
                    matrix_bytes + std::size_t{o->parts[i].push[Objects::kPushInstance]} * Objects::kMatrixBytes,
                    Objects::kMatrixBytes);
    }
    stream(GL_UNIFORM_BUFFER, object_pushes, object_push_bytes.data(), object_push_bytes.size());

    // The lamp constants from texel 0, then the lamp shadow entries (zone_at.w is unused by the objects).
    const auto round16 = [](std::size_t n) { return (n + 15) & ~std::size_t{15}; };
    const std::size_t constants = o->grid[0].id ? o->lamp_constant_bytes : 0;
    const std::size_t shadows = o->grid[0].id ? o->lamp_shadow_bytes : 0;
    const std::size_t shadows_at = round16(constants);
    const std::size_t texels = (shadows_at + round16(shadows)) / 16;
    const auto rows = static_cast<std::uint32_t>(std::max<std::size_t>((texels + kZoneTexels - 1) / kZoneTexels, 1));
    if (rows > static_cast<std::uint32_t>(texture_limit))
        throw std::runtime_error("the objects' frame data is too large");
    object_frame_data.assign(std::size_t{rows} * kZoneTexels * 4, 0);
    auto* bytes = reinterpret_cast<std::byte*>(object_frame_data.data());
    if (constants) std::memcpy(bytes, o->lamp_constants, constants);
    if (shadows) std::memcpy(bytes + shadows_at, o->lamp_shadows, shadows);
    object_lamp_shadows_at = static_cast<std::uint32_t>(shadows_at / 16);
    gl.ActiveTexture(GL_TEXTURE0 + kZoneFrameUnit);
    zone_data_texture(object_frame, rows);
    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(kZoneTexels), static_cast<GLsizei>(rows),
                     GL_RGBA_INTEGER, GL_UNSIGNED_INT, object_frame_data.data());
    gl.ActiveTexture(GL_TEXTURE0);
    objects = o;
}

// `range`'s parts with `kind`'s program and state. The bound target, viewport and scissor are the caller's. Leaves
// the state the module's other draws expect (the caller calls zone_done()).
void Renderer::draw_object_parts(const ObjectRange& range, ObjectProgram kind) {
    if (!objects || !range.count || std::uint64_t{range.first} + range.count > objects->part_count) return;
    const Objects& o = *objects;
    upload_zone_grid(o.grid); // the zone may have left its own there
    const auto handle = [&](std::uint32_t slot) {
        const auto found = textures.find(o.textures[slot < o.texture_count ? slot : 0].id);
        return found == textures.end() ? GLuint{0} : found->second;
    };
    const auto fixed = [&](GLuint unit, GLenum target, GLuint texture) {
        gl.ActiveTexture(GL_TEXTURE0 + unit);
        gl.BindTexture(target, texture);
    };

    gl.UseProgram(object_programs[kind].id);
    if (object_programs[kind].at >= 0) {
        const std::array<std::uint32_t, 4> at{zone_at[0], zone_at[1], zone_at[2], 0};
        gl.Uniform4uiv(object_programs[kind].at, 1, at.data());
    }
    if (object_programs[kind].lamp_shadows_at >= 0)
        gl.Uniform1ui(object_programs[kind].lamp_shadows_at, object_lamp_shadows_at);
    gl.BindVertexArray(object_vao);
    gl.BindBufferBase(GL_UNIFORM_BUFFER, LightingBlock, object_lighting);
    fixed(kZoneGridUnit, GL_TEXTURE_2D, zone_grid);
    fixed(kZoneFrameUnit, GL_TEXTURE_2D, object_frame);
    // The casters draw into the shadow map: nothing of it is bound for them.
    const bool lit = kind == ObjectScene && zone_shadow_map;
    fixed(kZoneShadowUnit, GL_TEXTURE_2D_ARRAY, lit ? zone_shadow_map : zone_no_shadow);
    gl.BindSampler(kZoneShadowUnit, shadow_sampler);
    const bool lamp_lit = kind == ObjectScene && lamp_map;
    fixed(kZoneLampUnit, GL_TEXTURE_2D_ARRAY, lamp_lit ? lamp_map : zone_no_shadow);
    gl.BindSampler(kZoneLampUnit, shadow_sampler);

    gl.Enable(GL_DEPTH_TEST);
    gl.DepthFunc(GL_LEQUAL);
    if (kind == ObjectCaster) {
        gl.Enable(GL_POLYGON_OFFSET_FILL);
        gl.PolygonOffset(1.75f, 1.0f);
    }

    const std::size_t part_stride = object_push_stride + object_matrix_stride;
    std::array<GLuint, kObjectTextures> bound{};
    bound.fill(~0u); // whatever another pass left on the units
    std::uint64_t bound_vertices = 0, bound_indices = 0;
    int covering = -1; // unknown for this program
    int staged = -1;   // its kScenePass, likewise
    for (std::uint32_t i = range.first; i < range.first + range.count; ++i) {
        const ObjectPart& part = o.parts[i];
        if (!part.index_count) continue;
        if (kind == ObjectScene) {
            const std::array<std::uint32_t, kObjectTextures> slots{
                part.push[Objects::kPushTexture] & 0xffffu,
                part.push[Objects::kPushTexture] >> 16,
                part.push[Objects::kPushMaps] & 0xffffu,
                part.push[Objects::kPushMaps] >> 16,
                part.push[31] >> 16,
            };
            for (GLuint k = 0; k < kObjectTextures; ++k) {
                const GLuint texture = handle(slots[k]);
                if (texture != bound[k]) fixed(k, GL_TEXTURE_2D, bound[k] = texture);
            }
        } else {
            const GLuint texture = handle(part.push[Objects::kPushTexture]);
            if (texture != bound[0]) fixed(0, GL_TEXTURE_2D, bound[0] = texture);
        }

        if (part.vertices.id != bound_vertices) {
            bound_vertices = part.vertices.id;
            gl.BindBuffer(GL_ARRAY_BUFFER, buffers.at(bound_vertices).object);
            constexpr auto stride = static_cast<GLsizei>(Objects::kVertexBytes);
            gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t{0}));
            gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t{12}));
            gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t{24}));
            gl.VertexAttribPointer(4, 4, GL_BYTE, GL_TRUE, stride, reinterpret_cast<const void*>(std::uintptr_t{32}));
        }
        if (part.indices.id != bound_indices) {
            bound_indices = part.indices.id;
            gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers.at(bound_indices).object);
        }

        const std::size_t base = i * part_stride;
        gl.BindBufferRange(GL_UNIFORM_BUFFER, PushBlock, object_pushes, static_cast<GLintptr>(base),
                           static_cast<GLsizeiptr>(sizeof(ObjectPart::push)));
        gl.BindBufferRange(GL_UNIFORM_BUFFER, InstancesBlock, object_pushes,
                           static_cast<GLintptr>(base + object_push_stride),
                           static_cast<GLsizeiptr>(Objects::kMatrixBytes));

        if (kind != ObjectScene || part.two_sided) {
            gl.Disable(GL_CULL_FACE);
        } else {
            gl.Enable(GL_CULL_FACE);
            // The picture is upside down for OpenGL (HAILSTONE_SHARED_VERTEX_END), which turns winding round.
            gl.FrontFace(part.front_ccw ? GL_CW : GL_CCW);
        }
        const bool blended = kind == ObjectScene && part.pass != 0;
        if (const int cover = kind == ObjectScene && !blended && multisample.samples > 1; cover != covering) {
            covering = cover;
            cover_alpha(object_programs[kind].coverage, cover != 0);
        }
        if (const int stage = blended ? static_cast<int>(part.pass) : 0; stage != staged) {
            staged = stage;
            gl.Uniform1i(object_programs[kind].scene_pass, stage);
        }
        gl.DepthMask(blended ? GL_FALSE : GL_TRUE);
        if (blended) {
            gl.Enable(GL_BLEND);
            // The scene's alpha is the AO's share (ao_share.glsl): both take from it what they cover.
            const GLenum src = part.pass == 1 ? GL_SRC_ALPHA : GL_ONE;
            const GLenum dst = part.pass == 1 ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE;
            gl.BlendFuncSeparate(src, dst, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
        } else {
            gl.Disable(GL_BLEND);
        }
        gl.DrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(part.index_count), GL_UNSIGNED_INT,
                                 reinterpret_cast<const void*>(std::uintptr_t{part.first_index} * sizeof(std::uint32_t)),
                                 1);
    }

    gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    if (kind == ObjectCaster) gl.Disable(GL_POLYGON_OFFSET_FILL);
    gl.Disable(GL_CULL_FACE);
    gl.DepthFunc(GL_LEQUAL);
    gl.DepthMask(GL_TRUE);
    gl.BindSampler(kZoneShadowUnit, 0);
    gl.BindSampler(kZoneLampUnit, 0);
    fixed(kZoneShadowUnit, GL_TEXTURE_2D_ARRAY, 0);
    fixed(kZoneLampUnit, GL_TEXTURE_2D_ARRAY, 0);
    gl.ActiveTexture(GL_TEXTURE0);
}

// The sun's casters, each cascade within its scissor (its push block's matrix already moved into its quarter of the
// map by the host), into the bound shadow map.
void Renderer::draw_object_shadows() {
    if (!objects || !objects->cascade_count) return;
    gl.Enable(GL_SCISSOR_TEST);
    for (std::uint32_t i = 0; i < std::min(objects->cascade_count, Objects::kMaxCascades); ++i) {
        const auto& c = objects->cascades[i];
        if (!c.parts.count || !c.width || !c.height) continue;
        gl.Scissor(static_cast<GLint>(c.x), static_cast<GLint>(c.y), static_cast<GLsizei>(c.width),
                   static_cast<GLsizei>(c.height));
        draw_object_parts(c.parts, ObjectCaster);
    }
    gl.Disable(GL_SCISSOR_TEST);
}

// The reflection, after the zone's reflected draws, into the mirror's targets as they are bound.
void Renderer::draw_object_mirror() {
    if (!objects || !objects->mirror.count) return;
    draw_object_parts(objects->mirror, ObjectMirror);
}
