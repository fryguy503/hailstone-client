// Included by backend.cpp after object_passes.inc. The characters (rhi::Actors), drawn as the Vulkan renderer's
// ActorRenderer draws them and with its shaders (actor.vert, actor.frag, actor_shadow.*, actor_point_shadow.*,
// actor_mirror.*): the scene's opaque and translucent parts, the sun's casters, the lamps' cubes and the reflection.
// What OpenGL 3.3 and WebGL 2 lack is made up here:
// - no storage buffers: the bone matrices live in an RGBA32F texture (actor_bones.glsl), each part's surface and lamp
//   record live in the Instances uniform block beside its push block, and the light grid and lamp constants are
//   textures (light_grid.glsl), sharing the zone's grid units;
// - no sampler arrays indexed by a number: each part's textures are bound by role to actor_t0..actor_t6
//   (actor_textures.glsl);
// - no push constants: all parts' push blocks and Instances blocks live in one uniform buffer and the views in another,
//   bound per draw with BindBufferRange.

namespace {
constexpr GLuint kActorTextures = 7; // actor_t0..actor_t6: colour, second, native, environment, coverage, normal, rough
constexpr GLuint kActorBonesUnit = 8;
constexpr std::uint32_t kActorBoneRow = 512, kActorBoneTexels = kActorBoneRow * 4; // 2048 RGBA32F texels across
// render::SceneLighting (shaders/lighting.glsl SCENE_LIGHTING_FIELDS: 746 vec4s), render::ActorSurface (6 vec4s),
// render::ActorLampRecord (18 vec4s/uvec4s) and render::kActorLampSlots (this module does not link GLM).
constexpr std::size_t kActorSceneLightingBytes = 746 * 16;
constexpr std::size_t kActorSurfaceBytes = 96;
constexpr std::size_t kActorLampRecordBytes = 288;
constexpr std::size_t kActorInstanceBytes = kActorSurfaceBytes + kActorLampRecordBytes;
constexpr std::uint32_t kActorLampSlots = 65536;
constexpr std::size_t kActorLampTableBytes = std::size_t{kActorLampSlots} * sizeof(std::uint32_t);
} // namespace

void Renderer::prepare_actor_state() {
    if (actor_vao) return;
    GLint alignment = 1;
    gl.GetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
    const auto align = static_cast<std::size_t>(std::max(alignment, 1));
    const auto round_up = [align](std::size_t size) { return (size + align - 1) / align * align; };
    actor_push_stride = round_up(sizeof(ActorPart::push));
    actor_instance_stride = round_up(kActorInstanceBytes);
    actor_view_stride = round_up(Actors::kViewBytes);

    gl.GenVertexArrays(1, &actor_vao);
    gl.GenBuffers(1, &actor_pushes);
    gl.GenBuffers(1, &actor_views);
    gl.GenBuffers(1, &actor_lighting);
    gl.GenTextures(1, &actor_bones);
    gl.GenTextures(1, &actor_frame);
    gl.BindVertexArray(actor_vao);
    for (GLuint at = 0; at < 7; ++at) gl.EnableVertexAttribArray(at);
    prepare_zone_maps();
}

