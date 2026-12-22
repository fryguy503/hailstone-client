#include "render/rhi.h"

#include "platform/d3d12.h"

#include "build_info.inc" // generated: this module's own stamp

#include <cstddef>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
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

    void create(ID3D12Device* device) {
        // b0: the draw transform and light. t0: its texture. b1: frame lighting and matrices.
        // t1..5 are the shadow, mirror, resolved colour, opaque depth and cloud shade.
        D3D12_DESCRIPTOR_RANGE textures[6]{};
        D3D12_ROOT_PARAMETER params[9]{};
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
        D3D12_STATIC_SAMPLER_DESC samplers[2]{};
        for (UINT i = 0; i < 2; ++i) {
            auto& sampler = samplers[i];
            sampler.ShaderRegister = i + 1;
            sampler.Filter = i ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.MaxAnisotropy = 1;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC signature{9, params, 2, samplers,
                                            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize root signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create root signature");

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
                variants(kFire, code(dxbc_fire_ps));
                variants(kSpell, code(dxbc_spell_ps));
            }
        }
    }

    void create_modern(ID3D12Device* device) {
        if (post) return;
        auto desc = descriptor(code(dxbc_shadow_vs));
        desc.InputLayout.NumElements = 1; // position only
        desc.NumRenderTargets = 0;
        desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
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

enum class Kind { Vertices, Indices, Texture };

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

private:
    static constexpr UINT64 kBudget = 32 * 1024 * 1024;
    std::array<Allocation, 64> entries_{};
    std::size_t next_ = 0;
    UINT64 bytes_ = 0;

    void advance() noexcept { next_ = (next_ + 1) % entries_.size(); }
};

struct Resource {
    Allocation storage;
    UINT64 id = 0;
    Kind kind{};
    UINT size = 0; // Buffer bytes or texture descriptor index.
    UINT pending = kNone;
    UINT next = kNone; // Free list or frame retirement list.
    bool mipped = false;
};

struct Upload {
    Allocation staging;
    // Buffers and single-level images (including the UI) need no heap storage for layouts.
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    std::unique_ptr<D3D12_PLACED_SUBRESOURCE_FOOTPRINT[]> chain;
    UINT levels = 1;
    UINT index = 0;
};

struct Slot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> color;
    Allocation environment, skyline;
    Allocation rings; // the target rings' instances (rhi::Rings), Rings::kMax of them
    Allocation flora_lighting, flora_frame, flora_plants; // rhi::Flora's buffers, copied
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

enum class Phase { Scene, Shadow, Water };

enum SkyImage : UINT { Shape, Detail, Weather, CloudsA, CloudsB, Shade, SkyImages };
constexpr UINT kSkyViews = kViewCount + static_cast<UINT>(ImageCount) + 1;
// The flora's views (flora_passes.inc): each slot's lighting and frame buffers, the pictures, the shadow array.
constexpr UINT kFloraViews = kSkyViews + 2 * SkyImages;
constexpr UINT kFloraPictures = kFloraViews + 2 * kFrames;
constexpr UINT kFloraShadow = kFloraPictures + Flora::kMaxTextures;
constexpr UINT kAllViews = kFloraShadow + 1;
struct SkyPass {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> noise, march, atmosphere[3];
    ComPtr<ID3D12Resource> images[SkyImages];
    Srv reads[SkyImages]{}, writes[SkyImages]{}, clear{};
    UINT next = CloudsA, width{}, height{};
    bool generated{}, valid{}, enabled{}, volume{}, skyline{};
};

