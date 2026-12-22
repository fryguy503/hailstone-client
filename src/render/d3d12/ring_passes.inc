// Included by backend.cpp after Renderer. The target rings (rhi::Rings, ring_pipelines.inc), as the Vulkan renderer
// draws them (render/target_ring_renderer.cpp): the world's opaque depth is copied before the first character, as
// reverse Z from sample zero (rhi_reverse.frag, the post chain's own copy), and the rings project onto that copy after
// the opaque characters, the live depth hiding them behind what stands in front.

namespace {
// The inverse of target_ring.frag's to_linear: the classic scene stores display values as they are (no linear light),
// so a ring there is given the colour whose linear value is its display colour.
float display_encoded(float c) {
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}
} // namespace

void Renderer::prepare_rings(const Frame& frame, Slot& slot, UINT samples) {
    rings_ = nullptr;
    ring_snapshot_ = rings_drawn_ = ring_xray_ = false;
    const Rings* r = frame.rings;
    if (!r || !r->count || batches_.empty()) return;
    const bool modern = frame.effects != nullptr;
    filters_.ensure(device_.Get(), pipelines_, samples > 1 ? DepthCopyMs : DepthCopy);
    ring_pipelines_.ensure(device_.Get(), pipelines_, modern, samples, false);
    for (UINT i = 0; i < r->count; ++i) ring_xray_ = ring_xray_ || r->rings[i].cues[2] > 0.0f;
    if (ring_xray_) ring_pipelines_.ensure(device_.Get(), pipelines_, modern, samples, true);
    auto& snapshot = post_.images[RingDepth];
    if (!snapshot.image) {
        auto desc = image_desc(width_, height_, DXGI_FORMAT_R32_FLOAT);
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        snapshot.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        snapshot.attachment = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 3 + RingDepth);
        device_->CreateRenderTargetView(snapshot.image.Get(), nullptr, snapshot.attachment);
        snapshot.sample = sample(snapshot.image.Get(), DXGI_FORMAT_R32_FLOAT, kViewCount + RingDepth);
    }
    if (!slot.rings.gpu) slot.rings = acquire_buffer(sizeof(Ring) * Rings::kMax, D3D12_HEAP_TYPE_UPLOAD);
    auto* out = static_cast<Ring*>(slot.rings.mapped);
    for (UINT i = 0; i < r->count; ++i) {
        out[i] = r->rings[i];
        if (!modern)
            for (int k = 0; k < 3; ++k) out[i].color[k] = display_encoded(out[i].color[k]);
    }
    rings_ = r;
}

bool Renderer::hooks_due(UINT index) const {
    return (rings_ && ((!ring_snapshot_ && index >= rings_->world_end) || (!rings_drawn_ && index >= rings_->draw_at))) ||
           (flora_ && !flora_drawn_ && index >= flora_->draw_at);
}

// What runs at a place in the scene's draws: the world's depth copied, the rings drawn, then the flora (Vulkan's
// order: the rings before begin_translucent, the flora just after it).
bool Renderer::scene_hooks(UINT index) {
    bool ran = false;
    if (rings_ && !ring_snapshot_ && index >= rings_->world_end) {
        snapshot_ring_depth();
        ring_snapshot_ = ran = true;
    }
    if (rings_ && !rings_drawn_ && index >= rings_->draw_at) {
        draw_rings();
        rings_drawn_ = ran = true;
    }
    if (flora_ && !flora_drawn_ && index >= flora_->draw_at) {
        draw_flora();
        flora_drawn_ = ran = true;
    }
    if (ran) restore_scene();
    return ran;
}

void Renderer::snapshot_ring_depth() {
    auto* cmd = commands_.Get();
    const auto& depth = *scene_bind_.depth;
    auto& snapshot = post_.images[RingDepth];
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto depth_write = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    transition(cmd, depth.image.Get(), depth_write, sampled);
    transition(cmd, snapshot.image.Get(), sampled, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const struct { float unused[4]; } push{};
    filters_.draw(cmd, scene_bind_.samples > 1 ? DepthCopyMs : DepthCopy, snapshot.attachment, width_, height_, push,
                  depth.sample);
    transition(cmd, snapshot.image.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, sampled);
    transition(cmd, depth.image.Get(), sampled, depth_write);
}

void Renderer::draw_rings() {
    auto* cmd = commands_.Get();
    const auto& r = *rings_;
    const auto& bind = scene_bind_;
    RingPush push{};
    std::copy_n(r.view_proj, 16, push.view_proj);
    if (plan_.temporal) {
        // Jittered as the scene's draws are (draw_batches), so the ring lands on the snapshot's pixels.
        for (int i = 0; i < 16; i += 4) {
            push.view_proj[i] += jitter_x_ * push.view_proj[i + 3];
            push.view_proj[i + 1] += jitter_y_ * push.view_proj[i + 3];
        }
    }
    std::copy_n(r.camera, 3, push.camera_msaa);
    push.camera_msaa[3] = bind.samples > 1 ? 1.0f : 0.0f;
    const float range = std::max(r.far_plane - r.near_plane, 1e-3f);
    push.screen[0] = r.near_plane / range;
    push.screen[1] = r.far_plane * r.near_plane / range;
    push.screen[2] = 1.0f / static_cast<float>(width_);
    push.screen[3] = 1.0f / static_cast<float>(height_);
    std::copy_n(r.haze, 4, push.haze);
    std::copy_n(r.forward, 3, push.forward);
    const D3D12_VIEWPORT view{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetViewports(1, &view);
    cmd->RSSetScissorRects(1, &full);
    cmd->OMSetRenderTargets(1, &bind.color, FALSE, &bind.depth->attachment);
    cmd->SetGraphicsRootSignature(ring_pipelines_.root.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_VERTEX_BUFFER_VIEW instances{bind.slot->rings.gpu->GetGPUVirtualAddress(),
                                             static_cast<UINT>(sizeof(Ring) * r.count), sizeof(Ring)};
    cmd->IASetVertexBuffers(0, 1, &instances);
    cmd->SetGraphicsRootDescriptorTable(1, post_.images[RingDepth].sample);
    const auto pass = [&](bool hidden) {
        push.forward[3] = hidden ? 1.0f : 0.0f;
        cmd->SetPipelineState(ring_pipelines_.programs[RingPipelines::slot(bind.modern, bind.samples, hidden)].Get());
        cmd->SetGraphicsRoot32BitConstants(0, sizeof(push) / 4, &push, 0);
        cmd->DrawInstanced(36, r.count, 0, 0); // a box of six faces round each ring (target_ring.vert)
    };
    pass(false);
    if (ring_xray_) pass(true); // only the faint x-ray pass covers what the live scene hides
}

void Renderer::restore_scene() {
    auto* cmd = commands_.Get();
    const auto& bind = scene_bind_;
    const D3D12_VIEWPORT view{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    cmd->RSSetViewports(1, &view);
    cmd->OMSetRenderTargets(1, &bind.color, FALSE, &bind.depth->attachment);
    cmd->SetGraphicsRootSignature(pipelines_.root.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRootDescriptorTable(8, bind.shade);
    if (bind.modern) {
        cmd->SetGraphicsRootConstantBufferView(2, bind.environment);
        cmd->SetGraphicsRootDescriptorTable(3, bind.shadow);
        cmd->SetGraphicsRootDescriptorTable(4, bind.mirror);
    }
}