// Each variant is compiled when first used, since linking all seven at once stalls a browser frame.
void Renderer::prepare_actor_program(ActorProgram kind) {
    auto& program = actor_programs[kind];
    if (program.id) return;
    const std::string shared = HAILSTONE_SHARED_SHADER;
    const std::string lighting = HAILSTONE_LIGHTING_SHADER;
    const std::string vertex = HAILSTONE_SHARED_VERTEX;
    const std::string end = HAILSTONE_SHARED_VERTEX_END;

    const auto set_const = [](std::string& text, const char* from, const char* to) {
        const auto pos = text.find(from);
        if (pos == std::string::npos) throw std::runtime_error("missing actor shader constant");
        text.replace(pos, std::strlen(from), to);
    };

    std::string vs, fs;
    switch (kind) {
    case ActorScene:
    case ActorAdditive:
    case ActorSceneLamps:
    case ActorAdditiveLamps:
        vs = vertex + HAILSTONE_ACTOR_VERT_SHADER + end;
        fs = shared + lighting;
        for (const char* part : kACTOR_FRAG_PARTS) fs += part;
        if (kind == ActorAdditive || kind == ActorAdditiveLamps)
            set_const(fs, "kAdditive = false", "kAdditive = true");
        if (kind == ActorSceneLamps || kind == ActorAdditiveLamps)
            set_const(fs, "kLampSum = false", "kLampSum = true");
        break;
    case ActorCaster:
        vs = vertex + HAILSTONE_ACTOR_SHADOW_VERT_SHADER + end;
        fs = shared + lighting + HAILSTONE_ACTOR_SHADOW_FRAG_SHADER;
        break;
    case ActorLamp:
        // HAILSTONE_CLIP_Y_UP turns y once more against HAILSTONE_SHARED_VERTEX_END, so a face's rows lie as Vulkan's do.
        vs = vertex + "#define HAILSTONE_CLIP_Y_UP\n" + lighting + HAILSTONE_ACTOR_POINT_SHADOW_VERT_SHADER + end;
        fs = shared + lighting + HAILSTONE_ACTOR_POINT_SHADOW_FRAG_SHADER;
        break;
    case ActorMirror:
        vs = vertex + HAILSTONE_ACTOR_MIRROR_VERT_SHADER + end;
        fs = shared + HAILSTONE_ACTOR_MIRROR_FRAG_SHADER;
        break;
    case kActorPrograms:
        return;
    }

    program.id = shared_program(vs.c_str(), fs.c_str());
    program.at = gl.GetUniformLocation(program.id, "zone_at");
    program.lamp_shadows_at = gl.GetUniformLocation(program.id, "lamp_shadows_at");
    program.coverage = gl.GetUniformLocation(program.id, "kAlphaToCoverage");
    program.scene_pass = gl.GetUniformLocation(program.id, "kScenePass");
    program.bone_count = gl.GetUniformLocation(program.id, "actor_bone_count");
    const auto unit = [&](const char* name, GLuint n) {
        const GLint loc = gl.GetUniformLocation(program.id, name);
        if (loc >= 0) gl.Uniform1i(loc, static_cast<GLint>(n));
    };
    for (GLuint i = 0; i < kActorTextures; ++i) {
        const char name[] = {'a', 'c', 't', 'o', 'r', '_', 't', static_cast<char>('0' + i), '\0'};
        unit(name, i);
    }
    unit("actor_bones", kActorBonesUnit);
    unit("zone_grid", kZoneGridUnit);
    unit("zone_frame", kZoneFrameUnit);
    unit("shadow_map", kZoneShadowUnit);
    unit("point_map", kZoneLampUnit);
}

