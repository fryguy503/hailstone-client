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
    if (f->corner_count) fill(slot.flora_corners, f->corners, UINT64{f->corner_count} * sizeof(std::uint16_t));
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
            desc.Format = sun_depth_.view;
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
    prepare_lawn_cull(*f, slot, samples);
    flora_ = f;
}

void Renderer::prepare_lawn_cull(const Flora& f, Slot& slot, UINT samples) {
    auto& cull = slot.lawn_cull;
    constexpr UINT64 kCommandBytes = sizeof(render::LawnCommand) * Flora::kMaxDraws;
    if (f.counts) {
        // This slot's last frame has run: what the test left of its draws.
        *f.counts = {};
        void* mapped = nullptr;
        const D3D12_RANGE read{0, static_cast<SIZE_T>(kCommandBytes)};
        if (cull.asked.count && cull.read && SUCCEEDED(cull.read->Map(0, &read, &mapped))) {
            std::array<render::LawnCommand, Flora::kMaxDraws> commands;
            std::memcpy(commands.data(), mapped, sizeof(commands));
            const D3D12_RANGE none{};
            cull.read->Unmap(0, &none);
            *f.counts = cull.asked;
            for (UINT i = 0; i < f.counts->count; ++i) f.counts->draws[i].kept = commands[i].instances;
        }
    }
    cull.asked = {};
    lawn_cull_ready_ = false;
    if (!f.hide_covered) return;
    lawn_cull_.ensure(device_.Get(), samples > 1);
    // Refused for want of memory (null): the grass is drawn whole.
    const auto room = [&](ComPtr<ID3D12Resource>& buffer, UINT64& have, UINT64 bytes) {
        if (buffer && have >= bytes) return;
        constexpr UINT64 kStep = 1 << 20; // a moving camera's changing count does not make it again each frame
        buffer.Reset();
        have = (bytes + kStep - 1) / kStep * kStep;
        auto desc = buffer_desc(have);
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        buffer = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, true);
    };
    room(cull.tiles, cull.tile_bytes, UINT64{render::lawn_cull_tile_count(width_, height_)} * sizeof(float));
    room(cull.kept, cull.kept_bytes, UINT64{f.plant_count} * Flora::kPlantBytes);
    UINT64 command_bytes = cull.commands ? kCommandBytes : 0;
    room(cull.commands, command_bytes, kCommandBytes);
    if (!cull.read)
        cull.read = allocate(buffer_desc(kCommandBytes), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                             nullptr, true);
    if (!cull.begin.gpu) cull.begin = acquire_buffer(kCommandBytes, D3D12_HEAP_TYPE_UPLOAD);
    lawn_cull_ready_ = cull.tiles && cull.kept && cull.commands && cull.read;
}

