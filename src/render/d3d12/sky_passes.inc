// The atmosphere and the compute stages are built from the GLSL Vulkan uses: the atmosphere reading this frame's
// scattering table (shaders/sky_lut.comp, as Vulkan's render/sky_lut.h), and the cloud march, unmasked, or over the
// zone's depth pre-pass only where sky shows (clouds.comp as it is, over cloud_mask.comp's tiles; cmake/
// D3D12Shaders.cmake).
#include "dx12/atmosphere.h"
#include "dx12/atmosphere_vs.h"
#include "dx12/cloud_mask.h"
#include "dx12/cloud_noise.h"
#include "dx12/clouds.h"
#include "dx12/clouds_masked.h"
#include "dx12/sky_lut.h"

constexpr auto kSkyRead = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
constexpr auto kSkyWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr UINT kCloudWords = 56; // clouds.comp binding 5, through extent
static_assert(offsetof(CloudParams, extent) + 16 == kCloudWords * sizeof(float));

void create_cloud_pipelines(ID3D12Device* device, SkyPass& sky) {
    // The two kernels share a root signature. The noise images are contiguous
    // in both tables so the noise pass can fill all three with one binding.
    // The masked march's two masks (t7, t8) a table, as parameter 7: two root views would take the signature past its
    // 64 words.
    D3D12_DESCRIPTOR_RANGE ranges[] = {
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 3, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 4, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 6, 0, 0},
    };
    D3D12_DESCRIPTOR_RANGE masks{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 7, 0, 0};
    D3D12_ROOT_PARAMETER params[8]{};
    for (UINT i = 0; i < 5; ++i) {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[i].DescriptorTable = {1, &ranges[i]};
    }
    params[5].ParameterType = params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[5].Constants = {0, 0, 1};
    params[6].Constants = {5, 0, kCloudWords};
    params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[7].DescriptorTable = {1, &masks};
    D3D12_STATIC_SAMPLER_DESC samplers[4]{};
    for (UINT i = 0; i < 4; ++i) {
        auto& s = samplers[i];
        s.ShaderRegister = i;
        s.AddressU = s.AddressV = s.AddressW =
            i == 3 ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        s.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        s.MaxAnisotropy = 1;
        s.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    }
    D3D12_ROOT_SIGNATURE_DESC desc{8, params, 4, samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob;
    check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
          "serialize cloud signature");
    check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&sky.root)), "create cloud signature");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = sky.root.Get();
    pso.CS = {dxbc_cloud_noise, sizeof(dxbc_cloud_noise)};
    check(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&sky.noise)), "create cloud noise");
    pso.CS = {dxbc_clouds, sizeof(dxbc_clouds)};
    check(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&sky.march)), "create cloud march");
    pso.CS = {dxbc_clouds_masked, sizeof(dxbc_clouds_masked)};
    check(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&sky.masked)), "create masked cloud march");

    // The mask's kernel (cloud_mask.comp): b0 the cloud image's size and its `quick` (0),
    // t0 the scene's depth (read by its texels),
    // u1 the mask, u2 the marked count.
    D3D12_DESCRIPTOR_RANGE depth{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER mask[4]{};
    mask[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    mask[0].Constants = {0, 0, 3};
    mask[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    mask[1].DescriptorTable = {1, &depth};
    mask[2].ParameterType = mask[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    mask[2].Descriptor = {1, 0};
    mask[3].Descriptor = {2, 0};
    D3D12_STATIC_SAMPLER_DESC point{};
    point.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    point.AddressU = point.AddressV = point.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    point.MaxAnisotropy = 1;
    point.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    D3D12_ROOT_SIGNATURE_DESC mask_desc{4, mask, 1, &point, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    check(D3D12SerializeRootSignature(&mask_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
          "serialize cloud mask signature");
    check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&sky.mask_root)), "create cloud mask signature");
    pso.pRootSignature = sky.mask_root.Get();
    pso.CS = {dxbc_cloud_mask, sizeof(dxbc_cloud_mask)};
    check(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&sky.mask)), "create cloud mask");
}

