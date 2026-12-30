#include "render/ao_half_extent.h"
#include "render/rhi.h"
#include "render/cloud_mask_choice.h"
#include "render/heap_ranges.h"
#include "render/lawn_cull.h"
#include "render/sun_shafts.h"

#include "platform/d3d12.h"

#include "build_info.inc" // generated: this module's own stamp

#include <cstddef>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <stdexcept>
#include <array>
#include <atomic>
#include <chrono>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hailstone::render::d3d12 {
namespace {

using Microsoft::WRL::ComPtr;
using namespace rhi;
constexpr DXGI_FORMAT kColor = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT kDepth = DXGI_FORMAT_D32_FLOAT;
constexpr DXGI_FORMAT kHdr = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr UINT kFrames = 3;
// The largest sun atlas (rhi::Device::shadow_atlas_max): two cascades of 4096 a side, as Vulkan's at the Options'
// highest (High), 128 MiB in 16 bits. Vulkan takes up to 8192 a cascade from the settings file; here that is Direct3D
// 12's largest texture side and 512 MiB, so such a setting draws 4096 a cascade. Where there is no memory for the
// atlas a small one at depth 1 stands in, so the sun casts no shadows (sun_atlas logs it).
constexpr UINT kAtlasMax = 8192;
constexpr UINT kStandInAtlas = 64;
// A lamp shadow cube's faces (render/point_shadows.h kPointShadowFaces): its layers in the lamp map.
constexpr UINT kLampFaces = 6;
// The lamp map's depth (rhi::Effects::lamp_size), as Vulkan's on a device with 16-bit depth.
constexpr DXGI_FORMAT kLampDepth = DXGI_FORMAT_D16_UNORM;
// Its state while the scene reads it: the pixel shaders, and the plants' vertex shaders (plant_shadowed_light).
constexpr D3D12_RESOURCE_STATES kLampRead =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
// Material capacity remains available even before the first SMAA / clear-sky upload.
constexpr UINT kTextures = 65536 + 3;
constexpr UINT kNone = UINT32_MAX;
// The last SRVs are private to the renderer. The two null views are never overwritten.
enum : UINT { kShadowView = kTextures, kMirrorView, kSceneView, kDepthView, kMsDepthView, kWaterView,
              kNullDepth, kNullColor, kNullAo, kViewCount };

[[noreturn]] void fail(const char* message, HRESULT hr = E_FAIL) {
    Error failure{};
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG ||
        hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR)
        failure.status = Status::DeviceLost;
    std::snprintf(failure.text, sizeof(failure.text), "DX12: %s (0x%08X)", message, static_cast<UINT>(hr));
    throw failure;
}

void check(HRESULT hr, const char* operation) {
    if (FAILED(hr)) fail(operation, hr);
}

template <typename T, typename F>
T guarded(Error& error, T fallback, F&& call) noexcept {
    error = {};
    try {
        return call();
    } catch (const Error& failure) {
        error = failure;
        if constexpr (std::is_same_v<T, Status>) return failure.status;
    } catch (const std::exception& e) {
        std::snprintf(error.text, sizeof(error.text), "DX12: %s", e.what());
    } catch (...) {
        std::snprintf(error.text, sizeof(error.text), "DX12: unknown renderer error");
    }
    return fallback;
}

// The scene's shaders (surface.hlsl), compiled with the module.
#include "dx12/classic_vs.h"
#include "dx12/classic_ps.h"
#include "dx12/classic_cut.h"
#include "dx12/shadow_vs.h"
#include "dx12/shadow_cut_vs.h"
#include "dx12/shadow_cut_ps.h"
#include "dx12/surface_vs.h"
#include "dx12/surface_ps.h"
#include "dx12/surface_cut.h"
#include "dx12/water_ps.h"
#include "dx12/water_ms_ps.h"
#include "dx12/fire_ps.h"
#include "dx12/spell_ps.h"
#include "dx12/screen_vs.h"
#include "dx12/screen_ps.h"
#include "dx12/screen_ms_ps.h"
#include "dx12/plate_vs.h"
#include "dx12/plate_ps.h"
#include "dx12/plate_ms_ps.h"

template <std::size_t N>
constexpr D3D12_SHADER_BYTECODE code(const BYTE (&bytes)[N]) {
    return {bytes, N};
}

// A scene needs the same sample count on colour and depth. Colour resolves
// in hardware, depth is read through an R32_FLOAT view by the post shader.
UINT supported_samples(ID3D12Device* device, DXGI_FORMAT color) {
    const auto supports = [device](DXGI_FORMAT format, UINT bits) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT formats{};
        formats.Format = format;
        return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &formats, sizeof(formats))) &&
               (formats.Support1 & bits) == bits;
    };
    if (!supports(color, D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RESOLVE | D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET) ||
        !supports(DXGI_FORMAT_R32_FLOAT, D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD)) return 1;
    UINT counts = 1;
    for (const UINT samples : {2u, 4u}) {
        const auto available = [device, samples](DXGI_FORMAT format) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels{};
            levels.Format = format;
            levels.SampleCount = samples;
            return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS,
                                                          &levels, sizeof(levels))) && levels.NumQualityLevels > 0;
        };
        if (available(color) && available(kDepth)) counts |= samples;
    }
    return counts;
}

// A depth image's formats: as attached, as made (typeless, so it can be both), and as the shaders read it.
struct DepthFormats {
    DXGI_FORMAT depth, typeless, view;
};
constexpr DepthFormats kDepth32{DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT};
constexpr DepthFormats kDepth16{DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM};

// The sun's shadow atlas, as Vulkan's shadow maps (VkContext::create_shadow_resources): 16-bit depth first, 32-bit
// float only where the device cannot attach it, sample it and filter its comparisons. The cascades are orthographic
// over 2,000 to 4,500 units, so a 16-bit step is 0.03 to 0.07 units, under the bias and the normal offset; half the
// memory.
DepthFormats sun_depth_formats(ID3D12Device* device) {
    const auto supports = [device](DXGI_FORMAT format, UINT bits) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT formats{};
        formats.Format = format;
        return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &formats, sizeof(formats))) &&
               (formats.Support1 & bits) == bits;
    };
    if (supports(kDepth16.depth, D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) &&
        supports(kDepth16.view, D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE_COMPARISON))
        return kDepth16;
    return kDepth32;
}

constexpr UINT kBlendCount = static_cast<UINT>(Blend::Overlay) + 1;
constexpr UINT kFire = kBlendCount, kSpell = kFire + 1, kWater = kSpell + 1;
using Modes = std::array<ComPtr<ID3D12PipelineState>, kWater + 1>;
struct ScenePipelines {
    UINT counts = 1; // supported counts as a bit mask
    std::array<Modes, 3> variants; // 1x, 2x, 4x
    const Modes& at(UINT samples) const { return variants[samples / 2]; }
};

struct Pipelines {
    ComPtr<ID3D12RootSignature> root;
    ScenePipelines classic, surface;
    Modes shadow;
    ComPtr<ID3D12PipelineState> post, ms_post;
    // A name plate's text over the display, tested against the scene's depth (rhi::kPlateSurface): the Vulkan
    // renderer's plate_depth.vert and plate_depth.frag, with a single-sampled scene depth and a multisampled one.
    ComPtr<ID3D12PipelineState> plate, plate_ms;

    void create(ID3D12Device* device) {
        // b0: the draw transform and light. t0: its texture. b1: frame lighting and matrices.
        // t1..5 are the shadow, mirror, resolved colour, opaque depth and cloud shade; the atmosphere reads its
        // clouds at t2 (s2) and its scattering table at t3 and t4 (s3, s4).
        // The name plates' shaders keep Vulkan's descriptor sets as register spaces: ImGui's image at t0 and its
        // sampler at s0 space1; the scene's depth at t0 space2 (table 10) and the plate's block at b1 space2 (9).
        D3D12_DESCRIPTOR_RANGE textures[6]{};
        D3D12_ROOT_PARAMETER params[11]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 32};
        // Water reprojects reflection rays with the same transform as its vertices.
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[2].Descriptor = {1, 0};
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        constexpr UINT tables[]{1, 3, 4, 5, 7, 8};
        for (UINT i = 0; i < 6; ++i) {
            textures[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i, 0, 0};
            auto& param = params[tables[i]];
            param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            param.DescriptorTable = {1, &textures[i]};
            param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        // s0 switches between single-level UI/FX and mipped world textures.
        D3D12_DESCRIPTOR_RANGE material{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 0, 0};
        params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[6].DescriptorTable = {1, &material};
        params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[9].Constants = {1, 2, 12};
        params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_DESCRIPTOR_RANGE plate_depth{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 2, 0};
        params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[10].DescriptorTable = {1, &plate_depth};
        params[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC samplers[6]{};
        for (UINT i = 0; i < 6; ++i) {
            auto& sampler = samplers[i];
            sampler.ShaderRegister = i < 4 ? i + 1 : 0;
            sampler.Filter = i && i < 5 ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.MaxAnisotropy = 1;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        // The plates' ImGui sampler (s0 space1) as the module's other overlays' (linear_sampler_), and the one beside
        // their scene depth (s0 space2), which they only fetch.
        samplers[4].RegisterSpace = 1;
        samplers[4].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[4].AddressU = samplers[4].AddressV = samplers[4].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[4].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[5].RegisterSpace = 2;
        D3D12_ROOT_SIGNATURE_DESC signature{11, params, 6, samplers,
                                            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize root signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create root signature");

        {
            // plate_depth.vert's inputs, ImGui's vertex (locations 0..2): its position, UV and colour.
            static constexpr D3D12_INPUT_ELEMENT_DESC input[] = {
                {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, x), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, u), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                {"TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(Vertex, r), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            };
            auto desc = descriptor(code(dxbc_plate_vs));
            desc.InputLayout = {input, 3};
            desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
            desc.DepthStencilState.DepthEnable = FALSE;
            desc.BlendState.RenderTarget[0].BlendEnable = TRUE;
            desc.PS = code(dxbc_plate_ps);
            check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&plate)), "create plate pipeline");
            desc.PS = code(dxbc_plate_ms_ps);
            check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&plate_ms)), "create plate pipeline");
        }
        classic.counts = supported_samples(device, kColor);
        surface.counts = supported_samples(device, kHdr);
        create_modes(device, classic, false);
    }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC descriptor(D3D12_SHADER_BYTECODE vs) const {
        static constexpr D3D12_INPUT_ELEMENT_DESC input[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, x), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, u), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(Vertex, r), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, nx), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root.Get();
        desc.InputLayout = {input, 4};
        desc.VS = vs;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = kColor;
        desc.DSVFormat = kDepth;
        desc.SampleDesc.Count = 1;
        desc.SampleMask = UINT32_MAX;
        auto& color = desc.BlendState.RenderTarget[0];
        color.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        color.SrcBlend = D3D12_BLEND_SRC_ALPHA;
        color.BlendOp = D3D12_BLEND_OP_ADD;
        color.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        color.SrcBlendAlpha = D3D12_BLEND_ONE;
        color.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        color.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        return desc;
    }

    void create_modes(ID3D12Device* device, ScenePipelines& modes, bool modern) {
        const auto ps = modern ? code(dxbc_surface_ps) : code(dxbc_classic_ps);
        const auto cut = modern ? code(dxbc_surface_cut) : code(dxbc_classic_cut);
        auto desc = descriptor(modern ? code(dxbc_surface_vs) : code(dxbc_classic_vs));
        desc.RTVFormats[0] = modern ? kHdr : kColor;
        auto& color = desc.BlendState.RenderTarget[0];
        // The cutout shader reads the active sample count: one shader, a pipeline for each count.
        const auto variants = [&](UINT index, D3D12_SHADER_BYTECODE shader, D3D12_SHADER_BYTECODE ms = {}) {
            for (const UINT samples : {1u, 2u, 4u}) {
                if (!(modes.counts & samples)) continue;
                desc.PS = samples > 1 && ms.pShaderBytecode ? ms : shader;
                desc.SampleDesc.Count = samples;
                desc.RasterizerState.MultisampleEnable = samples > 1;
                auto& output = modes.variants[samples / 2][index];
                check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&output)), "create scene pipeline");
            }
        };
        for (UINT i = 0; i < kBlendCount; ++i) {
            const auto mode = static_cast<Blend>(i);
            if (modern && mode == Blend::Overlay) continue;
            const bool opaque = mode == Blend::Opaque || mode == Blend::Cutout;
            color.BlendEnable = !opaque;
            color.DestBlend = mode == Blend::Additive ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
            desc.DSVFormat = mode == Blend::Overlay ? DXGI_FORMAT_UNKNOWN : kDepth;
            desc.DepthStencilState.DepthEnable = mode != Blend::Overlay;
            desc.DepthStencilState.DepthWriteMask = opaque ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
            variants(i, mode == Blend::Cutout ? cut : ps);
            if (modern && mode == Blend::Alpha) {
                // The water shader composites its own background. Keep the
                // opaque depth intact for the other translucent surfaces.
                color.BlendEnable = FALSE;
                variants(kWater, code(dxbc_water_ps), code(dxbc_water_ms_ps));
            }
            if (modern && mode == Blend::Additive) {
                // The flames keep the target's alpha, as Vulkan's fire pipeline does: in the water's mirror it is what
                // covers the open air, so the reflected sky still shows round a flame.
                color.SrcBlendAlpha = D3D12_BLEND_ZERO;
                color.DestBlendAlpha = D3D12_BLEND_ONE;
                variants(kFire, code(dxbc_fire_ps));
                color.SrcBlendAlpha = D3D12_BLEND_ONE;
                color.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
                variants(kSpell, code(dxbc_spell_ps));
            }
        }
    }

    // `sun_depth`: the sun atlas's depth (sun_depth_formats), which the casters' pipelines draw into.
    void create_modern(ID3D12Device* device, DXGI_FORMAT sun_depth) {
        if (post) return;
        auto desc = descriptor(code(dxbc_shadow_vs));
        desc.InputLayout.NumElements = 1; // position only
        desc.NumRenderTargets = 0;
        desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
        desc.DSVFormat = sun_depth;
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow[static_cast<UINT>(Blend::Opaque)])),
              "create opaque shadow pipeline");
        desc.InputLayout.NumElements = 3; // position, UV and vertex alpha
        desc.VS = code(dxbc_shadow_cut_vs);
        desc.PS = code(dxbc_shadow_cut_ps);
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow[static_cast<UINT>(Blend::Cutout)])),
              "create masked shadow pipeline");

        create_modes(device, surface, true);
        desc = descriptor(code(dxbc_screen_vs));
        desc.InputLayout = {};
        desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        if (surface.counts != 1) {
            desc.PS = code(dxbc_screen_ms_ps);
            check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&ms_post)), "create MSAA post pipeline");
        }
        desc.PS = code(dxbc_screen_ps);
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&post)), "create post pipeline");
    }
};

// Every BC format is required at feature level 11_0, so none is refused here.
DXGI_FORMAT texture_format(TextureFormat format) {
    switch (format) {
    case TextureFormat::RGBA8: return kColor;
    case TextureFormat::BC1: return DXGI_FORMAT_BC1_UNORM;
    case TextureFormat::BC2: return DXGI_FORMAT_BC2_UNORM;
    case TextureFormat::BC3: return DXGI_FORMAT_BC3_UNORM;
    case TextureFormat::BC4: return DXGI_FORMAT_BC4_UNORM;
    case TextureFormat::BC5: return DXGI_FORMAT_BC5_UNORM;
    case TextureFormat::BC7: return DXGI_FORMAT_BC7_UNORM;
    }
    fail("unknown texture format");
}

bool valid_size(UINT width, UINT height) {
    constexpr UINT limit = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    return width && height && width <= limit && height <= limit;
}

D3D12_RESOURCE_DESC buffer_desc(UINT64 bytes) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}

D3D12_RESOURCE_DESC image_desc(UINT width, UINT height, DXGI_FORMAT format) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Format = format;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    return desc;
}

void transition(ID3D12GraphicsCommandList* cmd, ID3D12Resource* resource, D3D12_RESOURCE_STATES from,
                D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    cmd->ResourceBarrier(1, &barrier);
}

enum class Kind { Vertices, Indices, Texture, Raw };

struct Allocation {
    ComPtr<ID3D12Resource> gpu;
    void* mapped = nullptr; // Upload heaps stay mapped until the last resource reference is dropped.
    UINT64 capacity = 0; // Rounded buffer bytes. Textures never enter the pool.
};

// Streaming vertex/index data changes size as actors, UI and weather come into view. Keep only
// idle allocations and prefer the closest fit, so a tiny upload cannot pin a large allocation.
// Fixed storage keeps release() allocation-free. Each heap type has its own limit.
class BufferPool {
public:
    Allocation take(UINT64 capacity) noexcept {
        Allocation* best = nullptr;
        for (auto& entry : entries_) {
            if (entry.capacity < capacity || entry.capacity >= 2 * capacity) continue;
            if (!best || entry.capacity < best->capacity) best = &entry;
            if (entry.capacity == capacity) break;
        }
        if (!best) return {};
        bytes_ -= best->capacity;
        return std::exchange(*best, {});
    }

    void put(Allocation allocation) noexcept {
        if (!allocation.capacity || allocation.capacity > kBudget / 2) return;
        // Replace old entries in rotation, dropping more if needed to stay under budget.
        do {
            bytes_ -= entries_[next_].capacity;
            entries_[next_] = {};
            if (bytes_ + allocation.capacity <= kBudget) break;
            advance();
        } while (true);
        bytes_ += allocation.capacity;
        entries_[next_] = std::move(allocation);
        advance();
    }

    bool empty() const noexcept { return bytes_ == 0; }
    UINT64 bytes() const noexcept { return bytes_; } // what the idle buffers kept hold

private:
    static constexpr UINT64 kBudget = 32 * 1024 * 1024;
    std::array<Allocation, 64> entries_{};
    std::size_t next_ = 0;
    UINT64 bytes_ = 0;

    void advance() noexcept { next_ = (next_ + 1) % entries_.size(); }
};

// The uploads' bytes (Renderer::buffer, Renderer::texture), written into large mapped pages in order: an upload takes
// the next bytes of the current page, and a page is written again once every upload in it has been copied and its
// frame has finished (done). A character's look is 10 to 30 textures, and an upload buffer of their own each (a
// committed resource, made and mapped on the frame's thread) took most of the 17 to 36 ms a look cost to put up; Vulkan
// stages them in memory it already has. An upload over half a page, or past kMostPages, gets a buffer of its own.
class StagingPages {
public:
    static constexpr UINT64 kPageBytes = 32ull * 1024 * 1024;
    static constexpr std::size_t kMostPages = 8; // 256 MiB at most, as a crowd's looks go up behind the loading screen
    static constexpr std::size_t kIdlePages = 2;  // kept when no upload is in them
    struct Span {
        ID3D12Resource* buffer = nullptr;
        std::byte* mapped = nullptr; // the page's start
        UINT64 offset = 0;           // the span's, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT aligned
        UINT page = kNone;
    };

