// Included by backend.cpp after object_passes.inc. The particles (rhi::Particles, particle_pipelines.inc), drawn as the
// Vulkan renderer's ParticleRenderer draws them (render/particle_renderer.cpp draw): each of the host's layers one
// stream from the frame's vertices, its runs each one draw, at its place in the scene's draws. The modern stream reads
// the opaque scene's depth (reverse Z, the copy the zone's water reads too, made here when nothing made it yet).

void Renderer::prepare_particles(const Frame& frame, Slot& slot, UINT samples) {
    particles_ = nullptr;
    particle_streams_drawn_ = 0;
    depth_copied_ = false;
    const Particles* p = frame.particles;
    // Not tied to the scene's own draws: a frame the module draws all of itself (a zone without fires, its sky, water
    // and land the module's) has none, and its streams still draw from the last scene hook (draw_batches).
    if (!p || !p->stream_count) return;
    if (!actor_supported_) {
        if (!particle_refusal_logged_ && log_) {
            constexpr std::string_view text = "DX12: resource binding tier 1: the particles are not drawn";
            log_(2, text.data(), text.size());
        }
        particle_refusal_logged_ = true;
        return;
    }
    // As the host checked them (render::Renderer::present): the module trusts no count it indexes with.
    const bool modern = frame.effects != nullptr;
    if (p->stream_count > Particles::kMaxStreams || !p->vertices || !p->vertex_count ||
        p->vertex_count > Particles::kMaxVertices || !p->runs || !p->run_count || !p->textures || !p->texture_count ||
        p->texture_count > Particles::kMaxTextures)
        fail("invalid particles");
    for (UINT i = 0; i < p->run_count; ++i) {
        const auto& r = p->runs[i];
        // The modern stream in the HDR scene, the classic quads in the classic one.
        if (r.pass > 2 || (r.pass == 0) != modern || r.count % 3 || UINT64{r.first} + r.count > p->vertex_count)
            fail("invalid particle run");
    }
    for (UINT i = 0; i < p->stream_count; ++i) {
        const auto& stream = p->streams[i];
        if (stream.draw_at > frame.count || UINT64{stream.first_run} + stream.run_count > p->run_count)
            fail("invalid particle stream");
    }
    // Each vertex's texture slot is the host's to prove (render::Renderer::present walks every vertex before submit):
    // a second walk here would double the frame's cost for the same check.
    for (UINT i = 0; i < p->texture_count; ++i) {
        const auto id = p->textures[i].id;
        const auto index = static_cast<UINT>(id);
        if (!id || index >= resources_.size() || resources_[index].id != id || resources_[index].kind != Kind::Texture)
            fail("invalid or expired particle texture");
    }
    for (UINT i = 0; i < p->run_count; ++i) particle_pipelines_.ensure(device_.Get(), pipelines_, p->runs[i].pass, samples);
    if (modern) ensure_depth_copy(samples);

    // This slot's copy of the vertices (retired with it before this frame reuses it), grown as both renderers grow
    // their particle buffers (grown_vertices): by doubling, so a crowd's rising count makes a new buffer a few times,
    // not every 64 KiB.
    const UINT64 size = UINT64{p->vertex_count} * Particles::kVertexBytes;
    const auto held = static_cast<std::uint32_t>(slot.particle_vertices.capacity / Particles::kVertexBytes);
    if (held < p->vertex_count) {
        const UINT64 grown =
            UINT64{grown_vertices(held, p->vertex_count, Particles::kMaxVertices)} * Particles::kVertexBytes;
        staging_.put(std::move(slot.particle_vertices));
        slot.particle_vertices = acquire_buffer(grown, D3D12_HEAP_TYPE_UPLOAD);
    }
    std::memcpy(slot.particle_vertices.mapped, p->vertices, static_cast<std::size_t>(size));

    // The textures: this slot's table, its entries made again where the host's slots changed since its last frame.
    const auto view = [&](UINT index) {
        auto cpu = views_->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(index) * stride_;
        return cpu;
    };
    const UINT index = static_cast<UINT>(&slot - slots_.data());
    auto& made = particle_images_[index];
    const UINT images = kParticleImages + Particles::kMaxTextures * index;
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
    const UINT rewrite = std::max(p->texture_count, particle_image_counts_[index]);
    for (UINT i = 0; i < rewrite; ++i) {
        const UINT64 id = i < p->texture_count ? p->textures[i].id : 0;
        if (made[i] == id) continue;
        image_view(id ? resources_[static_cast<UINT>(id)].storage.gpu.Get() : nullptr, images + i);
        made[i] = id;
    }
    if (!particle_tables_made_[index] && p->texture_count < Particles::kMaxTextures) {
        // The slot's first frame: the rest of its range null, so no entry names what a freed texture held.
        for (UINT i = p->texture_count; i < Particles::kMaxTextures; ++i) image_view(nullptr, images + i);
    }
    particle_tables_made_[index] = true;
    particle_image_counts_[index] = p->texture_count;
    particles_ = p;
}

bool Renderer::particles_due(UINT index) const {
    if (!particles_) return false;
    for (UINT i = 0; i < particles_->stream_count; ++i)
        if (!(particle_streams_drawn_ & (1u << i)) && index >= particles_->streams[i].draw_at) return true;
    return false;
}

// The streams due at `index` (in the host's order), each run one draw: the scene's targets as bound, the view jittered
// as the scene's draws are (draw_batches).
void Renderer::draw_particles(UINT index) {
    auto* cmd = list();
    const auto& p = *particles_;
    const auto& bind = scene_bind_;
    const bool modern = bind.modern;
    if (modern && !depth_copied_) copy_scene_depth();
    const auto gpu = [&](UINT at) {
        auto handle = views_->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(at) * stride_;
        return handle;
    };
    const UINT slot = static_cast<UINT>(bind.slot - slots_.data());
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &full);
    cmd->OMSetRenderTargets(1, &bind.color, FALSE, &bind.depth->attachment);
    cmd->SetGraphicsRootSignature(particle_pipelines_.root.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRootDescriptorTable(1, gpu(kParticleImages + Particles::kMaxTextures * slot));
    cmd->SetGraphicsRootDescriptorTable(2, modern ? post_.images[ZoneDepth].sample : null_color_);
    const auto& vertices = bind.slot->particle_vertices;
    const D3D12_VERTEX_BUFFER_VIEW stream{vertices.gpu->GetGPUVirtualAddress(),
                                          p.vertex_count * Particles::kVertexBytes, Particles::kVertexBytes};
    cmd->IASetVertexBuffers(0, 1, &stream);
    for (UINT i = 0; i < p.stream_count; ++i) {
        const auto& s = p.streams[i];
        if ((particle_streams_drawn_ & (1u << i)) || index < s.draw_at) continue;
        particle_streams_drawn_ |= 1u << i;
        if (skipped(kSkipParticles)) continue; // /debug_gpu_skip: due, and left out
        float push[24];
        std::copy_n(s.push, 24, push);
        if (plan_.temporal) {
            for (int k = 0; k < 16; k += 4) {
                push[k] += jitter_x_ * push[k + 3];
                push[k + 1] += jitter_y_ * push[k + 3];
            }
        }
        cmd->SetGraphicsRoot32BitConstants(0, 24, push, 0);
        for (UINT r = s.first_run; r < s.first_run + s.run_count; ++r) {
            const auto& run = p.runs[r];
            if (!run.count) continue;
            cmd->SetPipelineState(
                particle_pipelines_.programs[ParticlePipelines::slot(run.pass, bind.samples)].Get());
            cmd->DrawInstanced(run.count, 1, run.first, 0);
        }
    }
}