// The scattering table's kernel: the two sums' images as one UAV table (u0, u1), the sun's direction and the haze in
// four root constants (b0, sky_lut.comp's push block).
void create_sky_table_pipeline(ID3D12Device* device, SkyPass& sky) {
    D3D12_DESCRIPTOR_RANGE sums{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &sums};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 4};
    D3D12_ROOT_SIGNATURE_DESC desc{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob;
    check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
          "serialize sky table signature");
    check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&sky.table_root)), "create sky table signature");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = sky.table_root.Get();
    pso.CS = {dxbc_sky_lut, sizeof(dxbc_sky_lut)};
    check(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&sky.table)), "create sky table");
}

void Renderer::sky_image(UINT image, UINT width, UINT height, UINT depth, DXGI_FORMAT format) {
    auto& texture = sky_.images[image];
    if (texture) return;
    auto desc = image_desc(width, height, format);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (depth > 1) {
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        desc.DepthOrArraySize = static_cast<UINT16>(depth);
    }
    texture = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, kSkyRead);
    auto bind = [&](UINT index, Srv& gpu) {
        gpu = views_->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += static_cast<UINT64>(index) * stride_;
        return attachment(views_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, index);
    };
    // All six are single-mip, fully typed resources. The default views
    // include all slices of a volume and preserve its dimensionality.
    device_->CreateShaderResourceView(texture.Get(), nullptr, bind(kSkyViews + image, sky_.reads[image]));
    device_->CreateUnorderedAccessView(texture.Get(), nullptr, nullptr,
                                        bind(kSkyViews + SkyImages + image, sky_.writes[image]));
}

void Renderer::prepare_sky(const Frame& frame, Slot& slot, UINT samples) {
    const auto* e = frame.effects;
    auto& sky = sky_;
    sky.enabled = e && e->clouds.atmosphere[0][3] > 0;
    sky.volume = sky.enabled && e->clouds.extent[0] > 0 && e->clouds.extent[1] > 0;
    sky.skyline = sky.enabled && e->skyline;
    if (!sky.volume) sky.valid = false;
    if (!sky.enabled) return;
    auto& pipeline = sky.atmosphere[samples / 2];
    if (!pipeline) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = pipelines_.root.Get();
        pso.VS = {dxbc_atmosphere_vs, sizeof(dxbc_atmosphere_vs)};
        pso.PS = {dxbc_atmosphere, sizeof(dxbc_atmosphere)};
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;
        pso.RasterizerState.MultisampleEnable = samples > 1;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = kHdr;
        pso.DSVFormat = kDepth;
        pso.SampleMask = UINT32_MAX;
        pso.SampleDesc.Count = samples;
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        check(device_->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)), "create atmosphere");
        // Behind what is drawn: atmosphere.vert puts the triangle at depth 0, Vulkan's reverse-Z far plane; here the
        // viewport's depth range of [1, 1] (draw_sky) puts it at this module's far plane, and an equal test passes
        // only where the depth is still the clear's. Nothing is written to the depth.
        pso.DepthStencilState.DepthEnable = TRUE;
        pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
        check(device_->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&sky.behind[samples / 2])),
              "create atmosphere behind");
    }
    // The scattering table (Vulkan's render/sky_lut.h), worked out each frame for the sun where it stands
    // (compute_sky_table) and read once a pixel, in place of marching the atmosphere at each pixel.
    if (!sky.table) create_sky_table_pipeline(device_.Get(), sky);
    sky_image(SkyRayleigh, kSkyTableWidth, kSkyTableHeight, 1, kHdr);
    sky_image(SkyMie, kSkyTableWidth, kSkyTableHeight, 1, kHdr);
    constexpr UINT bytes = (18 + 2 + 768) * 16;
    if (!slot.skyline.gpu) slot.skyline = acquire_buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
    if (sky.skyline) std::memcpy(slot.skyline.mapped, e->skyline, bytes);
    else std::memset(slot.skyline.mapped, 0, bytes);
    if (!sky.volume) {
        if (!sky.clear.ptr) {
            const std::uint8_t clear[]{0, 0, 0, 255};
            sky.clear = lookup(clear, 1, 1, 4);
        }
        return;
    }
    const auto w = static_cast<UINT>(e->clouds.extent[0]), h = static_cast<UINT>(e->clouds.extent[1]);
    if (!valid_size(w, h) || e->clouds.extent[2] < 0 || e->clouds.extent[2] > 128)
        fail("invalid cloud dimensions");
    if (!sky.march) create_cloud_pipelines(device_.Get(), sky);
    if (w != sky.width || h != sky.height) {
        if (sky.width) wait(sequence_);
        sky.images[CloudsA].Reset();
        sky.images[CloudsB].Reset();
        sky.valid = false;
        sky.width = w;
        sky.height = h;
    }
    sky_image(Shape, 128, 128, 128, kColor);
    sky_image(Detail, 32, 32, 32, kColor);
    sky_image(Weather, 512, 512, 1, kColor);
    sky_image(CloudsA, w, h, 1, kHdr);
    sky_image(CloudsB, w, h, 1, kHdr);
    sky_image(Shade, 128, 128, 1, kHdr);
    if (e->clouds.extent[3]) cloud_masks(w, h);
}

