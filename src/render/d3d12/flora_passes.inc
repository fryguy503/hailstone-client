// Included by backend.cpp after ring_passes.inc. The flora and the lawn (rhi::Flora, flora_pipelines.inc), drawn as the
// Vulkan renderer draws them (render/flora_renderer.cpp): the host's instances, one draw for the pictured plants and
// one for each lawn level, with the frame's lighting and the sun's shadow.

void Renderer::prepare_flora(const Frame& frame, Slot& slot, UINT samples) {
    flora_ = nullptr;
    flora_drawn_ = false;
    const Flora* f = frame.flora;
    if (!f || !f->draw_count) return; // with or without the scene's own draws, as the particles (prepare_particles)
    const bool modern = frame.effects != nullptr;
    for (UINT i = 0; i < f->draw_count; ++i)
        flora_pipelines_.ensure(device_.Get(), pipelines_, f->draws[i].lawn != 0, modern, samples);
    const auto view = [&](UINT index) {
        auto cpu = views_->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(index) * stride_;
        return cpu;
    };

    // This slot's copies (retired with it before this frame reuses them), read as raw buffers.
    const auto fill = [&](Allocation& a, const void* data, UINT64 bytes) {
        const UINT64 rounded = (bytes + 255) & ~UINT64{255};
        if (a.capacity < rounded) {
            staging_.put(std::move(a));
            a = acquire_buffer(rounded, D3D12_HEAP_TYPE_UPLOAD);
        }
        std::memcpy(a.mapped, data, static_cast<std::size_t>(bytes));
    };
    fill(slot.flora_lighting, f->lighting, f->lighting_bytes);
    fill(slot.flora_frame, f->frame, f->frame_bytes);
    if (f->coverage) {
        // FloraFrame::params.y: the cutout's coverage over this scene's samples (FloraRenderer's scene_samples).
        const float count = static_cast<float>(samples);
        std::memcpy(static_cast<std::byte*>(slot.flora_frame.mapped) + 20, &count, sizeof(count));
    }
    fill(slot.flora_plants, f->plants, UINT64{f->plant_count} * Flora::kPlantBytes);
    const auto raw = [&](const Allocation& a, UINT bytes, UINT index) {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.NumElements = bytes / 4;
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        device_->CreateShaderResourceView(a.gpu.Get(), &desc, view(index));
    };
    const UINT first = kFloraViews + 2 * static_cast<UINT>(&slot - slots_.data());
    raw(slot.flora_lighting, f->lighting_bytes, first);
    raw(slot.flora_frame, f->frame_bytes, first + 1);

    // The pictures, contiguous for flora.frag's array: made again only when the host's textures change (a zone's
    // load), after the frames that read the old views.
    bool changed = f->texture_count != flora_picture_count_;
    for (UINT i = 0; i < f->texture_count && !changed; ++i) changed = f->textures[i].id != flora_pictures_[i];
    if (changed) {
        wait(sequence_);
        for (UINT i = 0; i < Flora::kMaxTextures; ++i) {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = kColor;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2D.MipLevels = 1;
            ID3D12Resource* image = nullptr;
            if (i < f->texture_count) {
                const auto& texture = resources_[static_cast<UINT>(f->textures[i].id)];
                image = texture.storage.gpu.Get();
                desc.Texture2D.MipLevels = image->GetDesc().MipLevels;
                desc.Format = image->GetDesc().Format; // RGBA8 or a block format (rhi::TextureFormat)
            }
            device_->CreateShaderResourceView(image, &desc, view(kFloraPictures + i));
            flora_pictures_[i] = i < f->texture_count ? f->textures[i].id : 0;
        }
        flora_picture_count_ = f->texture_count;
    }

    // The sun's shadow: the atlas as a one-slice array, so the cascade blade_shadow picks is the host's quarter of it.
    // Drawn when the atlas is used (atlas_: drawn into or kept). Then t1..t3 null, and t4 the lamp map.
    ID3D12Resource* shadow = modern && atlas_ ? shadow_.image.Get() : nullptr;
    const UINT lamp = modern && lamp_map_ ? lamp_generation_ : 0u;
    if (!flora_shadow_made_ || shadow != flora_shadow_ || lamp != flora_lamp_) {
        wait(sequence_);
        for (UINT i = 0; i + 1 < FloraPipelines::kShadowViews; ++i) {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_R32_FLOAT;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2DArray.MipLevels = 1;
            desc.Texture2DArray.ArraySize = 1;
            device_->CreateShaderResourceView(i == 0 ? shadow : nullptr, &desc, view(kFloraShadow + i));
        }
        lamp_view(view(kFloraShadow + FloraPipelines::kShadowViews - 1), modern);
        flora_shadow_ = shadow;
        flora_lamp_ = lamp;
        flora_shadow_made_ = true;
    }
    flora_ = f;
}

void Renderer::draw_flora() {
    auto* cmd = list();
    const auto& f = *flora_;
    const auto& bind = scene_bind_;
    const UINT slot = static_cast<UINT>(bind.slot - slots_.data());
    const auto gpu = [&](UINT index) {
        auto handle = views_->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(index) * stride_;
        return handle;
    };
    float push[32];
    std::copy_n(f.push, 32, push);
    if (plan_.temporal) {
        // Jittered as the scene's draws are (draw_batches).
        for (int i = 0; i < 16; i += 4) {
            push[i] += jitter_x_ * push[i + 3];
            push[i + 1] += jitter_y_ * push[i + 3];
        }
    }
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &full);
    cmd->OMSetRenderTargets(1, &bind.color, FALSE, &bind.depth->attachment);
    cmd->SetGraphicsRootSignature(flora_pipelines_.root.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRootDescriptorTable(1, gpu(kFloraViews + 2 * slot));
    cmd->SetGraphicsRootDescriptorTable(2, gpu(kFloraPictures));
    cmd->SetGraphicsRootDescriptorTable(3, gpu(kFloraShadow));
    const auto& plants = bind.slot->flora_plants;
    const D3D12_VERTEX_BUFFER_VIEW instances{plants.gpu->GetGPUVirtualAddress(), f.plant_count * Flora::kPlantBytes,
                                             Flora::kPlantBytes};
    cmd->IASetVertexBuffers(0, 1, &instances);
    for (UINT i = 0; i < f.draw_count; ++i) {
        const auto& d = f.draws[i];
        if (!d.count) continue;
        std::copy_n(d.lod, 4, push + 20); // FloraPush::lod
        cmd->SetPipelineState(flora_pipelines_.programs[FloraPipelines::slot(d.lawn != 0, bind.modern, bind.samples)].Get());
        cmd->SetGraphicsRoot32BitConstants(0, 32, push, 0);
        cmd->DrawInstanced(d.vertices, d.count, 0, d.first);
    }
}
