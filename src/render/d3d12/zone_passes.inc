// Included by backend.cpp after actor_passes.inc. The zone (rhi::Zone, zone_pipelines.inc), drawn as the Vulkan
// renderer's ZoneRenderer draws it (render/zone_renderer.cpp draw, draw_shadow, prepare_reflection): the host's runs,
// each one indexed, instanced draw with its push block, from the zone's own vertex, instance and index buffers. The
// opaque runs at their place in the scene's draws, before the characters; the copies of the opaque scene (its colour,
// and its depth as reverse Z, which zone.frag reads as Vulkan's) where the translucent runs begin, before the flora;
// the translucent runs (the water first) after the translucent characters, as Vulkan's order has them. The casters
// into the sun's cascades before the characters', and the reflection before the characters' reflected parts. The
// lights' shadow cubes (rhi::Zone::lamp_faces, Vulkan's draw_point_shadows) before all of them.

bool Renderer::zone_light_target() {
    if (zone_light_failed_) return false;
    auto& light = post_.images[ZoneLight];
    if (light.image) return true;
    auto desc = image_desc(width_, height_, kHdr);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    light.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, true);
    if (!light.image) {
        zone_light_failed_ = true; // Retry after resize.
        return false;
    }
    light.attachment = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 3 + ZoneLight);
    device_->CreateRenderTargetView(light.image.Get(), nullptr, light.attachment);
    return true;
}

