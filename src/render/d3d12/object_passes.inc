// Included by backend.cpp after zone_passes.inc. The world's objects (rhi::Objects, object_pipelines.inc), drawn as the
// Vulkan renderer's ObjectRenderer draws them (render/object_renderer.cpp draw_prepared, draw_layer): the host's parts,
// each one draw of its model with its push block, placed by its matrix in object.vert. The opaque parts after the
// zone's opaque runs and before the opaque characters, the blended and additive ones after the flora and before the
// translucent characters (Vulkan's order); the casters into the sun's cascades after the zone's and before the
// characters', and the reflection likewise.

void Renderer::prepare_objects(const Frame& frame, Slot& slot, UINT samples) {
    objects_ = nullptr;
    objects_opaque_drawn_ = objects_translucent_drawn_ = false;
    const Objects* o = frame.objects;
    if (!o || !o->part_count) return;
    if (!actor_supported_) {
        if (!object_refusal_logged_ && log_) {
            constexpr std::string_view text = "DX12: resource binding tier 1: the world's objects are not drawn";
            log_(2, text.data(), text.size());
        }
        object_refusal_logged_ = true;
        return;
    }
    const auto resolve = [&](UINT64 id, Kind kind) -> const Resource& {
        const auto index = static_cast<UINT>(id);
        if (!id || index >= resources_.size() || resources_[index].id != id || resources_[index].kind != kind)
            fail("invalid or expired object handle");
        return resources_[index];
    };
    // As the host checked them (render::Renderer::present): the module trusts no count it indexes with.
    const auto range = [&](const ObjectRange& r) { return UINT64{r.first} + r.count <= o->part_count; };
    if (!o->parts || !o->matrices || !o->matrix_bytes || o->matrix_bytes % Objects::kMatrixBytes ||
        o->matrix_bytes > UINT64{Objects::kMatrixBytes} * Objects::kMaxInstances || !o->lighting ||
        !o->lighting_bytes || o->lighting_bytes % 16 || !o->textures || !o->texture_count ||
        o->texture_count > Objects::kMaxTextures || o->opaque_at > frame.count || o->translucent_at > frame.count ||
        o->opaque_at > o->translucent_at || !range(o->opaque) || !range(o->translucent) || !range(o->mirror) ||
        o->cascade_count > Objects::kMaxCascades || (o->mirror.count && !frame.effects) ||
        (o->cascade_count && (!frame.effects || !frame.effects->shadow_size)))
        fail("invalid objects");
    for (UINT i = 0; i < o->cascade_count; ++i) {
        const auto& c = o->cascades[i];
        if (!range(c.parts) || UINT64{c.x} + c.width > frame.effects->shadow_size ||
            UINT64{c.y} + c.height > frame.effects->shadow_size)
            fail("invalid object cascade");
    }
    if (o->lamp_face_count > Objects::kMaxLampFaces ||
        (o->lamp_face_count && (!frame.effects || !frame.effects->lamp_size || !frame.effects->lamp_cubes)))
        fail("invalid object lamp faces");
    for (UINT i = 0; i < o->lamp_face_count; ++i) {
        const auto& f = o->lamp_faces[i];
        if (!range(f.parts) || f.cube >= frame.effects->lamp_cubes || f.face >= kLampFaces)
            fail("invalid object lamp face");
    }
    const UINT matrices = o->matrix_bytes / Objects::kMatrixBytes;
    for (UINT i = 0; i < o->part_count; ++i) {
        const auto& part = o->parts[i];
        const auto& vertices = resolve(part.vertices.id, Kind::Raw);
        const auto& indices = resolve(part.indices.id, Kind::Indices);
        if (part.pass > 2 || part.two_sided > 1 || part.front_ccw > 1 || !vertices.size || vertices.size % Objects::kVertexBytes ||
            part.push[Objects::kPushInstance] >= matrices ||
            UINT64{part.first_index} + part.index_count > indices.size / sizeof(UINT))
            fail("invalid object part");
    }
    for (UINT i = 0; i < o->texture_count; ++i) resolve(o->textures[i].id, Kind::Texture);
    if (o->grid[0].id) {
        for (const auto& g : o->grid) resolve(g.id, Kind::Raw);
        if (!o->lamp_shadows || !o->lamp_shadow_bytes || o->lamp_shadow_bytes % 4 || !o->lamp_constants ||
            !o->lamp_constant_bytes || o->lamp_constant_bytes % 16)
            fail("invalid object light grid");
    }

    const bool modern = frame.effects != nullptr;
    for (const auto* r : {&o->opaque, &o->translucent})
        for (UINT i = r->first; i < r->first + r->count; ++i)
            object_pipelines_.ensure(device_.Get(), o->parts[i].pass, modern, samples,
                                     ObjectPipelines::cull(o->parts[i]));
    if (o->cascade_count) object_pipelines_.ensure_shadow(device_.Get(), sun_depth_.depth);
    if (o->lamp_face_count && lamp_map_) object_pipelines_.ensure_lamp(device_.Get());
    if (o->mirror.count) object_pipelines_.ensure_mirror(device_.Get());

    const auto view = [&](UINT index) {
        auto cpu = views_->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(index) * stride_;
        return cpu;
    };
    // This slot's copies (retired with it before this frame reuses them).
    const auto fill = [&](Allocation& to, const void* data, UINT64 bytes) {
        const UINT64 rounded = (bytes + 255) & ~UINT64{255};
        if (to.capacity < rounded) {
            staging_.put(std::move(to));
            to = acquire_buffer(rounded, D3D12_HEAP_TYPE_UPLOAD);
        }
        if (data) std::memcpy(to.mapped, data, static_cast<std::size_t>(bytes));
    };
    const auto raw = [&](ID3D12Resource* buffer, UINT64 bytes, UINT index) {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.NumElements = buffer ? static_cast<UINT>(bytes / 4) : 1;
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        device_->CreateShaderResourceView(buffer, &desc, view(index));
    };
    const UINT index = static_cast<UINT>(&slot - slots_.data());
    const UINT first = kObjectViews + kObjectSlotViews * index;
    // t0, t1: the matrices (sized to the frame's, object.vert's models.length()) and the lighting.
    fill(slot.object_matrices, o->matrices, o->matrix_bytes);
    fill(slot.object_lighting, o->lighting, o->lighting_bytes);
    raw(slot.object_matrices.gpu.Get(), o->matrix_bytes, first);
    raw(slot.object_lighting.gpu.Get(), o->lighting_bytes, first + 1);
    // t1..t6 space2: the zone's grid and this frame's entries and constants; null views without a grid (dims 0).
    const UINT grid = first + ObjectPipelines::kBuffers;
    if (o->grid[0].id) {
        for (UINT g = 0; g < 3; ++g) {
            const auto& buffer = resources_[static_cast<UINT>(o->grid[g].id)];
            raw(buffer.storage.gpu.Get(), buffer.size, grid + g);
        }
        fill(slot.object_lamp_shadows, o->lamp_shadows, o->lamp_shadow_bytes);
        fill(slot.object_lamp_constants, o->lamp_constants, o->lamp_constant_bytes);
        raw(slot.object_lamp_shadows.gpu.Get(), o->lamp_shadow_bytes, grid + 4);
        raw(slot.object_lamp_constants.gpu.Get(), o->lamp_constant_bytes, grid + 5);
    } else {
        for (UINT g = 0; g < 6; ++g) raw(nullptr, 0, grid + g);
    }
    raw(nullptr, 0, grid + 3); // t4 space2, which the objects do not read

    // The textures: this slot's table, its entries made again where the host's slots changed since its last frame.
    auto& made = object_images_[index];
    const UINT images = kObjectImages + Objects::kMaxTextures * index;
    const UINT rewrite = std::max(o->texture_count, object_image_counts_[index]);
    const auto image_view = [&](ID3D12Resource* image, UINT at) {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = kColor;
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Texture2D.MipLevels = 1;
        if (image) {
            desc.Texture2D.MipLevels = image->GetDesc().MipLevels;
            desc.Format = image->GetDesc().Format; // RGBA8 or a block format (rhi::TextureFormat)
        }
        device_->CreateShaderResourceView(image, &desc, view(at));
    };
    for (UINT i = 0; i < rewrite; ++i) {
        const UINT64 id = i < o->texture_count ? o->textures[i].id : 0;
        if (made[i] == id) continue;
        image_view(id ? resources_[static_cast<UINT>(id)].storage.gpu.Get() : nullptr, images + i);
        made[i] = id;
    }
    if (object_image_counts_[index] == 0 && o->texture_count < Objects::kMaxTextures) {
        // The slot's first frame: the rest of its range null, so no entry names what a texture freed held.
        for (UINT i = o->texture_count; i < Objects::kMaxTextures; ++i) image_view(nullptr, images + i);
    }
    object_image_counts_[index] = o->texture_count;

    // t0, t3, t4 space1: the sun's atlas as a one-slice array, the water map (none here) and the lights' cubes (the
    // lamp map). Made again only when the atlas or the lamp map changes, after the frames that read the old views.
    ID3D12Resource* shadow = modern && atlas_ ? shadow_.image.Get() : nullptr;
    const UINT lamp = modern && lamp_map_ ? lamp_generation_ : 0u;
    if (!object_shadow_made_ || shadow != object_shadow_ || lamp != object_lamp_) {
        wait(sequence_);
        for (UINT i = 0; i < ObjectPipelines::kShadowViews; ++i) {
            if (i == 4) {
                lamp_view(view(kObjectShadow + i), modern);
                continue;
            }
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = sun_depth_.view;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2DArray.MipLevels = 1;
            desc.Texture2DArray.ArraySize = 1;
            device_->CreateShaderResourceView(i == 0 ? shadow : nullptr, &desc, view(kObjectShadow + i));
        }
        object_shadow_ = shadow;
        object_lamp_ = lamp;
        object_shadow_made_ = true;
    }
    objects_ = o;
}

