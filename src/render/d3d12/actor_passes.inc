// Included by backend.cpp after flora_passes.inc. The characters (rhi::Actors, actor_pipelines.inc), drawn as the
// Vulkan renderer's ActorRenderer draws them (render/actor_renderer.cpp record, draw_layer): the host's parts, each one
// draw of its mesh with its push block and its view's record, skinned by the frame's bones in actor.vert. The opaque
// parts and then the blended and additive ones at their places in the scene's draws, the casters into the sun's
// cascades after the zone's, and the reflection after the zone's reflected draws.

void Renderer::prepare_actors(const Frame& frame, Slot& slot, UINT samples) {
    actors_ = nullptr;
    actors_opaque_drawn_ = actors_translucent_drawn_ = false;
    const Actors* a = frame.actors;
    if (!a || !a->part_count) return;
    if (!actor_supported_) {
        if (!actor_refusal_logged_ && log_) {
            constexpr std::string_view text = "DX12: resource binding tier 1: the characters are not drawn";
            log_(2, text.data(), text.size());
        }
        actor_refusal_logged_ = true;
    }
    if (!actor_supported_) return;
    const auto resolve = [&](UINT64 id, Kind kind) -> const Resource& {
        const auto index = static_cast<UINT>(id);
        if (!id || index >= resources_.size() || resources_[index].id != id || resources_[index].kind != kind)
            fail("invalid or expired actor handle");
        return resources_[index];
    };
    // As the host checked them (render::Renderer::present): the module trusts no count it indexes with.
    const auto range = [&](const ActorRange& r) { return UINT64{r.first} + r.count <= a->part_count; };
    if (!a->parts || !a->bones || !a->bone_bytes || a->bone_bytes % Actors::kBoneBytes ||
        a->bone_bytes > UINT64{Actors::kBoneBytes} * Actors::kMaxBones || !a->lighting || !a->lighting_bytes ||
        a->lighting_bytes % 16 || (a->lamps && (!a->lamp_bytes || a->lamp_bytes % 4)) || !a->views ||
        !a->view_count || a->view_count > Actors::kMaxViews || !a->textures || !a->texture_count ||
        a->texture_count > Actors::kMaxTextures || a->opaque_at > frame.count || a->translucent_at > frame.count ||
        !range(a->opaque) || !range(a->translucent) || !range(a->mirror) || a->cascade_count > Actors::kMaxCascades ||
        (a->mirror.count && !frame.effects) ||
        (a->cascade_count && (!frame.effects || !frame.effects->shadow_size)))
        fail("invalid actors");
    for (UINT i = 0; i < a->cascade_count; ++i) {
        const auto& c = a->cascades[i];
        if (!range(c.parts) || UINT64{c.x} + c.width > frame.effects->shadow_size ||
            UINT64{c.y} + c.height > frame.effects->shadow_size)
            fail("invalid actor cascade");
    }
    if (a->lamp_face_count > Actors::kMaxLampFaces ||
        (a->lamp_face_count && (!frame.effects || !frame.effects->lamp_size || !frame.effects->lamp_cubes)))
        fail("invalid actor lamp faces");
    for (UINT i = 0; i < a->lamp_face_count; ++i) {
        const auto& f = a->lamp_faces[i];
        if (!range(f.parts) || f.cube >= frame.effects->lamp_cubes || f.face >= kLampFaces)
            fail("invalid actor lamp face");
    }
    for (UINT i = 0; i < a->part_count; ++i) {
        const auto& part = a->parts[i];
        const auto& vertices = resolve(part.vertices.id, Kind::Raw);
        const auto& indices = resolve(part.indices.id, Kind::Indices);
        if (part.view >= a->view_count || part.pass > 2 || part.two_sided > 1 || part.front_ccw > 1 ||
            vertices.size % Actors::kVertexBytes ||
            UINT64{part.first_index} + part.index_count > indices.size / sizeof(UINT))
            fail("invalid actor part");
    }
    for (UINT i = 0; i < a->texture_count; ++i) resolve(a->textures[i].id, Kind::Texture);
    if (a->grid[0].id) {
        for (const auto& g : a->grid) resolve(g.id, Kind::Raw);
        if (!a->lamp_shadows || !a->lamp_shadow_bytes || a->lamp_shadow_bytes % 4 || !a->lamp_constants ||
            !a->lamp_constant_bytes || a->lamp_constant_bytes % 16)
            fail("invalid actor light grid");
    }

    const bool modern = frame.effects != nullptr;
    const bool lamps = a->lamps != nullptr;
    actor_lamps_ = lamps;
    for (const auto* r : {&a->opaque, &a->translucent})
        for (UINT i = r->first; i < r->first + r->count; ++i)
            actor_pipelines_.ensure(device_.Get(), a->parts[i].pass, lamps, modern, samples,
                                    ActorPipelines::cull(a->parts[i]));
    if (a->cascade_count) actor_pipelines_.ensure_shadow(device_.Get(), sun_depth_.depth);
    if (a->lamp_face_count && lamp_map_) actor_pipelines_.ensure_lamp(device_.Get());
    if (a->mirror.count) actor_pipelines_.ensure_mirror(device_.Get());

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
    const UINT first = kActorViews + kActorSlotViews * index;
    // t0..t2: the bones (sized to the frame's, actor.vert's bones.length()), the lighting, the lamp records.
    fill(slot.actor_bones, a->bones, a->bone_bytes);
    fill(slot.actor_lighting, a->lighting, a->lighting_bytes);
    raw(slot.actor_bones.gpu.Get(), a->bone_bytes, first);
    raw(slot.actor_lighting.gpu.Get(), a->lighting_bytes, first + 1);
    if (lamps) {
        fill(slot.actor_lamps, a->lamps, a->lamp_bytes);
        raw(slot.actor_lamps.gpu.Get(), a->lamp_bytes, first + 2);
    } else {
        raw(nullptr, 0, first + 2);
    }
    // t1..t6 space2: the zone's grid and this frame's entries and constants; null views without a grid (dims 0).
    const UINT grid = first + ActorPipelines::kBuffers;
    if (a->grid[0].id) {
        for (UINT g = 0; g < 3; ++g) {
            const auto& buffer = resources_[static_cast<UINT>(a->grid[g].id)];
            raw(buffer.storage.gpu.Get(), buffer.size, grid + g);
        }
        fill(slot.actor_lamp_shadows, a->lamp_shadows, a->lamp_shadow_bytes);
        fill(slot.actor_lamp_constants, a->lamp_constants, a->lamp_constant_bytes);
        raw(slot.actor_lamp_shadows.gpu.Get(), a->lamp_shadow_bytes, grid + 4);
        raw(slot.actor_lamp_constants.gpu.Get(), a->lamp_constant_bytes, grid + 5);
    } else {
        for (UINT g = 0; g < 6; ++g) raw(nullptr, 0, grid + g);
    }
    raw(nullptr, 0, grid + 3); // t4 space2, which the actors do not read
    // The views' records at the constant buffers' alignment: as given, then the scene's jittered as its draws are
    // (draw_batches), for the colour passes.
    fill(slot.actor_views, nullptr, UINT64{2} * Actors::kMaxViews * kActorViewStride);
    auto* records = static_cast<std::byte*>(slot.actor_views.mapped);
    for (UINT v = 0; v < a->view_count; ++v) {
        float matrix[Actors::kViewBytes / 4];
        std::memcpy(matrix, static_cast<const std::byte*>(a->views) + UINT64{v} * Actors::kViewBytes, sizeof(matrix));
        std::memcpy(records + UINT64{v} * kActorViewStride, matrix, sizeof(matrix));
        if (plan_.temporal) {
            for (int i = 0; i < 16; i += 4) {
                matrix[i] += jitter_x_ * matrix[i + 3];
                matrix[i + 1] += jitter_y_ * matrix[i + 3];
            }
        }
        std::memcpy(records + (UINT64{Actors::kMaxViews} + v) * kActorViewStride, matrix, sizeof(matrix));
    }

    // The textures: this slot's table, its entries made again where the host's slots changed since its last frame.
    auto& made = actor_images_[index];
    const UINT images = kActorImages + Actors::kMaxTextures * index;
    const UINT rewrite = std::max(a->texture_count, actor_image_counts_[index]);
    for (UINT i = 0; i < rewrite; ++i) {
        const UINT64 id = i < a->texture_count ? a->textures[i].id : 0;
        if (made[i] == id) continue;
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = kColor;
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Texture2D.MipLevels = 1;
        ID3D12Resource* image = nullptr;
        if (id) {
            image = resources_[static_cast<UINT>(id)].storage.gpu.Get();
            desc.Texture2D.MipLevels = image->GetDesc().MipLevels;
            desc.Format = image->GetDesc().Format; // RGBA8 or a block format (rhi::TextureFormat)
        }
        device_->CreateShaderResourceView(image, &desc, view(images + i));
        made[i] = id;
    }
    if (actor_image_counts_[index] == 0 && a->texture_count < Actors::kMaxTextures) {
        // The slot's first frame: the rest of its range null, so no entry names what a texture freed held.
        for (UINT i = a->texture_count; i < Actors::kMaxTextures; ++i) {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = kColor;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2D.MipLevels = 1;
            device_->CreateShaderResourceView(nullptr, &desc, view(images + i));
        }
    }
    actor_image_counts_[index] = a->texture_count;

    // t0, t3, t4 space1: the sun's atlas as a one-slice array (as the flora's), the water map (none here) and the
    // lights' cubes (the lamp map). Made again only when the atlas or the lamp map changes, after the frames that read
    // the old views.
    ID3D12Resource* shadow = modern && atlas_ ? shadow_.image.Get() : nullptr;
    const UINT lamp = modern && lamp_map_ ? lamp_generation_ : 0u;
    if (!actor_shadow_made_ || shadow != actor_shadow_ || lamp != actor_lamp_) {
        wait(sequence_);
        for (UINT i = 0; i < ActorPipelines::kShadowViews; ++i) {
            if (i == 4) {
                lamp_view(view(kActorShadow + i), modern);
                continue;
            }
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = sun_depth_.view;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2DArray.MipLevels = 1;
            desc.Texture2DArray.ArraySize = 1;
            device_->CreateShaderResourceView(i == 0 ? shadow : nullptr, &desc, view(kActorShadow + i));
        }
        actor_shadow_ = shadow;
        actor_lamp_ = lamp;
        actor_shadow_made_ = true;
    }
    actors_ = a;
}