void Renderer::prepare_zone(const Frame& frame, Slot& slot, UINT samples) {
    zone_ = nullptr;
    zone_opaque_drawn_ = zone_colour_drawn_ = zone_copied_ = zone_translucent_drawn_ = false;
    const Zone* z = frame.zone;
    if (!z || !z->run_count) return;
    if (!actor_supported_) {
        if (!zone_refusal_logged_ && log_) {
            constexpr std::string_view text = "DX12: resource binding tier 1: the zone's runs are not drawn";
            log_(2, text.data(), text.size());
        }
        zone_refusal_logged_ = true;
        return;
    }
    const auto resolve = [&](UINT64 id, Kind kind) -> const Resource& {
        const auto index = static_cast<UINT>(id);
        if (!id || index >= resources_.size() || resources_[index].id != id || resources_[index].kind != kind)
            fail("invalid or expired zone handle");
        return resources_[index];
    };
    // As the host checked them (render::Renderer::present): the module trusts no count it indexes with.
    const auto range = [&](const ZoneRange& r) { return UINT64{r.first} + r.count <= z->run_count; };
    const auto& vertices = resolve(z->vertices.id, Kind::Raw);
    const auto& instances = resolve(z->instances.id, Kind::Raw);
    const auto& indices = resolve(z->indices.id, Kind::Indices);
    if (!z->runs || !vertices.size || vertices.size % Zone::kVertexBytes || !instances.size ||
        instances.size % Zone::kInstanceBytes || !z->scene || !z->scene_bytes || z->scene_bytes % 16 ||
        z->scene_bytes > Zone::kMaxSceneBytes || (z->motions && (!z->motion_bytes || z->motion_bytes % 16)) ||
        !z->textures || !z->texture_count || z->texture_count > Zone::kMaxTextures || z->opaque_at > frame.count ||
        z->translucent_at > frame.count || z->opaque_at > z->translucent_at || !range(z->opaque) ||
        !range(z->translucent) || !range(z->mirror) || !range(z->depth) || z->colour_after_opaque > 1 ||
        !range(z->light) || z->light_width > 2 || z->light_height > 2 ||
        (z->light.count && (!z->light_width || !z->light_height || !z->depth.count)) ||
        (z->depth.count && !frame.effects) || z->cascade_count > Zone::kMaxCascades ||
        (z->mirror.count && !frame.effects) || z->mirror_slot >= z->texture_count ||
        (z->cascade_count && (!frame.effects || !frame.effects->shadow_size || !z->caster_scene ||
                              !z->caster_scene_bytes || z->caster_scene_bytes % 16 ||
                              z->caster_scene_bytes > Zone::kMaxSceneBytes)))
        fail("invalid zone");
    for (UINT i = 0; i < z->cascade_count; ++i) {
        const auto& c = z->cascades[i];
        if (!range(c.runs) || UINT64{c.x} + c.width > frame.effects->shadow_size ||
            UINT64{c.y} + c.height > frame.effects->shadow_size)
            fail("invalid zone cascade");
    }
    if (z->lamp_face_count > Zone::kMaxLampFaces ||
        (z->lamp_face_count && (!frame.effects || !frame.effects->lamp_size || !frame.effects->lamp_cubes)))
        fail("invalid zone lamp faces");
    for (UINT i = 0; i < z->lamp_face_count; ++i) {
        const auto& f = z->lamp_faces[i];
        if (!range(f.runs) || f.cube >= frame.effects->lamp_cubes || f.face >= kLampFaces || f.clear > 1)
            fail("invalid zone lamp face");
    }
    // Each run's indices against the vertices the host proved (render::Renderer::present).
    const UINT64 instance_count = instances.size / Zone::kInstanceBytes;
    for (UINT i = 0; i < z->run_count; ++i) {
        const auto& run = z->runs[i];
        if (run.pass >= kZonePasses || run.two_sided > 1 || run.front_ccw > 1 || !run.instance_count || UINT64{run.first_index} + run.index_count > indices.size / sizeof(UINT) ||
            UINT64{run.first_instance} + run.instance_count > instance_count)
            fail("invalid zone run");
    }
    for (UINT i = 0; i < z->texture_count; ++i) resolve(z->textures[i].id, Kind::Texture);
    if (z->grid[0].id) {
        for (const auto& g : z->grid) resolve(g.id, Kind::Raw);
        if (!z->lamp_shadows || !z->lamp_shadow_bytes || z->lamp_shadow_bytes % 4 || !z->lamp_constants ||
            !z->lamp_constant_bytes || z->lamp_constant_bytes % 16)
            fail("invalid zone light grid");
    }
    if (z->ground_layers.id) {
        const auto& layers = resolve(z->ground_layers.id, Kind::Raw);
        if (!layers.size || layers.size % Zone::kGroundLayerBytes) fail("invalid zone ground layers");
    }

    const bool modern = frame.effects != nullptr;
    // Coarse Lamp Light (rhi::Zone::light): with one sample, the modern lighting and the device's coarse rate, into
    // ZoneLight (the scene's size, RGBA16F: about 30 MB at 2560 x 1440), made the first frame that draws it. Without
    // it the light's readers draw as the equal pass, working their light out themselves.
    zone_light_ready_ = false;
    if (z->light.count && shades_coarse_ && samples == 1 && modern && !zone_light_failed_) {
        zone_light_ready_ = zone_light_target();
        const bool wide = z->light_width > 1, tall = z->light_height > 1;
        zone_light_rate_ = wide && tall ? D3D12_SHADING_RATE_2X2
                           : wide       ? D3D12_SHADING_RATE_2X1
                           : tall       ? D3D12_SHADING_RATE_1X2
                                        : D3D12_SHADING_RATE_1X1;
    }
    for (const auto* r : {&z->opaque, &z->translucent, &z->depth})
        for (UINT i = r->first; i < r->first + r->count; ++i)
            zone_pipelines_.ensure(device_.Get(), zone_run_pass(z->runs[i]), z->runs[i].ground_overlay != 0, modern,
                                   samples, ZonePipelines::cull(z->runs[i]));
    if (zone_light_ready_)
        for (UINT i = z->light.first; i < z->light.first + z->light.count; ++i)
            zone_pipelines_.ensure(device_.Get(), kZonePassLight, false, true, 1, ZonePipelines::cull(z->runs[i]));
    if (z->cascade_count) zone_pipelines_.ensure_shadow(device_.Get(), sun_depth_.depth);
    if (z->lamp_face_count && lamp_map_) zone_pipelines_.ensure_lamp(device_.Get());
    for (UINT i = z->mirror.first; i < z->mirror.first + z->mirror.count; ++i)
        zone_pipelines_.ensure_mirror(device_.Get(), ZonePipelines::cull(z->runs[i]));
    if (z->water_copies && z->translucent.count) {
        ensure_depth_copy(samples);
        if (samples == 1 && !water_copy_.image && !water_copy_failed_) {
            const auto desc = image_desc(width_, height_, kHdr);
            water_copy_.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                         nullptr, true);
            if (water_copy_.image) water_copy_.sample = sample(water_copy_.image.Get(), kHdr, kWaterView);
            else water_copy_failed_ = true; // Retry after resize.
        }
    }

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
    const auto image_view = [&](ID3D12Resource* image, DXGI_FORMAT format, UINT index, bool array) {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = format;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (array) {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.MipLevels = 1;
            desc.Texture2DArray.ArraySize = 1;
        } else {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Texture2D.MipLevels = 1;
        }
        device_->CreateShaderResourceView(image, &desc, view(index));
    };
    const UINT index = static_cast<UINT>(&slot - slots_.data());
    const UINT first = kZoneViews + kZoneSlotViews * index;

    // b0 space1: the Scene block, its view jittered as the scene's draws are (draw_batches).
    fill(slot.zone_scene, z->scene, z->scene_bytes);
    if (plan_.temporal) {
        float matrix[16];
        std::memcpy(matrix, slot.zone_scene.mapped, sizeof(matrix));
        for (int i = 0; i < 16; i += 4) {
            matrix[i] += jitter_x_ * matrix[i + 3];
            matrix[i + 1] += jitter_y_ * matrix[i + 3];
        }
        std::memcpy(slot.zone_scene.mapped, matrix, sizeof(matrix));
    }
    // The cascades' runs' block (its casters' matrices), unjittered.
    if (z->cascade_count) fill(slot.zone_caster_scene, z->caster_scene, z->caster_scene_bytes);
    // t1..t6 space1: the grid, the motion rows (t4), this frame's lamp shadows and constants; null views without them.
    if (z->grid[0].id) {
        for (UINT g = 0; g < 3; ++g) {
            const auto& buffer = resources_[static_cast<UINT>(z->grid[g].id)];
            raw(buffer.storage.gpu.Get(), buffer.size, first + g);
        }
        fill(slot.zone_lamp_shadows, z->lamp_shadows, z->lamp_shadow_bytes);
        fill(slot.zone_lamp_constants, z->lamp_constants, z->lamp_constant_bytes);
        raw(slot.zone_lamp_shadows.gpu.Get(), z->lamp_shadow_bytes, first + 4);
        raw(slot.zone_lamp_constants.gpu.Get(), z->lamp_constant_bytes, first + 5);
    } else {
        for (UINT g : {0u, 1u, 2u, 4u, 5u}) raw(nullptr, 0, first + g);
    }
    if (z->motions) {
        fill(slot.zone_motions, z->motions, z->motion_bytes);
        raw(slot.zone_motions.gpu.Get(), z->motion_bytes, first + 3);
    } else {
        raw(nullptr, 0, first + 3);
    }
    // t0..t4 space2: the sun's atlas as a one-slice array, the copies (colour: the 1x copy or the multisampled
    // scene's resolve; depth: reverse Z), the water map (none here) and the lights' cubes (the lamp map).
    const UINT copies = first + ZonePipelines::kGridViews;
    const bool shadowed = modern && atlas_;
    image_view(shadowed ? shadow_.image.Get() : nullptr, sun_depth_.view, copies, true);
    ID3D12Resource* color = z->water_copies ? (samples > 1 ? scene_.image.Get() : water_copy_.image.Get()) : nullptr;
    image_view(color, kHdr, copies + 1, false);
    image_view(z->water_copies ? post_.images[ZoneDepth].image.Get() : nullptr, DXGI_FORMAT_R32_FLOAT, copies + 2, false);
    image_view(nullptr, DXGI_FORMAT_R32_FLOAT, copies + 3, true);
    lamp_view(view(copies + 4), modern);
    // t0..t2 space3: the clouds' shade (the sky pass's, when it has one), the light pass's light (read by its
    // readers, kZonePassFetched; a null view without it) and the ground's detail layers (a null view without them).
    const UINT shade = copies + ZonePipelines::kCopyViews;
    ID3D12Resource* clouds = sky_.volume ? sky_.images[Shade].Get() : nullptr;
    image_view(clouds, clouds ? clouds->GetDesc().Format : kColor, shade, false);
    image_view(zone_light_ready_ ? post_.images[ZoneLight].image.Get() : nullptr, kHdr, shade + 1, false);
    if (z->ground_layers.id) {
        const auto& layers = resources_[static_cast<UINT>(z->ground_layers.id)];
        raw(layers.storage.gpu.Get(), layers.size, shade + 2);
    } else {
        raw(nullptr, 0, shade + 2);
    }

    // The textures: this slot's table, its entries made again where the host's slots changed since its last frame.
    auto& made = zone_images_[index];
    const UINT images = kZoneImages + Zone::kMaxTextures * index;
    const UINT rewrite = std::max(z->texture_count, zone_image_counts_[index]);
    // The reflection's slot holds the mirror's image this frame (zone.frag reads it there), made again each frame.
    const UINT mirror = z->mirror.count ? z->mirror_slot : 0;
    constexpr UINT64 kMirrorMade = UINT64_MAX;
    for (UINT i = 0; i < rewrite; ++i) {
        const UINT64 id = i < z->texture_count ? z->textures[i].id : 0;
        if (mirror && i == mirror) {
            image_view(mirror_.image.Get(), kHdr, images + i, false);
            made[i] = kMirrorMade;
            continue;
        }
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
    if (zone_image_counts_[index] == 0 && z->texture_count < Zone::kMaxTextures) {
        // The slot's first frame: the rest of its range null, so no entry names what a texture freed held.
        for (UINT i = z->texture_count; i < Zone::kMaxTextures; ++i) image_view(nullptr, kColor, images + i, false);
    }
    zone_image_counts_[index] = z->texture_count;
    zone_ = z;
}