// The objects' root signature and tables. `lit`: the colour passes' space1 and space2 too (the shadow pass draws into
// the atlas those views read, and its shaders read neither).
void Renderer::bind_objects(const Slot& slot, bool lit) {
    auto* cmd = list();
    const UINT index = static_cast<UINT>(&slot - slots_.data());
    const auto gpu = [&](UINT at) {
        auto handle = views_->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(at) * stride_;
        return handle;
    };
    cmd->SetGraphicsRootSignature(object_pipelines_.root.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT first = kObjectViews + kObjectSlotViews * index;
    cmd->SetGraphicsRootDescriptorTable(ObjectPipelines::Buffers, gpu(first));
    cmd->SetGraphicsRootDescriptorTable(ObjectPipelines::Images, gpu(kObjectImages + Objects::kMaxTextures * index));
    if (!lit) return;
    cmd->SetGraphicsRootDescriptorTable(ObjectPipelines::Shadows, gpu(kObjectShadow));
    cmd->SetGraphicsRootDescriptorTable(ObjectPipelines::Grid, gpu(first + ObjectPipelines::kBuffers));
}

// `range`'s parts, each with its pipeline (`pipeline` for all of them when given), its buffers and its push block
// (`jittered`: its view moved by the frame's jitter, as the scene's draws are).
void Renderer::draw_object_parts(const ObjectRange& range, ID3D12PipelineState* pipeline, bool jittered, bool modern,
                                 UINT samples) {
    auto* cmd = list();
    const auto& o = *objects_;
    ID3D12PipelineState* bound = nullptr;
    UINT64 bound_vertices = 0, bound_indices = 0;
    for (UINT i = range.first; i < range.first + range.count; ++i) {
        const auto& part = o.parts[i];
        if (!part.index_count) continue;
        auto* program = pipeline ? pipeline
                                 : object_pipelines_.programs[ObjectPipelines::slot(part.pass, modern, samples,
                                                                                    ObjectPipelines::cull(part))]
                                       .Get();
        if (program != bound) {
            cmd->SetPipelineState(program);
            bound = program;
        }
        if (part.vertices.id != bound_vertices) {
            const auto& vertices = resources_[static_cast<UINT>(part.vertices.id)];
            const D3D12_VERTEX_BUFFER_VIEW vb{vertices.storage.gpu->GetGPUVirtualAddress(), vertices.size,
                                              Objects::kVertexBytes};
            cmd->IASetVertexBuffers(0, 1, &vb);
            bound_vertices = part.vertices.id;
        }
        if (part.indices.id != bound_indices) {
            const auto& indices = resources_[static_cast<UINT>(part.indices.id)];
            const D3D12_INDEX_BUFFER_VIEW ib{indices.storage.gpu->GetGPUVirtualAddress(), indices.size,
                                             DXGI_FORMAT_R32_UINT};
            cmd->IASetIndexBuffer(&ib);
            bound_indices = part.indices.id;
        }
        if (jittered) {
            // The push block's view_proj (its first 16 words, column by column): clip x and y moved by w.
            std::uint32_t push[32];
            std::memcpy(push, part.push, sizeof(push));
            float matrix[16];
            std::memcpy(matrix, push, sizeof(matrix));
            for (int c = 0; c < 16; c += 4) {
                matrix[c] += jitter_x_ * matrix[c + 3];
                matrix[c + 1] += jitter_y_ * matrix[c + 3];
            }
            std::memcpy(push, matrix, sizeof(matrix));
            cmd->SetGraphicsRoot32BitConstants(ObjectPipelines::Push, 32, push, 0);
        } else {
            cmd->SetGraphicsRoot32BitConstants(ObjectPipelines::Push, 32, part.push, 0);
        }
        cmd->DrawIndexedInstanced(part.index_count, 1, part.first_index, 0, 0);
    }
}

// The scene's parts at a hook (scene_hooks): the opaque or the blended and additive ones, into the scene's targets.
void Renderer::draw_objects(const ObjectRange& range) {
    auto* cmd = list();
    const auto& bind = scene_bind_;
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &full);
    cmd->OMSetRenderTargets(1, &bind.color, FALSE, &bind.depth->attachment);
    bind_objects(*bind.slot, true);
    draw_object_parts(range, nullptr, plan_.temporal, bind.modern, bind.samples);
}