    // `bytes` in a page (`make` makes a new one: a mapped upload buffer of kPageBytes, or null), or a span with no
    // buffer when it does not fit one.
    template <class Make>
    Span take(UINT64 bytes, Make&& make) {
        if (!bytes || bytes > kPageBytes / 2) return {};
        const auto fits = [&](const Page& page) {
            return page.buffer && align(page.used) + bytes <= kPageBytes;
        };
        if (current_ == kNone || !fits(pages_[current_])) {
            current_ = kNone;
            // An empty page first (written again from its start), else a new one.
            for (UINT i = 0; i < pages_.size() && current_ == kNone; ++i)
                if (pages_[i].buffer && !pages_[i].users) {
                    pages_[i].used = 0;
                    current_ = i;
                }
            if (current_ == kNone) {
                if (live() >= kMostPages) return {};
                Page page;
                if (!make(page.buffer, page.mapped)) return {};
                current_ = slot_for(std::move(page));
            }
        }
        auto& page = pages_[current_];
        const UINT64 offset = align(page.used);
        page.used = offset + bytes;
        ++page.users;
        return {page.buffer.Get(), static_cast<std::byte*>(page.mapped), offset, current_};
    }
    // An upload in `page` has been copied, and its frame has finished (or it was dropped before it was submitted).
    void done(UINT page) noexcept {
        if (page >= pages_.size() || !pages_[page].users) return;
        if (--pages_[page].users || page == current_) return;
        // Idle: keep a few for the next burst, release the rest.
        std::size_t idle = 0;
        for (const auto& p : pages_) idle += p.buffer && !p.users ? 1u : 0u;
        if (idle > kIdlePages) pages_[page] = {};
    }
    // Whether trim would release anything.
    bool has_idle() const noexcept {
        return std::any_of(pages_.begin(), pages_.end(), [](const Page& p) { return p.buffer && !p.users; });
    }
    // What the pages made hold (rhi::Memory), in use or idle.
    UINT64 bytes() const noexcept { return static_cast<UINT64>(live()) * kPageBytes; }
    // Every idle page released (memory is short).
    void trim() noexcept {
        for (UINT i = 0; i < pages_.size(); ++i)
            if (pages_[i].buffer && !pages_[i].users) {
                pages_[i] = {};
                if (current_ == i) current_ = kNone;
            }
    }

private:
    struct Page {
        ComPtr<ID3D12Resource> buffer;
        void* mapped = nullptr;
        UINT64 used = 0;
        UINT users = 0; // uploads in it not yet done
    };
    static UINT64 align(UINT64 at) {
        constexpr UINT64 a = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        return (at + a - 1) & ~(a - 1);
    }
    std::size_t live() const {
        return static_cast<std::size_t>(
            std::count_if(pages_.begin(), pages_.end(), [](const Page& p) { return p.buffer != nullptr; }));
    }
    UINT slot_for(Page page) {
        for (UINT i = 0; i < pages_.size(); ++i)
            if (!pages_[i].buffer) {
                pages_[i] = std::move(page);
                return i;
            }
        pages_.push_back(std::move(page));
        return static_cast<UINT>(pages_.size() - 1);
    }
    std::vector<Page> pages_;
    UINT current_ = kNone;
};

// The textures uploaded (Renderer::texture), placed in heaps rather than each a committed resource of its own:
// making one costs no allocation from the system, as Vulkan's (VMA's blocks). Best fit over every heap
// (render/heap_ranges.h); a range freed joins its neighbours, and a heap left empty is released while another empty one
// is kept. A texture over half a heap is committed on its own, as VMA gives anything over half a block memory of its
// own.
//
// A heap goes back only once nothing lies in it, so after a crowd the few textures that stay (the player's, some
// effects') would hold whole heaps: 64 MiB ones kept 232 MiB unused for 88 MiB in use in Befallen after the Temple of
// Marr, 8 MiB ones with first fit 99 MiB. 8 MiB heaps, as Vulkan's 8 MiB blocks (VkContext kMemoryBlockBytes), empty far
// more often; a character's look still makes one or two heaps, not an allocation for each texture.
class TextureHeaps {
public:
    static constexpr UINT64 kHeapBytes = 8ull * 1024 * 1024;
    struct Place {
        UINT heap = kNone; // kNone: not placed (committed)
        UINT64 offset = 0, bytes = 0;
    };

    // Room for `bytes` at `alignment` (`make` makes a new heap of kHeapBytes, or null); Place::heap kNone when none.
    template <class Make>
    Place take(UINT64 bytes, UINT64 alignment, Make&& make) {
        if (!bytes || bytes > kHeapBytes / 2 || !alignment) return {};
        auto where = ranges_.take(bytes, alignment);
        if (!where) {
            auto heap = make();
            if (!heap) return {};
            const auto index = ranges_.add_heap();
            if (index >= heaps_.size()) heaps_.resize(index + 1);
            heaps_[index] = std::move(heap);
            where = ranges_.take(bytes, alignment);
        }
        if (!where) return {};
        return {static_cast<UINT>(where->heap), where->offset, where->bytes};
    }
    ID3D12Heap* heap(UINT index) const { return heaps_[index].Get(); }
    // What the heaps made hold, and what of it the placed textures take (rhi::Memory): the rest is kept unused, as a
    // heap goes back only when nothing lies in it.
    UINT64 reserved() const noexcept { return ranges_.reserved(); }
    UINT64 used() const noexcept { return ranges_.used(); }
    // A placed texture's range, once the GPU is done with it.
    void give_back(const Place& place) noexcept {
        if (place.heap == kNone || place.heap >= heaps_.size()) return;
        try {
            if (ranges_.give_back({place.heap, place.offset, place.bytes})) heaps_[place.heap].Reset();
        } catch (...) {} // no room to note the free range: it stays taken, as a texture that lives on
    }

private:
    render::HeapRanges ranges_{kHeapBytes};
    std::vector<ComPtr<ID3D12Heap>> heaps_; // by HeapRanges' index; null where released
};

struct Resource {
    Allocation storage;
    UINT64 id = 0;
    Kind kind{};
    UINT size = 0; // Buffer bytes or texture descriptor index.
    UINT pending = kNone;
    UINT next = kNone; // Free list or frame retirement list.
    bool mipped = false;
    bool frame = false; // BufferKind::FrameVertex / FrameIndex: drawn from its upload memory, no copy
    TextureHeaps::Place place; // a texture's range in TextureHeaps (heap kNone: committed)
};

struct Upload {
    Allocation staging;
    // Buffers and single-level images (including the UI) need no heap storage for layouts.
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    std::unique_ptr<D3D12_PLACED_SUBRESOURCE_FOOTPRINT[]> chain;
    UINT levels = 1;
    UINT index = 0;
    UINT page = kNone; // StagingPages' page holding the bytes (staging then names it, its capacity 0), or kNone
    UINT64 offset = 0; // a buffer's bytes in the staging buffer (a texture's footprints hold theirs)
};

// A command list of the frame's own besides the first (record_parallel), with its allocator.
struct Recording {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
};

// The list a worker records into inside record_parallel's job (else none: the frame's main list).
thread_local ID3D12GraphicsCommandList* worker_list = nullptr;

struct Slot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> color;
    Allocation environment, skyline;
    Allocation rings; // the target rings' instances (rhi::Rings), Rings::kMax of them
    Allocation flora_lighting, flora_frame, flora_plants, flora_corners; // rhi::Flora's buffers, copied
    // Skipping hidden grass (flora_passes.inc cull_lawn): the depth's tiles, the squares kept, the draws' commands (and as
    // they begin, uploaded), and their counts read back. `asked`: the draws of this slot's last frame that were tested.
    struct LawnCull {
        ComPtr<ID3D12Resource> tiles, kept, commands, read;
        UINT64 tile_bytes = 0, kept_bytes = 0;
        Allocation begin;
        FloraCounts asked;
    } lawn_cull;
    // rhi::Actors' buffers, copied: the bones, lighting, lamp records, view records, lamp shadows and constants.
    Allocation actor_bones, actor_lighting, actor_lamps, actor_views, actor_lamp_shadows, actor_lamp_constants;
    // rhi::Zone's, copied: the Scene block, the motion rows, the lamp shadows and constants.
    Allocation zone_scene, zone_caster_scene, zone_motions, zone_lamp_shadows, zone_lamp_constants;
    // rhi::Objects', copied: the matrices, the lighting, the lamp shadows and constants.
    Allocation object_matrices, object_lighting, object_lamp_shadows, object_lamp_constants;
    Allocation particle_vertices; // rhi::Particles' vertices, copied
    // The frame's further command lists (record_parallel): the main list's continuations and the workers' lists, each
    // with its own allocator; reset when the slot is reused, after the frame that recorded them has run.
    std::vector<Recording> recordings;
    UINT recordings_used = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE view{};
    std::vector<Upload> uploads;
    UINT64 fence = 0;
    UINT retired = kNone;
};

struct Batch {
    const Draw* draw;
    const Resource* vertices;
    const Resource* indices;
    D3D12_GPU_DESCRIPTOR_HANDLE texture;
    D3D12_RECT clip;
    UINT count;
    bool mipped;
    UINT index; // in Frame::draws
};

struct Target {
    ComPtr<ID3D12Resource> image;
    D3D12_CPU_DESCRIPTOR_HANDLE attachment{};
    D3D12_GPU_DESCRIPTOR_HANDLE sample{};
    D3D12_CPU_DESCRIPTOR_HANDLE read_only{};
};

#include "post_pipelines.inc"
#include "ring_pipelines.inc"
#include "flora_pipelines.inc"
#include "actor_pipelines.inc"
#include "zone_pipelines.inc"
#include "object_pipelines.inc"
#include "particle_pipelines.inc"

enum class Phase { Scene, Shadow, Water };

// The clouds' noise, march and shade; the sky's scattering table (Vulkan's render/sky_lut.h: the Rayleigh and Mie sums
// for this frame's sun, kSkyTableWidth x kSkyTableHeight, one after the other for one UAV table).
enum SkyImage : UINT { Shape, Detail, Weather, CloudsA, CloudsB, Shade, SkyRayleigh, SkyMie, SkyImages };
constexpr UINT kSkyTableWidth = 64, kSkyTableHeight = 128; // shaders/sky_scatter.glsl kSkyLutSize
constexpr UINT kSkyViews = kViewCount + static_cast<UINT>(ImageCount) + 1;
// The flora's views (flora_passes.inc): each slot's lighting and frame buffers, the pictures, the shadow array.
constexpr UINT kFloraViews = kSkyViews + 2 * SkyImages;
constexpr UINT kFloraPictures = kFloraViews + 2 * kFrames;
constexpr UINT kFloraShadow = kFloraPictures + Flora::kMaxTextures;
// The characters' views (actor_passes.inc): each slot's buffers and light grid, the shadow maps, each slot's textures.
constexpr UINT kActorSlotViews = ActorPipelines::kBuffers + ActorPipelines::kGridViews;
constexpr UINT kActorViews = kFloraShadow + FloraPipelines::kShadowViews;
constexpr UINT kActorShadow = kActorViews + kActorSlotViews * kFrames;
constexpr UINT kActorImages = kActorShadow + ActorPipelines::kShadowViews;
// The zone's views (zone_passes.inc): each slot's grid, copies and shade tables, each slot's textures.
constexpr UINT kZoneSlotViews = ZonePipelines::kGridViews + ZonePipelines::kCopyViews + ZonePipelines::kShadeViews;
constexpr UINT kZoneViews = kActorImages + Actors::kMaxTextures * kFrames;
constexpr UINT kZoneImages = kZoneViews + kZoneSlotViews * kFrames;
// The objects' views (object_passes.inc): each slot's buffers and light grid, the shadow maps, each slot's textures.
constexpr UINT kObjectSlotViews = ObjectPipelines::kBuffers + ObjectPipelines::kGridViews;
constexpr UINT kObjectViews = kZoneImages + Zone::kMaxTextures * kFrames;
constexpr UINT kObjectShadow = kObjectViews + kObjectSlotViews * kFrames;
constexpr UINT kObjectImages = kObjectShadow + ObjectPipelines::kShadowViews;
// The particles' views (particle_passes.inc): each slot's textures.
constexpr UINT kParticleImages = kObjectImages + Objects::kMaxTextures * kFrames;
// The kept HUD's view (rhi::Hud).
constexpr UINT kHudView = kParticleImages + Particles::kMaxTextures * kFrames;
// The clouds' masks (sky_passes.inc): for each mask written, it and the other (t7, t8).
constexpr UINT kCloudMaskViews = kHudView + 1;
constexpr UINT kAllViews = kCloudMaskViews + 4;
struct SkyPass {
    ComPtr<ID3D12RootSignature> root;
    // atmosphere: over the whole scene, before it; behind: only where the depth is still the clear's (the far plane),
    // after the zone's depth pre-pass.
    ComPtr<ID3D12PipelineState> noise, march, atmosphere[3], behind[3];
    // The scattering table's kernel (shaders/sky_lut.comp) and its root signature (u0..u1 the two sums, b0 the sun).
    ComPtr<ID3D12RootSignature> table_root;
    ComPtr<ID3D12PipelineState> table;
    ComPtr<ID3D12Resource> images[SkyImages];
    Srv reads[SkyImages]{}, writes[SkyImages]{}, clear{};
    UINT next = CloudsA, width{}, height{};
    bool generated{}, valid{}, enabled{}, volume{}, skyline{};
    // The clouds marched only where sky shows, over the zone's depth pre-pass (Vulkan's CloudRenderer::record_mask,
    // shaders/cloud_mask.comp; sky_passes.inc): the mask's kernel and its root signature (b0 the cloud image's size,
    // t0 the scene's depth, u1 the mask, u2 the marked count), the march that reads the masks (clouds.comp, t7 this
    // frame's, t8 the last's), a mask for each cloud image (masks[0] with CloudsA's), the count, its read for each
    // slot, and what fills the masks (a mask of zeros, then one of ones).
    ComPtr<ID3D12RootSignature> mask_root;
    ComPtr<ID3D12PipelineState> mask, masked;
    ComPtr<ID3D12Resource> masks[2], count, fill;
    std::array<ComPtr<ID3D12Resource>, kFrames> count_reads;
    std::array<UINT, kFrames> counted{}; // a slot's mask tiles, until its count is read
    Srv mask_tables[2]{};                // t7..t8 for the mask written
    UINT tiles_x = 0, tiles_y = 0;       // the masks' tiles (0: none made)
    CloudMaskChoice choice;              // whether the mask pays (render/cloud_mask_choice.h)
    bool masks_fresh = false;            // made, not yet filled with ones
    bool pending = false;                // this frame's march waits for the pre-pass
};