// The zone's root signature, tables, Scene block (`casters`: the cascades' runs' block) and buffers.
void Renderer::bind_zone(const Slot& slot, bool casters) {
    auto* cmd = list();
    const auto& z = *zone_;
    const UINT index = static_cast<UINT>(&slot - slots_.data());
    const auto gpu = [&](UINT at) {
        auto handle = views_->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(at) * stride_;
        return handle;
    };
    cmd->SetGraphicsRootSignature(zone_pipelines_.root.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT first = kZoneViews + kZoneSlotViews * index;
    const auto& block = casters ? slot.zone_caster_scene : slot.zone_scene;
    cmd->SetGraphicsRootConstantBufferView(ZonePipelines::Scene, block.gpu->GetGPUVirtualAddress());
    cmd->SetGraphicsRootDescriptorTable(ZonePipelines::Images, gpu(kZoneImages + Zone::kMaxTextures * index));
    cmd->SetGraphicsRootDescriptorTable(ZonePipelines::Grid, gpu(first));
    cmd->SetGraphicsRootDescriptorTable(ZonePipelines::Copies, gpu(first + ZonePipelines::kGridViews));
    cmd->SetGraphicsRootDescriptorTable(ZonePipelines::Shade,
                                        gpu(first + ZonePipelines::kGridViews + ZonePipelines::kCopyViews));
    const auto& vertices = resources_[static_cast<UINT>(z.vertices.id)];
    const auto& instances = resources_[static_cast<UINT>(z.instances.id)];
    const auto& indices = resources_[static_cast<UINT>(z.indices.id)];
    const D3D12_VERTEX_BUFFER_VIEW buffers[] = {
        {vertices.storage.gpu->GetGPUVirtualAddress(), vertices.size, Zone::kVertexBytes},
        {instances.storage.gpu->GetGPUVirtualAddress(), instances.size, Zone::kInstanceBytes}};
    cmd->IASetVertexBuffers(0, 2, buffers);
    const D3D12_INDEX_BUFFER_VIEW ib{indices.storage.gpu->GetGPUVirtualAddress(), indices.size, DXGI_FORMAT_R32_UINT};
    cmd->IASetIndexBuffer(&ib);
}

// `range`'s runs, each with its pipeline (`pipeline` for all of them when given) and its push block.
void Renderer::draw_zone_runs(const ZoneRange& range, ID3D12PipelineState* pipeline, bool modern, UINT samples,
                              bool mirror) {
    auto* cmd = list();
    const auto& z = *zone_;
    ID3D12PipelineState* bound = nullptr;
    for (UINT i = range.first; i < range.first + range.count; ++i) {
        const auto& run = z.runs[i];
        if (!run.index_count) continue;
        const UINT culling = ZonePipelines::cull(run);
        auto* program = pipeline ? pipeline
                        : mirror ? zone_pipelines_.mirror[culling].Get()
                                 : zone_pipelines_.programs[ZonePipelines::slot(zone_run_pass(run), run.ground_overlay != 0,
                                                                                modern, samples, culling)]
                                       .Get();
        if (program != bound) {
            cmd->SetPipelineState(program);
            bound = program;
        }
        cmd->SetGraphicsRoot32BitConstants(ZonePipelines::Push, 32, run.push, 0);
        cmd->DrawIndexedInstanced(run.index_count, run.instance_count, run.first_index, 0, run.first_instance);
    }
}

// The scene's runs at a hook (scene_hooks): the opaque or the translucent ones, into the scene's targets.
void Renderer::draw_zone(const ZoneRange& range) {
    auto* cmd = list();
    const auto& bind = scene_bind_;
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &full);
    cmd->OMSetRenderTargets(1, &bind.color, FALSE, &bind.depth->attachment);
    bind_zone(*bind.slot, false);
    draw_zone_runs(range, nullptr, bind.modern, bind.samples);
}