// This frame's bones, lighting, per-part push/surface/lamp records, views and lamp constants, before anything draws.
void Renderer::prepare_actors(const Frame& frame) {
    actors = nullptr;
    const Actors* a = frame.actors;
    if (!a || !a->part_count) return;
    prepare_actor_state();
    GLint block_limit = 0;
    gl.GetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &block_limit);
    const auto range = [&](const ActorRange& r) { return std::uint64_t{r.first} + r.count <= a->part_count; };
    if (!a->parts || !a->bones || !a->bone_bytes || a->bone_bytes % Actors::kBoneBytes ||
        a->bone_bytes > std::uint64_t{Actors::kBoneBytes} * Actors::kMaxBones || !a->lighting ||
        a->lighting_bytes < kActorSceneLightingBytes || a->lighting_bytes % 16 ||
        kActorSceneLightingBytes > static_cast<std::uint32_t>(block_limit) ||
        (a->lamps && (!a->lamp_bytes || a->lamp_bytes % 4)) || !a->views || !a->view_count ||
        a->view_count > Actors::kMaxViews || !a->textures || !a->texture_count ||
        a->texture_count > Actors::kMaxTextures || a->opaque_at > frame.count || a->translucent_at > frame.count ||
        !range(a->opaque) || !range(a->translucent) || !range(a->mirror) || a->cascade_count > Actors::kMaxCascades ||
        (a->mirror.count && !frame.effects) || (a->cascade_count && (!frame.effects || !frame.effects->shadow_size)))
        throw std::runtime_error("invalid actors");
    for (std::uint32_t i = 0; i < a->cascade_count; ++i) {
        const auto& c = a->cascades[i];
        if (!range(c.parts) || std::uint64_t{c.x} + c.width > frame.effects->shadow_size ||
            std::uint64_t{c.y} + c.height > frame.effects->shadow_size)
            throw std::runtime_error("invalid actor cascade");
    }
    if (a->lamp_face_count > Actors::kMaxLampFaces ||
        (a->lamp_face_count && (!frame.effects || !frame.effects->lamp_size || !frame.effects->lamp_cubes)))
        throw std::runtime_error("invalid actor lamp faces");
    for (std::uint32_t i = 0; i < a->lamp_face_count; ++i) {
        const auto& f = a->lamp_faces[i];
        if (!range(f.parts) || f.cube >= frame.effects->lamp_cubes || f.face >= kLampFaces)
            throw std::runtime_error("invalid actor lamp face");
    }
    for (std::uint32_t i = 0; i < a->part_count; ++i) {
        const auto& part = a->parts[i];
        const auto vb = buffers.find(part.vertices.id);
        const auto ib = buffers.find(part.indices.id);
        if (vb == buffers.end() || vb->second.kind != BufferKind::Raw ||
            ib == buffers.end() || ib->second.kind != BufferKind::Index)
            throw std::runtime_error("invalid or expired actor buffer");
        if (part.view >= a->view_count || part.pass > 2 || part.two_sided > 1 || part.front_ccw > 1 ||
            !vb->second.count || vb->second.count % Actors::kVertexBytes ||
            std::uint64_t{part.first_index} + part.index_count > ib->second.count)
            throw std::runtime_error("invalid actor part");
    }
    for (std::uint32_t i = 0; i < a->texture_count; ++i) {
        if (textures.find(a->textures[i].id) == textures.end())
            throw std::runtime_error("invalid or expired actor texture");
    }
    if (a->grid[0].id) {
        for (const auto& g : a->grid) raw_buffer(g.id);
        if (!a->lamp_shadows || !a->lamp_shadow_bytes || a->lamp_shadow_bytes % 4 || !a->lamp_constants ||
            !a->lamp_constant_bytes || a->lamp_constant_bytes % 16)
            throw std::runtime_error("invalid actor light grid");
    }

    // The frame's bone matrices in an RGBA32F texture (four columns a bone, 512 bones a row).
    const std::uint32_t bones_count = a->bone_bytes / Actors::kBoneBytes;
    const std::uint32_t bone_rows = (bones_count + kActorBoneRow - 1) / kActorBoneRow;
    if (bone_rows > static_cast<std::uint32_t>(texture_limit))
        throw std::runtime_error("the characters' bones are too large");
    gl.ActiveTexture(GL_TEXTURE0 + kActorBonesUnit);
    gl.BindTexture(GL_TEXTURE_2D, actor_bones);
    if (bone_rows > actor_bone_rows) {
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast<GLsizei>(kActorBoneTexels),
                      static_cast<GLsizei>(bone_rows), 0, GL_RGBA, GL_FLOAT, nullptr);
        actor_bone_rows = bone_rows;
    }
    const std::uint32_t whole = bones_count / kActorBoneRow, rest = bones_count % kActorBoneRow;
    const auto* bone_floats = static_cast<const float*>(a->bones);
    if (whole)
        gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(kActorBoneTexels), static_cast<GLsizei>(whole),
                         GL_RGBA, GL_FLOAT, bone_floats);
    if (rest)
        gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, static_cast<GLint>(whole), static_cast<GLsizei>(rest * 4), 1, GL_RGBA,
                         GL_FLOAT, bone_floats + std::size_t{whole} * kActorBoneRow * 16);
    gl.ActiveTexture(GL_TEXTURE0);
    actor_bone_count = bones_count;

    // SceneLighting alone in Lighting; each part gets its own ActorSurface and ActorLampRecord in Instances.
    stream(GL_UNIFORM_BUFFER, actor_lighting, a->lighting, kActorSceneLightingBytes);
    const auto* lighting_bytes = static_cast<const std::byte*>(a->lighting);
    const std::size_t surface_count = (a->lighting_bytes - kActorSceneLightingBytes) / kActorSurfaceBytes;
    const auto* lamp_bytes = static_cast<const std::byte*>(a->lamps);
    const std::size_t lamp_record_count =
        a->lamps && a->lamp_bytes > kActorLampTableBytes
            ? (a->lamp_bytes - kActorLampTableBytes) / kActorLampRecordBytes
            : 0;
    const std::size_t part_stride = actor_push_stride + actor_instance_stride;
    actor_push_bytes.assign(part_stride * a->part_count, std::byte{0});
    for (std::uint32_t i = 0; i < a->part_count; ++i) {
        const ActorPart& part = a->parts[i];
        std::byte* at = actor_push_bytes.data() + i * part_stride;
        std::memcpy(at, part.push, sizeof(ActorPart::push));
        std::byte* inst = at + actor_push_stride;
        const float mat_z = std::bit_cast<float>(part.push[6]);
        const std::uint32_t surface_index =
            mat_z >= 0.0f && mat_z < 65536.0f ? (static_cast<std::uint32_t>(mat_z) & 4095u) : 0u;
        if (surface_index < surface_count)
            std::memcpy(inst, lighting_bytes + kActorSceneLightingBytes + std::size_t{surface_index} * kActorSurfaceBytes,
                        kActorSurfaceBytes);
        std::byte* lamp_dst = inst + kActorSurfaceBytes;
        bool copied_lamp = false;
        if (lamp_record_count) {
            const std::uint32_t slot = std::min(part.push[1], kActorLampSlots - 1u);
            std::uint32_t record_index = 0;
            std::memcpy(&record_index, lamp_bytes + std::size_t{slot} * sizeof(std::uint32_t), sizeof(record_index));
            if (record_index < lamp_record_count) {
                std::memcpy(lamp_dst,
                            lamp_bytes + kActorLampTableBytes + std::size_t{record_index} * kActorLampRecordBytes,
                            kActorLampRecordBytes);
                copied_lamp = true;
            }
        }
        if (!copied_lamp) {
            const std::uint32_t none = ~std::uint32_t{0};
            std::memcpy(lamp_dst, &none, sizeof(none));
        }
    }
    stream(GL_UNIFORM_BUFFER, actor_pushes, actor_push_bytes.data(), actor_push_bytes.size());

    actor_view_bytes.resize(actor_view_stride * a->view_count);
    const auto* view_src = static_cast<const std::byte*>(a->views);
    for (std::uint32_t v = 0; v < a->view_count; ++v)
        std::memcpy(actor_view_bytes.data() + v * actor_view_stride, view_src + std::size_t{v} * Actors::kViewBytes,
                    Actors::kViewBytes);
    stream(GL_UNIFORM_BUFFER, actor_views, actor_view_bytes.data(), actor_view_bytes.size());

    // The lamp constants from texel 0, then the lamp shadow entries (zone_at.w is unused by the characters).
    const auto round16 = [](std::size_t n) { return (n + 15) & ~std::size_t{15}; };
    const std::size_t constants = a->grid[0].id ? a->lamp_constant_bytes : 0;
    const std::size_t shadows = a->grid[0].id ? a->lamp_shadow_bytes : 0;
    const std::size_t shadows_at = round16(constants);
    const std::size_t texels = (shadows_at + round16(shadows)) / 16;
    const auto rows = static_cast<std::uint32_t>(std::max<std::size_t>((texels + kZoneTexels - 1) / kZoneTexels, 1));
    if (rows > static_cast<std::uint32_t>(texture_limit))
        throw std::runtime_error("the characters' frame data is too large");
    actor_frame_data.assign(std::size_t{rows} * kZoneTexels * 4, 0);
    auto* bytes = reinterpret_cast<std::byte*>(actor_frame_data.data());
    if (constants) std::memcpy(bytes, a->lamp_constants, constants);
    if (shadows) std::memcpy(bytes + shadows_at, a->lamp_shadows, shadows);
    actor_lamp_shadows_at = static_cast<std::uint32_t>(shadows_at / 16);
    gl.ActiveTexture(GL_TEXTURE0 + kZoneFrameUnit);
    zone_data_texture(actor_frame, rows);
    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(kZoneTexels), static_cast<GLsizei>(rows),
                     GL_RGBA_INTEGER, GL_UNSIGNED_INT, actor_frame_data.data());
    gl.ActiveTexture(GL_TEXTURE0);
    actors = a;
}