class Renderer {
public:
    explicit Renderer(const DeviceOptions& options);
    ~Renderer();
    Device api{};
    Buffer buffer(BufferKind kind, const void* data, UINT64 bytes);
    Texture texture(DXGI_FORMAT format, UINT width, UINT height, const std::uint8_t* const* levels, UINT count);
    void release(UINT64 id, bool texture) noexcept;
    // What the device holds now (rhi::Device::memory): the driver's figures for the card's memory and the system's
    // (DXGI's QueryVideoMemoryInfo), and the parts /debug_perfdump compares with Vulkan's (VkContext::memory_report).
    void memory(Memory& out) const;
    Status submit(const Frame& frame);
    // Before the frame is built: asleep until the swap chain's frame latency lets one more wait for the display.
    void wait_frame();
    // Variable-rate shading per draw, for the zone's light pass (rhi::kShadesCoarse).
    bool shades_coarse() const { return shades_coarse_; }

private:
    ComPtr<ID3D12Resource> allocate(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type,
                                   D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear = nullptr,
                                   bool optional = false);
    Allocation acquire_buffer(UINT64 bytes, D3D12_HEAP_TYPE heap_type);
    // An upload's `bytes` (StagingPages, else a buffer of its own): `job`'s staging, page and offset set, and the
    // bytes' start returned.
    std::byte* stage(UINT64 bytes, Upload& job);
    // A texture uploaded with `desc`, placed in TextureHeaps where it fits (resource.place), else committed.
    ComPtr<ID3D12Resource> place_texture(const D3D12_RESOURCE_DESC& desc, Resource& resource);
    // An upload's staging, once copied and its frame finished (or dropped before it was submitted).
    void staged(Upload& job) noexcept;
    ComPtr<ID3D12DescriptorHeap> heap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count);
    D3D12_CPU_DESCRIPTOR_HANDLE attachment(ID3D12DescriptorHeap* table, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT index);
    D3D12_GPU_DESCRIPTOR_HANDLE sample(ID3D12Resource* image, DXGI_FORMAT format, UINT index, UINT levels = 1,
                                      bool multisampled = false);
    Target color_target(UINT width, UINT height, UINT rtv, UINT srv);
    Target depth_target(UINT width, UINT height, UINT dsv, bool sampled, UINT samples = 1,
                        const DepthFormats& formats = kDepth32, bool optional = false);
    void targets(UINT width, UINT height);
    void prepare_post(const Frame& frame);
    Srv lookup(const std::uint8_t* bytes, UINT width, UINT height, UINT components);
    void prepare_sky(const Frame& frame, Slot& slot, UINT samples);
    void sky_image(UINT image, UINT width, UINT height, UINT depth, DXGI_FORMAT format);
    // The clouds' march; with `depth` (the zone's pre-pass, sampled), first their mask from it and then only the tiles
    // it marked (SkyPass::masks).
    void compute_clouds(const Effects& effects, const Srv* depth = nullptr);
    // The masks for a cloud image of w x h (made again when it changes), and whether this frame's march waits for the
    // pre-pass and keeps to the sky: the host lets it (CloudParams::extent's w), one sample, the pre-pass drawn, no
    // cloud shadow map, and the mask pays (SkyPass::choice). After the slot's frame is done: its count read back.
    void cloud_masks(UINT width, UINT height);
    bool clouds_wait_for_depth(const Effects& effects, UINT samples);
    void read_cloud_count(UINT index);
    // This frame's scattering table (SkyRayleigh, SkyMie) for the sun where it stands, before the atmosphere reads it.
    void compute_sky_table(const Effects& effects);
    // `behind`: only where nothing is drawn yet (the depth still the clear's), as the Vulkan renderer draws the sky
    // after its depth pre-pass. sky_late_: this frame's sky goes after the zone's depth (scene_hooks), sky_effects_
    // its effects.
    void draw_sky(const Slot& slot, const Effects& effects, UINT samples, bool behind = false);
    bool sky_late_ = false;
    const Effects* sky_effects_ = nullptr;
    SkyPass sky_;
    Srv null_ao_{};
    void finish_scene(const Frame& frame, const Slot& slot, UINT samples, Srv depth);
    UINT scene_samples(UINT request, bool modern, bool module_scene);
    void modern_targets(const Effects& effects, Slot& slot, bool atlas, bool reflects);
    // What the zone in play no longer needs (Effects::let_go, given while the loading screen covers a zone change):
    // the sun's atlas and the opaque colour copy, each let go once, after the GPU is done with them, unless this
    // frame uses it (then it stays, and nothing waits).
    void let_go(const Effects& effects, const Zone* zone);
    // What the zone may draw later (Effects::warm, given behind the loading screen), made now: each target once, as
    // a frame that draws it would, and the pipelines it draws with.
    void warm_up(const Effects& effects);
    void mirror_targets();      // the reflection's, half the scene's size, made once
    void sun_atlas(UINT size);  // made at `size` a side, or made again at another (waiting for the GPU)
    bool zone_light_target();   // Coarse Lamp Light's (ZoneLight), made once; false where there is no memory for it
    void wait(UINT64 value);
    void recycle(UINT index) noexcept;
    void retire(Slot& slot);
    UINT64 upload(Kind kind, const D3D12_RESOURCE_DESC& desc, Upload job);
    UINT64 place(Resource resource);
    void copy_uploads();
    void prepare(const Frame& frame);
    void draw(const Frame& frame, const Slot& slot, UINT samples);
    void draw_batches(const std::vector<Batch>& batches, const Modes& modes, Phase phase = Phase::Scene);
    // The target rings (rhi::Rings, ring_pipelines.inc): their snapshot target, pipelines and instances before the
    // frame, then, in the scene's draws, the world's depth copied and the rings drawn at their indices.
    void prepare_rings(const Frame& frame, Slot& slot, UINT samples);
    bool scene_hooks(UINT index); // true when one ran (the scene's bindings were restored, its caches not)
    bool hooks_due(UINT index) const;
    // The flora (rhi::Flora, flora_pipelines.inc): its buffers, views and pipelines before the frame, drawn in the
    // scene's draws at its index, after the rings there.
    void prepare_flora(const Frame& frame, Slot& slot, UINT samples);
    void draw_flora();
    // Skipping hidden grass: its buffers, with the last use's counts read (prepare); then the test, with the push block's
    // jittered matrix (draw_flora). False: every square is drawn.
    void prepare_lawn_cull(const Flora& flora, Slot& slot, UINT samples);
    bool cull_lawn(const float* view_proj);
    LawnCullPipelines lawn_cull_;
    bool lawn_cull_ready_ = false; // this frame's buffers are made
    FloraPipelines flora_pipelines_;
    const Flora* flora_ = nullptr; // this frame's, until drawn
    bool flora_drawn_ = false;
    std::array<UINT64, Flora::kMaxTextures> flora_pictures_{}; // the textures the picture views were made for
    UINT flora_picture_count_ = UINT32_MAX;
    ID3D12Resource* flora_shadow_ = nullptr; // the shadow view's image (none: a null view)
    UINT flora_lamp_ = 0; // the lamp map its view shows (lamp_generation_; 0 none)
    bool flora_shadow_made_ = false;
    // The characters (rhi::Actors, actor_pipelines.inc): their buffers, views and pipelines before the frame (after
    // the jitter is known), then drawn at their places in the scene's draws, into the sun's cascades and the mirror.
    void prepare_actors(const Frame& frame, Slot& slot, UINT samples);
    void bind_actors(const Slot& slot, bool lit);
    void draw_actor_parts(const Slot& slot, const ActorRange& range, ID3D12PipelineState* pipeline, bool jittered,
                          bool modern, UINT samples);
    void draw_actors(const ActorRange& range);
    void draw_actor_shadows(const Slot& slot);
    void draw_actor_mirror(const Slot& slot);
    void restore_root(const Slot& slot, Srv shade);
    ActorPipelines actor_pipelines_;
    const Actors* actors_ = nullptr; // this frame's, until drawn
    bool actors_opaque_drawn_ = false, actors_translucent_drawn_ = false;
    bool actor_lamps_ = false; // this frame's parts read Character Lamp Light's records (kLampSum)
    // The textures' range (Actors::kMaxTextures images in one table) needs resource binding tier 2.
    bool actor_supported_ = false, actor_refusal_logged_ = false;
    std::array<std::array<UINT64, Actors::kMaxTextures>, kFrames> actor_images_{}; // each slot's textures' views
    std::array<UINT, kFrames> actor_image_counts_{};
    ID3D12Resource* actor_shadow_ = nullptr; // the actors' shadow view's image (none: a null view)
    UINT actor_lamp_ = 0; // the lamp map their view shows (lamp_generation_; 0 none)
    bool actor_shadow_made_ = false;
    // The zone (rhi::Zone, zone_pipelines.inc): its buffers, views and pipelines before the frame (after the jitter is
    // known), then drawn at its places in the scene's draws, into the sun's cascades and the mirror.
    void prepare_zone(const Frame& frame, Slot& slot, UINT samples);
    void bind_zone(const Slot& slot, bool casters);
    // `pipeline` for every run (the casters'), else each run's own by its culling: the reflection's with `mirror`.
    void draw_zone_runs(const ZoneRange& range, ID3D12PipelineState* pipeline, bool modern, UINT samples,
                        bool mirror = false);
    void draw_zone(const ZoneRange& range);
    // The zone's light pass (rhi::Zone::light): `range`'s light runs into ZoneLight at the frame's coarse rate.
    void draw_zone_light(const ZoneRange& range);
    // A run's pipeline pass: a reader of the light pass's light (kZonePassFetched) as the equal pass in a frame that
    // draws no light pass.
    UINT zone_run_pass(const ZoneRun& run) const {
        return run.pass == kZonePassFetched && !zone_light_ready_ ? kZonePassEqual : run.pass;
    }
    void copy_zone_scene();
    void draw_zone_shadows(const Slot& slot, UINT first = 0, UINT count = Zone::kMaxCascades);
    void draw_zone_mirror(const Slot& slot);
    ZonePipelines zone_pipelines_;
    const Zone* zone_ = nullptr; // this frame's, until drawn
    // The zone lights' shadow map (rhi::Effects::lamp_size, lamp_targets): lamp_cubes_ cubes of six D16 faces, kept
    // between frames, with a depth view a face and one of the whole array (the last); cleared to 1 by the first frame
    // after it is made (lamp_fresh_); the cubes drawn into it before the scene (draw_lamps). Made again
    // only when the host asks for another size or count; lamp_generation_ counts the maps made, for the readers'
    // views. lamp_view: the map as the scene's shaders read it (t4 of their shadow views), a null view without it.
    // A map that cannot be made is not asked for again at that size and count (lamp_refused_*), and the readers get
    // lamp_standin_ instead: one face at depth 1, so the host's shadow entries read as lit rather than as the null
    // view's 0 (in shadow everywhere); cleared on the frame's list before anything reads it (lamp_standin_fresh_).
    void lamp_targets(const Effects& effects);
    void lamp_view(D3D12_CPU_DESCRIPTOR_HANDLE at, bool modern);
    void draw_lamps(const Slot& slot, const Effects& effects, LampRead* read);
    // Whether this frame draws into the lamp map or reads it (draw_lamps).
    bool lamps_due(const Effects& effects, const LampRead* read) const {
        return lamp_map_ && (lamp_fresh_ || effects.lamp_copy_count || (zone_ && zone_->lamp_face_count) ||
                             (objects_ && objects_->lamp_face_count) || (actors_ && actors_->lamp_face_count) ||
                             (read && read->ask));
    }
    // The host's read of a lamp cache (rhi::LampRead): read_lamp copies the asked cube's faces into lamp_readback_
    // (the map's layers in depth writing, as draw_lamps leaves them), give_lamp_read hands back one whose frame the GPU
    // has finished, at the start of a submit (lamp_read_given_: then this submit takes no ask).
    void read_lamp(LampRead& read);
    void give_lamp_read(LampRead* read);
    ComPtr<ID3D12Resource> lamp_readback_;
    UINT64 lamp_readback_bytes_ = 0, lamp_read_frame_ = 0, lamp_read_tag_ = 0;
    UINT lamp_read_size_ = 0;
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, kLampFaces> lamp_read_layout_{};
    std::vector<std::uint16_t> lamp_texels_;
    bool lamp_read_given_ = false;
    ComPtr<ID3D12Resource> lamp_map_;
    ComPtr<ID3D12DescriptorHeap> lamp_dsv_;
    UINT lamp_size_ = 0, lamp_cubes_ = 0, lamp_generation_ = 0;
    bool lamp_fresh_ = false, lamp_failed_logged_ = false;
    UINT lamp_refused_size_ = 0, lamp_refused_cubes_ = 0;
    ComPtr<ID3D12Resource> lamp_standin_;
    ComPtr<ID3D12DescriptorHeap> lamp_standin_dsv_;
    bool lamp_standin_fresh_ = false;
    // zone_opaque_drawn_: the zone's place among the opaque draws passed (its pre-pass's depth, and its colour unless
    // that goes after the characters, rhi::Zone::colour_after_opaque); zone_colour_drawn_: its opaque colour.
    bool zone_opaque_drawn_ = false, zone_colour_drawn_ = false, zone_copied_ = false, zone_translucent_drawn_ = false;
    bool zone_refusal_logged_ = false;
    // Coarse Lamp Light (rhi::Zone::light): the device sets a draw's shading rate (variable-rate shading tier 1;
    // rhi::kShadesCoarse); this frame draws the light pass (one sample, the modern lighting, its target made) at
    // zone_light_rate_, and its readers (kZonePassFetched) read it, else they draw as kZonePassEqual; its target could
    // not be made at this size.
    bool shades_coarse_ = false;
    bool zone_light_ready_ = false, zone_light_failed_ = false;
    D3D12_SHADING_RATE zone_light_rate_ = D3D12_SHADING_RATE_1X1;
    std::array<std::array<UINT64, Zone::kMaxTextures>, kFrames> zone_images_{}; // each slot's textures' views
    std::array<UINT, kFrames> zone_image_counts_{};
    // The world's objects (rhi::Objects, object_pipelines.inc): their buffers, views and pipelines before the frame
    // (after the jitter is known), then drawn at their places in the scene's draws, into the sun's cascades and the
    // mirror.
    void prepare_objects(const Frame& frame, Slot& slot, UINT samples);
    void bind_objects(const Slot& slot, bool lit);
    void draw_object_parts(const ObjectRange& range, ID3D12PipelineState* pipeline, bool jittered, bool modern,
                           UINT samples);
    void draw_objects(const ObjectRange& range);
    void draw_object_shadows(const Slot& slot);
    void draw_object_mirror(const Slot& slot);
    ObjectPipelines object_pipelines_;
    const Objects* objects_ = nullptr; // this frame's, until drawn
    bool objects_opaque_drawn_ = false, objects_translucent_drawn_ = false;
    bool object_refusal_logged_ = false;
    std::array<std::array<UINT64, Objects::kMaxTextures>, kFrames> object_images_{}; // each slot's textures' views
    std::array<UINT, kFrames> object_image_counts_{};
    ID3D12Resource* object_shadow_ = nullptr; // the objects' shadow view's image (none: a null view)
    UINT object_lamp_ = 0; // the lamp map their view shows (lamp_generation_; 0 none)
    bool object_shadow_made_ = false;
    // The particles (rhi::Particles, particle_pipelines.inc): their vertices and textures before the frame, then each
    // stream drawn at its place in the scene's draws.
    void prepare_particles(const Frame& frame, Slot& slot, UINT samples);
    bool particles_due(UINT index) const;
    void draw_particles(UINT index);
    ParticlePipelines particle_pipelines_;
    const Particles* particles_ = nullptr; // this frame's, until every stream is drawn
    UINT particle_streams_drawn_ = 0;      // a bit each
    bool particle_refusal_logged_ = false;
    std::array<std::array<UINT64, Particles::kMaxTextures>, kFrames> particle_images_{}; // each slot's textures' views
    std::array<UINT, kFrames> particle_image_counts_{};
    std::array<bool, kFrames> particle_tables_made_{};
    // The opaque scene's depth copied this frame (ZoneDepth: the zone's water and the particles read it).
    void ensure_depth_copy(UINT samples);
    void copy_scene_depth();
    bool depth_copied_ = false;
    void (*log_)(std::uint32_t, const char*, std::uint64_t) = nullptr;
    void snapshot_ring_depth();
    void draw_rings();
    void restore_scene();
    RingPipelines ring_pipelines_;
    const Rings* rings_ = nullptr; // this frame's, until both hooks ran
    bool ring_snapshot_ = false, rings_drawn_ = false, ring_xray_ = false;
    // What the scene pass binds, for restore_scene after a ring hook replaced it.
    struct SceneBinding {
        D3D12_CPU_DESCRIPTOR_HANDLE color{};
        const Target* depth = nullptr;
        UINT samples = 1;
        bool modern = false;
        D3D12_GPU_VIRTUAL_ADDRESS environment = 0;
        Srv shadow{}, mirror{}, shade{};
        const Slot* slot = nullptr;
    } scene_bind_;

    ComPtr<ID3D12Device> device_;
    ComPtr<IDXGIAdapter3> adapter_; // the device's, for its memory budget (memory); null where DXGI has none
    DepthFormats sun_depth_ = kDepth32; // the sun's atlas (sun_depth_formats), chosen with the device
    ComPtr<ID3D12InfoQueue> validation_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_;
    platform::FenceEvent fence_event_; // what wait sleeps on
    // Frame::timings' GPU frame and the display's refreshes: each slot's frame timed on the GPU (a timestamp at its
    // first and last command, read once its fence passed), and DXGI's frame statistics after each present.
    ComPtr<ID3D12QueryHeap> timestamps_;
    ComPtr<ID3D12Resource> timestamp_readback_;
    // Frame::gpu_passes (rhi::GpuPasses): a timestamp after each pass (gpu_mark), besides the frame's start and end,
    // in each slot's run of kSlotQueries; the names of the slot's marks, and the last table read back.
    static constexpr UINT kPassMarks = GpuPasses::kMax - 1; // the table's last row: the frame's end
    static constexpr UINT kSlotQueries = kPassMarks + 2;
    void gpu_mark(const char* name);
    void read_gpu_passes(UINT index, const UINT64* ticks);
    bool pass_timing_ = false; // this frame's (Frame::gpu_passes given)
    // This frame's Frame::skip (/debug_gpu_skip): the passes left out, to compare the GPU's power.
    std::uint32_t skip_ = 0;
    bool skipped(std::uint32_t pass) const { return (skip_ & pass) != 0; }
    std::array<std::array<const char*, kPassMarks>, kFrames> marks_{};
    std::array<UINT, kFrames> mark_counts_{};
    // The recording thread's time for each mark's pass (GpuPasses::cpu_ms), the frame's end last, and when the pass
    // under way began.
    std::array<std::array<float, kPassMarks + 1>, kFrames> mark_cpu_{};
    std::chrono::steady_clock::time_point mark_clock_{};
    std::array<bool, kFrames> passes_timed_{};
    GpuPasses passes_{};
    double tick_ms_ = 0.0;
    std::array<bool, kFrames> timed_{};
    float gpu_ms_ = 0.0f, refreshes_ = 0.0f;
    UINT last_present_count_ = 0, last_sync_refresh_ = 0;
    std::chrono::steady_clock::time_point last_present_{}; // when the last Present returned
    // The GPU waits that did wait (wait): how many and how long, since submit last started counting them. A wait for
    // the whole queue (sequence_) costs about a GPU frame, so a slow prepare is most often one of them.
    UINT waits_ = 0;
    float waited_ms_ = 0.0f;
    // A slow prepare's parts, logged at most once a second (submit).
    std::chrono::steady_clock::time_point slow_prepare_logged_{};
    ComPtr<IDXGISwapChain3> swapchain_;
    // The swap chain's frame latency (wait_frame): how many frames may wait for the display, the event that says one
    // more may be built, and whether this frame waited for it already.
    static constexpr UINT kFrameLatency = 2;
    platform::OwnedHandle frame_latency_;
    bool frame_waited_ = false;
    ComPtr<ID3D12DescriptorHeap> rtv_, dsv_, views_, samplers_;
    D3D12_GPU_DESCRIPTOR_HANDLE linear_sampler_{}, material_sampler_{};
    Target depth_, shadow_, mirror_, mirror_depth_, scene_;
    Target ms_color_, ms_depth_;
    Target water_copy_;
    bool water_copy_failed_ = false;
    DXGI_FORMAT ms_format_ = DXGI_FORMAT_UNKNOWN;
    UINT ms_count_ = 1;
    UINT ms_limit_ = 4;
    D3D12_GPU_DESCRIPTOR_HANDLE null_depth_{}, null_color_{};
    UINT shadow_size_ = 0;
    bool shadow_stand_in_ = false; // no memory for the atlas: shadow_ is a small one, cleared and never drawn into
    // The atlas is used this frame: drawn into or kept (Effects::shadow_keep). `shadow_fresh_`: made since it was last
    // drawn, so nothing in it can be kept.
    bool atlas_ = false, shadow_fresh_ = true;
    ComPtr<ID3D12GraphicsCommandList> commands_;
    // The frame's command lists, run in this order: the main list (commands_, then each continuation after a cut) and
    // what the workers recorded between (record_parallel). list() is the one the calling thread records into.
    ID3D12GraphicsCommandList* main_ = nullptr;
    std::vector<ID3D12CommandList*> run_order_;
    Slot* recording_slot_ = nullptr;
    ID3D12GraphicsCommandList* list() const { return worker_list ? worker_list : main_; }
    // /debug_framedump (rhi::FrameDump): this frame's log, and the images copied into readback buffers as it recorded,
    // handed to the host at the end of submit once the GPU has finished the frame.
    struct DumpImage {
        std::string name;
        ComPtr<ID3D12Resource> buffer;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT width = 0, height = 0;
    };
    const FrameDump* dump_ = nullptr;
    std::vector<std::string> dump_lines_;
    std::vector<DumpImage> dump_images_;
    std::mutex dump_mutex_;
    void dump_line(std::string line);
    // A copy of `image` (subresource 0, one 32-bit channel: a depth buffer or an R32 float target) in `state`, recorded
    // into the calling thread's list at this point of the frame and left in `state` again.
    void dump_image(const char* name, ID3D12Resource* image, D3D12_RESOURCE_STATES state);
    void dump_frame(const Frame& frame, UINT samples);
    void dump_give(const Slot& slot);
    // The host's workers for this frame (Frame::parallel), and how many run at once.
    void (*parallel_)(void*, std::uint32_t, void (*)(void*, std::uint32_t), void*) = nullptr;
    void* parallel_context_ = nullptr;
    UINT lanes_ = 1;
    Recording& next_recording();
    std::vector<ID3D12GraphicsCommandList*> record_lists_;  // record_parallel's, by job
    std::vector<std::exception_ptr> record_errors_;
    // Runs job(i) for i below `jobs`, each recording into a list of its own on the host's workers, the lists run in
    // order after what the main list recorded so far; the main list then goes on in a fresh list (its descriptor heaps
    // and the frame's triangle-list topology set, nothing else: the caller sets what it draws with next). Without
    // workers, or for one job, they record into the main list in order. A job reads the frame's state and writes only
    // its list.
    template <class Job> void record_parallel(UINT jobs, Job&& job);
    // How many chunks to record `count` items of one range in (record_parallel): one for a small range.
    UINT chunks_for(UINT count) const;
    Pipelines pipelines_;
    PostPipelines filters_;
    PostTargets post_;
    PostPlan plan_{};
    float jitter_x_ = 0, jitter_y_ = 0;
    UINT output_width_ = 0, output_height_ = 0;
    bool temporal_ = false;
    // Before the slots and the resources: their uploads name its pages, their textures lie in its heaps.
    StagingPages pages_;
    TextureHeaps texture_heaps_;
    std::array<Slot, kFrames> slots_;
    BufferPool staging_, geometry_;
    UINT width_ = 0, height_ = 0, swap_flags_ = 0, stride_ = 0;
    bool vsync_ = true;
    UINT64 sequence_ = 0;
    UINT last_ = 0;
    UINT free_ = kNone;
    std::vector<Resource> resources_;
    std::vector<UINT> free_views_;
    std::vector<Upload> pending_;
    // reflected_flames_: the fires' flames in the reflection (surface 27), drawn after the module's own mirror passes.
    std::vector<Batch> batches_, casters_, reflected_, reflected_flames_, overlays_;
    // The kept HUD (rhi::Hud, as VkContext's hud cache): its image at the window's size, whether it holds a painted
    // HUD, and the frame's overlays under it, its own and over it.
    Target hud_;
    UINT hud_width_ = 0, hud_height_ = 0;
    bool hud_painted_ = false;
    std::vector<Batch> hud_below_, hud_batches_, hud_above_;
    void prepare_hud(const Frame& frame);
    // The name plates' pipeline for this frame's overlays (Pipelines::plate, plate_ms), set while they are drawn with the
    // scene's depth bound (table 10); null draws a plate's text as any overlay.
    ID3D12PipelineState* plate_pipeline_ = nullptr;
    bool overlay_list(const std::vector<Batch>& batches) const {
        return &batches == &overlays_ || &batches == &hud_below_ || &batches == &hud_batches_ ||
               &batches == &hud_above_;
    }
    std::vector<Batch> water_, translucent_;
};

#include "post_passes.inc"
#include "ring_passes.inc"
#include "flora_passes.inc"
#include "actor_passes.inc"
#include "zone_passes.inc"
#include "object_passes.inc"
#include "particle_passes.inc"
#include "sky_passes.inc"

Renderer::Renderer(const DeviceOptions& options) : log_(options.log), vsync_(options.vsync != 0) {
    const auto window = platform::d3d12_window(options.sdl_window);
    if (!window) fail("a native SDL window is required");
    if (!valid_size(options.width, options.height)) fail("invalid initial dimensions");
    if (options.validation) {
        ComPtr<ID3D12Debug> debug;
        check(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)), "enable debug layer (Windows Graphics Tools)");
        debug->EnableDebugLayer();
    }

    ComPtr<IDXGIFactory4> factory;
    check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "create DXGI factory");
    ComPtr<IDXGIFactory6> modern;
    if (SUCCEEDED(factory.As(&modern))) {
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(modern->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                         IID_PPV_ARGS(&adapter)))) break;
            if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)))) break;
        }
    }
    if (!device_)
        check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)), "create D3D12 device");
