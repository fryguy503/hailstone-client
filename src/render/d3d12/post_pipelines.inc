// Included by backend.cpp after the common pipeline and target definitions.
// These arrays come from the same GLSL as the Vulkan passes.
#include "dx12/ao.h"
#include "dx12/post.h"
#include "dx12/sky_cover.h"
#include "dx12/sun_shafts.h"
#include "dx12/rhi_reverse.h"
#include "dx12/rhi_reverse_ms.h"
#include "dx12/hud_cache.h"
#include "dx12/temporal_camera.h"
#include "dx12/bloom_down.h"
#include "dx12/bloom_up.h"
#include "dx12/taa_camera.h"
#include "dx12/fsr_easu.h"
#include "dx12/fsr_rcas.h"
#include "dx12/smaa_blend.h"
#include "dx12/smaa_edges_low.h"
#include "dx12/smaa_edges_medium.h"
#include "dx12/smaa_edges_high.h"
#include "dx12/smaa_edges_ultra.h"
#include "dx12/smaa_weights_low.h"
#include "dx12/smaa_weights_medium.h"
#include "dx12/smaa_weights_high.h"
#include "dx12/smaa_weights_ultra.h"

namespace tables {
#include <AreaTex.h>
#include <SearchTex.h>
} // namespace tables

enum PostImage : UINT {
    Bloom0, Bloom5 = Bloom0 + 5, History0, History1, Graded, Edges, Weights, Blended, Upscaled,
    ReverseZ, Occlusion, OcclusionHalf, Prepared,
    RingDepth, // the world's depth before the characters, for the target rings (ring_pipelines.inc)
    ZoneDepth, // the opaque scene's depth as reverse Z, for the zone's water (zone_passes.inc)
    ZoneLight, // the zone's light pass's light (rhi::Zone::light, zone_passes.inc), made when a frame draws it
    SkyCover, Shafts, // the sun shafts, a quarter of the scene's size (render::shafts_side)
    ImageCount
};
enum PostShader : UINT {
    Down, Up, Resolve, Easu, Rcas, BlendEdges, EdgeLow, EdgeMedium, EdgeHigh, EdgeUltra,
    WeightLow, WeightMedium, WeightHigh, WeightUltra,
    DepthCopy, DepthCopyMs, Ambient, Prep, Final,
    HudComposite, // the kept HUD laid over the window (hud_cache.frag, rhi::Hud)
    CoverPass, ShaftsPass, // the sun shafts' two passes
    ShaderCount
};

using Srv = D3D12_GPU_DESCRIPTOR_HANDLE;
using Rtv = D3D12_CPU_DESCRIPTOR_HANDLE;

struct PostTargets {
    std::array<Target, ImageCount> images;
    Srv graded_srgb{};
    UINT history = 0;
    bool valid = false;
};

// Vulkan push constants become b0, combined image samplers become matching
// tN/sN pairs. No descriptor in this layout is rewritten during a frame.
struct PostPipelines {
    ComPtr<ID3D12RootSignature> root;
    std::array<ComPtr<ID3D12PipelineState>, ShaderCount> programs;
    Srv area{}, search{};

    void create(ID3D12Device* device) {
        if (root) return;
        D3D12_DESCRIPTOR_RANGE ranges[5]{};
        D3D12_ROOT_PARAMETER params[6]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 32};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC samplers[5]{};
        for (UINT i = 0; i < 5; ++i) {
            const UINT binding = i < 4 ? i : 6; // post.frag's shafts_map
            ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, binding, 0, 0};
            auto& p = params[i + 1];
            p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p.DescriptorTable = {1, &ranges[i]};
            p.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            auto& s = samplers[i];
            s.ShaderRegister = binding;
            s.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            s.MaxAnisotropy = 1;
            s.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC signature{6, params, 5, samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize post signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create post signature");
    }