// The zone's light pass (rhi::Zone::light; Vulkan's ZoneRenderer::draw_light), over the pre-pass and right before the
// zone's colour: the lit runs' light without the sun's direct term into ZoneLight, testing the scene's depth equal, at
// the frame's coarse rate (a draw's shading rate, variable-rate shading tier 1), then the rate back at 1 x 1 for what
// this list records next. The scene's colour pass reads it at its pixel (kZonePassFetched).
void Renderer::draw_zone_light(const ZoneRange& range) {
    auto* cmd = list();
    const auto& bind = scene_bind_;
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &full);
    cmd->OMSetRenderTargets(1, &post_.images[ZoneLight].attachment, FALSE, &bind.depth->attachment);
    bind_zone(*bind.slot, false);
    ComPtr<ID3D12GraphicsCommandList5> rated;
    if (SUCCEEDED(cmd->QueryInterface(IID_PPV_ARGS(&rated)))) rated->RSSetShadingRate(zone_light_rate_, nullptr);
    draw_zone_runs(range, nullptr, true, 1);
    if (rated) rated->RSSetShadingRate(D3D12_SHADING_RATE_1X1, nullptr);
}

// The copies of the opaque scene the water reads, before the translucent draws: the colour (the multisampled
// scene resolved into its single-sample image, or the 1x scene copied), and the depth as reverse Z from sample zero
// (the ring snapshot's filter). For a perspective projection 1 - d is the reversed depth of the same near and far
// planes, which zone.frag's view_depth reads.
void Renderer::copy_zone_scene() {
    auto* cmd = list();
    const auto& bind = scene_bind_;
    dump_image("depth_before_copy", bind.depth->image.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto render = D3D12_RESOURCE_STATE_RENDER_TARGET;
    cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    if (bind.samples > 1) {
        auto* source = ms_color_.image.Get();
        transition(cmd, source, render, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        transition(cmd, scene_.image.Get(), sampled, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        cmd->ResolveSubresource(scene_.image.Get(), 0, source, 0, ms_format_);
        transition(cmd, scene_.image.Get(), D3D12_RESOURCE_STATE_RESOLVE_DEST, sampled);
        transition(cmd, source, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, render);
    } else if (water_copy_.image) {
        transition(cmd, scene_.image.Get(), render, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(cmd, water_copy_.image.Get(), sampled, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd->CopyResource(water_copy_.image.Get(), scene_.image.Get());
        transition(cmd, water_copy_.image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, sampled);
        transition(cmd, scene_.image.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, render);
    }
    dump_image("zone_depth_before", post_.images[ZoneDepth].image.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    copy_scene_depth();
    dump_image("zone_depth_copy", post_.images[ZoneDepth].image.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

// The opaque scene's depth as reverse Z (rhi_reverse.frag) in ZoneDepth, the copy the zone's water and the particles
// read (Vulkan's begin_translucent copy): its image before the frame, then the copy at the first place that needs it.
void Renderer::ensure_depth_copy(UINT samples) {
    filters_.ensure(device_.Get(), pipelines_, samples > 1 ? DepthCopyMs : DepthCopy);
    auto& copy = post_.images[ZoneDepth];
    if (copy.image) return;
    auto desc = image_desc(width_, height_, DXGI_FORMAT_R32_FLOAT);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    copy.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    copy.attachment = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 3 + ZoneDepth);
    device_->CreateRenderTargetView(copy.image.Get(), nullptr, copy.attachment);
    copy.sample = sample(copy.image.Get(), DXGI_FORMAT_R32_FLOAT, kViewCount + static_cast<UINT>(ZoneDepth));
}

void Renderer::copy_scene_depth() {
    auto* cmd = list();
    const auto& bind = scene_bind_;
    const auto& depth = *bind.depth;
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto render = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr auto depth_write = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    auto& copy = post_.images[ZoneDepth];
    transition(cmd, depth.image.Get(), depth_write, sampled);
    transition(cmd, copy.image.Get(), sampled, render);
    const struct { float unused[4]; } push{};
    filters_.draw(cmd, bind.samples > 1 ? DepthCopyMs : DepthCopy, copy.attachment, width_, height_, push, depth.sample);
    transition(cmd, copy.image.Get(), render, sampled);
    transition(cmd, depth.image.Get(), sampled, depth_write);
    depth_copied_ = true;
    if (dump_) {
        const auto d = depth.image->GetDesc();
        const auto c = copy.image->GetDesc();
        dump_line(std::format("copy_scene_depth (list {}): from depth {} ({}x{} format {}, view {}) into ZoneDepth {} "
                              "({}x{} format {}, target {}), filter {}, pipeline {}",
                              run_order_.size(), static_cast<const void*>(depth.image.Get()), d.Width, d.Height,
                              static_cast<int>(d.Format), depth.sample.ptr, static_cast<const void*>(copy.image.Get()),
                              c.Width, c.Height, static_cast<int>(c.Format), copy.attachment.ptr,
                              bind.samples > 1 ? "DepthCopyMs" : "DepthCopy",
                              static_cast<const void*>(filters_.programs[bind.samples > 1 ? DepthCopyMs : DepthCopy].Get())));
    }
}

// The casters into the sun's atlas, after the world's draws there and before the characters': each cascade within
// its scissor (zone_shadow.vert takes the cascade's matrix from the Scene block, moved into its quarter by the host).
void Renderer::draw_zone_shadows(const Slot& slot, UINT first, UINT count) {
    auto* cmd = list();
    const auto& z = *zone_;
    bind_zone(slot, true);
    for (UINT c = first; c < std::min(z.cascade_count, first + count); ++c) {
        const auto& cascade = z.cascades[c];
        if (!cascade.runs.count || !cascade.width || !cascade.height) continue;
        const auto x = static_cast<LONG>(cascade.x), y = static_cast<LONG>(cascade.y);
        const D3D12_RECT clip{x, y, x + static_cast<LONG>(cascade.width), y + static_cast<LONG>(cascade.height)};
        cmd->RSSetScissorRects(1, &clip);
        draw_zone_runs(cascade.runs, zone_pipelines_.shadow.Get(), true, 1);
    }
}

// The lights' shadow cubes (rhi::Effects::lamp_size's order; Vulkan's draw_point_shadows with VkContext::
// begin_point_shadow and copy_point_shadow), before the scene and the sun's cascades: a map made since the last frame
// cleared whole; the zone's faces cleared first (the caches drawn this frame); the copies, a cache into its live
// cube; then the faces drawn over what they hold: the zone's moving parts, the objects, the characters; then a cache
// read back (rhi::LampRead). Each face into its layer of the lamp map, each kind with its own tables bound (the zone's
// Scene block is not read).
void Renderer::draw_lamps(const Slot& slot, const Effects& effects, LampRead* read) {
    auto* cmd = list();
    constexpr auto sampled = kLampRead;
    constexpr auto depth_write = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    const auto target = [&](UINT index) { return attachment(lamp_dsv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, index); };
    const D3D12_VIEWPORT whole{0, 0, static_cast<float>(lamp_size_), static_cast<float>(lamp_size_), 0, 1};
    const D3D12_RECT full{0, 0, static_cast<LONG>(lamp_size_), static_cast<LONG>(lamp_size_)};
    // A face's layer bound, the viewport and scissor its own (a pass's binding leaves them as they were).
    const auto face_target = [&](UINT cube, UINT face) {
        const auto layer = target(cube * kLampFaces + face);
        cmd->OMSetRenderTargets(0, nullptr, FALSE, &layer);
        return layer;
    };
    transition(cmd, lamp_map_.Get(), sampled, depth_write);
    if (lamp_fresh_) {
        cmd->ClearDepthStencilView(target(lamp_cubes_ * kLampFaces), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        lamp_fresh_ = false;
    }
    cmd->RSSetViewports(1, &whole);
    cmd->RSSetScissorRects(1, &full);
    const bool zone_faces = zone_ && zone_->lamp_face_count && zone_pipelines_.lamp;
    const auto zone_round = [&](bool cleared) {
        if (!zone_faces) return;
        bool bound = false;
        for (UINT i = 0; i < zone_->lamp_face_count; ++i) {
            const auto& f = zone_->lamp_faces[i];
            if ((f.clear != 0) != cleared || f.cube >= lamp_cubes_) continue; // past a map that could not be made
            if (!bound) {
                bind_zone(slot, false);
                bound = true;
            }
            const auto layer = face_target(f.cube, f.face);
            if (f.clear) cmd->ClearDepthStencilView(layer, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
            draw_zone_runs(f.runs, zone_pipelines_.lamp.Get(), true, 1);
        }
    };
    zone_round(true);

    // The copies, each cube's six faces whole (a depth image copies whole subresources): their layers out of depth
    // writing, copied, and back. The host gives each cube once among them.
    const UINT copies = std::min(effects.lamp_copy_count, Effects::kMaxLampCopies);
    if (copies) {
        std::array<D3D12_RESOURCE_BARRIER, 2 * kLampFaces * Effects::kMaxLampCopies> barriers{};
        UINT count = 0;
        const auto barrier = [&](UINT layer, D3D12_RESOURCE_STATES to) {
            auto& b = barriers[count++];
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {lamp_map_.Get(), layer, depth_write, to};
        };
        for (UINT c = 0; c < copies; ++c) {
            const auto& copy = effects.lamp_copies[c];
            for (UINT f = 0; f < kLampFaces; ++f) {
                barrier(copy.from * kLampFaces + f, D3D12_RESOURCE_STATE_COPY_SOURCE);
                barrier(copy.to * kLampFaces + f, D3D12_RESOURCE_STATE_COPY_DEST);
            }
        }
        cmd->ResourceBarrier(count, barriers.data());
        for (UINT c = 0; c < copies; ++c) {
            const auto& copy = effects.lamp_copies[c];
            for (UINT f = 0; f < kLampFaces; ++f) {
                D3D12_TEXTURE_COPY_LOCATION to{lamp_map_.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
                D3D12_TEXTURE_COPY_LOCATION from = to;
                to.SubresourceIndex = copy.to * kLampFaces + f;
                from.SubresourceIndex = copy.from * kLampFaces + f;
                cmd->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            }
        }
        for (UINT b = 0; b < count; ++b) std::swap(barriers[b].Transition.StateBefore, barriers[b].Transition.StateAfter);
        cmd->ResourceBarrier(count, barriers.data());
    }

    zone_round(false);
    if (objects_ && objects_->lamp_face_count && object_pipelines_.lamp) {
        bind_objects(slot, false);
        for (UINT i = 0; i < objects_->lamp_face_count; ++i) {
            const auto& f = objects_->lamp_faces[i];
            if (f.cube >= lamp_cubes_ || !f.parts.count) continue;
            face_target(f.cube, f.face);
            draw_object_parts(f.parts, object_pipelines_.lamp.Get(), false, true, 1);
        }
    }
    if (actors_ && actors_->lamp_face_count && actor_pipelines_.lamp) {
        bind_actors(slot, false);
        for (UINT i = 0; i < actors_->lamp_face_count; ++i) {
            const auto& f = actors_->lamp_faces[i];
            if (f.cube >= lamp_cubes_ || !f.parts.count) continue;
            face_target(f.cube, f.face);
            draw_actor_parts(slot, f.parts, actor_pipelines_.lamp.Get(), false, true, 1);
        }
    }
    // The cache the host asked to read, as it stands now (rhi::LampRead).
    if (read) read_lamp(*read);
    transition(cmd, lamp_map_.Get(), depth_write, sampled);
}

// The reflection, after the world's reflected draws and before the characters', into the mirror's targets as bound.
void Renderer::draw_zone_mirror(const Slot& slot) {
    auto* cmd = list();
    const D3D12_RECT full{0, 0, static_cast<LONG>(std::max(1u, width_ / 2)),
                          static_cast<LONG>(std::max(1u, height_ / 2))};
    cmd->RSSetScissorRects(1, &full);
    bind_zone(slot, false);
    draw_zone_runs(zone_->mirror, nullptr, true, 1, true);
}