#ifdef HAILSTONE_ZONE_DXIL
    // The zone's DXIL (zone_pipelines.inc): refused here, so the host falls back to Vulkan, not at the zone's first
    // draw.
    if (const char* why = zone_dxil_refusal(device_.Get())) fail(why);
    if (log_) {
        constexpr std::string_view text = "DX12: the zone's shaders are DXIL (DXC, shader model 6.0)";
        log_(0, text.data(), text.size());
    }
#endif
    // The adapter the device was made on, for memory()'s budgets; without it memory() reports the module's own counts.
    if (FAILED(factory->EnumAdapterByLuid(device_->GetAdapterLuid(), IID_PPV_ARGS(&adapter_)))) adapter_.Reset();
    sun_depth_ = sun_depth_formats(device_.Get());
    if (log_) {
        const std::string_view text = sun_depth_.depth == kDepth16.depth
                                          ? "DX12: sun shadow atlas in 16-bit depth"
                                          : "DX12: sun shadow atlas in 32-bit depth (16-bit cannot be filtered here)";
        log_(0, text.data(), text.size());
    }
    if (options.validation) {
        // A hidden test client has no debugger attached. Surface invalid
        // bindings and transitions as test failures even if Present succeeds.
        check(device_.As(&validation_), "get validation queue");
        D3D12_MESSAGE_SEVERITY errors[]{D3D12_MESSAGE_SEVERITY_CORRUPTION, D3D12_MESSAGE_SEVERITY_ERROR};
        D3D12_INFO_QUEUE_FILTER filter{};
        filter.AllowList.NumSeverities = 2;
        filter.AllowList.pSeverityList = errors;
        check(validation_->PushRetrievalFilter(&filter), "filter validation queue");
    }
    D3D12_COMMAND_QUEUE_DESC queue{};
    queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    check(device_->CreateCommandQueue(&queue, IID_PPV_ARGS(&queue_)), "create command queue");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "create frame fence");
    if (UINT64 frequency = 0; SUCCEEDED(queue_->GetTimestampFrequency(&frequency)) && frequency) {
        D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kSlotQueries * kFrames, 0};
        if (SUCCEEDED(device_->CreateQueryHeap(&queries, IID_PPV_ARGS(&timestamps_)))) {
            timestamp_readback_ = allocate(buffer_desc(kSlotQueries * kFrames * sizeof(UINT64)), D3D12_HEAP_TYPE_READBACK,
                                           D3D12_RESOURCE_STATE_COPY_DEST);
            tick_ms_ = 1000.0 / static_cast<double>(frequency);
        }
    }
    for (auto& slot : slots_)
        check(device_->CreateCommandAllocator(queue.Type, IID_PPV_ARGS(&slot.allocator)), "create command allocator");
    check(device_->CreateCommandList(0, queue.Type, slots_[0].allocator.Get(), nullptr, IID_PPV_ARGS(&commands_)),
          "create command list");
    check(commands_->Close(), "finish initial command list");
    main_ = commands_.Get();
    pipelines_.create(device_.Get());
    D3D12_FEATURE_DATA_D3D12_OPTIONS binding{};
    actor_supported_ =
        SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &binding, sizeof(binding))) &&
        binding.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_2;
    // Variable-rate shading, a rate per draw (tier 1: 1 x 1, 1 x 2, 2 x 1 and 2 x 2 on every device that has it), for
    // the zone's light pass; the zone needs tier 2 binding too.
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 shading{};
    shades_coarse_ =
        actor_supported_ &&
        SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &shading, sizeof(shading))) &&
        shading.VariableShadingRateTier >= D3D12_VARIABLE_SHADING_RATE_TIER_1;

    ComPtr<IDXGIFactory5> factory5;
    BOOL tearing = FALSE;
    if (!vsync_ && SUCCEEDED(factory.As(&factory5)) &&
        SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) &&
        tearing)
        swap_flags_ = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    // The frame latency kept as Vulkan's frames in flight (wait_frame), not DXGI's default of three queued frames.
    swap_flags_ |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.BufferCount = kFrames;
    desc.Width = options.width;
    desc.Height = options.height;
    desc.Format = kColor;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Flags = swap_flags_;
    ComPtr<IDXGISwapChain1> swap;
    check(factory->CreateSwapChainForHwnd(queue_.Get(), window, &desc, nullptr, nullptr, &swap), "create swap chain");
    check(swap.As(&swapchain_), "query swap chain");
    check(swapchain_->SetMaximumFrameLatency(kFrameLatency), "set frame latency");
    frame_latency_ = platform::OwnedHandle(swapchain_->GetFrameLatencyWaitableObject());
    check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "set SDL fullscreen ownership");
    rtv_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 3 + ImageCount + 1); // the last: the kept HUD's
    dsv_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 6);
    views_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kAllViews);
    stride_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    null_depth_ = sample(nullptr, DXGI_FORMAT_R32_FLOAT, kNullDepth);
    null_color_ = sample(nullptr, kHdr, kNullColor);
    null_ao_ = sample(nullptr, DXGI_FORMAT_R32_UINT, kNullAo);
    // Match the Vulkan scene samplers without changing the footprint of
    // fonts, atlases or the procedural effects' small lookup textures.
    samplers_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2);
    auto cpu = samplers_->GetCPUDescriptorHandleForHeapStart();
    const auto step = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    linear_sampler_ = samplers_->GetGPUDescriptorHandleForHeapStart();
    material_sampler_.ptr = linear_sampler_.ptr + step;
    D3D12_SAMPLER_DESC filter{};
    filter.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    filter.AddressU = filter.AddressV = filter.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    filter.MaxAnisotropy = 1;
    filter.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    filter.MaxLOD = D3D12_FLOAT32_MAX;
    device_->CreateSampler(&filter, cpu);
    cpu.ptr += step;
    filter.Filter = D3D12_FILTER_ANISOTROPIC;
    filter.MaxAnisotropy = 8;
    device_->CreateSampler(&filter, cpu);
    free_views_.reserve(kTextures);
    for (UINT i = kTextures; i; --i) free_views_.push_back(i - 1);
    plan_.width = desc.Width;
    plan_.height = desc.Height;
    targets(desc.Width, desc.Height);
}

Renderer::~Renderer() {
    // A removed device cannot complete normal submissions. Its objects still need releasing.
    try {
        wait(sequence_);
    } catch (...) {}
}

ComPtr<ID3D12DescriptorHeap> Renderer::heap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count) {
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    desc.Type = type;
    desc.NumDescriptors = count;
    if (type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER)
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> result;
    check(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&result)), "create descriptor heap");
    return result;
}

ComPtr<ID3D12Resource> Renderer::allocate(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type,
                                        D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear, bool optional) {
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = type;
    properties.CreationNodeMask = properties.VisibleNodeMask = 1;
    ComPtr<ID3D12Resource> result;
    auto create_resource = [&] {
        return device_->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, clear,
                                                IID_PPV_ARGS(&result));
    };
    HRESULT hr = create_resource();
    // Out of memory: what is kept for later uploads let go first (the pools' buffers, the idle staging pages), even
    // when only the pages hold any.
    if (hr == E_OUTOFMEMORY && (!staging_.empty() || !geometry_.empty() || pages_.has_idle())) {
        staging_ = {};
        geometry_ = {};
        pages_.trim();
        hr = create_resource();
    }
    // Optional water capture and MSAA can fall back to the regular scene.
    if (hr == E_OUTOFMEMORY && (optional || desc.SampleDesc.Count > 1)) return {};
    check(hr, "allocate GPU resource");
    return result;
}

Allocation Renderer::acquire_buffer(UINT64 bytes, D3D12_HEAP_TYPE heap_type) {
    // A committed buffer already occupies whole placement units. Make that space available
    // for the next upload too, keeping the exact byte count in the vertex/index views.
    constexpr UINT64 unit = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    const auto capacity = (bytes + unit - 1) & ~(unit - 1);
    const bool upload_heap = heap_type == D3D12_HEAP_TYPE_UPLOAD;
    auto result = (upload_heap ? staging_ : geometry_).take(capacity);
    if (result.gpu) return result;
    result.capacity = capacity;
    result.gpu = allocate(buffer_desc(capacity), heap_type,
                          upload_heap ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COMMON);
    if (upload_heap) {
        D3D12_RANGE no_read{};
        check(result.gpu->Map(0, &no_read, &result.mapped), "map upload");
    }
    return result;
}

std::byte* Renderer::stage(UINT64 bytes, Upload& job) {
    const auto span = pages_.take(bytes, [&](ComPtr<ID3D12Resource>& buffer, void*& mapped) {
        buffer = allocate(buffer_desc(StagingPages::kPageBytes), D3D12_HEAP_TYPE_UPLOAD,
                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, true);
        if (!buffer) return false;
        D3D12_RANGE no_read{};
        check(buffer->Map(0, &no_read, &mapped), "map upload page");
        return true;
    });
    if (span.buffer) {
        job.staging = {};
        job.staging.gpu = span.buffer;
        job.staging.mapped = span.mapped;
        job.page = span.page;
        job.offset = span.offset;
        return span.mapped + span.offset;
    }
    job.staging = acquire_buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
    job.page = kNone;
    job.offset = 0;
    return static_cast<std::byte*>(job.staging.mapped);
}

void Renderer::staged(Upload& job) noexcept {
    if (job.page != kNone) {
        pages_.done(job.page);
        job.page = kNone;
        job.staging = {};
    } else {
        staging_.put(std::move(job.staging));
    }
}

ComPtr<ID3D12Resource> Renderer::place_texture(const D3D12_RESOURCE_DESC& desc, Resource& resource) {
    resource.place = {};
    // A small texture may take 4 KiB alignment: where its most detailed level spans at most 16 tiles of 4 KiB (the
    // tile 32 x 32 texels of RGBA8, 32 x 16 blocks of BC1 and BC4, 16 x 16 blocks of the other BC formats), as
    // D3D12MA works it out. Asked only then (a refused alignment is a validation error), and checked against what the
    // device says.
    D3D12_RESOURCE_DESC placed = desc;
    const bool rgba = desc.Format == kColor;
    const bool half_blocks = desc.Format == DXGI_FORMAT_BC1_UNORM || desc.Format == DXGI_FORMAT_BC4_UNORM;
    const UINT64 across = rgba ? desc.Width : (desc.Width + 3) / 4;
    const UINT64 down = rgba ? desc.Height : (UINT64{desc.Height} + 3) / 4;
    const UINT64 tile_x = rgba || half_blocks ? 32 : 16, tile_y = rgba ? 32 : 16;
    const UINT64 tiles = ((across + tile_x - 1) / tile_x) * ((down + tile_y - 1) / tile_y);
    const bool small_tiles = desc.SampleDesc.Count == 1 && tiles <= 16;
    D3D12_RESOURCE_ALLOCATION_INFO info{};
    if (small_tiles) {
        placed.Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
        info = device_->GetResourceAllocationInfo(0, 1, &placed);
    }
    if (info.Alignment != D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT) {
        placed.Alignment = 0;
        info = device_->GetResourceAllocationInfo(0, 1, &placed);
    }
    if (info.SizeInBytes && info.SizeInBytes != UINT64_MAX) {
        const auto where = texture_heaps_.take(info.SizeInBytes, info.Alignment, [&]() -> ComPtr<ID3D12Heap> {
            D3D12_HEAP_DESC heap{};
            heap.SizeInBytes = TextureHeaps::kHeapBytes;
            heap.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
            heap.Properties.CreationNodeMask = heap.Properties.VisibleNodeMask = 1;
            heap.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
            ComPtr<ID3D12Heap> made;
            if (FAILED(device_->CreateHeap(&heap, IID_PPV_ARGS(&made)))) return {};
            return made;
        });
        if (where.heap != kNone) {
            ComPtr<ID3D12Resource> result;
            if (SUCCEEDED(device_->CreatePlacedResource(texture_heaps_.heap(where.heap), where.offset, &placed,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                        IID_PPV_ARGS(&result)))) {
                resource.place = where;
                return result;
            }
            texture_heaps_.give_back(where);
        }
    }
    // Committed on its own: its size kept for memory() (a place with no heap, which give_back leaves be).
    if (info.SizeInBytes && info.SizeInBytes != UINT64_MAX) resource.place.bytes = info.SizeInBytes;
    return allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
}

void Renderer::wait(UINT64 value) {
    auto completed = fence_->GetCompletedValue();
    if (completed < value) {
        const auto started = std::chrono::steady_clock::now();
        ++waits_;
        // Asleep on an event, as Vulkan's fence wait sleeps; with a null event the runtime may keep the thread busy.
        if (fence_event_.handle()) {
            check(fence_->SetEventOnCompletion(value, fence_event_.handle()), "wait for frame");
            if (!fence_event_.wait()) check(fence_->SetEventOnCompletion(value, nullptr), "wait for frame");
        } else {
            check(fence_->SetEventOnCompletion(value, nullptr), "wait for frame");
        }
        completed = fence_->GetCompletedValue();
        waited_ms_ += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
    }
    if (completed == UINT64_MAX)
        fail("device removed while waiting for frame", DXGI_ERROR_DEVICE_REMOVED);
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::attachment(ID3D12DescriptorHeap* table, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                                 UINT index) {
    auto handle = table->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * device_->GetDescriptorHandleIncrementSize(type);
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE Renderer::sample(ID3D12Resource* image, DXGI_FORMAT format, UINT index, UINT levels,
                                            bool multisampled) {
    auto cpu = views_->GetCPUDescriptorHandleForHeapStart();
    auto gpu = views_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += static_cast<SIZE_T>(index) * stride_;
    gpu.ptr += static_cast<UINT64>(index) * stride_;
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = multisampled ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    if (!multisampled) view.Texture2D.MipLevels = levels;
    device_->CreateShaderResourceView(image, &view, cpu);
    return gpu;
}

Target Renderer::color_target(UINT width, UINT height, UINT rtv, UINT srv) {
    Target target;
    auto desc = image_desc(width, height, kHdr);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    target.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    target.attachment = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, rtv);
    device_->CreateRenderTargetView(target.image.Get(), nullptr, target.attachment);
    target.sample = sample(target.image.Get(), kHdr, srv);
    return target;
}

Target Renderer::depth_target(UINT width, UINT height, UINT dsv, bool sampled, UINT samples,
                               const DepthFormats& formats, bool optional) {
    Target target;
    auto desc = image_desc(width, height, sampled ? formats.typeless : formats.depth);
    desc.SampleDesc.Count = samples;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (!sampled) desc.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = formats.depth;
    clear.DepthStencil.Depth = 1.0f;
    const auto initial = dsv == 2 ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_DEPTH_WRITE;
    target.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, initial, &clear, optional);
    if (!target.image) return {};
    target.attachment = attachment(dsv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, dsv);
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = formats.depth;
    view.ViewDimension = samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
    device_->CreateDepthStencilView(target.image.Get(), &view, target.attachment);
    if (sampled) {
        const UINT index = samples > 1 ? kMsDepthView : dsv == 0 ? kDepthView : kShadowView;
        target.sample = sample(target.image.Get(), formats.view, index, 1, samples > 1);
        if (index != kShadowView) {
            // Water tests against and reads the same opaque depths.
            view.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
            target.read_only = attachment(dsv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, samples > 1 ? 5 : 4);
            device_->CreateDepthStencilView(target.image.Get(), &view, target.read_only);
        }
    }
    return target;
}

void Renderer::targets(UINT width, UINT height) {
    const bool resize = output_width_ != width || output_height_ != height;
    if (!resize && depth_.image && width_ == plan_.width && height_ == plan_.height && temporal_ == plan_.temporal) return;
    if (width_) {
        // DXGI requires every reference to the previous buffers to be gone before resizing.
        wait(sequence_);
        for (auto& slot : slots_) {
            retire(slot);
            if (resize) slot.color.Reset();
        }
        depth_ = {};
        mirror_ = {};
        mirror_depth_ = {};
        water_copy_ = {};
        water_copy_failed_ = false;
        zone_light_failed_ = false;
        scene_ = {};
        post_ = {};
        ms_color_ = {};
        ms_depth_ = {};
        ms_count_ = 1;
        ms_limit_ = 4;
        sky_.valid = false;
        // Keep a failed resize retryable, including reverting to the previous resolution.
        if (resize) output_width_ = output_height_ = 0;
        if (resize) check(swapchain_->ResizeBuffers(kFrames, width, height, kColor, swap_flags_), "resize swap chain");
    }
    if (resize) for (UINT i = 0; i < kFrames; ++i) {
        auto& slot = slots_[i];
        check(swapchain_->GetBuffer(i, IID_PPV_ARGS(&slot.color)), "get swap chain image");
        slot.view = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, i);
        device_->CreateRenderTargetView(slot.color.Get(), nullptr, slot.view);
    }
    depth_ = depth_target(plan_.width, plan_.height, 0, true);
    width_ = plan_.width;
    height_ = plan_.height;
    output_width_ = width;
    output_height_ = height;
    temporal_ = plan_.temporal;
}

UINT Renderer::scene_samples(UINT request, bool modern, bool module_scene) {
    // A login screen or a frame containing only ImGui needs no multisample targets. A frame whose scene the module
    // draws all of itself (`module_scene`: its zone, characters, objects, plants, particles or rings, with no draws of
    // the scene's own) is still a scene. batches_ is the last frame's here (prepare fills it after).
    if (batches_.empty() && water_.empty() && !module_scene) return 1;
    const auto format = modern ? kHdr : kColor;
    const auto supported = modern ? pipelines_.surface.counts : pipelines_.classic.counts;
    for (const UINT count : {4u, 2u, 1u}) {
        if (count > std::max(1u, request) || count > ms_limit_ || !(supported & count)) continue;
        if (ms_count_ == count && ms_format_ == format) return count;
        if (ms_count_ > 1) {
            // Only a setting or scene format change replaces the resources
            // and descriptor in place. All frames share one ordered queue.
            wait(sequence_);
            ms_color_ = {};
            ms_depth_ = {};
            ms_count_ = 1;
        }
        if (count == 1) break;
        auto desc = image_desc(width_, height_, format);
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        desc.SampleDesc.Count = count;
        auto color = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (color) ms_depth_ = depth_target(width_, height_, 3, true, count);
        if (!color || !ms_depth_.image) {
            ms_limit_ = count / 2; // Try the higher count again after a resize.
            continue;
        }
        ms_color_.image = std::move(color);
        ms_color_.attachment = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 2);
        device_->CreateRenderTargetView(ms_color_.image.Get(), nullptr, ms_color_.attachment);
        ms_format_ = format;
        ms_count_ = count;
        return count;
    }
    return 1;
}

void Renderer::let_go(const Effects& effects, const Zone* zone) {
    const bool atlas = (effects.let_go & kLetGoSunAtlas) && !atlas_ && shadow_.image;
    const bool copy = (effects.let_go & kLetGoWaterCopy) && water_copy_.image && !(zone && zone->water_copies);
    if (!atlas && !copy) return;
    wait(sequence_);
    if (atlas) {
        shadow_ = {};
        shadow_size_ = 0;
        // The views of it are made again with the next atlas, which may lie where this one did.
        actor_shadow_made_ = object_shadow_made_ = flora_shadow_made_ = false;
    }
    if (copy) water_copy_ = {};
    if (log_) {
        const std::string text =
            std::format("DX12: let go in this zone, where nothing draws into or reads it: {}{}{}",
                        atlas ? "the sun shadow atlas" : "", atlas && copy ? ", " : "", copy ? "the opaque colour copy" : "");
        log_(1, text.data(), text.size());
    }
}