    void ensure(ID3D12Device* device, const Pipelines& base, UINT shader) {
        if (programs[shader]) return;
        create(device);
        static constexpr D3D12_SHADER_BYTECODE bytecode[] = {
            {dxbc_bloom_down, sizeof(dxbc_bloom_down)},
            {dxbc_bloom_up, sizeof(dxbc_bloom_up)},
            {dxbc_taa_camera, sizeof(dxbc_taa_camera)},
            {dxbc_fsr_easu, sizeof(dxbc_fsr_easu)},
            {dxbc_fsr_rcas, sizeof(dxbc_fsr_rcas)},
            {dxbc_smaa_blend, sizeof(dxbc_smaa_blend)},
            {dxbc_smaa_edges_low, sizeof(dxbc_smaa_edges_low)},
            {dxbc_smaa_edges_medium, sizeof(dxbc_smaa_edges_medium)},
            {dxbc_smaa_edges_high, sizeof(dxbc_smaa_edges_high)},
            {dxbc_smaa_edges_ultra, sizeof(dxbc_smaa_edges_ultra)},
            {dxbc_smaa_weights_low, sizeof(dxbc_smaa_weights_low)},
            {dxbc_smaa_weights_medium, sizeof(dxbc_smaa_weights_medium)},
            {dxbc_smaa_weights_high, sizeof(dxbc_smaa_weights_high)},
            {dxbc_smaa_weights_ultra, sizeof(dxbc_smaa_weights_ultra)},
            {dxbc_rhi_reverse, sizeof(dxbc_rhi_reverse)},
            {dxbc_rhi_reverse_ms, sizeof(dxbc_rhi_reverse_ms)},
            {dxbc_ao, sizeof(dxbc_ao)},
            {dxbc_temporal_camera, sizeof(dxbc_temporal_camera)},
            {dxbc_post, sizeof(dxbc_post)},
            {dxbc_hud_cache, sizeof(dxbc_hud_cache)},
            {dxbc_sky_cover, sizeof(dxbc_sky_cover)},
            {dxbc_sun_shafts, sizeof(dxbc_sun_shafts)}
        };
        static_assert(std::size(bytecode) == ShaderCount);
        auto desc = base.descriptor(code(dxbc_screen_vs));
        desc.pRootSignature = root.Get();
        desc.InputLayout = {};
        desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        desc.PS = bytecode[shader];
        desc.RTVFormats[0] = shader <= Resolve || shader == Prep ? kHdr : kColor;
        if (shader == Ambient) desc.RTVFormats[0] = DXGI_FORMAT_R32_UINT;
        if (shader == DepthCopy || shader == DepthCopyMs) desc.RTVFormats[0] = DXGI_FORMAT_R32_FLOAT;
        if (shader == CoverPass) desc.RTVFormats[0] = DXGI_FORMAT_R8_UNORM;
        if (shader == ShaftsPass) desc.RTVFormats[0] = DXGI_FORMAT_R16_FLOAT;
        if (shader == Up) {
            auto& color = desc.BlendState.RenderTarget[0];
            color.BlendEnable = TRUE;
            color.SrcBlend = color.DestBlend = D3D12_BLEND_ONE;
        }
        if (shader == HudComposite) {
            // Premultiplied over the window, as VkContext's hud_cache pipeline.
            auto& color = desc.BlendState.RenderTarget[0];
            color.BlendEnable = TRUE;
            color.SrcBlend = color.SrcBlendAlpha = D3D12_BLEND_ONE;
            color.DestBlend = color.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            color.BlendOp = color.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&programs[shader])), "create post pipeline");
    }

    template<class Constants>
    void draw(ID3D12GraphicsCommandList* cmd, UINT shader, Rtv destination, UINT width, UINT height,
              const Constants& push, Srv source, Srv second = {}, Srv third = {}, Srv fourth = {},
              Srv fifth = {}) const {
        static_assert(sizeof(push) <= 128 && sizeof(push) % 4 == 0);
        const D3D12_VIEWPORT view{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        const D3D12_RECT full{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        cmd->RSSetViewports(1, &view);
        cmd->RSSetScissorRects(1, &full);
        cmd->OMSetRenderTargets(1, &destination, FALSE, nullptr);
        // Its own topology: a filter may be the first draw in a list (record_parallel's continuation), which has none.
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->SetGraphicsRootSignature(root.Get());
        cmd->SetPipelineState(programs[shader].Get());
        cmd->SetGraphicsRoot32BitConstants(0, static_cast<UINT>(sizeof(push) / 4), &push, 0);
        cmd->SetGraphicsRootDescriptorTable(1, source);
        cmd->SetGraphicsRootDescriptorTable(2, second.ptr ? second : source);
        cmd->SetGraphicsRootDescriptorTable(3, third.ptr ? third : source);
        cmd->SetGraphicsRootDescriptorTable(4, fourth.ptr ? fourth : source);
        cmd->SetGraphicsRootDescriptorTable(5, fifth.ptr ? fifth : source);
        cmd->DrawInstanced(3, 1, 0, 0);
    }
};

struct PostPlan {
    UINT width, height;
    bool temporal, bloom, upscale, sharpen;
    UINT smaa;
    bool intermediate() const { return smaa || sharpen || upscale; }
};

PostPlan post_plan(const Frame& frame) {
    PostPlan p{frame.width, frame.height, false, false, false, false, 0};
    if (const auto* e = frame.effects) {
        if (!(e->render_scale >= 0.33f && e->render_scale <= 1.0f) || e->smaa > 4)
            fail("invalid post settings");
        const auto pixels = [&](UINT n) {
            return std::max(1u, static_cast<UINT>(static_cast<float>(n) * e->render_scale + 0.5f));
        };
        p.width = pixels(frame.width);
        p.height = pixels(frame.height);
        p.bloom = (e->post.depth[3] > 0.0f ? e->post.grade[3] : e->data[7][3]) > 0.0f;
        p.temporal = e->temporal != 0;
        p.upscale = !p.temporal && (p.width != frame.width || p.height != frame.height);
        p.sharpen = p.temporal && e->sharpness > 0.0f;
        if (!p.temporal && frame.msaa <= 1) p.smaa = e->smaa;
    }
    return p;
}
