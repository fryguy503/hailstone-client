// post.frag flags, also used when moving lighting ahead of a temporal resolve.
constexpr UINT kDither = 4, kAo = 8, kIndirect = 32, kAoHalf = 64;

Srv Renderer::lookup(const unsigned char* bytes, UINT width, UINT height, UINT components) {
    std::vector<std::uint8_t> rgba(width * height * 4);
    for (std::size_t p = 0; p < rgba.size() / 4; ++p)
        std::copy_n(bytes + components * p, components, rgba.data() + p * 4);
    const std::uint8_t* pixels = rgba.data();
    const auto handle = texture(kColor, width, height, &pixels, 1);
    auto view = views_->GetGPUDescriptorHandleForHeapStart();
    view.ptr += static_cast<UINT64>(resources_[static_cast<UINT>(handle.id)].size) * stride_;
    return view;
}

// Included after Renderer. Allocate resources before opening the command
// list, so a failed pipeline or upload cannot strand a half-recorded frame.
void Renderer::prepare_post(const Frame& frame) {
    if (!plan_.temporal) post_.valid = false;
    if (!frame.effects) return;
    auto ensure = [&](UINT shader) { filters_.ensure(device_.Get(), pipelines_, shader); };
    const auto target = [&](UINT image, UINT w, UINT h, DXGI_FORMAT format) {
        auto& t = post_.images[image];
        if (t.image) return;
        const bool gamma = image == Graded;
        auto desc = image_desc(w, h, gamma ? DXGI_FORMAT_R8G8B8A8_TYPELESS : format);
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        t.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        t.attachment = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 3 + image);
        D3D12_RENDER_TARGET_VIEW_DESC rtv{};
        rtv.Format = format;
        rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        device_->CreateRenderTargetView(t.image.Get(), &rtv, t.attachment);
        t.sample = sample(t.image.Get(), format, kViewCount + image);
        if (gamma) post_.graded_srgb = sample(t.image.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, kViewCount + static_cast<UINT>(ImageCount));
    };
    const UINT w = plan_.temporal ? frame.width : width_;
    const UINT h = plan_.temporal ? frame.height : height_;
    const auto& post = frame.effects->post;
    if (post.depth[3] > 0.0f) {
        ensure(DepthCopy);
        if (frame.msaa > 1) ensure(DepthCopyMs);
        ensure(Final);
        target(ReverseZ, width_, height_, DXGI_FORMAT_R32_FLOAT);
        if (render::sun_shafts_run(post.sun[2])) {
            const UINT across = render::shafts_side(width_), down = render::shafts_side(height_);
            ensure(CoverPass);
            ensure(ShaftsPass);
            target(SkyCover, across, down, DXGI_FORMAT_R8_UNORM);
            target(Shafts, across, down, DXGI_FORMAT_R16_FLOAT);
        }
        if (post.flags & kAo) {
            ensure(Ambient);
            if (post.flags & kAoHalf) {
                const AoHalfExtent ao_size = ao_half_extent(width_, height_);
                target(OcclusionHalf, ao_size.width, ao_size.height, DXGI_FORMAT_R32_UINT);
            } else target(Occlusion, width_, height_, DXGI_FORMAT_R32_UINT);
        }
        if (plan_.temporal && (post.flags & (kAo | kIndirect))) {
            ensure(Prep);
            target(Prepared, width_, height_, kHdr);
        }
    }
    if (plan_.temporal) {
        ensure(Resolve);
        target(History0, w, h, kHdr);
        target(History1, w, h, kHdr);
    }
    if (plan_.bloom) {
        ensure(Down);
        ensure(Up);
        for (UINT i = 0; i < 6; ++i)
            target(Bloom0 + i, std::max(1u, w >> (i + 1)), std::max(1u, h >> (i + 1)), kHdr);
    }
    if (plan_.intermediate()) target(Graded, w, h, kColor);
    if (plan_.upscale) {
        ensure(Easu);
        target(Upscaled, frame.width, frame.height, kColor);
    }
    if (plan_.upscale || plan_.sharpen) ensure(Rcas);
    if (plan_.smaa) {
        ensure(EdgeLow + plan_.smaa - 1);
        ensure(WeightLow + plan_.smaa - 1);
        ensure(BlendEdges);
        target(Edges, w, h, kColor);
        target(Weights, w, h, kColor);
        if (plan_.upscale) target(Blended, w, h, kColor);
        // The two permanent lookup textures share the material upload queue.
        // Upload before prepare(), which borrows pointers into resources_.
        if (!filters_.area.ptr) filters_.area = lookup(tables::areaTexBytes, AREATEX_WIDTH, AREATEX_HEIGHT, 2);
        if (!filters_.search.ptr) filters_.search = lookup(tables::searchTexBytes, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1);
    }
}