class Renderer {
public:
    explicit Renderer(const DeviceOptions& options);
    ~Renderer();
    Device api{};
    Buffer buffer(BufferKind kind, const void* data, UINT64 bytes);
    Texture texture(UINT width, UINT height, const std::uint8_t* const* levels, UINT count);
    void release(UINT64 id, bool texture) noexcept;
    Status submit(const Frame& frame);

private:
    ComPtr<ID3D12Resource> allocate(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type,
                                   D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear = nullptr,
                                   bool optional = false);
    Allocation acquire_buffer(UINT64 bytes, D3D12_HEAP_TYPE heap_type);
    ComPtr<ID3D12DescriptorHeap> heap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count);
    D3D12_CPU_DESCRIPTOR_HANDLE attachment(ID3D12DescriptorHeap* table, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT index);
    D3D12_GPU_DESCRIPTOR_HANDLE sample(ID3D12Resource* image, DXGI_FORMAT format, UINT index, UINT levels = 1,
                                      bool multisampled = false);
    Target color_target(UINT width, UINT height, UINT rtv, UINT srv);
    Target depth_target(UINT width, UINT height, UINT dsv, bool sampled, UINT samples = 1);
    void targets(UINT width, UINT height);
    void prepare_post(const Frame& frame);
    Srv lookup(const std::uint8_t* bytes, UINT width, UINT height, UINT components);
    void prepare_sky(const Frame& frame, Slot& slot, UINT samples);
    void sky_image(UINT image, UINT width, UINT height, UINT depth, DXGI_FORMAT format);
    void compute_clouds(const Effects& effects);
    void draw_sky(const Slot& slot, const Effects& effects, UINT samples);
    SkyPass sky_;
    Srv null_ao_{};
    void finish_scene(const Frame& frame, const Slot& slot, UINT samples, Srv depth);
    UINT scene_samples(UINT request, bool modern);
    void modern_targets(const Effects& effects, Slot& slot);
    void wait(UINT64 value);
    void recycle(UINT index) noexcept;
    void retire(Slot& slot);
    UINT64 upload(Kind kind, const D3D12_RESOURCE_DESC& desc, Upload job);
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
    FloraPipelines flora_pipelines_;
    const Flora* flora_ = nullptr; // this frame's, until drawn
    bool flora_drawn_ = false;
    std::array<UINT64, Flora::kMaxTextures> flora_pictures_{}; // the textures the picture views were made for
    UINT flora_picture_count_ = UINT32_MAX;
    ID3D12Resource* flora_shadow_ = nullptr; // the shadow view's image (none: a null view)
    bool flora_shadow_made_ = false;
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
    ComPtr<ID3D12InfoQueue> validation_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<IDXGISwapChain3> swapchain_;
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
    ComPtr<ID3D12GraphicsCommandList> commands_;
    Pipelines pipelines_;
    PostPipelines filters_;
    PostTargets post_;
    PostPlan plan_{};
    float jitter_x_ = 0, jitter_y_ = 0;
    UINT output_width_ = 0, output_height_ = 0;
    bool temporal_ = false;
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
    std::vector<Batch> batches_, casters_, reflected_, overlays_;
    std::vector<Batch> water_, translucent_;
};

#include "post_passes.inc"
#include "ring_passes.inc"
#include "flora_passes.inc"
#include "sky_passes.inc"