// The casters into the sun's atlas, after the zone's (draw): each cascade within its scissor, its push block's matrix
// already moved into its quarter by the host.
void Renderer::draw_object_shadows(const Slot& slot) {
    auto* cmd = list();
    const auto& o = *objects_;
    bind_objects(slot, false);
    for (UINT c = 0; c < o.cascade_count; ++c) {
        const auto& cascade = o.cascades[c];
        if (!cascade.parts.count || !cascade.width || !cascade.height) continue;
        const auto x = static_cast<LONG>(cascade.x), y = static_cast<LONG>(cascade.y);
        const D3D12_RECT clip{x, y, x + static_cast<LONG>(cascade.width), y + static_cast<LONG>(cascade.height)};
        cmd->RSSetScissorRects(1, &clip);
        draw_object_parts(cascade.parts, object_pipelines_.shadow.Get(), false, true, 1);
    }
}

// The reflection, after the zone's reflected draws (draw), into the mirror's targets as they are bound.
void Renderer::draw_object_mirror(const Slot& slot) {
    auto* cmd = list();
    const D3D12_RECT full{0, 0, static_cast<LONG>(std::max(1u, width_ / 2)),
                          static_cast<LONG>(std::max(1u, height_ / 2))};
    cmd->RSSetScissorRects(1, &full);
    bind_objects(slot, false);
    draw_object_parts(objects_->mirror, object_pipelines_.mirror.Get(), false, true, 1);
}