void Renderer::modern_targets(const Effects& effects, Slot& slot, bool atlas, bool reflects) {
    pipelines_.create_modern(device_.Get(), sun_depth_.depth);
    // A slot's upload memory is safe to rewrite after retire(). The targets are single-copy:
    // one direct queue owns them, ordered by the write/read barriers in each command list.
    static_assert(sizeof(effects.data) == 64 * 4 * sizeof(float));
    if (!slot.environment.gpu)
        slot.environment = acquire_buffer(sizeof(effects.data) + 16, D3D12_HEAP_TYPE_UPLOAD);
    std::memcpy(slot.environment.mapped, effects.data, sizeof(effects.data));
    if (!scene_.image) scene_ = color_target(width_, height_, kFrames, kSceneView);
    if (reflects) mirror_targets();
    if (atlas) sun_atlas(effects.shadow_size);
    lamp_targets(effects);
}

void Renderer::mirror_targets() {
    if (mirror_.image) return;
    const auto w = std::max(1u, width_ / 2);
    const auto h = std::max(1u, height_ / 2);
    mirror_depth_ = depth_target(w, h, 1, false);
    mirror_ = color_target(w, h, kFrames + 1, kMirrorView);
}

void Renderer::sun_atlas(UINT size) {
    if (shadow_size_ == size) return;
    if (shadow_.image) {
        // A resolution change replaces both the resource and its shader-visible descriptor.
        wait(sequence_);
        shadow_ = {};
        shadow_size_ = 0;
        // As let_go: the views are made again, the new atlas may lie where this one did.
        actor_shadow_made_ = object_shadow_made_ = flora_shadow_made_ = false;
    }
    shadow_ = depth_target(size, size, 2, true, 1, sun_depth_, true);
    shadow_stand_in_ = !shadow_.image;
    // Every shader reads the atlas by its share of a side, so any size at depth 1 reads as lit everywhere; a null view
    // reads 0, in shadow everywhere.
    if (shadow_stand_in_) shadow_ = depth_target(kStandInAtlas, kStandInAtlas, 2, true, 1, sun_depth_);
    shadow_size_ = size; // not tried again at this size, made or not
    shadow_fresh_ = true;
    if (shadow_stand_in_ && log_) {
        const std::string text = std::format("DX12: no memory for the sun shadow atlas at {} texels a side: no sun "
                                             "shadows at this size", size);
        log_(2, text.data(), text.size());
    }
}

void Renderer::warm_up(const Effects& effects) {
    if (!effects.warm) return;
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    ID3D12Device* device = device_.Get();
    std::string made;
    const auto note = [&made](const char* what) { made += made.empty() ? what : std::string(", ") + what; };
    pipelines_.create_modern(device, sun_depth_.depth);
    if (effects.warm & kWarmReflection) {
        if (!mirror_.image) note("the reflection's targets");
        mirror_targets();
        for (UINT culling = 0; culling < 3; ++culling) zone_pipelines_.ensure_mirror(device, culling);
        if (actor_supported_) {
            actor_pipelines_.ensure_mirror(device);
            object_pipelines_.ensure_mirror(device);
        }
    }
    // Not while a frame keeps another atlas: making it at another size waits for the GPU.
    if ((effects.warm & kWarmSunAtlas) && !shadow_.image) {
        note("the sun's atlas");
        sun_atlas(effects.warm_shadow_size);
    }
    if (effects.warm & kWarmSunAtlas) {
        zone_pipelines_.ensure_shadow(device, sun_depth_.depth);
        if (actor_supported_) {
            actor_pipelines_.ensure_shadow(device, sun_depth_.depth);
            object_pipelines_.ensure_shadow(device, sun_depth_.depth);
        }
    }
    if (effects.warm & kWarmLampShadows) {
        zone_pipelines_.ensure_lamp(device);
        if (actor_supported_) {
            actor_pipelines_.ensure_lamp(device);
            object_pipelines_.ensure_lamp(device);
        }
    }
    if ((effects.warm & kWarmZoneLight) && shades_coarse_) {
        if (!post_.images[ZoneLight].image && zone_light_target()) note("the zone light pass's target");
        for (UINT culling = 0; culling < 3; ++culling) {
            zone_pipelines_.ensure(device, kZonePassLight, false, true, 1, culling);
            zone_pipelines_.ensure(device, kZonePassFetched, false, true, 1, culling);
        }
    }
    const float spent = std::chrono::duration<float, std::milli>(Clock::now() - started).count();
    if (log_ && (spent >= 0.5f || !made.empty())) {
        const std::string text = std::format("DX12: made ahead behind the loading screen in {:.2f} ms{}{}", spent,
                                             made.empty() ? "" : ": ", made);
        log_(1, text.data(), text.size());
    }
}

void Renderer::lamp_targets(const Effects& effects) {
    // As the host checked them (render::Renderer::present): each cube once among the copies, within the map.
    std::uint64_t copied = 0;
    if (effects.lamp_copy_count > Effects::kMaxLampCopies || effects.lamp_cubes > 64) fail("invalid lamp copies");
    for (UINT c = 0; c < effects.lamp_copy_count; ++c) {
        const auto& copy = effects.lamp_copies[c];
        if (copy.from >= effects.lamp_cubes || copy.to >= effects.lamp_cubes || copy.from == copy.to)
            fail("invalid lamp copy");
        const auto cubes = (std::uint64_t{1} << copy.from) | (std::uint64_t{1} << copy.to);
        if (copied & cubes) fail("invalid lamp copy");
        copied |= cubes;
    }
    // Kept while a frame asks for none (a classic frame, the shadows off): the host's cubes stay drawn in it.
    if (!effects.lamp_size || !effects.lamp_cubes ||
        (effects.lamp_size == lamp_size_ && effects.lamp_cubes == lamp_cubes_))
        return;
    // Refused at this size and count already: not tried again every frame.
    if (effects.lamp_size == lamp_refused_size_ && effects.lamp_cubes == lamp_refused_cubes_) return;
    if (lamp_map_) {
        wait(sequence_); // the frames in flight read the old one
        lamp_map_.Reset();
        lamp_dsv_.Reset();
    }
    lamp_size_ = lamp_cubes_ = 0;
    const UINT layers = effects.lamp_cubes * kLampFaces;
    auto desc = image_desc(effects.lamp_size, effects.lamp_size, DXGI_FORMAT_R16_TYPELESS);
    desc.DepthOrArraySize = static_cast<UINT16>(layers);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = kLampDepth;
    clear.DepthStencil.Depth = 1.0f;
    lamp_map_ = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, kLampRead, &clear, true);
    if (!lamp_map_) {
        // The scene reads the stand-in, no lamp shadows, until the host asks for another size or count.
        lamp_refused_size_ = effects.lamp_size;
        lamp_refused_cubes_ = effects.lamp_cubes;
        if (!lamp_standin_) {
            auto one = image_desc(1, 1, DXGI_FORMAT_R16_TYPELESS);
            one.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
            lamp_standin_ = allocate(one, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, true);
            if (lamp_standin_) {
                lamp_standin_dsv_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1);
                D3D12_DEPTH_STENCIL_VIEW_DESC face{};
                face.Format = kLampDepth;
                face.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
                face.Texture2DArray.ArraySize = 1;
                device_->CreateDepthStencilView(lamp_standin_.Get(), &face,
                                                attachment(lamp_standin_dsv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 0));
                lamp_standin_fresh_ = true;
            }
        }
        if (!lamp_failed_logged_ && log_) {
            constexpr std::string_view text = "DX12: no memory for the lamp shadow map: lamps cast no shadows";
            log_(2, text.data(), text.size());
        }
        lamp_failed_logged_ = true;
        return;
    }
    lamp_refused_size_ = lamp_refused_cubes_ = 0;
    lamp_dsv_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, layers + 1);
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = kLampDepth;
    view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
    for (UINT layer = 0; layer <= layers; ++layer) {
        view.Texture2DArray.FirstArraySlice = layer < layers ? layer : 0;
        view.Texture2DArray.ArraySize = layer < layers ? 1 : layers;
        device_->CreateDepthStencilView(lamp_map_.Get(), &view,
                                        attachment(lamp_dsv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, layer));
    }
    lamp_size_ = effects.lamp_size;
    lamp_cubes_ = effects.lamp_cubes;
    lamp_fresh_ = true;
    ++lamp_generation_;
}

void Renderer::give_lamp_read(LampRead* read) {
    lamp_read_given_ = false;
    if (read) {
        read->taken = read->done = 0;
        read->done_tag = 0;
        read->size = 0;
        read->texels = nullptr;
    }
    if (!lamp_read_frame_ || fence_->GetCompletedValue() < lamp_read_frame_) return;
    lamp_read_frame_ = 0;
    // The faces' rows packed one after another, as the host takes them.
    const UINT size = lamp_read_size_;
    lamp_texels_.resize(std::size_t{kLampFaces} * size * size);
    void* mapped = nullptr;
    const D3D12_RANGE range{0, static_cast<SIZE_T>(lamp_readback_bytes_)};
    check(lamp_readback_->Map(0, &range, &mapped), "map lamp read");
    for (UINT f = 0; f < kLampFaces; ++f) {
        const auto& layout = lamp_read_layout_[f];
        for (UINT y = 0; y < size; ++y)
            std::memcpy(lamp_texels_.data() + (std::size_t{f} * size + y) * size,
                        static_cast<const std::byte*>(mapped) + layout.Offset + UINT64{y} * layout.Footprint.RowPitch,
                        std::size_t{size} * sizeof(std::uint16_t));
    }
    const D3D12_RANGE none{};
    lamp_readback_->Unmap(0, &none);
    lamp_read_given_ = true;
    if (!read) return;
    read->done = 1;
    read->done_tag = lamp_read_tag_;
    read->size = size;
    read->texels = lamp_texels_.data();
}