Renderer::Renderer(const DeviceOptions& options) : vsync_(options.vsync != 0) {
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
    for (auto& slot : slots_)
        check(device_->CreateCommandAllocator(queue.Type, IID_PPV_ARGS(&slot.allocator)), "create command allocator");
    check(device_->CreateCommandList(0, queue.Type, slots_[0].allocator.Get(), nullptr, IID_PPV_ARGS(&commands_)),
          "create command list");
    check(commands_->Close(), "finish initial command list");
    pipelines_.create(device_.Get());

    ComPtr<IDXGIFactory5> factory5;
    BOOL tearing = FALSE;
    if (!vsync_ && SUCCEEDED(factory.As(&factory5)) &&
        SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) &&
        tearing)
        swap_flags_ = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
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
    check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "set SDL fullscreen ownership");
    rtv_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 3 + ImageCount);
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
    if (hr == E_OUTOFMEMORY && (!staging_.empty() || !geometry_.empty())) {
        staging_ = {};
        geometry_ = {};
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

void Renderer::wait(UINT64 value) {
    auto completed = fence_->GetCompletedValue();
    if (completed < value) {
        check(fence_->SetEventOnCompletion(value, nullptr), "wait for frame");
        completed = fence_->GetCompletedValue();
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

Target Renderer::depth_target(UINT width, UINT height, UINT dsv, bool sampled, UINT samples) {
    Target target;
    auto desc = image_desc(width, height, sampled ? DXGI_FORMAT_R32_TYPELESS : kDepth);
    desc.SampleDesc.Count = samples;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (!sampled) desc.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = kDepth;
    clear.DepthStencil.Depth = 1.0f;
    const auto initial = dsv == 2 ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_DEPTH_WRITE;
    target.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, initial, &clear);
    if (!target.image) return {};
    target.attachment = attachment(dsv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, dsv);
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = kDepth;
    view.ViewDimension = samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
    device_->CreateDepthStencilView(target.image.Get(), &view, target.attachment);
    if (sampled) {
        const UINT index = samples > 1 ? kMsDepthView : dsv == 0 ? kDepthView : kShadowView;
        target.sample = sample(target.image.Get(), DXGI_FORMAT_R32_FLOAT, index, 1, samples > 1);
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

UINT Renderer::scene_samples(UINT request, bool modern) {
    // A login screen or a frame containing only ImGui needs no multisample targets.
    if (batches_.empty() && water_.empty()) return 1;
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

void Renderer::modern_targets(const Effects& effects, Slot& slot) {
    pipelines_.create_modern(device_.Get());
    // A slot's upload memory is safe to rewrite after retire(). The targets are single-copy:
    // one direct queue owns them, ordered by the write/read barriers in each command list.
    static_assert(sizeof(effects.data) == 64 * 4 * sizeof(float));
    if (!slot.environment.gpu)
        slot.environment = acquire_buffer(sizeof(effects.data) + 16, D3D12_HEAP_TYPE_UPLOAD);
    std::memcpy(slot.environment.mapped, effects.data, sizeof(effects.data));
    if (!scene_.image) scene_ = color_target(width_, height_, kFrames, kSceneView);
    if (effects.reflection_count && !mirror_.image) {
        const auto w = std::max(1u, width_ / 2);
        const auto h = std::max(1u, height_ / 2);
        mirror_depth_ = depth_target(w, h, 1, false);
        mirror_ = color_target(w, h, kFrames + 1, kMirrorView);
    }
    if (effects.shadow_count && shadow_size_ != effects.shadow_size) {
        if (shadow_.image) {
            // A resolution change replaces both the resource and its shader-visible descriptor.
            wait(sequence_);
            shadow_ = {};
            shadow_size_ = 0;
        }
        shadow_ = depth_target(effects.shadow_size, effects.shadow_size, 2, true);
        shadow_size_ = effects.shadow_size;
    }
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
        resource.storage.gpu = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        sample(resource.storage.gpu.Get(), desc.Format, resource.size, desc.MipLevels);
    } else {
        resource.storage = acquire_buffer(desc.Width, D3D12_HEAP_TYPE_DEFAULT);
    }
    static std::atomic<UINT64> next{1};
    const UINT64 generation = next.fetch_add(1, std::memory_order_relaxed);
    if (generation > UINT32_MAX || resources_.size() >= kNone) fail("resource handle limit exceeded");
    if (free_ == kNone) {
        resources_.emplace_back();
        free_ = static_cast<UINT>(resources_.size() - 1);
    }
    job.index = free_;
    resource.pending = static_cast<UINT>(pending_.size());
    resource.id = (generation << 32) | free_;
    pending_.push_back(std::move(job));
    if (image) free_views_.pop_back();
    auto& target = resources_[free_];
    free_ = target.next;
    target = std::move(resource);
    return target.id;
}

Buffer Renderer::buffer(BufferKind kind, const void* data, UINT64 bytes) {
    if (kind != BufferKind::Index && kind != BufferKind::Vertex) fail("invalid buffer kind");
    const bool vertex = kind == BufferKind::Vertex;
    if (!data || !bytes || bytes > UINT32_MAX || bytes % (vertex ? sizeof(Vertex) : sizeof(UINT)))
        fail("invalid buffer data");
    Upload job{};
    job.staging = acquire_buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
    std::memcpy(job.staging.mapped, data, static_cast<std::size_t>(bytes));
    return {upload(vertex ? Kind::Vertices : Kind::Indices, buffer_desc(bytes), std::move(job))};
}

Texture Renderer::texture(UINT width, UINT height, const std::uint8_t* const* levels, UINT count) {
    if (!valid_size(width, height) || !levels || !count ||
        count > static_cast<UINT>(std::bit_width(std::max(width, height)))) fail("invalid RGBA mip chain");
    for (UINT i = 0; i < count; ++i)
        if (!levels[i]) fail("missing RGBA mip data");
    if (free_views_.empty()) fail("texture descriptor capacity exceeded");
    auto desc = image_desc(width, height, kColor);
    desc.MipLevels = static_cast<UINT16>(count);
    Upload job{};
    job.levels = count;
    if (count > 1) job.chain = std::make_unique<D3D12_PLACED_SUBRESOURCE_FOOTPRINT[]>(count);
    auto* layouts = job.chain ? job.chain.get() : &job.footprint;
    UINT64 bytes = 0;
    device_->GetCopyableFootprints(&desc, 0, count, 0, layouts, nullptr, nullptr, &bytes);
    if (!bytes || bytes == UINT64_MAX) fail("invalid texture copy layout");
    job.staging = acquire_buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
    for (UINT i = 0; i < count; ++i) {
        const auto& layout = layouts[i];
        const auto& level = layout.Footprint;
        const auto row = std::size_t{level.Width} * 4;
        auto* dst = static_cast<std::byte*>(job.staging.mapped) + layout.Offset;
        for (std::size_t y = 0; y < level.Height; ++y)
            std::memcpy(dst + y * level.RowPitch, levels[i] + y * row, row);
    }
    return {upload(Kind::Texture, desc, std::move(job))};
}

void Renderer::recycle(UINT index) noexcept {
    auto& resource = resources_[index];
    if (resource.kind == Kind::Texture) free_views_.push_back(resource.size);
    else geometry_.put(std::move(resource.storage));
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
        staging_.put(std::move(pending_[pos].staging));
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
    for (auto& job : slot.uploads) staging_.put(std::move(job.staging));
    slot.uploads.clear();
    while (slot.retired != kNone) {
        const auto index = slot.retired;
        slot.retired = resources_[index].next;
        recycle(index);
    }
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
                commands_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            }
            state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        } else {
            // Buffers decay to COMMON after ExecuteCommandLists completes, even after an
            // explicit transition. The first copy promotes both new and recycled buffers.
            commands_->CopyBufferRegion(gpu, 0, job.staging.gpu.Get(), 0, resource.size);
            state = resource.kind == Kind::Vertices ? D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
                                                    : D3D12_RESOURCE_STATE_INDEX_BUFFER;
        }
        transition(commands_.Get(), gpu, D3D12_RESOURCE_STATE_COPY_DEST, state);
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
        (effects && ((shadows && !effects->shadow_size) || effects->shadow_size > 4096)))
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
                destination = &reflected_;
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
            if (destination != &reflected_ && destination != &casters_ &&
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
    auto* cmd = commands_.Get();
    ID3D12DescriptorHeap* heaps[] = {views_.Get(), samplers_.Get()};
    cmd->SetDescriptorHeaps(2, heaps);
    if (sky_.volume) compute_clouds(*frame.effects);
    cmd->SetGraphicsRootSignature(pipelines_.root.Get());
    cmd->SetGraphicsRootDescriptorTable(8, sky_.volume ? sky_.reads[Shade] : null_color_);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const auto viewport = [cmd](UINT w, UINT h) {
        const D3D12_VIEWPORT view{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        cmd->RSSetViewports(1, &view);
    };
    const auto begin_color = [cmd](D3D12_CPU_DESCRIPTOR_HANDLE color, const Target& depth, const float* clear) {
        cmd->OMSetRenderTargets(1, &color, FALSE, &depth.attachment);
        cmd->ClearRenderTargetView(color, clear, 0, nullptr);
        cmd->ClearDepthStencilView(depth.attachment, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    };
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto render = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr auto depth_write = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    const auto& depth = samples > 1 ? ms_depth_ : depth_;
    const auto resolve = [&](ID3D12Resource* result, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        auto* source = ms_color_.image.Get();
        cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        transition(cmd, source, render, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        transition(cmd, result, before, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        cmd->ResolveSubresource(result, 0, source, 0, ms_format_);
        transition(cmd, result, D3D12_RESOURCE_STATE_RESOLVE_DEST, after);
        transition(cmd, source, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, render);
    };
    const auto overlay = [&] {
        if (overlays_.empty()) return;
        viewport(frame.width, frame.height);
        cmd->OMSetRenderTargets(1, &slot.view, FALSE, nullptr);
        draw_batches(overlays_, pipelines_.classic.at(1));
    };
    if (!frame.effects) {
        viewport(width_, height_);
        begin_color(samples > 1 ? ms_color_.attachment : slot.view, depth, frame.clear);
        scene_bind_ = {samples > 1 ? ms_color_.attachment : slot.view, &depth, samples, false, 0, {}, {}, {}, &slot};
        scene_bind_.shade = sky_.volume ? sky_.reads[Shade] : null_color_;
        draw_batches(batches_, pipelines_.classic.at(samples));
        if (samples > 1) resolve(slot.color.Get(), render, render);
        overlay();
        return;
    }

    const auto& effects = *frame.effects;
    cmd->SetGraphicsRootConstantBufferView(2, slot.environment.gpu->GetGPUVirtualAddress());
    if (effects.shadow_count) {
        transition(cmd, shadow_.image.Get(), sampled, depth_write);
        viewport(shadow_size_, shadow_size_);
        cmd->OMSetRenderTargets(0, nullptr, FALSE, &shadow_.attachment);
        cmd->ClearDepthStencilView(shadow_.attachment, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        draw_batches(casters_, pipelines_.shadow, Phase::Shadow);
        transition(cmd, shadow_.image.Get(), depth_write, sampled);
    }
    cmd->SetGraphicsRootDescriptorTable(3, effects.shadow_count ? shadow_.sample : null_depth_);
    // The mirror uses the same surface shader as the scene. Never bind its colour output
    // as an input, including for a material that happens not to sample it.
    cmd->SetGraphicsRootDescriptorTable(4, null_color_);
    const auto* c = frame.clear;
    const float linear[4]{c[0] * c[0], c[1] * c[1], c[2] * c[2], c[3]};
    if (effects.reflection_count) {
        transition(cmd, mirror_.image.Get(), sampled, render);
        viewport(std::max(1u, width_ / 2), std::max(1u, height_ / 2));
        begin_color(mirror_.attachment, mirror_depth_, linear);
        draw_batches(reflected_, pipelines_.surface.at(1));
        transition(cmd, mirror_.image.Get(), render, sampled);
        cmd->SetGraphicsRootDescriptorTable(4, mirror_.sample);
    }

    if (samples == 1) transition(cmd, scene_.image.Get(), sampled, render);
    viewport(width_, height_);
    begin_color(samples > 1 ? ms_color_.attachment : scene_.attachment, depth, linear);
    if (sky_.enabled) draw_sky(slot, effects, samples);
    scene_bind_ = {samples > 1 ? ms_color_.attachment : scene_.attachment, &depth, samples, true,
                   slot.environment.gpu->GetGPUVirtualAddress(), effects.shadow_count ? shadow_.sample : null_depth_,
                   effects.reflection_count ? mirror_.sample : null_color_,
                   sky_.volume ? sky_.reads[Shade] : null_color_, &slot};
    draw_batches(batches_, pipelines_.surface.at(samples));
    if (!water_.empty()) {
        const auto& modes = pipelines_.surface.at(samples);
        if (samples > 1 || water_copy_.image) {
            // The MSAA target remains live through transparency, so its normal
            // resolve destination can also hold the opaque snapshot. At 1x
            // the HDR target itself is live and needs a separate copy.
            if (samples > 1) {
                resolve(scene_.image.Get(), sampled, sampled);
            } else {
                cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
                transition(cmd, scene_.image.Get(), render, D3D12_RESOURCE_STATE_COPY_SOURCE);
                transition(cmd, water_copy_.image.Get(), sampled, D3D12_RESOURCE_STATE_COPY_DEST);
                cmd->CopyResource(water_copy_.image.Get(), scene_.image.Get());
                transition(cmd, water_copy_.image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, sampled);
                transition(cmd, scene_.image.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, render);
            }
            const auto depth_read = sampled | D3D12_RESOURCE_STATE_DEPTH_READ;
            transition(cmd, depth.image.Get(), depth_write, depth_read);
            const auto color = samples > 1 ? ms_color_.attachment : scene_.attachment;
            cmd->OMSetRenderTargets(1, &color, FALSE, &depth.read_only);
            cmd->SetGraphicsRootDescriptorTable(5, samples > 1 ? scene_.sample : water_copy_.sample);
            cmd->SetGraphicsRootDescriptorTable(7, depth.sample);
            draw_batches(water_, modes, Phase::Water);
            cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
            transition(cmd, depth.image.Get(), depth_read, depth_write);
            if (!translucent_.empty()) cmd->OMSetRenderTargets(1, &color, FALSE, &depth.attachment);
        } else {
            draw_batches(water_, modes);
        }
        draw_batches(translucent_, modes);
    }
    if (samples > 1) resolve(scene_.image.Get(), sampled, sampled);
    else transition(cmd, scene_.image.Get(), render, sampled);

    cmd->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    transition(cmd, depth.image.Get(), depth_write, sampled);
    finish_scene(frame, slot, samples, depth.sample);
    transition(cmd, depth.image.Get(), sampled, depth_write);
    overlay();
}

void Renderer::draw_batches(const std::vector<Batch>& batches, const Modes& modes, Phase phase) {
    auto* cmd = commands_.Get();
    const bool shadow = phase == Phase::Shadow;
    const Batch* previous = nullptr;
    const Batch* material = nullptr;
    ID3D12PipelineState* bound = nullptr;
    const bool scene = &batches == &batches_ && phase == Phase::Scene;
    for (const auto& batch : batches) {
        const auto& item = *batch.draw;
        if (scene && hooks_due(batch.index) && scene_hooks(batch.index)) {
            previous = material = nullptr; // the hook bound its own state
            bound = nullptr;
        }
        if (sky_.enabled && &batches == &batches_ &&
            (item.light[15] == 7.0f || (sky_.skyline && item.light[15] == 13.0f))) continue;
        auto* pipeline = modes[phase == Phase::Water ? kWater : static_cast<UINT>(item.blend)].Get();
        if (phase == Phase::Scene && modes[kFire] && item.blend == Blend::Additive) {
            if (item.light[15] == 11.0f) pipeline = modes[kFire].Get();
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
        if (!previous || std::memcmp(previous->draw->transform, item.transform, sizeof(item.transform))) {
            // Only the visible scene is jittered. Leave the atlas, planar
            // projection and full-resolution UI in their own pixel grids.
            if (plan_.temporal && !shadow && &batches != &reflected_ && &batches != &overlays_) {
                float moved[16];
                std::copy_n(item.transform, 16, moved);
                for (int i = 0; i < 16; i += 4) {
                    moved[i] += jitter_x_ * moved[i + 3];
                    moved[i + 1] += jitter_y_ * moved[i + 3];
                }
                cmd->SetGraphicsRoot32BitConstants(0, 16, moved, 0);
            } else cmd->SetGraphicsRoot32BitConstants(0, 16, item.transform, 0);
        }
        if (!shadow && (!previous || std::memcmp(previous->draw->light, item.light, sizeof(item.light))))
            cmd->SetGraphicsRoot32BitConstants(0, 16, item.light, 16);
        cmd->DrawIndexedInstanced(batch.count, 1, item.first_index, item.vertex_offset, 0);
        previous = &batch;
    }
    // A hook past the last scene draw (no characters, or nothing blended after them) runs before water and the UI.
    if (scene && hooks_due(UINT32_MAX)) scene_hooks(UINT32_MAX);
}

Status Renderer::submit(const Frame& frame) {
    if (!frame.width || !frame.height) return Status::Skip;
    if (!valid_size(frame.width, frame.height)) fail("invalid frame dimensions");
    // Reject bad handles or ranges before opening a command list. A corrected frame can still use pending uploads.
    plan_ = post_plan(frame);
    targets(frame.width, frame.height);
    prepare_post(frame);
    const UINT index = swapchain_->GetCurrentBackBufferIndex();
    auto& slot = slots_[index];
    retire(slot);
    if (frame.effects) modern_targets(*frame.effects, slot);
    const UINT samples = scene_samples(plan_.temporal ? 1u : frame.msaa, frame.effects != nullptr);
    prepare_sky(frame, slot, samples);
    prepare(frame); // All internal texture uploads must precede borrowing draw resources.
    prepare_rings(frame, slot, samples);
    prepare_flora(frame, slot, samples);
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
    copy_uploads();
    auto* color = slot.color.Get();
    transition(cmd, color, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    draw(frame, slot, samples);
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
    check(cmd->Close(), "close command list");
    ID3D12CommandList* lists[] = {cmd};
    queue_->ExecuteCommandLists(1, lists);
    for (const auto& job : pending_) resources_[job.index].pending = kNone;
    slot.uploads.swap(pending_);
    last_ = index;
    const HRESULT present = swapchain_->Present(vsync_ ? 1 : 0, swap_flags_ ? DXGI_PRESENT_ALLOW_TEARING : 0);
    check(queue_->Signal(fence_.Get(), sequence_ + 1), "signal frame fence");
    slot.fence = ++sequence_;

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

Device* create(const DeviceOptions& options, Error& error) {
    return guarded<Device*>(error, nullptr, [&] {
        auto renderer = std::make_unique<Renderer>(options);
        renderer->api = {
            renderer.get(),
            [](void* self, BufferKind kind, const void* data, std::uint64_t bytes, Error& e) {
                return guarded(e, Buffer{}, [&] { return static_cast<Renderer*>(self)->buffer(kind, data, bytes); });
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* pixels, Error& e) {
                return guarded(e, Texture{}, [&] { return static_cast<Renderer*>(self)->texture(w, h, &pixels, 1); });
            },
            [](void* self, Buffer b) { static_cast<Renderer*>(self)->release(b.id, false); },
            [](void* self, Texture t) { static_cast<Renderer*>(self)->release(t.id, true); },
            [](void* self, const Frame& frame, Error& e) {
                return guarded(e, Status::Failed, [&] { return static_cast<Renderer*>(self)->submit(frame); });
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* const* levels,
               std::uint32_t count, Error& e) {
                return guarded(e, Texture{}, [&] { return static_cast<Renderer*>(self)->texture(w, h, levels, count); });
            },
        };
        return &renderer.release()->api;
    });
}

void destroy(Device* device) {
    if (device) delete static_cast<Renderer*>(device->self);
}

constexpr Backend kBackend{kVersion, HAILSTONE_BUILD_VERSION, "dx12", create, destroy, Surface::Native};

} // namespace
} // namespace hailstone::render::d3d12

extern "C" __declspec(dllexport) const hailstone::render::rhi::Backend* hailstone_draws() noexcept {
    return &hailstone::render::d3d12::kBackend;
}