void Renderer::cloud_masks(UINT width, UINT height) {
    auto& sky = sky_;
    // cloud_mask.glsl's cloud_tiles: kCloudTileSide (8) texels a side.
    const UINT tiles_x = (width + 7) / 8, tiles_y = (height + 7) / 8;
    if (tiles_x == sky.tiles_x && tiles_y == sky.tiles_y) return;
    if (sky.tiles_x) wait(sequence_); // frames in flight read the old ones
    sky.counted = {};
    const UINT64 bytes = UINT64{tiles_x} * tiles_y * sizeof(UINT);
    auto desc = buffer_desc(bytes);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    for (auto& m : sky.masks) m = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, kSkyRead);
    auto one = buffer_desc(sizeof(UINT));
    one.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    sky.count = allocate(one, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    for (auto& r : sky.count_reads)
        r = allocate(buffer_desc(sizeof(UINT)), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    // A mask of zeros (and the count's zero), then one with every tile marched: cloud_mask.glsl's kCloudTileSky and
    // kCloudTileKept.
    sky.fill = allocate(buffer_desc(2 * bytes), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* mapped = nullptr;
    const D3D12_RANGE none{};
    check(sky.fill->Map(0, &none, &mapped), "map cloud mask fill");
    std::memset(mapped, 0, static_cast<std::size_t>(bytes));
    std::fill_n(static_cast<UINT*>(mapped) + bytes / sizeof(UINT), bytes / sizeof(UINT), 3u);
    sky.fill->Unmap(0, nullptr);
    // For the mask written (masks[0] with CloudsA's), t7 it and t8 the other: raw views.
    for (UINT written = 0; written < 2; ++written) {
        for (UINT j = 0; j < 2; ++j) {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R32_TYPELESS;
            view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Buffer.NumElements = tiles_x * tiles_y;
            view.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            const UINT index = kCloudMaskViews + 2 * written + j;
            device_->CreateShaderResourceView(sky.masks[written ^ j].Get(), &view,
                                              attachment(views_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, index));
        }
        sky.mask_tables[written] = views_->GetGPUDescriptorHandleForHeapStart();
        sky.mask_tables[written].ptr += static_cast<UINT64>(kCloudMaskViews + 2 * written) * stride_;
    }
    sky.tiles_x = tiles_x;
    sky.tiles_y = tiles_y;
    sky.masks_fresh = true;
}

bool Renderer::clouds_wait_for_depth(const Effects& e, UINT samples) {
    // render::cloud_mask_usable's terms, the pre-pass asked of this frame's zone, then the choice (taken only where
    // the mask could run, as Vulkan's CloudRenderer::wants_mask).
    if (!e.clouds.extent[3] || samples != 1 || e.clouds.extent[2] != 0 || !sky_.tiles_x || !sky_.mask) return false;
    if (!zone_ || !zone_->depth.count || skipped(kSkipZone)) return false;
    return sky_.choice.take();
}

void Renderer::read_cloud_count(UINT index) {
    auto& sky = sky_;
    UINT& tiles = sky.counted[index];
    if (!tiles) return;
    void* mapped = nullptr;
    const D3D12_RANGE read{0, sizeof(UINT)};
    // A count that cannot be read is left out: the choice stays as it was.
    if (SUCCEEDED(sky.count_reads[index]->Map(0, &read, &mapped))) {
        UINT marked = 0;
        std::memcpy(&marked, mapped, sizeof(marked));
        const D3D12_RANGE none{};
        sky.count_reads[index]->Unmap(0, &none);
        sky.choice.counted(static_cast<float>(marked) / static_cast<float>(tiles));
    }
    tiles = 0;
}

void Renderer::compute_clouds(const Effects& e, const Srv* depth) {
    auto* cmd = list();
    auto& sky = sky_;
    // The mask written with this frame's cloud image (masks[0] with CloudsA's): from the pre-pass's depth, else every
    // tile (Vulkan's record_mask fills it with both bits), so the next frame masked reads a whole last mask.
    const UINT written = sky.next == CloudsA ? 0u : 1u;
    if (sky.tiles_x) {
        const UINT64 bytes = UINT64{sky.tiles_x} * sky.tiles_y * sizeof(UINT);
        constexpr auto copy = D3D12_RESOURCE_STATE_COPY_DEST;
        constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        if (sky.masks_fresh) {
            for (auto& m : sky.masks) {
                transition(cmd, m.Get(), kSkyRead, copy);
                cmd->CopyBufferRegion(m.Get(), 0, sky.fill.Get(), bytes, bytes);
                transition(cmd, m.Get(), copy, kSkyRead);
            }
            sky.masks_fresh = false;
        }
        auto* mask = sky.masks[written].Get();
        transition(cmd, mask, kSkyRead, copy);
        cmd->CopyBufferRegion(mask, 0, sky.fill.Get(), depth ? 0 : bytes, bytes);
        if (depth) {
            cmd->CopyBufferRegion(sky.count.Get(), 0, sky.fill.Get(), 0, sizeof(UINT));
            transition(cmd, mask, copy, uav);
            transition(cmd, sky.count.Get(), copy, uav);
            cmd->SetComputeRootSignature(sky.mask_root.Get());
            cmd->SetPipelineState(sky.mask.Get());
            const std::int32_t push[3]{static_cast<std::int32_t>(sky.width), static_cast<std::int32_t>(sky.height), 0};
            cmd->SetComputeRoot32BitConstants(0, 3, push, 0);
            cmd->SetComputeRootDescriptorTable(1, *depth);
            cmd->SetComputeRootUnorderedAccessView(2, mask->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(3, sky.count->GetGPUVirtualAddress());
            cmd->Dispatch(sky.tiles_x, sky.tiles_y, 1);
            transition(cmd, mask, uav, kSkyRead);
            transition(cmd, sky.count.Get(), uav, D3D12_RESOURCE_STATE_COPY_SOURCE);
            const UINT index = static_cast<UINT>(recording_slot_ - slots_.data());
            cmd->CopyBufferRegion(sky.count_reads[index].Get(), 0, sky.count.Get(), 0, sizeof(UINT));
            transition(cmd, sky.count.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, copy);
            sky.counted[index] = sky.tiles_x * sky.tiles_y;
        } else {
            transition(cmd, mask, copy, kSkyRead);
        }
    }
    cmd->SetComputeRootSignature(sky.root.Get());
    const auto access = [&](UINT image, bool write) {
        transition(cmd, sky.images[image].Get(), write ? kSkyRead : kSkyWrite, write ? kSkyWrite : kSkyRead);
    };
    if (!sky.generated) {
        cmd->SetPipelineState(sky.noise.Get());
        for (UINT i = Shape; i <= Weather; ++i) access(i, true);
        cmd->SetComputeRootDescriptorTable(0, sky.writes[Shape]);
        for (UINT i = Shape; i <= Weather; ++i) {
            cmd->SetComputeRoot32BitConstant(5, i, 0);
            const UINT groups = i == Shape ? 32 : i == Detail ? 8 : 128;
            cmd->Dispatch(groups, groups, i == Weather ? 1 : groups);
        }
        for (UINT i = Shape; i <= Weather; ++i) access(i, false);
        sky.generated = true;
    }
    const UINT previous = sky.next == CloudsA ? CloudsB : CloudsA;
    access(sky.next, true);
    access(Shade, true);
    cmd->SetPipelineState(depth ? sky.masked.Get() : sky.march.Get());
    if (depth) cmd->SetComputeRootDescriptorTable(7, sky.mask_tables[written]);
    cmd->SetComputeRootDescriptorTable(1, sky.reads[Shape]);
    cmd->SetComputeRootDescriptorTable(2, sky.reads[previous]);
    cmd->SetComputeRootDescriptorTable(3, sky.writes[sky.next]);
    cmd->SetComputeRootDescriptorTable(4, sky.writes[Shade]);
    auto params = e.clouds;
    if (!sky.valid || e.reset_history) params.wind[3] = 1.0f;
    cmd->SetComputeRoot32BitConstants(6, kCloudWords, &params, 0);
    const auto shade = static_cast<UINT>(params.extent[2]);
    cmd->Dispatch((std::max(sky.width, shade) + kCloudGroupWidth - 1) / kCloudGroupWidth,
                  (std::max(sky.height, shade) + kCloudGroupHeight - 1) / kCloudGroupHeight, 1);
    access(sky.next, false);
    access(Shade, false);
    sky.next = previous;
    sky.valid = true;
}

void Renderer::compute_sky_table(const Effects& effects) {
    auto* cmd = list();
    auto& sky = sky_;
    for (const UINT image : {SkyRayleigh, SkyMie}) transition(cmd, sky.images[image].Get(), kSkyRead, kSkyWrite);
    cmd->SetComputeRootSignature(sky.table_root.Get());
    cmd->SetPipelineState(sky.table.Get());
    cmd->SetComputeRootDescriptorTable(0, sky.writes[SkyRayleigh]); // and SkyMie's after it
    cmd->SetComputeRoot32BitConstants(1, 4, effects.clouds.atmosphere[0], 0); // to_sun, w the haze
    constexpr UINT kGroup = 8; // sky_lut.comp's local size
    static_assert(kSkyTableWidth % kGroup == 0 && kSkyTableHeight % kGroup == 0);
    cmd->Dispatch(kSkyTableWidth / kGroup, kSkyTableHeight / kGroup, 1);
    for (const UINT image : {SkyRayleigh, SkyMie}) transition(cmd, sky.images[image].Get(), kSkyWrite, kSkyRead);
}

void Renderer::draw_sky(const Slot& slot, const Effects& effects, UINT samples, bool behind) {
    auto* cmd = list();
    const UINT current = sky_.next == CloudsA ? CloudsB : CloudsA;
    cmd->SetPipelineState((behind ? sky_.behind : sky_.atmosphere)[samples / 2].Get());
    if (behind) {
        // (Not named "far": Windows' headers make that word an empty macro.)
        const D3D12_VIEWPORT at_far_plane{0, 0, static_cast<float>(width_), static_cast<float>(height_), 1, 1};
        cmd->RSSetViewports(1, &at_far_plane);
    }
    cmd->SetGraphicsRootDescriptorTable(4, sky_.volume ? sky_.reads[current] : sky_.clear);
    // The scattering table at t3 and t4, where the scene's resolved colour and opaque depth go: none is read before
    // the copies for the water set them, so they are left as null views after.
    cmd->SetGraphicsRootDescriptorTable(5, sky_.reads[SkyRayleigh]);
    cmd->SetGraphicsRootDescriptorTable(7, sky_.reads[SkyMie]);
    cmd->SetGraphicsRootConstantBufferView(2, slot.skyline.gpu->GetGPUVirtualAddress());
    cmd->SetGraphicsRoot32BitConstants(0, 16, effects.clouds.inverse_view_proj, 0);
    cmd->SetGraphicsRoot32BitConstants(0, 16, effects.clouds.atmosphere, 16);
    D3D12_RECT rect{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetScissorRects(1, &rect);
    cmd->DrawInstanced(3, 1, 0, 0);
    if (behind) {
        const D3D12_VIEWPORT view{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
        cmd->RSSetViewports(1, &view);
    }
    cmd->SetGraphicsRootDescriptorTable(4, effects.reflection_count ? mirror_.sample : null_color_);
    cmd->SetGraphicsRootDescriptorTable(5, null_color_);
    cmd->SetGraphicsRootDescriptorTable(7, null_depth_);
    cmd->SetGraphicsRootConstantBufferView(2, slot.environment.gpu->GetGPUVirtualAddress());
}
