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
    if (!r || !r->count) return; // with or without the scene's own draws, as the particles (prepare_particles)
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
        snapshot.sample = sample(snapshot.image.Get(), DXGI_FORMAT_R32_FLOAT, kViewCount + static_cast<UINT>(RingDepth));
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
    return (zone_ && ((!zone_opaque_drawn_ && index >= zone_->opaque_at) ||
                      (!zone_translucent_drawn_ && index >= zone_->translucent_at))) ||
           (rings_ && ((!ring_snapshot_ && index >= rings_->world_end) || (!rings_drawn_ && index >= rings_->draw_at))) ||
           (flora_ && !flora_drawn_ && index >= flora_->draw_at) ||
           (objects_ && ((!objects_opaque_drawn_ && index >= objects_->opaque_at) ||
                         (!objects_translucent_drawn_ && index >= objects_->translucent_at))) ||
           (actors_ && ((!actors_opaque_drawn_ && index >= actors_->opaque_at) ||
                        (!actors_translucent_drawn_ && index >= actors_->translucent_at))) ||
           particles_due(index);
}

// What runs at a place in the scene's draws: the zone's opaque runs, the objects' opaque parts, the world's depth
// copied, the opaque characters, the rings, the copies of the opaque scene for the zone's water, the flora, the
// objects' blended and additive parts, the blended and additive characters, the zone's translucent runs, then the
// particle streams due here (Vulkan's order: the objects after the zone, the characters after the world, the rings
// before begin_translucent, the flora just after it, the objects' translucent parts before the characters', the zone's
// translucent draws after them, the particles after the world's).
bool Renderer::scene_hooks(UINT index) {
    bool ran = false;
    // /debug_framedump: each hook as it runs, and the list it starts in.
    const auto hook = [&](const char* name, UINT count = 0) {
        // The performance window's passes: the scene's own draws since the last mark, then this hook's (done()).
        gpu_mark("scene draws");
        if (dump_)
            dump_line(std::format("hook {} at draw {} ({} items, list {}, chunks {})", name, index, count,
                                  run_order_.size(), count ? chunks_for(count) : 0u));
    };
    // A range of the zone's runs, the objects' or the characters' parts, recorded in chunks on the host's workers when
    // it is large (record_parallel): each chunk its own list with its state set, the chunks run in their order.
    const auto split = [&](auto range, auto&& draw) {
        const UINT chunks = chunks_for(range.count);
        record_parallel(chunks, [&](UINT i) {
            auto part = range;
            part.first = range.first + static_cast<UINT>(UINT64{range.count} * i / chunks);
            part.count = range.first + static_cast<UINT>(UINT64{range.count} * (i + 1) / chunks) - part.first;
            draw(part);
        });
    };
    // The zone's colour: at its place among the opaque draws, or over its pre-pass after the opaque objects and
    // characters (rhi::Zone::colour_after_opaque), where what covers it fails its equal test and is not shaded.
    const auto zone_colour = [&] {
        if (zone_light_ready_ && !skipped(kSkipZone)) {
            // Coarse Lamp Light (rhi::Zone::light): the light its readers among the opaque runs read, just before them.
            hook("zone light", zone_->light.count);
            constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            constexpr auto render = D3D12_RESOURCE_STATE_RENDER_TARGET;
            auto* light = post_.images[ZoneLight].image.Get();
            transition(list(), light, sampled, render);
            split(zone_->light, [&](const ZoneRange& r) { draw_zone_light(r); });
            transition(list(), light, render, sampled);
            gpu_mark("zone light");
        }
        hook("zone opaque", zone_->opaque.count);
        if (zone_->opaque.count && !skipped(kSkipZone)) split(zone_->opaque, [&](const ZoneRange& r) { draw_zone(r); });
        zone_colour_drawn_ = ran = true;
        gpu_mark("zone");
    };
    if (zone_ && !zone_opaque_drawn_ && index >= zone_->opaque_at) {
        if (zone_->depth.count) {
            hook("zone depth", zone_->depth.count);
            if (!skipped(kSkipZone)) split(zone_->depth, [&](const ZoneRange& r) { draw_zone(r); });
            gpu_mark("zone depth prepass");
            if (sky_.pending) {
                // The clouds over the pre-pass, only in the tiles where sky shows (compute_clouds; Vulkan's
                // SkyRenderer::march_clouds), before the sky reads them.
                hook("clouds over the pre-pass");
                auto* depth = scene_bind_.depth->image.Get();
                constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                list()->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
                transition(list(), depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, read);
                compute_clouds(*sky_effects_, &scene_bind_.depth->sample);
                transition(list(), depth, read, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                sky_.pending = false;
                restore_scene();
                gpu_mark("sky prepare (clouds)");
            }
            if (sky_late_) {
                // The sky only where the zone's depth left the far plane (draw: sky_late_), under what is coloured
                // next; the characters and objects drawn over it later cover what little it shaded for nothing.
                hook("sky behind the zone");
                restore_scene();
                draw_sky(*scene_bind_.slot, *sky_effects_, scene_bind_.samples, true);
                restore_scene();
                gpu_mark("sky");
            }
        }
        zone_opaque_drawn_ = ran = true;
        if (!zone_->colour_after_opaque) zone_colour();
    }
    if (objects_ && !objects_opaque_drawn_ && index >= objects_->opaque_at) {
        hook("objects opaque", objects_->opaque.count);
        if (objects_->opaque.count && !skipped(kSkipObjects))
            split(objects_->opaque, [&](const ObjectRange& r) { draw_objects(r); });
        objects_opaque_drawn_ = ran = true;
        gpu_mark("objects");
    }
    if (rings_ && !ring_snapshot_ && index >= rings_->world_end) {
        hook("ring snapshot");
        snapshot_ring_depth();
        ring_snapshot_ = ran = true;
        gpu_mark("rings");
    }
    if (actors_ && !actors_opaque_drawn_ && index >= actors_->opaque_at) {
        hook("actors opaque", actors_->opaque.count);
        if (actors_->opaque.count && !skipped(kSkipActors))
            split(actors_->opaque, [&](const ActorRange& r) { draw_actors(r); });
        actors_opaque_drawn_ = ran = true;
        gpu_mark("actors");
    }
    if (zone_ && zone_opaque_drawn_ && !zone_colour_drawn_ && (!objects_ || objects_opaque_drawn_) &&
        (!actors_ || actors_opaque_drawn_))
        zone_colour();
    if (rings_ && !rings_drawn_ && index >= rings_->draw_at) {
        hook("rings");
        draw_rings();
        rings_drawn_ = ran = true;
        gpu_mark("rings");
    }
    if (zone_ && !zone_copied_ && index >= zone_->translucent_at) {
        hook("zone copies");
        if (zone_->water_copies && zone_->translucent.count) copy_zone_scene();
        zone_copied_ = ran = true;
        gpu_mark("depth copy, translucent");
    }
    if (flora_ && !flora_drawn_ && index >= flora_->draw_at) {
        hook("flora");
        if (!skipped(kSkipFlora)) draw_flora();
        flora_drawn_ = ran = true;
        gpu_mark("flora");
    }
    if (objects_ && !objects_translucent_drawn_ && index >= objects_->translucent_at) {
        hook("objects translucent", objects_->translucent.count);
        if (objects_->translucent.count && !skipped(kSkipObjects))
            split(objects_->translucent, [&](const ObjectRange& r) { draw_objects(r); });
        objects_translucent_drawn_ = ran = true;
        gpu_mark("objects translucent");
    }
    if (actors_ && !actors_translucent_drawn_ && index >= actors_->translucent_at) {
        hook("actors translucent", actors_->translucent.count);
        if (actors_->translucent.count && !skipped(kSkipActors))
            split(actors_->translucent, [&](const ActorRange& r) { draw_actors(r); });
        actors_translucent_drawn_ = ran = true;
        gpu_mark("actors translucent");
    }
    if (zone_ && !zone_translucent_drawn_ && index >= zone_->translucent_at) {
        hook("zone translucent", zone_->translucent.count);
        dump_image("depth_before_water", scene_bind_.depth->image.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
        if (zone_->translucent.count && !skipped(kSkipZone)) {
            const auto& t = zone_->translucent;
            if (pass_timing_ && chunks_for(t.count) == 1) {
                // While the passes are timed and the runs go on this list: the water's (zone.frag's kWaterSurface, 8,
                // render::zone_flags in ZonePush tex2.z) marked apart from the zone's other blended and additive runs.
                const auto water = [&](UINT i) { return (zone_->runs[i].push[6] & 8u) != 0; };
                for (UINT at = t.first, end = t.first + t.count; at < end;) {
                    UINT stop = at + 1;
                    while (stop < end && water(stop) == water(at)) ++stop;
                    draw_zone({at, stop - at});
                    gpu_mark(water(at) ? "zone water" : "zone translucent");
                    at = stop;
                }
            } else {
                split(t, [&](const ZoneRange& r) { draw_zone(r); });
            }
        }
        zone_translucent_drawn_ = ran = true;
        gpu_mark("zone translucent");
    }
    if (particles_due(index)) {
        hook("particles");
        draw_particles(index);
        ran = true;
        gpu_mark("particles, fire, weather");
    }
    if (ran) restore_scene();
    return ran;
}

void Renderer::snapshot_ring_depth() {
    auto* cmd = list();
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
    auto* cmd = list();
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
    auto* cmd = list();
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