// `range`'s parts with `kind`'s program and state (`ActorScene` picks the additive and lamp-sum variants per part).
// The bound target, viewport and scissor are the caller's. Leaves the state the module's other draws expect (the
// caller calls zone_done()).
void Renderer::draw_actor_parts(const ActorRange& range, ActorProgram kind) {
    if (!actors || !range.count || std::uint64_t{range.first} + range.count > actors->part_count) return;
    const Actors& a = *actors;
    const bool scene_pass = kind == ActorScene;
    if (scene_pass) upload_zone_grid(a.grid);
    const auto handle = [&](std::uint32_t slot) {
        const auto found = textures.find(a.textures[slot < a.texture_count ? slot : 0].id);
        return found == textures.end() ? GLuint{0} : found->second;
    };
    const auto fixed = [&](GLuint unit, GLenum target, GLuint texture) {
        gl.ActiveTexture(GL_TEXTURE0 + unit);
        gl.BindTexture(target, texture);
    };

    gl.BindVertexArray(actor_vao);
    gl.BindBufferBase(GL_UNIFORM_BUFFER, LightingBlock, actor_lighting);
    fixed(kActorBonesUnit, GL_TEXTURE_2D, actor_bones);
    if (scene_pass) {
        fixed(kZoneGridUnit, GL_TEXTURE_2D, zone_grid);
        fixed(kZoneFrameUnit, GL_TEXTURE_2D, actor_frame);
        const bool lit = zone_shadow_map != 0;
        fixed(kZoneShadowUnit, GL_TEXTURE_2D_ARRAY, lit ? zone_shadow_map : zone_no_shadow);
        gl.BindSampler(kZoneShadowUnit, shadow_sampler);
        const bool lamp_lit = lamp_map != 0;
        fixed(kZoneLampUnit, GL_TEXTURE_2D_ARRAY, lamp_lit ? lamp_map : zone_no_shadow);
        gl.BindSampler(kZoneLampUnit, shadow_sampler);
    }

    gl.Enable(GL_DEPTH_TEST);
    gl.DepthFunc(GL_LEQUAL);
    if (kind == ActorCaster) {
        gl.Enable(GL_POLYGON_OFFSET_FILL);
        gl.PolygonOffset(1.75f, 1.0f);
    }

    const std::size_t part_stride = actor_push_stride + actor_instance_stride;
    std::array<GLuint, kActorTextures> bound{};
    bound.fill(~0u);
    std::uint64_t bound_vertices = 0, bound_indices = 0;
    std::uint32_t bound_view = ~std::uint32_t{0};
    ActorProgram used = kActorPrograms;
    const bool lamps = a.lamps != nullptr;
    int covering = -1; // unknown for the program in use
    int staged = -1;   // its kScenePass, likewise
    for (std::uint32_t i = range.first; i < range.first + range.count; ++i) {
        const ActorPart& part = a.parts[i];
        if (!part.index_count) continue;
        const ActorProgram program = !scene_pass ? kind
                                   : part.pass == 2 ? (lamps ? ActorAdditiveLamps : ActorAdditive)
                                                    : (lamps ? ActorSceneLamps : ActorScene);
        if (program != used) {
            used = program;
            covering = -1;
            staged = -1;
            prepare_actor_program(program);
            const ActorShader& shader = actor_programs[program];
            gl.UseProgram(shader.id);
            if (shader.at >= 0) {
                const std::array<std::uint32_t, 4> at{zone_at[0], zone_at[1], zone_at[2], 0};
                gl.Uniform4uiv(shader.at, 1, at.data());
            }
            if (shader.lamp_shadows_at >= 0) gl.Uniform1ui(shader.lamp_shadows_at, actor_lamp_shadows_at);
            if (shader.bone_count >= 0) gl.Uniform1ui(shader.bone_count, actor_bone_count);
        }

        const std::size_t base = i * part_stride;
        if (scene_pass) {
            std::uint32_t surface_slots[4]{};
            std::memcpy(surface_slots, actor_push_bytes.data() + base + actor_push_stride + 16, sizeof(surface_slots));
            const std::array<std::uint32_t, kActorTextures> slots{
                part.push[0] & 0xffffu,
                part.push[3] & 0xffffu,
                surface_slots[0],
                surface_slots[1],
                surface_slots[3],
                part.push[3] >> 16,
                part.push[0] >> 16,
            };
            for (GLuint k = 0; k < kActorTextures; ++k) {
                const GLuint texture = handle(slots[k]);
                if (texture != bound[k]) fixed(k, GL_TEXTURE_2D, bound[k] = texture);
            }
        } else {
            const GLuint texture = handle(part.push[0]);
            if (texture != bound[0]) fixed(0, GL_TEXTURE_2D, bound[0] = texture);
        }

        if (part.vertices.id != bound_vertices) {
            bound_vertices = part.vertices.id;
            gl.BindBuffer(GL_ARRAY_BUFFER, buffers.at(bound_vertices).object);
            constexpr auto stride = static_cast<GLsizei>(Actors::kVertexBytes);
            gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t{0}));
            gl.VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t{12}));
            gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t{24}));
            gl.VertexAttribIPointer(3, 4, GL_UNSIGNED_SHORT, stride, reinterpret_cast<const void*>(std::uintptr_t{32}));
            gl.VertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t{40}));
            gl.VertexAttribPointer(5, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(std::uintptr_t{56}));
            gl.VertexAttribPointer(6, 4, GL_BYTE, GL_TRUE, stride, reinterpret_cast<const void*>(std::uintptr_t{64}));
        }
        if (part.indices.id != bound_indices) {
            bound_indices = part.indices.id;
            gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers.at(bound_indices).object);
        }
        if (part.view != bound_view) {
            bound_view = part.view;
            gl.BindBufferRange(GL_UNIFORM_BUFFER, ActorViewBlock, actor_views,
                               static_cast<GLintptr>(part.view * actor_view_stride),
                               static_cast<GLsizeiptr>(Actors::kViewBytes));
        }
        gl.BindBufferRange(GL_UNIFORM_BUFFER, PushBlock, actor_pushes, static_cast<GLintptr>(base),
                           static_cast<GLsizeiptr>(sizeof(ActorPart::push)));
        gl.BindBufferRange(GL_UNIFORM_BUFFER, InstancesBlock, actor_pushes,
                           static_cast<GLintptr>(base + actor_push_stride),
                           static_cast<GLsizeiptr>(kActorInstanceBytes));

        if (!scene_pass || part.two_sided) {
            gl.Disable(GL_CULL_FACE);
        } else {
            gl.Enable(GL_CULL_FACE);
            // The picture is upside down for OpenGL (HAILSTONE_SHARED_VERTEX_END), which turns winding round.
            gl.FrontFace(part.front_ccw ? GL_CW : GL_CCW);
        }
        const bool blended = scene_pass && part.pass != 0;
        if (const int cover = scene_pass && !blended && multisample.samples > 1; cover != covering) {
            covering = cover;
            cover_alpha(actor_programs[used].coverage, cover != 0);
        }
        if (const int stage = blended ? static_cast<int>(part.pass) : 0; stage != staged) {
            staged = stage;
            gl.Uniform1i(actor_programs[used].scene_pass, stage);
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
    if (kind == ActorCaster) gl.Disable(GL_POLYGON_OFFSET_FILL);
    gl.Disable(GL_CULL_FACE);
    gl.DepthFunc(GL_LEQUAL);
    gl.DepthMask(GL_TRUE);
    if (scene_pass) {
        gl.BindSampler(kZoneShadowUnit, 0);
        gl.BindSampler(kZoneLampUnit, 0);
        fixed(kZoneShadowUnit, GL_TEXTURE_2D_ARRAY, 0);
        fixed(kZoneLampUnit, GL_TEXTURE_2D_ARRAY, 0);
    }
    fixed(kActorBonesUnit, GL_TEXTURE_2D, 0);
    gl.ActiveTexture(GL_TEXTURE0);
}

// The sun's casters, each cascade within its scissor (its view's matrix already moved into its quarter of the map by
// the host), into the bound shadow map.
void Renderer::draw_actor_shadows() {
    if (!actors || !actors->cascade_count) return;
    gl.Enable(GL_SCISSOR_TEST);
    for (std::uint32_t i = 0; i < std::min(actors->cascade_count, Actors::kMaxCascades); ++i) {
        const auto& c = actors->cascades[i];
        if (!c.parts.count || !c.width || !c.height) continue;
        gl.Scissor(static_cast<GLint>(c.x), static_cast<GLint>(c.y), static_cast<GLsizei>(c.width),
                   static_cast<GLsizei>(c.height));
        draw_actor_parts(c.parts, ActorCaster);
    }
    gl.Disable(GL_SCISSOR_TEST);
}

// The reflection, after the objects' reflected draws, into the mirror's targets as they are bound.
void Renderer::draw_actor_mirror() {
    if (!actors || !actors->mirror.count) return;
    draw_actor_parts(actors->mirror, ActorMirror);
}