// The characters' root signature and tables. `lit`: the colour passes' space1 and space2 too (the shadow pass draws
// into the atlas those views read, and its shaders read neither).
void Renderer::bind_actors(const Slot& slot, bool lit) {
    auto* cmd = list();
    const UINT index = static_cast<UINT>(&slot - slots_.data());
    const auto gpu = [&](UINT at) {
        auto handle = views_->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(at) * stride_;
        return handle;
    };
    cmd->SetGraphicsRootSignature(actor_pipelines_.root.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT first = kActorViews + kActorSlotViews * index;
    cmd->SetGraphicsRootDescriptorTable(ActorPipelines::Buffers, gpu(first));
    cmd->SetGraphicsRootDescriptorTable(ActorPipelines::Images, gpu(kActorImages + Actors::kMaxTextures * index));
    if (!lit) return;
    cmd->SetGraphicsRootDescriptorTable(ActorPipelines::Shadows, gpu(kActorShadow));
    cmd->SetGraphicsRootDescriptorTable(ActorPipelines::Grid, gpu(first + ActorPipelines::kBuffers));
}

// `range`'s parts, each with its pipeline (`pipeline` for all of them when given), its view's record (`jittered`: the
// scene's copy), its buffers and its push block.
void Renderer::draw_actor_parts(const Slot& slot, const ActorRange& range, ID3D12PipelineState* pipeline,
                                bool jittered, bool modern, UINT samples) {
    auto* cmd = list();
    const auto& a = *actors_;
    const auto records = slot.actor_views.gpu->GetGPUVirtualAddress() +
                         (jittered ? UINT64{Actors::kMaxViews} * kActorViewStride : 0);
    ID3D12PipelineState* bound = nullptr;
    UINT bound_view = UINT32_MAX;
    UINT64 bound_vertices = 0, bound_indices = 0;
    for (UINT i = range.first; i < range.first + range.count; ++i) {
        const auto& part = a.parts[i];
        if (!part.index_count) continue;
        auto* program = pipeline ? pipeline
                                 : actor_pipelines_.programs[ActorPipelines::slot(part.pass, actor_lamps_, modern,
                                                                                  samples, ActorPipelines::cull(part))]
                                       .Get();
        if (program != bound) {
            cmd->SetPipelineState(program);
            bound = program;
        }
        if (part.view != bound_view) {
            const auto record = records + UINT64{part.view} * kActorViewStride;
            cmd->SetGraphicsRootConstantBufferView(ActorPipelines::View, record);
            bound_view = part.view;
        }
        if (part.vertices.id != bound_vertices) {
            const auto& vertices = resources_[static_cast<UINT>(part.vertices.id)];
            const D3D12_VERTEX_BUFFER_VIEW vb{vertices.storage.gpu->GetGPUVirtualAddress(), vertices.size,
                                              Actors::kVertexBytes};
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
        cmd->SetGraphicsRoot32BitConstants(ActorPipelines::Push, 8, part.push, 0);
        cmd->DrawIndexedInstanced(part.index_count, 1, part.first_index, 0, 0);
    }
}

// The scene's parts at a hook (scene_hooks): the opaque or the blended and additive ones, into the scene's targets.
void Renderer::draw_actors(const ActorRange& range) {
    auto* cmd = list();
    const auto& bind = scene_bind_;
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &full);
    cmd->OMSetRenderTargets(1, &bind.color, FALSE, &bind.depth->attachment);
    bind_actors(*bind.slot, true);
    draw_actor_parts(*bind.slot, range, nullptr, true, bind.modern, bind.samples);
}

// The casters into the sun's atlas, after the zone's (draw): each cascade within its scissor, its view's matrix already
// moved into its quarter by the host, as the zone's casters' transforms are.
void Renderer::draw_actor_shadows(const Slot& slot) {
    auto* cmd = list();
    const auto& a = *actors_;
    bind_actors(slot, false);
    for (UINT c = 0; c < a.cascade_count; ++c) {
        const auto& cascade = a.cascades[c];
        if (!cascade.parts.count || !cascade.width || !cascade.height) continue;
        const auto x = static_cast<LONG>(cascade.x), y = static_cast<LONG>(cascade.y);
        const D3D12_RECT clip{x, y, x + static_cast<LONG>(cascade.width), y + static_cast<LONG>(cascade.height)};
        cmd->RSSetScissorRects(1, &clip);
        draw_actor_parts(slot, cascade.parts, actor_pipelines_.shadow.Get(), false, true, 1);
    }
}

// The reflection, after the zone's reflected draws (draw), into the mirror's targets as they are bound.
void Renderer::draw_actor_mirror(const Slot& slot) {
    auto* cmd = list();
    const auto& a = *actors_;
    const D3D12_RECT full{0, 0, static_cast<LONG>(std::max(1u, width_ / 2)),
                          static_cast<LONG>(std::max(1u, height_ / 2))};
    cmd->RSSetScissorRects(1, &full);
    bind_actors(slot, false);
    draw_actor_parts(slot, a.mirror, actor_pipelines_.mirror.Get(), false, true, 1);
}

// The scene's root signature and what draw() bound on it before a character pass replaced it.
void Renderer::restore_root(const Slot& slot, Srv shade) {
    auto* cmd = list();
    cmd->SetGraphicsRootSignature(pipelines_.root.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRootDescriptorTable(8, shade);
    cmd->SetGraphicsRootConstantBufferView(2, slot.environment.gpu->GetGPUVirtualAddress());
}