void Renderer::read_lamp(LampRead& read) {
    if (!read.ask || lamp_read_frame_ || lamp_read_given_ || read.cube >= lamp_cubes_) return;
    const auto desc = lamp_map_->GetDesc();
    UINT64 bytes = 0;
    device_->GetCopyableFootprints(&desc, read.cube * kLampFaces, kLampFaces, 0, lamp_read_layout_.data(), nullptr,
                                   nullptr, &bytes);
    if (lamp_readback_bytes_ < bytes) {
        lamp_readback_.Reset(); // no read is in flight
        lamp_readback_ = allocate(buffer_desc(bytes), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                  nullptr, true);
        lamp_readback_bytes_ = lamp_readback_ ? bytes : 0;
        if (!lamp_readback_) return; // asked again later
    }
    auto* cmd = list();
    std::array<D3D12_RESOURCE_BARRIER, kLampFaces> barriers{};
    for (UINT f = 0; f < kLampFaces; ++f) {
        barriers[f].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[f].Transition = {lamp_map_.Get(), read.cube * kLampFaces + f, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                  D3D12_RESOURCE_STATE_COPY_SOURCE};
    }
    cmd->ResourceBarrier(kLampFaces, barriers.data());
    for (UINT f = 0; f < kLampFaces; ++f) {
        D3D12_TEXTURE_COPY_LOCATION to{lamp_readback_.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        to.PlacedFootprint = lamp_read_layout_[f];
        D3D12_TEXTURE_COPY_LOCATION from{lamp_map_.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        from.SubresourceIndex = read.cube * kLampFaces + f;
        cmd->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    for (auto& b : barriers) std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    cmd->ResourceBarrier(kLampFaces, barriers.data());
    lamp_read_frame_ = sequence_ + 1; // this frame's fence (submit signals it)
    lamp_read_tag_ = read.tag;
    lamp_read_size_ = lamp_size_;
    read.taken = 1;
}

void Renderer::lamp_view(D3D12_CPU_DESCRIPTOR_HANDLE at, bool modern) {
    const bool map = modern && lamp_map_;
    // Without the map, the stand-in: its one face serves every cube and face (an array index past the last clamps to
    // it), at depth 1, so nothing reads as shadowed.
    ID3D12Resource* image = map ? lamp_map_.Get() : modern ? lamp_standin_.Get() : nullptr;
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = image ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R32_FLOAT;
    desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Texture2DArray.MipLevels = 1;
    desc.Texture2DArray.ArraySize = map ? lamp_cubes_ * kLampFaces : 1;
    device_->CreateShaderResourceView(image, &desc, at);
}

// An ID combines its slot with a process-wide generation. Stale handles, including those from a
// destroyed device, cannot accidentally bind the next occupant of that slot.
UINT64 Renderer::upload(Kind kind, const D3D12_RESOURCE_DESC& desc, Upload job) {
    const bool image = kind == Kind::Texture;
    Resource resource;
    resource.kind = kind;
    resource.size = image ? free_views_.back() : static_cast<UINT>(desc.Width);
    if (image) {
        resource.mipped = desc.MipLevels > 1;
        resource.storage.gpu = place_texture(desc, resource);
        sample(resource.storage.gpu.Get(), desc.Format, resource.size, desc.MipLevels);
    } else {
        resource.storage = acquire_buffer(desc.Width, D3D12_HEAP_TYPE_DEFAULT);
    }
    if (resources_.size() >= kNone) fail("resource handle limit exceeded");
    job.index = free_ == kNone ? static_cast<UINT>(resources_.size()) : free_;
    resource.pending = static_cast<UINT>(pending_.size());
    pending_.push_back(std::move(job));
    if (image) free_views_.pop_back();
    return place(std::move(resource));
}

UINT64 Renderer::place(Resource resource) {
    static std::atomic<UINT64> next{1};
    const UINT64 generation = next.fetch_add(1, std::memory_order_relaxed);
    if (generation > UINT32_MAX || resources_.size() >= kNone) fail("resource handle limit exceeded");
    if (free_ == kNone) {
        resources_.emplace_back();
        free_ = static_cast<UINT>(resources_.size() - 1);
    }
    resource.id = (generation << 32) | free_;
    auto& target = resources_[free_];
    free_ = target.next;
    target = std::move(resource);
    return target.id;
}

Buffer Renderer::buffer(BufferKind kind, const void* data, UINT64 bytes) {
    if (kind > BufferKind::Raw) fail("invalid buffer kind");
    const bool vertex = kind == BufferKind::Vertex || kind == BufferKind::FrameVertex;
    if (!data || !bytes || bytes > UINT32_MAX || bytes % (vertex ? sizeof(Vertex) : sizeof(UINT)))
        fail("invalid buffer data");
    if (kind == BufferKind::FrameVertex || kind == BufferKind::FrameIndex) {
        // Drawn by the next submit only: from the upload heap it is written to, with no copy to a default heap. The
        // memory returns to the upload pool when the frame that drew it retires (recycle).
        Resource resource;
        resource.kind = vertex ? Kind::Vertices : Kind::Indices;
        resource.size = static_cast<UINT>(bytes);
        resource.frame = true;
        resource.storage = acquire_buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
        std::memcpy(resource.storage.mapped, data, static_cast<std::size_t>(bytes));
        return {place(std::move(resource))};
    }
    Upload job{};
    std::memcpy(stage(bytes, job), data, static_cast<std::size_t>(bytes));
    const Kind stored = kind == BufferKind::Raw ? Kind::Raw : vertex ? Kind::Vertices : Kind::Indices;
    return {upload(stored, buffer_desc(bytes), std::move(job))};
}

Texture Renderer::texture(DXGI_FORMAT format, UINT width, UINT height, const std::uint8_t* const* levels, UINT count) {
    if (!valid_size(width, height) || !levels || !count ||
        count > static_cast<UINT>(std::bit_width(std::max(width, height)))) fail("invalid texture mip chain");
    // A block format's top level is whole blocks (D3D12 requires it); its smaller levels are padded by the copy.
    if (format != kColor && (width % 4 || height % 4)) fail("block texture is not a multiple of four");
    for (UINT i = 0; i < count; ++i)
        if (!levels[i]) fail("missing texture mip data");
    if (free_views_.empty()) fail("texture descriptor capacity exceeded");
    auto desc = image_desc(width, height, format);
    desc.MipLevels = static_cast<UINT16>(count);
    Upload job{};
    job.levels = count;
    if (count > 1) job.chain = std::make_unique<D3D12_PLACED_SUBRESOURCE_FOOTPRINT[]>(count);
    auto* layouts = job.chain ? job.chain.get() : &job.footprint;
    // Rows as the source holds them: texel rows for RGBA8, rows of 4x4 blocks for a block format.
    const auto rows = std::make_unique<UINT[]>(count);
    const auto row_bytes = std::make_unique<UINT64[]>(count);
    UINT64 bytes = 0;
    device_->GetCopyableFootprints(&desc, 0, count, 0, layouts, rows.get(), row_bytes.get(), &bytes);
    if (!bytes || bytes == UINT64_MAX) fail("invalid texture copy layout");
    std::byte* const to = stage(bytes, job);
    for (UINT i = 0; i < count; ++i) {
        auto& layout = layouts[i];
        const auto row = static_cast<std::size_t>(row_bytes[i]);
        auto* dst = to + layout.Offset;
        layout.Offset += job.offset; // where the copy reads it in the staging buffer
        for (std::size_t y = 0; y < rows[i]; ++y)
            std::memcpy(dst + y * layout.Footprint.RowPitch, levels[i] + y * row, row);
    }
    return {upload(Kind::Texture, desc, std::move(job))};
}

void Renderer::recycle(UINT index) noexcept {
    auto& resource = resources_[index];
    if (resource.kind == Kind::Texture) {
        free_views_.push_back(resource.size);
        resource.storage = {}; // the placed resource before its heap's range is given out again
        texture_heaps_.give_back(resource.place);
    } else {
        (resource.frame ? staging_ : geometry_).put(std::move(resource.storage));
    }
    resource = {};
    resource.next = free_;
    free_ = index;
}

void Renderer::release(UINT64 id, bool texture) noexcept {
    const auto index = static_cast<UINT>(id);
    if (!id || index >= resources_.size()) return;
    auto& resource = resources_[index];
    if (resource.id != id || (resource.kind == Kind::Texture) != texture) return;
    if (resource.pending != kNone) {
        // Released before submission. Cancel its upload without waiting for unrelated work.
        const auto pos = resource.pending;
        staged(pending_[pos]);
        if (pos != pending_.size() - 1) {
            pending_[pos] = std::move(pending_.back());
            resources_[pending_[pos].index].pending = pos;
        }
        pending_.pop_back();
        recycle(index);
    } else {
        // Invalidate the handle now. Keep both the GPU allocation and descriptor through the last submit.
        resource.id = 0;
        resource.next = slots_[last_].retired;
        slots_[last_].retired = index;
    }
}

void Renderer::retire(Slot& slot) {
    wait(slot.fence);
    // Until this fence completes, even a logically released handle can still be in use.
    for (auto& job : slot.uploads) staged(job);
    slot.uploads.clear();
    while (slot.retired != kNone) {
        const auto index = slot.retired;
        slot.retired = resources_[index].next;
        recycle(index);
    }
}

void Renderer::gpu_mark(const char* name) {
    // On the frame's main list alone, between passes (never inside record_parallel's jobs): the lists run in order.
    if (!pass_timing_ || !recording_slot_ || worker_list) return;
    const auto index = static_cast<UINT>(recording_slot_ - slots_.data());
    auto& count = mark_counts_[index];
    if (count >= kPassMarks) return;
    list()->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, kSlotQueries * index + 1 + count);
    const auto now = std::chrono::steady_clock::now();
    mark_cpu_[index][count] = std::chrono::duration<float, std::milli>(now - mark_clock_).count();
    mark_clock_ = now;
    marks_[index][count++] = name;
}

void Renderer::read_gpu_passes(UINT index, const UINT64* ticks) {
    // Each mark's pass: the time since the one before it (the frame's start for the first); the same name twice adds
    // up. Then what follows the last mark to the frame's end.
    const UINT count = mark_counts_[index];
    GpuPasses out;
    std::array<const char*, GpuPasses::kMax> names{};
    const auto add = [&](const char* name, UINT64 from, UINT64 to, float cpu) {
        const float ms = to > from ? static_cast<float>(static_cast<double>(to - from) * tick_ms_) : 0.0f;
        for (UINT i = 0; i < out.count; ++i)
            if (names[i] == name) {
                out.ms[i] += ms;
                out.cpu_ms[i] += cpu;
                return;
            }
        if (out.count == GpuPasses::kMax) return;
        names[out.count] = name;
        const std::size_t size = std::min<std::size_t>(std::strlen(name), GpuPasses::kNameBytes - 1);
        std::memcpy(out.names[out.count], name, size);
        out.names[out.count][size] = '\0';
        out.cpu_ms[out.count] = cpu;
        out.ms[out.count++] = ms;
    };
    for (UINT i = 0; i < count; ++i) add(marks_[index][i], ticks[i], ticks[i + 1], mark_cpu_[index][i]);
    add("frame end", ticks[count], ticks[count + 1], mark_cpu_[index][count]);
    out.serial = passes_.serial + 1;
    passes_ = out;
}

void Renderer::copy_uploads() {
    for (const auto& job : pending_) {
        const auto& resource = resources_[job.index];
        auto* gpu = resource.storage.gpu.Get();
        D3D12_RESOURCE_STATES state;
        if (resource.kind == Kind::Texture) {
            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource = job.staging.gpu.Get();
            src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = gpu;
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            for (UINT i = 0; i < job.levels; ++i) {
                src.PlacedFootprint = job.chain ? job.chain[i] : job.footprint;
                dst.SubresourceIndex = i;
                list()->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            }
            state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        } else {
            // Buffers decay to COMMON after ExecuteCommandLists completes, even after an
            // explicit transition. The first copy promotes both new and recycled buffers.
            list()->CopyBufferRegion(gpu, 0, job.staging.gpu.Get(), job.offset, resource.size);
            // A raw buffer is drawn from (a character's vertices) and read by the shaders (the light grid).
            state = resource.kind == Kind::Vertices ? D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
                    : resource.kind == Kind::Raw    ? D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
                                                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                                                          D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                                                    : D3D12_RESOURCE_STATE_INDEX_BUFFER;
        }
        transition(list(), gpu, D3D12_RESOURCE_STATE_COPY_DEST, state);
    }
}

void Renderer::prepare(const Frame& frame) {
    if (frame.count && !frame.draws) fail("missing draw list");
    const auto resolve = [&](UINT64 id, Kind kind) -> const Resource& {
        const auto index = static_cast<UINT>(id);
        if (!id || index >= resources_.size() || resources_[index].id != id || resources_[index].kind != kind)
            fail("invalid or expired draw handle");
        return resources_[index];
    };
    const auto* effects = frame.effects;
    const UINT shadows = effects ? effects->shadow_count : 0;
    const UINT mirrors = effects ? effects->reflection_count : 0;
    if (UINT64{shadows} + mirrors > frame.count ||
        (effects && (((shadows || effects->shadow_keep) && !effects->shadow_size) || effects->shadow_size > kAtlasMax ||
                     effects->shadow_keep > 15 || (effects->let_go & ~(kLetGoSunAtlas | kLetGoWaterCopy)) ||
                     (effects->warm & ~(kWarmReflection | kWarmSunAtlas | kWarmLampShadows | kWarmZoneLight)) ||
                     ((effects->warm & kWarmSunAtlas) &&
                      (!effects->warm_shadow_size || effects->warm_shadow_size > kAtlasMax)))))
        fail("invalid pass counts or shadow size");
    if (const auto* r = frame.rings; r && (r->count > Rings::kMax || r->world_end > frame.count ||
                                           r->draw_at > frame.count || r->world_end > r->draw_at))
        fail("invalid target rings");
    if (const auto* f = frame.flora; f && f->draw_count) {
        if (f->draw_count > Flora::kMaxDraws || f->texture_count > Flora::kMaxTextures || f->draw_at > frame.count ||
            !f->lighting || !f->lighting_bytes || f->lighting_bytes % 4 || !f->frame || f->frame_bytes < 24 ||
            f->frame_bytes % 4 || !f->plants || !f->plant_count)
            fail("invalid flora");
        for (UINT i = 0; i < f->draw_count; ++i) {
            const auto& d = f->draws[i];
            if (d.lawn > 1 || !d.vertices || UINT64{d.first} + d.count > f->plant_count) fail("invalid flora draw");
        }
        for (UINT i = 0; i < f->texture_count; ++i) resolve(f->textures[i].id, Kind::Texture);
    }
    batches_.clear();
    casters_.clear();
    reflected_.clear();
    reflected_flames_.clear();
    overlays_.clear();
    water_.clear();
    translucent_.clear();
    bool overlay = false;
    // The classic path also accepts interleaved overlays. Resolve before the
    // final contiguous UI list only, preserving all earlier draw ordering.
    auto ui_start = frame.count;
    while (ui_start && frame.draws[ui_start - 1].blend == Blend::Overlay) --ui_start;
    const auto base = views_->GetGPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < frame.count; ++i) {
        const auto& draw = frame.draws[i];
        const auto& vb = resolve(draw.vertices.id, Kind::Vertices);
        const auto& ib = resolve(draw.indices.id, Kind::Indices);
        const auto& texture = resolve(draw.texture.id, Kind::Texture);
        if (static_cast<UINT>(draw.blend) >= kBlendCount) fail("invalid blend mode");
        if (UINT64{draw.first_index} + draw.index_count > ib.size / sizeof(UINT)) fail("invalid index range");
        auto* destination = i >= ui_start ? &overlays_ : &batches_;
        UINT width = destination == &overlays_ ? frame.width : width_;
        UINT height = destination == &overlays_ ? frame.height : height_;
        if (effects) {
            if (draw.blend == Blend::Overlay) overlay = true;
            if (overlay && (i < shadows + mirrors || draw.blend != Blend::Overlay))
                fail("overlay must follow scene draws");
            if (i < shadows) {
                if (draw.blend != Blend::Opaque && draw.blend != Blend::Cutout) fail("invalid shadow blend");
                destination = &casters_;
                width = height = effects->shadow_size;
            } else if (i < shadows + mirrors) {
                destination = draw.light[15] == 27.0f ? &reflected_flames_ : &reflected_;
                width = std::max(1u, width / 2);
                height = std::max(1u, height / 2);
            } else if (!overlay && draw.light[15] == 3.0f && effects->data[48][1] < 0.0f) {
                // A perspective scene supplies the projection terms needed
                // to reconstruct opaque depth. Previews can omit them.
                destination = &water_;
            }
        }
        if (!draw.index_count) continue;
        D3D12_RECT rect{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        if (draw.width && draw.height) {
            if (destination != &reflected_ && destination != &reflected_flames_ && destination != &casters_ &&
                (width != frame.width || height != frame.height)) {
                if (draw.x >= frame.width || draw.y >= frame.height) continue;
                const auto scale = [](UINT p, UINT src, UINT dst) {
                    return static_cast<LONG>((UINT64{p} * dst + src / 2) / src);
                };
                rect.left = scale(draw.x, frame.width, width);
                rect.top = scale(draw.y, frame.height, height);
                rect.right = scale(draw.x + std::min(draw.width, frame.width - draw.x), frame.width, width);
                rect.bottom = scale(draw.y + std::min(draw.height, frame.height - draw.y), frame.height, height);
            } else {
                if (draw.x >= width || draw.y >= height) continue;
                rect.left = static_cast<LONG>(draw.x);
                rect.top = static_cast<LONG>(draw.y);
                rect.right = static_cast<LONG>(draw.x + std::min(draw.width, width - draw.x));
                rect.bottom = static_cast<LONG>(draw.y + std::min(draw.height, height - draw.y));
            }
        }
        // Opaque depth depends only on position. Join adjacent material
        // ranges after validation, preserving holes from frustum culling.
        if (i < shadows && draw.blend == Blend::Opaque && !casters_.empty()) {
            auto& last = casters_.back();
            const auto& prev = *last.draw;
            if (prev.blend == Blend::Opaque && last.indices == &ib && last.vertices == &vb &&
                prev.vertex_offset == draw.vertex_offset && prev.first_index + last.count == draw.first_index &&
                last.count % 3 == 0 && !std::memcmp(&last.clip, &rect, sizeof(rect)) &&
                !std::memcmp(prev.transform, draw.transform, sizeof(draw.transform))) {
                last.count += draw.index_count;
                continue;
            }
        }
        auto srv = base;
        srv.ptr += static_cast<UINT64>(texture.size) * stride_;
        destination->push_back({&draw, &vb, &ib, srv, rect, draw.index_count, texture.mipped, i});
    }
    if (!water_.empty()) {
        // Match ZonePhase::Translucent. Resolve sky and solid geometry first,
        // then draw water, then other transparency in the supplied order.
        std::erase_if(batches_, [&](const Batch& batch) {
            const auto& item = *batch.draw;
            if (item.blend == Blend::Opaque || item.blend == Blend::Cutout ||
                item.light[15] == 7.0f || item.light[15] == 8.0f) return false;
            translucent_.push_back(batch);
            return true;
        });
    }
}

void Renderer::draw(const Frame& frame, const Slot& slot, UINT samples) {
    ID3D12DescriptorHeap* heaps[] = {views_.Get(), samplers_.Get()};
    list()->SetDescriptorHeaps(2, heaps);
    // The performance window's passes (gpu_mark): named as the Vulkan renderer's where the work is the same.
    gpu_mark("frame start, uploads");
    // The sky's scattering table, then the clouds' march: Vulkan's prepare before the scene. Where the clouds may keep
    // to the sky, their march waits for the zone's depth pre-pass (scene_hooks), as Vulkan's SkyRenderer::march_clouds.
    const bool table = sky_.enabled && !skipped(kSkipSky);
    if (table) compute_sky_table(*frame.effects);
    const bool clouds = sky_.volume && !skipped(kSkipClouds);
    sky_.pending = clouds && clouds_wait_for_depth(*frame.effects, samples);
    if (clouds && !sky_.pending) compute_clouds(*frame.effects);
    if (table || (clouds && !sky_.pending)) gpu_mark("sky prepare (clouds)");
    list()->SetGraphicsRootSignature(pipelines_.root.Get());
    list()->SetGraphicsRootDescriptorTable(8, sky_.volume ? sky_.reads[Shade] : null_color_);
    list()->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const auto viewport = [this](UINT w, UINT h) {
        const D3D12_VIEWPORT view{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        list()->RSSetViewports(1, &view);
    };
    const auto begin_color = [this](D3D12_CPU_DESCRIPTOR_HANDLE color, const Target& depth, const float* clear) {
        list()->OMSetRenderTargets(1, &color, FALSE, &depth.attachment);
        list()->ClearRenderTargetView(color, clear, 0, nullptr);
        list()->ClearDepthStencilView(depth.attachment, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    };
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto render = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr auto depth_write = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    const auto& depth = samples > 1 ? ms_depth_ : depth_;
    const auto resolve = [&](ID3D12Resource* result, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        auto* source = ms_color_.image.Get();
        list()->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        transition(list(), source, render, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        transition(list(), result, before, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        list()->ResolveSubresource(result, 0, source, 0, ms_format_);
        transition(list(), result, D3D12_RESOURCE_STATE_RESOLVE_DEST, after);
        transition(list(), source, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, render);
    };
    // `depth_state`: the scene depth's state now, left so. Name plates' text (rhi::kPlateSurface) reads it, as Vulkan's
    // plates read the scene's depth over the display.
    const auto overlay = [&](D3D12_RESOURCE_STATES depth_state) {
        plate_pipeline_ = nullptr;
        const bool plates = depth.image && std::any_of(overlays_.begin(), overlays_.end(), [](const Batch& b) {
            return b.draw->blend == Blend::Overlay && b.draw->light[15] == kPlateSurface;
        });
        if (plates) {
            if (depth_state != sampled) transition(list(), depth.image.Get(), depth_state, sampled);
            plate_pipeline_ = (samples > 1 ? pipelines_.plate_ms : pipelines_.plate).Get();
        }
        // MSVC can bind an implicit list() call to the enclosing lambda instead of Renderer.
        auto* const commands = list();
        const auto bind_depth = [&] {
            if (plate_pipeline_) commands->SetGraphicsRootDescriptorTable(10, depth.sample);
        };
        const auto done = [&] {
            if (plates && depth_state != sampled) transition(commands, depth.image.Get(), sampled, depth_state);
            plate_pipeline_ = nullptr;
        };
        bind_depth();
        const auto& hud = frame.hud;
        if (hud.mode == kHudDirect) {
            if (overlays_.empty()) return;
            viewport(frame.width, frame.height);
            list()->OMSetRenderTargets(1, &slot.view, FALSE, nullptr);
            draw_batches(overlays_, pipelines_.classic.at(1));
            done();
            return;
        }
        // The kept HUD (rhi::Hud): the world's live overlays, the HUD (painted into its image when it repaints, then
        // laid over), the live foreground.
        hud_below_.clear();
        hud_batches_.clear();
        hud_above_.clear();
        for (const auto& batch : overlays_)
            (batch.index < hud.first ? hud_below_
             : batch.index < hud.first + hud.count ? hud_batches_ : hud_above_).push_back(batch);
        viewport(frame.width, frame.height);
        list()->OMSetRenderTargets(1, &slot.view, FALSE, nullptr);
        draw_batches(hud_below_, pipelines_.classic.at(1));
        if (hud.mode == kHudRepaint) {
            constexpr float none[4]{};
            transition(list(), hud_.image.Get(), sampled, render);
            list()->OMSetRenderTargets(1, &hud_.attachment, FALSE, nullptr);
            list()->ClearRenderTargetView(hud_.attachment, none, 0, nullptr);
            draw_batches(hud_batches_, pipelines_.classic.at(1));
            transition(list(), hud_.image.Get(), render, sampled);
            hud_painted_ = true;
        }
        if (hud_painted_) {
            const struct { float unused[4]; } push{};
            filters_.draw(list(), HudComposite, slot.view, frame.width, frame.height, push, hud_.sample);
            restore_root(slot, sky_.volume ? sky_.reads[Shade] : null_color_);
            bind_depth(); // the root signature set again: its tables with it
            viewport(frame.width, frame.height);
        }
        list()->OMSetRenderTargets(1, &slot.view, FALSE, nullptr);
        draw_batches(hud_above_, pipelines_.classic.at(1));
        done();
    };
    if (!frame.effects) {
        viewport(width_, height_);
        begin_color(samples > 1 ? ms_color_.attachment : slot.view, depth, frame.clear);
        scene_bind_ = {samples > 1 ? ms_color_.attachment : slot.view, &depth, samples, false, 0, {}, {}, {}, &slot};
        scene_bind_.shade = sky_.volume ? sky_.reads[Shade] : null_color_;
        draw_batches(batches_, pipelines_.classic.at(samples));
        gpu_mark("scene draws");
        if (samples > 1) resolve(slot.color.Get(), render, render);
        overlay(depth_write);
        gpu_mark("UI");
        return;
    }

    const auto& effects = *frame.effects;
    list()->SetGraphicsRootConstantBufferView(2, slot.environment.gpu->GetGPUVirtualAddress());
    const Srv shade = sky_.volume ? sky_.reads[Shade] : null_color_;
    // The lights' cubes (rhi::Effects::lamp_size) before anything reads them, a new map cleared first; or, the map
    // refused, its stand-in cleared to depth 1 the first time.
    if (lamp_standin_fresh_) {
        list()->ClearDepthStencilView(attachment(lamp_standin_dsv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 0),
                                      D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        transition(list(), lamp_standin_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, kLampRead);
        lamp_standin_fresh_ = false;
    }
    if (lamps_due(effects, frame.lamp_read)) {
        draw_lamps(slot, effects, frame.lamp_read);
        restore_root(slot, shade);
        gpu_mark("light shadows");
    }
    const bool actor_casters = actors_ && actors_->cascade_count;
    const bool zone_casters = zone_ && zone_->cascade_count;
    const bool object_casters = objects_ && objects_->cascade_count;
    const bool shadows = atlas_;
    if (shadows) {
        transition(list(), shadow_.image.Get(), sampled, depth_write);
        viewport(shadow_size_, shadow_size_);
        list()->OMSetRenderTargets(0, nullptr, FALSE, &shadow_.attachment);
        // A kept cascade's quarter keeps what an earlier frame drew there; only the others are cleared (the host gives
        // no casters for a kept one). A fresh atlas holds nothing to keep.
        const UINT keep = shadow_fresh_ || shadow_stand_in_ ? 0u : effects.shadow_keep;
        if (!keep) {
            list()->ClearDepthStencilView(shadow_.attachment, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        } else {
            const LONG tile = static_cast<LONG>(shadow_size_ / 2);
            D3D12_RECT quarters[4]{};
            UINT count = 0;
            for (UINT c = 0; c < 4; ++c)
                if (!(keep & (1u << c))) {
                    const LONG x = static_cast<LONG>(c & 1u) * tile, y = static_cast<LONG>(c >> 1) * tile;
                    quarters[count++] = {x, y, x + tile, y + tile};
                }
            if (count) list()->ClearDepthStencilView(shadow_.attachment, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, count, quarters);
        }
        shadow_fresh_ = false;
        // The casters on the host's workers (record_parallel), each kind a list of its own and the zone's a list a
        // cascade: depth alone, so the order they land in does not matter.
        enum class Casters : UINT { Draws, Zone, Objects, Actors };
        std::array<std::pair<Casters, UINT>, 3 + Zone::kMaxCascades> jobs{};
        UINT job_count = 0;
        if (!skipped(kSkipShadows) && !shadow_stand_in_) {
            if (!casters_.empty()) jobs[job_count++] = {Casters::Draws, 0};
            if (zone_casters)
                for (UINT c = 0; c < std::min(zone_->cascade_count, Zone::kMaxCascades); ++c)
                    jobs[job_count++] = {Casters::Zone, c};
            if (object_casters) jobs[job_count++] = {Casters::Objects, 0};
            if (actor_casters && !skipped(kSkipActorShadows)) jobs[job_count++] = {Casters::Actors, 0};
        }
        record_parallel(job_count, [&](UINT i) {
            auto* own = list();
            const D3D12_VIEWPORT atlas{0, 0, static_cast<float>(shadow_size_), static_cast<float>(shadow_size_), 0, 1};
            own->RSSetViewports(1, &atlas);
            own->OMSetRenderTargets(0, nullptr, FALSE, &shadow_.attachment);
            switch (jobs[i].first) {
            case Casters::Draws:
                restore_root(slot, shade);
                draw_batches(casters_, pipelines_.shadow, Phase::Shadow);
                break;
            case Casters::Zone: draw_zone_shadows(slot, jobs[i].second, 1); break;
            case Casters::Objects: draw_object_shadows(slot); break;
            case Casters::Actors: draw_actor_shadows(slot); break;
            }
        });
        restore_root(slot, shade);
        transition(list(), shadow_.image.Get(), depth_write, sampled);
        gpu_mark("sun shadows");
    }
    list()->SetGraphicsRootDescriptorTable(3, shadows ? shadow_.sample : null_depth_);
    // The mirror uses the same surface shader as the scene. Never bind its colour output
    // as an input, including for a material that happens not to sample it.
    list()->SetGraphicsRootDescriptorTable(4, null_color_);
    const auto* c = frame.clear;
    const float linear[4]{c[0] * c[0], c[1] * c[1], c[2] * c[2], c[3]};
    const bool reflects = !skipped(kSkipReflection) &&
                          (effects.reflection_count || (zone_ && zone_->mirror.count) ||
                           (objects_ && objects_->mirror.count) || (actors_ && actors_->mirror.count));
    if (reflects) {
        transition(list(), mirror_.image.Get(), sampled, render);
        viewport(std::max(1u, width_ / 2), std::max(1u, height_ / 2));
        // Transparent black, as Vulkan's reflection clears it (ZoneRenderer::prepare_reflection): zone.frag and the
        // surface shader read the mirror premultiplied, its alpha what covers the open air.
        constexpr float open_air[4]{0.0f, 0.0f, 0.0f, 0.0f};
        begin_color(mirror_.attachment, mirror_depth_, open_air);
        draw_batches(reflected_, pipelines_.surface.at(1));
        if (zone_ && zone_->mirror.count) {
            draw_zone_mirror(slot);
            restore_root(slot, shade);
            list()->SetGraphicsRootDescriptorTable(3, shadows ? shadow_.sample : null_depth_);
            list()->SetGraphicsRootDescriptorTable(4, null_color_);
        }
        if (objects_ && objects_->mirror.count) {
            draw_object_mirror(slot);
            restore_root(slot, shade);
            list()->SetGraphicsRootDescriptorTable(3, shadows ? shadow_.sample : null_depth_);
            list()->SetGraphicsRootDescriptorTable(4, null_color_);
        }
        if (actors_ && actors_->mirror.count && !skipped(kSkipActorMirror)) {
            draw_actor_mirror(slot);
            restore_root(slot, shade);
            list()->SetGraphicsRootDescriptorTable(3, shadows ? shadow_.sample : null_depth_);
            list()->SetGraphicsRootDescriptorTable(4, null_color_);
        }
        // The flames last, tested against everything mirrored, as Vulkan's FireRenderer::draw_reflection.
        if (!reflected_flames_.empty()) draw_batches(reflected_flames_, pipelines_.surface.at(1));
        transition(list(), mirror_.image.Get(), render, sampled);
        list()->SetGraphicsRootDescriptorTable(4, mirror_.sample);
        dump_image("mirror_depth", mirror_depth_.image.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
        gpu_mark("reflection");
    }

    if (samples == 1) transition(list(), scene_.image.Get(), sampled, render);
    viewport(width_, height_);
    begin_color(samples > 1 ? ms_color_.attachment : scene_.attachment, depth, linear);
    // With the zone's depth pre-pass the sky waits for it and is drawn only where nothing stands (scene_hooks): in a
    // street or a room most of the screen's atmosphere was marched to be covered.
    sky_late_ = sky_.enabled && !skipped(kSkipSky) && zone_ && zone_->depth.count && !skipped(kSkipZone);
    sky_effects_ = &effects;
    if (sky_.enabled && !skipped(kSkipSky) && !sky_late_) {
        draw_sky(slot, effects, samples);
        gpu_mark("sky");
    }
    scene_bind_ = {samples > 1 ? ms_color_.attachment : scene_.attachment, &depth, samples, true,
                   slot.environment.gpu->GetGPUVirtualAddress(), shadows ? shadow_.sample : null_depth_,
                   reflects ? mirror_.sample : null_color_,
                   sky_.volume ? sky_.reads[Shade] : null_color_, &slot};
    draw_batches(batches_, pipelines_.surface.at(samples));
    gpu_mark("scene draws");
    if (!water_.empty()) {
        const auto& modes = pipelines_.surface.at(samples);
        if (samples > 1 || water_copy_.image) {
            // The MSAA target remains live through transparency, so its normal
            // resolve destination can also hold the opaque snapshot. At 1x
            // the HDR target itself is live and needs a separate copy.
            if (samples > 1) {
                resolve(scene_.image.Get(), sampled, sampled);
            } else {
                list()->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
                transition(list(), scene_.image.Get(), render, D3D12_RESOURCE_STATE_COPY_SOURCE);
                transition(list(), water_copy_.image.Get(), sampled, D3D12_RESOURCE_STATE_COPY_DEST);
                list()->CopyResource(water_copy_.image.Get(), scene_.image.Get());
                transition(list(), water_copy_.image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, sampled);
                transition(list(), scene_.image.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, render);
            }
            const auto depth_read = sampled | D3D12_RESOURCE_STATE_DEPTH_READ;
            transition(list(), depth.image.Get(), depth_write, depth_read);
            const auto color = samples > 1 ? ms_color_.attachment : scene_.attachment;
            list()->OMSetRenderTargets(1, &color, FALSE, &depth.read_only);
            list()->SetGraphicsRootDescriptorTable(5, samples > 1 ? scene_.sample : water_copy_.sample);
            list()->SetGraphicsRootDescriptorTable(7, depth.sample);
            draw_batches(water_, modes, Phase::Water);
            list()->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
            transition(list(), depth.image.Get(), depth_read, depth_write);
            if (!translucent_.empty()) list()->OMSetRenderTargets(1, &color, FALSE, &depth.attachment);
        } else {
            draw_batches(water_, modes);
        }
        draw_batches(translucent_, modes);
        gpu_mark("water, translucent draws");
    }
    if (samples > 1) resolve(scene_.image.Get(), sampled, sampled);
    else transition(list(), scene_.image.Get(), render, sampled);
    gpu_mark("scene end (resolve)");

    list()->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    dump_image("depth_scene_end", depth.image.Get(), depth_write);
    transition(list(), depth.image.Get(), depth_write, sampled);
    finish_scene(frame, slot, samples, depth.sample);
    overlay(sampled); // the plates read the scene's depth as the post pass did
    transition(list(), depth.image.Get(), sampled, depth_write);
    gpu_mark("UI");
}

void Renderer::draw_batches(const std::vector<Batch>& batches, const Modes& modes, Phase phase) {
    auto* cmd = list();
    const bool shadow = phase == Phase::Shadow;
    const Batch* previous = nullptr;
    const Batch* material = nullptr;
    ID3D12PipelineState* bound = nullptr;
    bool pushed = false; // b0 starts with a plate's push constants, not the transform
    const bool scene = &batches == &batches_ && phase == Phase::Scene;
    for (const auto& batch : batches) {
        const auto& item = *batch.draw;
        if (scene && hooks_due(batch.index) && scene_hooks(batch.index)) {
            previous = material = nullptr; // the hook bound its own state
            bound = nullptr;
            cmd = list(); // and may have cut the frame's main list (record_parallel)
        }
        if (sky_.enabled && &batches == &batches_ &&
            (item.light[15] == 7.0f || (sky_.skyline && item.light[15] == 13.0f))) continue;
        auto* pipeline = modes[phase == Phase::Water ? kWater : static_cast<UINT>(item.blend)].Get();
        // A name plate's text over the display: tested against the scene's depth the overlay bound (plate_pipeline_).
        const bool plate = plate_pipeline_ && item.blend == Blend::Overlay && item.light[15] == kPlateSurface &&
                           overlay_list(batches);
        if (plate) pipeline = plate_pipeline_;
        if (phase == Phase::Scene && modes[kFire] && item.blend == Blend::Additive) {
            if (item.light[15] == 11.0f || item.light[15] == 27.0f) pipeline = modes[kFire].Get();
            if (item.light[15] == 12.0f) pipeline = modes[kSpell].Get();
        }
        if (pipeline != bound) {
            cmd->SetPipelineState(pipeline);
            bound = pipeline;
        }
        if (!previous || previous->vertices != batch.vertices) {
            const auto address = batch.vertices->storage.gpu->GetGPUVirtualAddress();
            const D3D12_VERTEX_BUFFER_VIEW vb{address, batch.vertices->size, sizeof(Vertex)};
            cmd->IASetVertexBuffers(0, 1, &vb);
        }
        if (!previous || previous->indices != batch.indices) {
            const auto address = batch.indices->storage.gpu->GetGPUVirtualAddress();
            const D3D12_INDEX_BUFFER_VIEW ib{address, batch.indices->size, DXGI_FORMAT_R32_UINT};
            cmd->IASetIndexBuffer(&ib);
        }
        if (!shadow || item.blend == Blend::Cutout) {
            if (!material || material->texture.ptr != batch.texture.ptr)
                cmd->SetGraphicsRootDescriptorTable(1, batch.texture);
            if (!material || material->mipped != batch.mipped)
                cmd->SetGraphicsRootDescriptorTable(6, batch.mipped ? material_sampler_ : linear_sampler_);
            material = &batch;
        }
        if (!previous || std::memcmp(&previous->clip, &batch.clip, sizeof(batch.clip)))
            cmd->RSSetScissorRects(1, &batch.clip);
        // Most zone batches share both the camera and the time-of-day lighting.
        if (!previous || pushed || std::memcmp(previous->draw->transform, item.transform, sizeof(item.transform))) {
            // Only the visible scene is jittered. Leave the atlas, planar
            // projection and full-resolution UI in their own pixel grids.
            if (plan_.temporal && !shadow && &batches != &reflected_ && &batches != &reflected_flames_ &&
                !overlay_list(batches)) {
                float moved[16];
                std::copy_n(item.transform, 16, moved);
                for (int i = 0; i < 16; i += 4) {
                    moved[i] += jitter_x_ * moved[i + 3];
                    moved[i + 1] += jitter_y_ * moved[i + 3];
                }
                cmd->SetGraphicsRoot32BitConstants(0, 16, moved, 0);
            } else cmd->SetGraphicsRoot32BitConstants(0, 16, item.transform, 0);
        }
        pushed = false;
        if (!shadow && (!previous || std::memcmp(previous->draw->light, item.light, sizeof(item.light))))
            cmd->SetGraphicsRoot32BitConstants(0, 16, item.light, 16);
        if (plate) {
            // plate_depth.vert's push constants, ImGui's scale and translate (the overlay's transform is its
            // orthographic projection), over b0's first four; plate_depth.frag's Plate block from the light.
            const float push[4]{item.transform[0], item.transform[5], item.transform[12], item.transform[13]};
            cmd->SetGraphicsRoot32BitConstants(0, 4, push, 0);
            cmd->SetGraphicsRoot32BitConstants(9, 12, item.light, 0);
            pushed = true;
        }
        cmd->DrawIndexedInstanced(batch.count, 1, item.first_index, item.vertex_offset, 0);
        previous = &batch;
    }
    // A hook past the last scene draw (no characters, or nothing blended after them) runs before water and the UI.
    if (scene && hooks_due(UINT32_MAX)) scene_hooks(UINT32_MAX);
}

void Renderer::prepare_hud(const Frame& frame) {
    const auto& hud = frame.hud;
    if (hud.mode == kHudDirect) return;
    // As the host checked it: the HUD's draws and everything after them are the trailing UI overlays.
    UINT ui_start = frame.count;
    while (ui_start && frame.draws[ui_start - 1].blend == Blend::Overlay) --ui_start;
    if (hud.mode > kHudReuse || hud.first < ui_start || UINT64{hud.first} + hud.count > frame.count ||
        (hud.mode == kHudReuse && hud.count))
        fail("invalid HUD");
    filters_.ensure(device_.Get(), pipelines_, HudComposite);
    if (hud_.image && hud_width_ == frame.width && hud_height_ == frame.height) return;
    if (hud_.image) wait(sequence_); // frames still lay the old one over theirs
    Target made;
    auto desc = image_desc(frame.width, frame.height, kColor);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    made.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    made.attachment = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 3 + ImageCount);
    device_->CreateRenderTargetView(made.image.Get(), nullptr, made.attachment);
    made.sample = sample(made.image.Get(), kColor, kHudView);
    hud_ = std::move(made);
    hud_width_ = frame.width;
    hud_height_ = frame.height;
    hud_painted_ = false; // nothing to lay over until a frame paints it
}

Recording& Renderer::next_recording() {
    auto& slot = *recording_slot_;
    if (slot.recordings_used == slot.recordings.size()) {
        Recording made;
        check(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&made.allocator)),
              "create recording allocator");
        check(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, made.allocator.Get(), nullptr,
                                         IID_PPV_ARGS(&made.list)),
              "create recording list");
        check(made.list->Close(), "finish recording list");
        slot.recordings.push_back(std::move(made));
    }
    auto& r = slot.recordings[slot.recordings_used++];
    check(r.allocator->Reset(), "reset recording allocator");
    check(r.list->Reset(r.allocator.Get(), nullptr), "reset recording list");
    return r;
}

UINT Renderer::chunks_for(UINT count) const {
    // A chunk is worth a list of its own (its state set again, one more list to run) from a few hundred draws.
    constexpr UINT kChunk = 256;
    if (lanes_ < 2 || count < 2 * kChunk) return 1;
    return std::min(lanes_, count / kChunk);
}

template <class Job> void Renderer::record_parallel(UINT jobs, Job&& job) {
    if (!jobs) return;
    if (jobs == 1 || lanes_ < 2 || worker_list) {
        for (UINT i = 0; i < jobs; ++i) job(i);
        return;
    }
    check(main_->Close(), "close command list");
    run_order_.push_back(main_);
    record_lists_.clear();
    for (UINT i = 0; i < jobs; ++i) record_lists_.push_back(next_recording().list.Get());
    record_errors_.assign(jobs, nullptr);
    ID3D12DescriptorHeap* heaps[] = {views_.Get(), samplers_.Get()};
    auto run = [&](std::uint32_t i) {
        auto* own = record_lists_[i];
        worker_list = own;
        try {
            own->SetDescriptorHeaps(2, heaps);
            job(i);
        } catch (...) {
            record_errors_[i] = std::current_exception();
        }
        if (FAILED(own->Close()) && !record_errors_[i])
            record_errors_[i] = std::make_exception_ptr(std::runtime_error("close recording list"));
        worker_list = nullptr;
    };
    using Run = decltype(run);
    parallel_(parallel_context_, jobs, [](void* data, std::uint32_t i) { (*static_cast<Run*>(data))(i); }, &run);
    for (auto* own : record_lists_) run_order_.push_back(own);
    main_ = next_recording().list.Get();
    main_->SetDescriptorHeaps(2, heaps);
    // A new list starts with no topology, and a draw without one draws nothing: the frame's own (draw sets it once on
    // the first list), so what records next draws as it would have in one list. The zone's water copies, the first
    // draw after the characters were split, drew nothing here, and the water read an older frame's depth.
    main_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (const auto& error : record_errors_)
        if (error) std::rethrow_exception(error);
}

void Renderer::dump_line(std::string line) {
    if (!dump_) return;
    const std::lock_guard lock(dump_mutex_);
    dump_lines_.push_back(std::move(line));
}

void Renderer::dump_image(const char* name, ID3D12Resource* image, D3D12_RESOURCE_STATES state) {
    if (!dump_ || !image) return;
    const auto desc = image->GetDesc();
    if (desc.SampleDesc.Count > 1) {
        dump_line(std::format("image {}: multisampled, not read back", name));
        return;
    }
    DumpImage out;
    out.name = name;
    out.width = static_cast<UINT>(desc.Width);
    out.height = desc.Height;
    UINT64 bytes = 0;
    device_->GetCopyableFootprints(&desc, 0, 1, 0, &out.footprint, nullptr, nullptr, &bytes);
    out.buffer = allocate(buffer_desc(bytes), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!out.buffer) {
        dump_line(std::format("image {}: no readback memory", name));
        return;
    }
    auto* cmd = list();
    constexpr auto source = D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (state != source) transition(cmd, image, state, source);
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = image;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = out.buffer.Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint = out.footprint;
    cmd->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    if (state != source) transition(cmd, image, source, state);
    dump_line(std::format("image {} read here ({}x{}, format {}, list {}{})", name, out.width, out.height,
                          static_cast<int>(desc.Format), run_order_.size(), worker_list ? ", a worker's" : ""));
    const std::lock_guard lock(dump_mutex_);
    dump_images_.push_back(std::move(out));
}

// What the frame asks for, before recording: the sizes, where each pass goes among the draws, the zone's runs and the
// scene's own draws (the ones drawn between the hooks, in order).
void Renderer::dump_frame(const Frame& frame, UINT samples) {
    if (!dump_) return;
    dump_line(std::format("module dx12: frame {}x{}, scene {}x{}, samples {}, msaa asked {}, modern {}, temporal {}, "
                          "draws {}, recording lanes {}",
                          frame.width, frame.height, width_, height_, samples, frame.msaa, frame.effects != nullptr,
                          plan_.temporal, frame.count, lanes_));
    if (frame.rings) dump_line(std::format("rings: {} world_end {} draw_at {}", frame.rings->count,
                                           frame.rings->world_end, frame.rings->draw_at));
    if (frame.flora) dump_line(std::format("flora: {} draws, draw_at {}", frame.flora->draw_count, frame.flora->draw_at));
    if (frame.actors) dump_line(std::format("actors: {} parts, opaque {}+{} at {}, translucent {}+{} at {}",
                                            frame.actors->part_count, frame.actors->opaque.first,
                                            frame.actors->opaque.count, frame.actors->opaque_at,
                                            frame.actors->translucent.first, frame.actors->translucent.count,
                                            frame.actors->translucent_at));
    if (frame.objects) dump_line(std::format("objects: {} parts, opaque {}+{} at {}, translucent {}+{} at {}",
                                             frame.objects->part_count, frame.objects->opaque.first,
                                             frame.objects->opaque.count, frame.objects->opaque_at,
                                             frame.objects->translucent.first, frame.objects->translucent.count,
                                             frame.objects->translucent_at));
    if (frame.particles)
        for (UINT i = 0; i < frame.particles->stream_count && i < Particles::kMaxStreams; ++i)
            dump_line(std::format("particles: stream {} draw_at {} runs {}+{}", i, frame.particles->streams[i].draw_at,
                                  frame.particles->streams[i].first_run, frame.particles->streams[i].run_count));
    if (const Zone* z = frame.zone) {
        dump_line(std::format("zone: {} runs, opaque {}+{} at {}, translucent {}+{} at {}, water_copies {}, mirror {}+{} "
                              "slot {}, cascades {}",
                              z->run_count, z->opaque.first, z->opaque.count, z->opaque_at, z->translucent.first,
                              z->translucent.count, z->translucent_at, z->water_copies, z->mirror.first, z->mirror.count,
                              z->mirror_slot, z->cascade_count));
        if (z->scene && z->scene_bytes >= 64) {
            float m[16];
            std::memcpy(m, z->scene, sizeof(m));
            dump_line(std::format("zone scene view_proj (columns): {} {} {} {} | {} {} {} {} | {} {} {} {} | {} {} {} {}",
                                  m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12],
                                  m[13], m[14], m[15]));
        }
        const auto range_of = [&](UINT i) -> const char* {
            const auto in = [&](const ZoneRange& r) { return i >= r.first && i < r.first + r.count; };
            if (in(z->opaque)) return "opaque";
            if (in(z->translucent)) return "translucent";
            if (in(z->mirror)) return "mirror";
            for (UINT c = 0; c < z->cascade_count && c < Zone::kMaxCascades; ++c)
                if (in(z->cascades[c].runs)) return "caster";
            return "none";
        };
        if (z->mirror.count) {
            // The reflection's push block (render::ZoneMirrorPush): its view (the scene's times the mirror), plane, slot.
            float m[20];
            std::memcpy(m, z->runs[z->mirror.first].push, sizeof(m));
            dump_line(std::format("zone mirror view_proj (columns): {} {} {} {} | {} {} {} {} | {} {} {} {} | {} {} {} {} "
                                  "plane {} slot {}",
                                  m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12],
                                  m[13], m[14], m[15], m[16], m[17]));
        }
        for (UINT i = 0; i < z->run_count; ++i) {
            const auto& r = z->runs[i];
            // The scene's push block (render::ZonePush): tex2.y the mode, tex2.z the flags, params.x the alpha test.
            dump_line(std::format("zone run {} {}: pass {} two_sided {} front_ccw {} indices {}+{} instances {}+{} "
                                  "mode {} flags {} alpha_ref {}",
                                  i, range_of(i), r.pass, r.two_sided, r.front_ccw, r.first_index, r.index_count,
                                  r.first_instance, r.instance_count, r.push[5], r.push[6],
                                  std::bit_cast<float>(r.push[8])));
        }
    }
    for (const auto& b : batches_)
        dump_line(std::format("scene draw {}: blend {} kind {} indices {}+{} offset {}", b.index,
                              static_cast<int>(b.draw->blend), b.draw->light[15], b.draw->first_index, b.count,
                              b.draw->vertex_offset));
    dump_line(std::format("reflected draws {}, reflected flames {}, caster draws {}, water draws {}, "
                          "translucent draws {}",
                          reflected_.size(), reflected_flames_.size(), casters_.size(), water_.size(),
                          translucent_.size()));
}

// After the frame is submitted: wait for it, then hand the host the images and the log.
void Renderer::dump_give(const Slot& slot) {
    if (!dump_) return;
    wait(slot.fence);
    for (auto& image : dump_images_) {
        const auto& f = image.footprint;
        const UINT64 bytes = UINT64{f.Footprint.RowPitch} * image.height;
        D3D12_RANGE range{0, static_cast<SIZE_T>(bytes)};
        void* mapped = nullptr;
        if (FAILED(image.buffer->Map(0, &range, &mapped))) {
            dump_lines_.push_back(std::format("image {}: map failed", image.name));
            continue;
        }
        if (dump_->image)
            dump_->image(dump_->context, image.name.c_str(), image.width, image.height,
                         static_cast<const float*>(mapped), f.Footprint.RowPitch / 4);
        D3D12_RANGE none{};
        image.buffer->Unmap(0, &none);
    }
    if (dump_->line)
        for (const auto& line : dump_lines_) dump_->line(dump_->context, line.data(), line.size());
    dump_images_.clear();
    dump_lines_.clear();
    dump_ = nullptr;
}

Status Renderer::submit(const Frame& frame) {
    if (!frame.width || !frame.height) return Status::Skip;
    if (!valid_size(frame.width, frame.height)) fail("invalid frame dimensions");
    dump_ = frame.dump;
    skip_ = frame.skip;
    dump_lines_.clear();
    dump_images_.clear();
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from, Clock::time_point to) {
        return std::chrono::duration<float, std::milli>(to - from).count();
    };
    // Reject bad handles or ranges before opening a command list. A corrected frame can still use pending uploads.
    const auto planning = Clock::now();
    plan_ = post_plan(frame);
    targets(frame.width, frame.height);
    prepare_post(frame);
    const UINT index = swapchain_->GetCurrentBackBufferIndex();
    auto& slot = slots_[index];
    const auto waiting = Clock::now();
    if (!frame_waited_) wait_frame(); // a host that did not call it before building the frame
    retire(slot); // the frame this slot held three frames ago: the GPU's lag behind the CPU
    read_cloud_count(index); // that frame's cloud mask, for whether the mask pays
    give_lamp_read(frame.lamp_read);
    const auto prepared = Clock::now();
    // Each part of the prepare and its GPU waits, for the log when the prepare is slow.
    struct Step {
        const char* name;
        float ms;
    };
    std::array<Step, 16> steps{};
    // The post chain's plan and the window's targets, made before the wait: the prepare's first part.
    steps[0] = {"post plan, targets", ms(planning, waiting)};
    UINT step_count = 1;
    auto step_from = prepared;
    const auto step = [&](const char* name) {
        const auto now = Clock::now();
        if (step_count < steps.size()) steps[step_count++] = {name, ms(step_from, now)};
        step_from = now;
    };
    waits_ = 0;
    waited_ms_ = 0.0f;
    if (timestamps_ && timestamp_readback_ && timed_[index]) {
        // That frame's time on the GPU, its fence passed: its start, its marks, its end.
        const UINT base = kSlotQueries * index, count = mark_counts_[index];
        const D3D12_RANGE read{base * sizeof(UINT64), (base + count + 2) * sizeof(UINT64)};
        void* mapped = nullptr;
        if (SUCCEEDED(timestamp_readback_->Map(0, &read, &mapped))) {
            const auto* ticks = static_cast<const UINT64*>(mapped) + base;
            if (ticks[count + 1] > ticks[0])
                gpu_ms_ = static_cast<float>(static_cast<double>(ticks[count + 1] - ticks[0]) * tick_ms_);
            if (passes_timed_[index]) read_gpu_passes(index, ticks);
            const D3D12_RANGE none{};
            timestamp_readback_->Unmap(0, &none);
        }
    }
    step("GPU times");
    // The characters', the zone's and the objects' casters need the atlas too (a frame whose world casts none).
    const bool actor_shadows =
        actor_supported_ && ((frame.actors && frame.actors->part_count && frame.actors->cascade_count) ||
                             (frame.zone && frame.zone->run_count && frame.zone->cascade_count) ||
                             (frame.objects && frame.objects->part_count && frame.objects->cascade_count));
    // The reflection: the world's reflected draws, or the zone's, the objects' or the characters' alone.
    const bool reflects = frame.effects &&
                          (frame.effects->reflection_count ||
                           (actor_supported_ && frame.zone && frame.zone->run_count && frame.zone->mirror.count) ||
                           (actor_supported_ && frame.objects && frame.objects->part_count &&
                            frame.objects->mirror.count) ||
                           (actor_supported_ && frame.actors && frame.actors->part_count && frame.actors->mirror.count));
    atlas_ = frame.effects && (frame.effects->shadow_count || frame.effects->shadow_keep || actor_shadows);
    if (frame.effects) {
        let_go(*frame.effects, frame.zone);
        modern_targets(*frame.effects, slot, atlas_, reflects);
        warm_up(*frame.effects);
    }
    step("targets");
    const bool module_scene = (frame.zone && frame.zone->run_count) || (frame.actors && frame.actors->part_count) ||
                              (frame.objects && frame.objects->part_count) || (frame.flora && frame.flora->draw_count) ||
                              (frame.particles && frame.particles->stream_count) || (frame.rings && frame.rings->count);
    const UINT samples = scene_samples(plan_.temporal ? 1u : frame.msaa, frame.effects != nullptr, module_scene);
    prepare_sky(frame, slot, samples);
    step("sky");
    prepare(frame); // All internal texture uploads must precede borrowing draw resources.
    step("draws");
    prepare_hud(frame);
    step("HUD");
    prepare_rings(frame, slot, samples);
    step("rings");
    prepare_flora(frame, slot, samples);
    step("flora");
    if (frame.effects) {
        auto* constants = static_cast<float*>(slot.environment.mapped);
        constants[256] = sky_.volume && frame.effects->clouds.extent[2] > 0 ? 1.0f : 0.0f;
        constants[257] = plan_.temporal ? frame.effects->jitter[0] / static_cast<float>(width_) : 0.0f;
        constants[258] = plan_.temporal ? frame.effects->jitter[1] / static_cast<float>(height_) : 0.0f;
        constants[259] = plan_.upscale || plan_.sharpen || !frame.effects->dither
                             ? 0.0f : static_cast<float>(sequence_ % 64 + 1);
        if (plan_.temporal || plan_.smaa) constants[9 * 4 + 1] = 0;
        if (plan_.upscale) {
            constants[7 * 4] = 1.0f / static_cast<float>(width_);
            constants[7 * 4 + 1] = 1.0f / static_cast<float>(height_);
        }
        jitter_x_ = 2.0f * frame.effects->jitter[0] / static_cast<float>(width_);
        jitter_y_ = -2.0f * frame.effects->jitter[1] / static_cast<float>(height_);
    }
    prepare_actors(frame, slot, samples); // after the jitter: the scene's views are jittered as its draws
    step("actors");
    prepare_zone(frame, slot, samples);
    step("zone");
    prepare_objects(frame, slot, samples);
    step("objects");
    prepare_particles(frame, slot, samples);
    step("particles");
    if (!water_.empty() && samples == 1 && !water_copy_.image && !water_copy_failed_) {
        const auto desc = image_desc(width_, height_, kHdr);
        water_copy_.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                     nullptr, true);
        if (water_copy_.image) water_copy_.sample = sample(water_copy_.image.Get(), kHdr, kWaterView);
        else water_copy_failed_ = true; // Retry after resize.
    }
    if (!water_.empty() && (samples > 1 || water_copy_.image))
        static_cast<float*>(slot.environment.mapped)[51 * 4 + 3] = 0.0f; // Native shore pass replaces the post approximation.
    // The shared shader's spatial AA is the fallback for single-sample targets.
    if (frame.effects && samples > 1) static_cast<float*>(slot.environment.mapped)[9 * 4 + 1] = 0.0f;

    ComPtr<ID3D12Resource> readback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes = 0;
    if (frame.capture) {
        const auto desc = slot.color->GetDesc();
        device_->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
        readback = allocate(buffer_desc(bytes), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    check(slot.allocator->Reset(), "reset command allocator");
    auto* cmd = commands_.Get();
    check(cmd->Reset(slot.allocator.Get(), nullptr), "reset command list");
    main_ = cmd;
    mark_counts_[index] = 0;
    pass_timing_ = passes_timed_[index] = frame.gpu_passes != nullptr && timestamps_ && timestamp_readback_;
    if (timestamps_ && timestamp_readback_)
        cmd->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, kSlotQueries * index);
    run_order_.clear();
    recording_slot_ = &slot;
    slot.recordings_used = 0;
    parallel_ = frame.parallel;
    parallel_context_ = frame.parallel_context;
    lanes_ = frame.parallel && frame.parallel_lanes > 1 ? std::min(frame.parallel_lanes, 16u) : 1u;
    dump_frame(frame, samples);
    step("list");
    copy_uploads();
    auto* color = slot.color.Get();
    transition(cmd, color, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    step("uploads");
    const auto recording = Clock::now();
    mark_clock_ = recording; // the first pass's recording starts here (gpu_mark)
    if (auto* out = frame.prepare_steps) {
        out->count = 0;
        for (UINT i = 0; i < step_count && out->count < PrepareSteps::kMax; ++i) {
            const std::size_t size = std::min<std::size_t>(std::strlen(steps[i].name), PrepareSteps::kNameBytes - 1);
            std::memcpy(out->names[out->count], steps[i].name, size);
            out->names[out->count][size] = '\0';
            out->ms[out->count++] = steps[i].ms;
        }
    }
    // A slow prepare (2 ms or more, a busy one's tenth): its parts and its GPU waits, once a second at most, to find
    // what made it so.
    if (const float prepare_ms = ms(prepared, recording) + steps[0].ms;
        prepare_ms >= 2.0f && log_ && recording - slow_prepare_logged_ >= std::chrono::seconds(1)) {
        slow_prepare_logged_ = recording;
        std::string text = std::format("DX12: prepare {:.2f} ms, GPU waits {} ({:.2f} ms):", prepare_ms, waits_,
                                       waited_ms_);
        for (UINT i = 0; i < step_count; ++i)
            if (steps[i].ms >= 0.05f) text += std::format(" {} {:.2f}", steps[i].name, steps[i].ms);
        log_(1, text.data(), text.size());
    }
    draw(frame, slot, samples);
    cmd = main_; // the main list as it goes on after the cuts draw made
    auto state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (readback) {
        transition(cmd, color, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        state = D3D12_RESOURCE_STATE_COPY_SOURCE;
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = color;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = readback.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = footprint;
        cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    transition(cmd, color, state, D3D12_RESOURCE_STATE_PRESENT);
    if (timestamps_ && timestamp_readback_) {
        const UINT base = kSlotQueries * index, count = mark_counts_[index];
        cmd->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, base + count + 1);
        cmd->ResolveQueryData(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, base, count + 2,
                              timestamp_readback_.Get(), base * sizeof(UINT64));
        timed_[index] = true;
    }
    check(cmd->Close(), "close command list");
    const auto executing = Clock::now();
    if (pass_timing_) mark_cpu_[index][mark_counts_[index]] = ms(mark_clock_, executing); // the frame's end
    run_order_.push_back(cmd);
    dump_line(std::format("executed: {} command lists, in the order their numbers above give", run_order_.size()));
    queue_->ExecuteCommandLists(static_cast<UINT>(run_order_.size()), run_order_.data());
    main_ = commands_.Get();
    recording_slot_ = nullptr;
    for (const auto& job : pending_) resources_[job.index].pending = kNone;
    slot.uploads.swap(pending_);
    last_ = index;
    const HRESULT present = swapchain_->Present(
        vsync_ ? 1 : 0, (swap_flags_ & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) ? DXGI_PRESENT_ALLOW_TEARING : 0);
    frame_waited_ = false;
    const auto presented = Clock::now();
    const float interval = last_present_ == Clock::time_point{} ? 0.0f : ms(last_present_, presented);
    last_present_ = presented;
    check(queue_->Signal(fence_.Get(), sequence_ + 1), "signal frame fence");
    slot.fence = ++sequence_;
    // The refreshes each frame shown since the last look stayed on screen (1: every refresh a new frame).
    if (DXGI_FRAME_STATISTICS stats{}; SUCCEEDED(swapchain_->GetFrameStatistics(&stats))) {
        if (last_present_count_ && stats.PresentCount > last_present_count_ && stats.SyncRefreshCount >= last_sync_refresh_)
            refreshes_ = static_cast<float>(stats.SyncRefreshCount - last_sync_refresh_) /
                         static_cast<float>(stats.PresentCount - last_present_count_);
        last_present_count_ = stats.PresentCount;
        last_sync_refresh_ = stats.SyncRefreshCount;
    }
    pass_timing_ = false;
    if (frame.gpu_passes) *frame.gpu_passes = passes_;
    if (frame.timings) {
        frame.timings[kTimingGpu] = gpu_ms_;
        frame.timings[kTimingRefreshes] = refreshes_;
        frame.timings[kTimingInterval] = interval;
        frame.timings[kTimingWait] = ms(waiting, prepared);
        frame.timings[kTimingPrepare] = ms(prepared, recording) + steps[0].ms;
        frame.timings[kTimingRecord] = ms(recording, executing);
        frame.timings[kTimingPresent] = ms(executing, Clock::now());
    }

    // Ordinary presentation stays asynchronous. A capture has to finish the copy into caller-owned memory.
    if (readback) {
        wait(slot.fence);
        D3D12_RANGE range{0, static_cast<SIZE_T>(bytes)};
        void* mapped = nullptr;
        check(readback->Map(0, &range, &mapped), "map screenshot");
        const auto row = static_cast<std::size_t>(frame.width) * 4;
        for (std::size_t y = 0; y < frame.height; ++y)
            std::memcpy(frame.capture + y * row,
                        static_cast<const std::byte*>(mapped) + y * footprint.Footprint.RowPitch, row);
        D3D12_RANGE no_write{};
        readback->Unmap(0, &no_write);
    }
    dump_give(slot);
    check(present, "present");
    if (validation_) {
        if (validation_->GetNumStoredMessagesAllowedByRetrievalFilter()) {
            SIZE_T size = 0;
            check(validation_->GetMessage(0, nullptr, &size), "query validation message");
            std::vector<std::byte> storage(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            check(validation_->GetMessage(0, message, &size), "read validation message");
            fail(message->pDescription);
        }
        validation_->ClearStoredMessages();
    }
    return Status::Ok;
}

void Renderer::memory(Memory& out) const {
    out = {};
    const auto bytes_of = [&](ID3D12Resource* resource) -> UINT64 {
        if (!resource) return 0;
        const auto desc = resource->GetDesc();
        const auto info = device_->GetResourceAllocationInfo(0, 1, &desc);
        return info.SizeInBytes == UINT64_MAX ? 0 : info.SizeInBytes;
    };
    const auto item = [&](const char* name, UINT64 bytes) {
        if (out.item_count == Memory::kMaxItems) return;
        std::snprintf(out.names[out.item_count], Memory::kNameBytes, "%s", name);
        out.bytes[out.item_count++] = bytes;
    };
    UINT64 committed = 0, buffers = 0;
    for (const auto& r : resources_) {
        if (!r.storage.gpu) continue;
        if (r.kind == Kind::Texture) committed += r.place.heap == kNone ? r.place.bytes : 0;
        else if (!r.frame) buffers += r.storage.capacity;
    }
    UINT64 targets = 0;
    for (const Target* t : {&depth_, &mirror_, &mirror_depth_, &scene_, &ms_color_, &ms_depth_, &hud_})
        targets += bytes_of(t->image.Get());
    for (const auto& t : post_.images) targets += bytes_of(t.image.Get());
    UINT64 particles = 0;
    for (const auto& slot : slots_) particles += slot.particle_vertices.capacity;
    const UINT64 reserved = texture_heaps_.reserved(), used = texture_heaps_.used();
    // Named as Vulkan's where the thing is the same (VkContext::memory_report).
    item("sun shadow map", bytes_of(shadow_.image.Get()));
    item("lamp shadow map", bytes_of(lamp_map_.Get()));
    item("opaque colour copy", bytes_of(water_copy_.image.Get()));
    item("opaque depth copy", bytes_of(post_.images[ZoneDepth].image.Get()));
    item("texture heaps on the card", reserved);
    item("in use in them", used);
    item("kept unused", reserved - used);
    item("textures committed on their own", committed);
    item("scene and post targets", targets);
    item("buffers", buffers);
    item("idle buffers kept", staging_.bytes() + geometry_.bytes());
    item("upload pages", pages_.bytes());
    item("particle vertex copies", particles);
    if (!adapter_) return;
    // The driver's figures for this process: the card's own memory and the system memory it reads.
    const DXGI_MEMORY_SEGMENT_GROUP groups[]{DXGI_MEMORY_SEGMENT_GROUP_LOCAL, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL};
    for (const auto group : groups) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (FAILED(adapter_->QueryVideoMemoryInfo(0, group, &info))) return;
        auto& heap = out.heaps[out.heap_count++];
        heap.device_local = group == DXGI_MEMORY_SEGMENT_GROUP_LOCAL ? 1u : 0u;
        heap.usage = info.CurrentUsage;
        heap.budget = info.Budget;
    }
    out.from_driver = 1;
}

void Renderer::wait_frame() {
    // A second before giving up: a lost device or a hidden window can leave it unsignalled; Present then paces.
    if (frame_latency_ && !frame_waited_) frame_latency_.wait(1000);
    frame_waited_ = true;
}

Device* create(const DeviceOptions& options, Error& error) {
    return guarded<Device*>(error, nullptr, [&] {
        auto renderer = std::make_unique<Renderer>(options);
        renderer->api = {
            renderer.get(),
            [](void* self, BufferKind kind, const void* data, std::uint64_t bytes, Error& e) {
                return guarded(e, Buffer{}, [&] { return static_cast<Renderer*>(self)->buffer(kind, data, bytes); });
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* pixels, Error& e) {
                return guarded(e, Texture{}, [&] { return static_cast<Renderer*>(self)->texture(kColor, w, h, &pixels, 1); });
            },
            [](void* self, Buffer b) { static_cast<Renderer*>(self)->release(b.id, false); },
            [](void* self, Texture t) { static_cast<Renderer*>(self)->release(t.id, true); },
            [](void* self, const Frame& frame, Error& e) {
                return guarded(e, Status::Failed, [&] { return static_cast<Renderer*>(self)->submit(frame); });
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* const* levels,
               std::uint32_t count, Error& e) {
                return guarded(e, Texture{}, [&] {
                    return static_cast<Renderer*>(self)->texture(kColor, w, h, levels, count);
                });
            },
            [](void* self, TextureFormat format, std::uint32_t w, std::uint32_t h, const std::uint8_t* const* levels,
               std::uint32_t count, Error& e) {
                return guarded(e, Texture{}, [&] {
                    return static_cast<Renderer*>(self)->texture(texture_format(format), w, h, levels, count);
                });
            },
            [](void* self) {
                try {
                    static_cast<Renderer*>(self)->wait_frame();
                } catch (...) {} // nothing to wait for: submit reports a lost device
            },
            renderer->shades_coarse() ? kShadesCoarse : 0u,
            [](void* self, Memory& memory) {
                try {
                    static_cast<const Renderer*>(self)->memory(memory);
                } catch (...) {
                    memory = {}; // nothing to report: a lost device shows at the next submit
                }
            },
            kAtlasMax,
        };
        return &renderer.release()->api;
    });
}

void destroy(Device* device) {
    if (device) delete static_cast<Renderer*>(device->self);
}

constexpr Backend kBackend{kVersion, HAILSTONE_BUILD_VERSION, "dx12", create, destroy, Surface::Native,
                           kDrawsActors | kDrawsZone | kDrawsObjects | kKeepsShadows | kDrawsParticles | kCachesHud |
                               kDrawsLampShadows | kReadsGroundLayers | kDepthTestsPlates};

} // namespace
} // namespace hailstone::render::d3d12

extern "C" __declspec(dllexport) const hailstone::render::rhi::Backend* hailstone_draws() noexcept {
    return &hailstone::render::d3d12::kBackend;
}