bool Renderer::cull_lawn(const float* view_proj) {
    const auto& f = *flora_;
    const auto& bind = scene_bind_;
    auto& cull = slots_[static_cast<std::size_t>(bind.slot - slots_.data())].lawn_cull;
    render::LawnCullPush push;
    if (!lawn_cull_ready_ || !render::lawn_cull_view(view_proj, true, width_, height_, bind.samples, push)) return false;
    constexpr UINT64 kCommandBytes = sizeof(render::LawnCommand) * Flora::kMaxDraws;
    std::array<render::LawnCommand, Flora::kMaxDraws> begin{};
    for (UINT i = 0; i < f.draw_count; ++i) begin[i].vertices = f.draws[i].vertices;
    std::memcpy(cull.begin.mapped, begin.data(), sizeof(begin));

    auto* cmd = list();
    auto* depth = bind.depth->image.Get();
    constexpr auto depth_write = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    constexpr auto depth_read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    const auto written = [&](ID3D12Resource* buffer) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = buffer;
        cmd->ResourceBarrier(1, &barrier);
    };
    // The buffers begin in the common state (each submission's end puts them back) and take their first use's by
    // themselves: the commands the copy's, the tiles and the squares kept the shader's.
    cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    transition(cmd, depth, depth_write, depth_read);
    cmd->CopyBufferRegion(cull.commands.Get(), 0, cull.begin.gpu.Get(), 0, kCommandBytes);
    transition(cmd, cull.commands.Get(), D3D12_RESOURCE_STATE_COPY_DEST, uav);
    cmd->SetComputeRootSignature(lawn_cull_.root.Get());
    cmd->SetPipelineState(lawn_cull_.programs[bind.samples > 1].Get());
    cmd->SetComputeRootDescriptorTable(1, bind.depth->sample);
    cmd->SetComputeRootUnorderedAccessView(2, cull.tiles->GetGPUVirtualAddress());
    cmd->SetComputeRootShaderResourceView(3, bind.slot->flora_plants.gpu->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(4, cull.kept->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(5, cull.commands->GetGPUVirtualAddress());
    const auto run = [&](UINT job, UINT x, UINT y) {
        push.job[0] = job;
        cmd->SetComputeRoot32BitConstants(0, sizeof(push) / 4, &push, 0);
        cmd->Dispatch(x, y, 1);
    };
    const UINT across = push.grid[2], down = push.grid[3];
    run(render::kLawnCullFine, render::lawn_cull_groups(across), render::lawn_cull_groups(down));
    written(cull.tiles.Get());
    run(render::kLawnCullCoarse, render::lawn_cull_groups(render::lawn_cull_tiles(across)),
        render::lawn_cull_groups(render::lawn_cull_tiles(down)));
    written(cull.tiles.Get());
    for (UINT i = 0; i < f.draw_count; ++i) {
        const auto& d = f.draws[i];
        if (!d.lawn || !d.count) continue;
        push.job[1] = d.first;
        push.job[2] = d.count;
        push.job[3] = i;
        push.rule[0] = d.wide;
        run(render::kLawnCullSquares, render::lawn_cull_square_groups(d.count), 1);
        cull.asked.draws[i] = {d.number, d.vertices, d.count, 0};
    }
    cull.asked.count = f.draw_count;
    transition(cmd, cull.kept.Get(), uav, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    transition(cmd, cull.commands.Get(), uav,
               D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd->CopyBufferRegion(cull.read.Get(), 0, cull.commands.Get(), 0, kCommandBytes);
    transition(cmd, depth, depth_read, depth_write);
    gpu_mark("flora hidden test");
    return true;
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
    // Before the grass's own state is set: the test sets a compute pass's.
    const bool culled = f.hide_covered && cull_lawn(push);
    const auto& cull = bind.slot->lawn_cull;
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
    if (f.corner_count) {
        const D3D12_INDEX_BUFFER_VIEW corners{bind.slot->flora_corners.gpu->GetGPUVirtualAddress(),
                                              f.corner_count * static_cast<UINT>(sizeof(std::uint16_t)),
                                              DXGI_FORMAT_R16_UINT};
        cmd->IASetIndexBuffer(&corners);
    }
    for (UINT i = 0; i < f.draw_count; ++i) {
        const auto& d = f.draws[i];
        if (!d.count) continue;
        std::copy_n(d.lod, 4, push + 20); // FloraPush::lod
        cmd->SetPipelineState(flora_pipelines_.programs[FloraPipelines::slot(d.lawn != 0, bind.modern, bind.samples)].Get());
        cmd->SetGraphicsRoot32BitConstants(0, 32, push, 0);
        if (culled && d.lawn) {
            // The squares that can show, packed from the draw's first on, as many as the test counted.
            const D3D12_VERTEX_BUFFER_VIEW kept{
                cull.kept->GetGPUVirtualAddress() + UINT64{d.first} * Flora::kPlantBytes, d.count * Flora::kPlantBytes,
                Flora::kPlantBytes};
            cmd->IASetVertexBuffers(0, 1, &kept);
            cmd->ExecuteIndirect(lawn_cull_.commands[d.indexed ? 1 : 0].Get(), 1, cull.commands.Get(),
                                 UINT64{i} * sizeof(render::LawnCommand), nullptr, 0);
            continue;
        }
        cmd->IASetVertexBuffers(0, 1, &instances); // the draw before may have left the squares kept
        if (d.indexed)
            cmd->DrawIndexedInstanced(d.vertices, d.count, 0, 0, d.first);
        else
            cmd->DrawInstanced(d.vertices, d.count, 0, d.first);
    }
}