void Renderer::finish_scene(const Frame& frame, const Slot& slot, UINT samples, Srv depth) {
    auto* cmd = list();
    auto& images = post_.images;
    const auto& e = *frame.effects;
    const UINT w = plan_.temporal ? frame.width : width_;
    const UINT h = plan_.temporal ? frame.height : height_;
    const auto draw_to = [&](UINT image, bool begin) {
        constexpr auto read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto write = D3D12_RESOURCE_STATE_RENDER_TARGET;
        if (!begin) cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        transition(cmd, images[image].image.Get(), begin ? read : write, begin ? write : read);
        return images[image].attachment;
    };
    auto lit = scene_.sample;
    const auto& p = e.post;
    const bool native = p.depth[3] > 0.0f;
    const bool half = (p.flags & kAoHalf) != 0;
    const UINT phase = static_cast<UINT>(sequence_);
    Srv occlusion = null_ao_;
    if (native) {
        // One conversion per frame. AO, indirect light and shafts then
        // share the original single-sample, reversed-depth contract.
        filters_.draw(cmd, samples > 1 ? DepthCopyMs : DepthCopy, draw_to(ReverseZ, true),
                      width_, height_, 0u, depth);
        draw_to(ReverseZ, false);
        gpu_mark("ambient occlusion depth");
        const auto reversed = images[ReverseZ].sample;
        if (p.flags & kAo) {
            const UINT image = half ? OcclusionHalf : Occlusion;
            // Sample full-size depth at every radius (kAoMipBiasOff).
            struct AoPush { float projection[4], params[4], options[4]; };
            const AoPush ao{{p.ao[0], p.ao[1], p.depth[0], p.depth[1]},
                            {p.ao[2], p.ao[3], 0.1f * static_cast<float>(height_),
                             p.horizons ? 1.0f + static_cast<float>(plan_.temporal ? phase % 8 : 0) : 0.0f},
                            {16, 0, 0, half ? 1.0f : 0.0f}};
            const AoHalfExtent ao_size = ao_half_extent(width_, height_);
            filters_.draw(cmd, Ambient, draw_to(image, true), half ? ao_size.width : width_, half ? ao_size.height : height_,
                          ao, reversed, reversed);
            draw_to(image, false);
            occlusion = images[image].sample;
            gpu_mark("ambient occlusion");
        }
        if (plan_.temporal && (p.flags & (kAo | kIndirect))) {
            struct PrepPush { float previous[16], depth[4], jitter[4], offset[4], sun[4]; };
            PrepPush prep{{}, {p.depth[0], p.depth[1], p.depth[2], (p.flags & kAo) ? (half ? 2.0f : 1.0f) : 0.0f},
                          {}, {(p.flags & kIndirect) ? p.depth[3] : 0.0f, static_cast<float>(phase % 8),
                               p.ao[0], p.ao[1]}, {}};
            // temporal_prep.frag's sun: x the packed contact sun, w the world light's switch.
            prep.sun[0] = p.sun_color[3];
            prep.sun[3] = p.sun[3];
            filters_.draw(cmd, Prep, draw_to(Prepared, true), width_, height_, prep, lit, occlusion, reversed);
            draw_to(Prepared, false);
            lit = images[Prepared].sample;
            gpu_mark("indirect light prepare");
        }
    }
    if (plan_.temporal) {
        struct ResolvePush {
            float sizes[4], jitter[4], params[4], previous[16];
        } push{{static_cast<float>(width_), static_cast<float>(height_), static_cast<float>(w), static_cast<float>(h)},
               {e.jitter[0], e.jitter[1], e.data[7][2], e.reset_history || !post_.valid ? 1.0f : 0.0f},
               {12.0f, 0, 0, 0}, {}};
        std::copy_n(e.reprojection, 16, push.previous);
        const UINT next = History0 + (1u - post_.history);
        filters_.draw(cmd, Resolve, draw_to(next, true), w, h, push, lit, {}, depth,
                      images[History0 + post_.history].sample);
        draw_to(next, false);
        post_.history = 1u - post_.history;
        post_.valid = true;
        lit = images[next].sample;
        gpu_mark("temporal resolve");
    }
    if (plan_.bloom) {
        struct BloomPush {
            float texel_x, texel_y, target_x, target_y;
            UINT first;
        };
        const auto step = [&](UINT level, bool down) {
            const UINT src = down ? level : level + 2;
            const UINT dst = level + 1;
            const auto inverse = [](UINT size) { return 1.0f / static_cast<float>(std::max(1u, size)); };
            const BloomPush push{inverse(w >> src), inverse(h >> src), inverse(w >> dst), inverse(h >> dst),
                                 src == 0 ? 1u : 0u};
            filters_.draw(cmd, down ? Down : Up, draw_to(Bloom0 + level, true),
                          std::max(1u, w >> dst), std::max(1u, h >> dst), push,
                          src == 0 ? lit : images[Bloom0 + src - 1].sample);
            draw_to(Bloom0 + level, false);
        };
        for (UINT level = 0; level < 6; ++level) step(level, true);
        for (UINT level = 5; level-- > 0;) step(level, false);
        gpu_mark("bloom");
    }

    Srv shafts = null_color_;
    if (native && render::sun_shafts_run(p.sun[2])) {
        // As VkContext::draw_sun_shafts.
        const UINT across = render::shafts_side(width_), down = render::shafts_side(height_);
        const std::array<float, 4> sun{p.sun[0], p.sun[1], static_cast<float>(width_) / static_cast<float>(height_), 0};
        filters_.draw(cmd, CoverPass, draw_to(SkyCover, true), across, down, sun, images[ReverseZ].sample);
        draw_to(SkyCover, false);
        filters_.draw(cmd, ShaftsPass, draw_to(Shafts, true), across, down, sun, images[SkyCover].sample);
        draw_to(Shafts, false);
        shafts = images[Shafts].sample;
        gpu_mark("sun shafts");
    }

    const auto output = plan_.intermediate() ? draw_to(Graded, true) : slot.view;
    const auto bloom = plan_.bloom ? images[Bloom0].sample : null_color_;
    const D3D12_VIEWPORT view{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    if (native) {
        auto post = p;
        post.frame = phase;
        if (plan_.temporal) post.flags &= ~(kAo | kIndirect);
        if (plan_.upscale || plan_.sharpen) post.flags &= ~kDither;
        std::array<UINT, 32> push{};
        static_assert(offsetof(PostParams, ao) == sizeof(push));
        std::memcpy(push.data(), &post, sizeof(push));
        filters_.draw(cmd, Final, output, w, h, push, lit, occlusion, images[ReverseZ].sample, bloom, shafts);
        cmd->SetGraphicsRootSignature(pipelines_.root.Get());
    } else {
        // Model previews and direct API clients without a depth projection
        // keep the shared tone mapper.
        const D3D12_RECT full{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
        cmd->RSSetViewports(1, &view);
        cmd->RSSetScissorRects(1, &full);
        cmd->OMSetRenderTargets(1, &output, FALSE, nullptr);
        cmd->SetGraphicsRootSignature(pipelines_.root.Get());
        cmd->SetGraphicsRootConstantBufferView(2, slot.environment.gpu->GetGPUVirtualAddress());
        cmd->SetGraphicsRootDescriptorTable(3, depth);
        cmd->SetGraphicsRootDescriptorTable(4, bloom);
        cmd->SetGraphicsRootDescriptorTable(5, lit);
        cmd->SetPipelineState(samples > 1 ? pipelines_.ms_post.Get() : pipelines_.post.Get());
        cmd->DrawInstanced(3, 1, 0, 0);
    }
    gpu_mark("post (fog, grade)");
    if (!plan_.intermediate()) return;
    draw_to(Graded, false);
    auto source = images[Graded].sample;

    if (plan_.smaa) {
        struct SmaaPush {
            float metrics[4], offset[4];
            UINT flags, pad[3];
        } push{{1.0f / view.Width, 1.0f / view.Height, view.Width, view.Height}, {}, 2u, {}};
        constexpr float black[4]{};
        const auto edges = draw_to(Edges, true);
        cmd->ClearRenderTargetView(edges, black, 0, nullptr);
        filters_.draw(cmd, EdgeLow + plan_.smaa - 1, edges, w, h, push, source);
        draw_to(Edges, false);
        filters_.draw(cmd, WeightLow + plan_.smaa - 1, draw_to(Weights, true), w, h, push,
                      images[Edges].sample, filters_.area, filters_.search);
        draw_to(Weights, false);
        filters_.draw(cmd, BlendEdges, plan_.upscale ? draw_to(Blended, true) : slot.view, w, h, push,
                      post_.graded_srgb, images[Weights].sample);
        if (plan_.upscale) {
            draw_to(Blended, false);
            source = images[Blended].sample;
        }
        gpu_mark("smaa");
    }
    if (plan_.upscale || plan_.sharpen) {
        struct FsrPush {
            float sizes[4], offset[4], sharpness;
            UINT flags, frame, pad;
        } push{{view.Width, view.Height, static_cast<float>(frame.width), static_cast<float>(frame.height)},
               {}, e.sharpness, e.dither ? 6u : 2u, static_cast<UINT>(sequence_), 0};
        if (plan_.upscale) {
            filters_.draw(cmd, Easu, draw_to(Upscaled, true), frame.width, frame.height, push, source);
            draw_to(Upscaled, false);
            source = images[Upscaled].sample;
        }
        filters_.draw(cmd, Rcas, slot.view, frame.width, frame.height, push, source);
        gpu_mark("upscale");
    }
    cmd->SetGraphicsRootSignature(pipelines_.root.Get());
}
