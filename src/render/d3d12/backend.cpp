#include "render/rhi.h"
#include "render/d3d12/shaders.h"

#include "platform/d3d12.h"

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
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
constexpr UINT kTextures = 65536;
constexpr UINT kNone = UINT32_MAX;
// The last five SRVs are private to the renderer. The two null views are never overwritten.
enum : UINT { kShadowView = kTextures, kMirrorView, kSceneView, kDepthView, kNullDepth, kNullColor, kViewCount };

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

ComPtr<ID3DBlob> compile(std::string_view source, const char* entry, const char* target,
                        UINT optimization = D3DCOMPILE_OPTIMIZATION_LEVEL3) {
    ComPtr<ID3DBlob> code, diagnostics;
    const HRESULT hr = D3DCompile(source.data(), source.size(), "hailstone", nullptr, nullptr, entry, target,
                                  D3DCOMPILE_ENABLE_STRICTNESS | optimization, 0, &code, &diagnostics);
    if (FAILED(hr)) fail(diagnostics ? static_cast<const char*>(diagnostics->GetBufferPointer()) : entry, hr);
    return code;
}

using Modes = std::array<ComPtr<ID3D12PipelineState>, static_cast<UINT>(Blend::Overlay) + 1>;

struct Pipelines {
    ComPtr<ID3D12RootSignature> root;
    Modes classic, surface, shadow;
    ComPtr<ID3D12PipelineState> post, fire, spell;

    void create(ID3D12Device* device) {
        // b0: the draw transform and light. t0: its texture. b1: frame lighting and matrices.
        // Separate t1..3 tables let each pass bind only the completed targets that it reads.
        D3D12_DESCRIPTOR_RANGE textures[4]{};
        D3D12_ROOT_PARAMETER params[6]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 32};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[2].Descriptor = {1, 0};
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        for (UINT i = 0; i < 4; ++i) {
            textures[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i, 0, 0};
            auto& param = params[i == 0 ? 1 : i + 2];
            param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            param.DescriptorTable = {1, &textures[i]};
            param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_STATIC_SAMPLER_DESC samplers[3]{};
        for (UINT i = 0; i < 3; ++i) {
            auto& sampler = samplers[i];
            sampler.ShaderRegister = i;
            sampler.Filter = i == 0 ? D3D12_FILTER_MIN_MAG_MIP_LINEAR :
                             i == 1 ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sampler.MaxLOD = i == 0 ? D3D12_FLOAT32_MAX : 0.0f;
            sampler.AddressU = sampler.AddressV = sampler.AddressW =
                i ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
            sampler.MaxAnisotropy = 1;
            sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC signature{6, params, 3, samplers,
                                            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize root signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create root signature");

        create_modes(device, kClassicShader, classic, false);
    }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC descriptor(ID3DBlob* vs) const {
        static constexpr D3D12_INPUT_ELEMENT_DESC input[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, x), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, u), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(Vertex, r), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, nx), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root.Get();
        desc.InputLayout = {input, 4};
        desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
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

    void create_modes(ID3D12Device* device, std::string_view source, Modes& modes, bool modern) {
        const auto vs = compile(source, modern ? "surfaceVertex" : "vertex", "vs_5_0");
        const auto ps = compile(source, modern ? "surfacePixel" : "pixel", "ps_5_0");
        const auto cut = compile(source, modern ? "surfaceCutout" : "cutout", "ps_5_0");
        auto desc = descriptor(vs.Get());
        desc.RTVFormats[0] = modern ? kHdr : kColor;
        auto& color = desc.BlendState.RenderTarget[0];
        for (UINT i = 0; i < modes.size(); ++i) {
            const auto mode = static_cast<Blend>(i);
            if (modern && mode == Blend::Overlay) continue;
            const bool opaque = mode == Blend::Opaque || mode == Blend::Cutout;
            auto* shader = mode == Blend::Cutout ? cut.Get() : ps.Get();
            desc.PS = {shader->GetBufferPointer(), shader->GetBufferSize()};
            color.BlendEnable = !opaque;
            color.DestBlend = mode == Blend::Additive ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
            desc.DepthStencilState.DepthEnable = mode != Blend::Overlay;
            desc.DepthStencilState.DepthWriteMask = opaque ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
            check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&modes[i])), "create pipeline");
            if (modern && mode == Blend::Additive) {
                // Compile the noise fields once each, outside the opaque and cutout shaders.
                // FXC's full optimisation pass spends seconds expanding their nested octaves.
                const auto effect = [&](const char* entry, ComPtr<ID3D12PipelineState>& output) {
                    constexpr UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL1 | D3DCOMPILE_PREFER_FLOW_CONTROL;
                    const auto code = compile(source, entry, "ps_5_0", flags);
                    desc.PS = {code->GetBufferPointer(), code->GetBufferSize()};
                    check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&output)), entry);
                };
                effect("firePixel", fire);
                effect("spellPixel", spell);
            }
        }
    }

    void create_modern(ID3D12Device* device) {
        if (post) return;
        const auto vs = compile(kClassicShader, "vertex", "vs_5_0");
        const auto cut = compile(kClassicShader, "shadowCutout", "ps_5_0");
        auto desc = descriptor(vs.Get());
        desc.NumRenderTargets = 0;
        desc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow[static_cast<UINT>(Blend::Opaque)])),
              "create opaque shadow pipeline");
        desc.PS = {cut->GetBufferPointer(), cut->GetBufferSize()};
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow[static_cast<UINT>(Blend::Cutout)])),
              "create masked shadow pipeline");

        const std::string source = std::string(kClassicShader) + kModernShader;
        create_modes(device, source, surface, true);
        const auto fullscreen = compile(source, "screenVertex", "vs_5_0");
        const auto finish = compile(source, "screenPixel", "ps_5_0");
        desc = descriptor(fullscreen.Get());
        desc.InputLayout = {};
        desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        desc.PS = {finish->GetBufferPointer(), finish->GetBufferSize()};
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
    Allocation environment;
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
};

struct Target {
    ComPtr<ID3D12Resource> image;
    D3D12_CPU_DESCRIPTOR_HANDLE attachment{};
    D3D12_GPU_DESCRIPTOR_HANDLE sample{};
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
                                   D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear = nullptr);
    Allocation acquire_buffer(UINT64 bytes, D3D12_HEAP_TYPE heap_type);
    ComPtr<ID3D12DescriptorHeap> heap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count);
    D3D12_CPU_DESCRIPTOR_HANDLE attachment(ID3D12DescriptorHeap* table, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT index);
    D3D12_GPU_DESCRIPTOR_HANDLE sample(ID3D12Resource* image, DXGI_FORMAT format, UINT index, UINT levels = 1);
    Target color_target(UINT width, UINT height, UINT rtv, UINT srv);
    Target depth_target(UINT width, UINT height, UINT dsv, bool sampled);
    void targets(UINT width, UINT height);
    void modern_targets(const Effects& effects, Slot& slot);
    void wait(UINT64 value);
    void recycle(UINT index) noexcept;
    void retire(Slot& slot);
    UINT64 upload(Kind kind, const D3D12_RESOURCE_DESC& desc, Upload job);
    void copy_uploads();
    void prepare(const Frame& frame);
    void draw(const Frame& frame, const Slot& slot);
    void draw_batches(const std::vector<Batch>& batches, const Modes& modes);

    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<IDXGISwapChain3> swapchain_;
    ComPtr<ID3D12DescriptorHeap> rtv_, dsv_, views_;
    Target depth_, shadow_, mirror_, mirror_depth_, scene_;
    D3D12_GPU_DESCRIPTOR_HANDLE null_depth_{}, null_color_{};
    UINT shadow_size_ = 0;
    ComPtr<ID3D12GraphicsCommandList> commands_;
    Pipelines pipelines_;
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
};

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
    rtv_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrames + 2);
    dsv_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 3);
    views_ = heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kViewCount);
    stride_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    null_depth_ = sample(nullptr, DXGI_FORMAT_R32_FLOAT, kNullDepth);
    null_color_ = sample(nullptr, kHdr, kNullColor);
    free_views_.reserve(kTextures);
    for (UINT i = kTextures; i; --i) free_views_.push_back(i - 1);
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
    if (type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> result;
    check(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&result)), "create descriptor heap");
    return result;
}

ComPtr<ID3D12Resource> Renderer::allocate(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type,
                                        D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear) {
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
    if (fence_->GetCompletedValue() < value)
        check(fence_->SetEventOnCompletion(value, nullptr), "wait for frame");
    if (fence_->GetCompletedValue() == UINT64_MAX)
        fail("device removed while waiting for frame", DXGI_ERROR_DEVICE_REMOVED);
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::attachment(ID3D12DescriptorHeap* table, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                                 UINT index) {
    auto handle = table->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * device_->GetDescriptorHandleIncrementSize(type);
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE Renderer::sample(ID3D12Resource* image, DXGI_FORMAT format, UINT index, UINT levels) {
    auto cpu = views_->GetCPUDescriptorHandleForHeapStart();
    auto gpu = views_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += static_cast<SIZE_T>(index) * stride_;
    gpu.ptr += static_cast<UINT64>(index) * stride_;
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = levels;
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

Target Renderer::depth_target(UINT width, UINT height, UINT dsv, bool sampled) {
    Target target;
    auto desc = image_desc(width, height, sampled ? DXGI_FORMAT_R32_TYPELESS : kDepth);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (!sampled) desc.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = kDepth;
    clear.DepthStencil.Depth = 1.0f;
    const auto initial = sampled && dsv != 0 ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_DEPTH_WRITE;
    target.image = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, initial, &clear);
    target.attachment = attachment(dsv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, dsv);
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = kDepth;
    view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device_->CreateDepthStencilView(target.image.Get(), &view, target.attachment);
    if (sampled) target.sample = sample(target.image.Get(), DXGI_FORMAT_R32_FLOAT, dsv == 0 ? kDepthView : kShadowView);
    return target;
}

void Renderer::targets(UINT width, UINT height) {
    if (width_ == width && height_ == height) return;
    if (width_) {
        // DXGI requires every reference to the previous buffers to be gone before resizing.
        wait(sequence_);
        for (auto& slot : slots_) {
            retire(slot);
            slot.color.Reset();
        }
        depth_ = {};
        mirror_ = {};
        mirror_depth_ = {};
        scene_ = {};
        check(swapchain_->ResizeBuffers(kFrames, width, height, kColor, swap_flags_), "resize swap chain");
    }
    for (UINT i = 0; i < kFrames; ++i) {
        auto& slot = slots_[i];
        check(swapchain_->GetBuffer(i, IID_PPV_ARGS(&slot.color)), "get swap chain image");
        slot.view = attachment(rtv_.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, i);
        device_->CreateRenderTargetView(slot.color.Get(), nullptr, slot.view);
    }
    depth_ = depth_target(width, height, 0, true);
    width_ = width;
    height_ = height;
}

void Renderer::modern_targets(const Effects& effects, Slot& slot) {
    pipelines_.create_modern(device_.Get());
    // A slot's upload memory is safe to rewrite after retire(). The targets are single-copy:
    // one direct queue owns them, ordered by the write/read barriers in each command list.
    static_assert(sizeof(effects.data) == 64 * 4 * sizeof(float));
    if (!slot.environment.gpu)
        slot.environment = acquire_buffer(sizeof(effects.data), D3D12_HEAP_TYPE_UPLOAD);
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
    batches_.clear();
    casters_.clear();
    reflected_.clear();
    overlays_.clear();
    bool overlay = false;
    for (UINT i = 0; i < frame.count; ++i) {
        const auto& draw = frame.draws[i];
        const auto& vb = resolve(draw.vertices.id, Kind::Vertices);
        const auto& ib = resolve(draw.indices.id, Kind::Indices);
        const auto& texture = resolve(draw.texture.id, Kind::Texture);
        if (static_cast<UINT>(draw.blend) >= pipelines_.classic.size()) fail("invalid blend mode");
        if (UINT64{draw.first_index} + draw.index_count > ib.size / sizeof(UINT)) fail("invalid index range");
        auto* destination = &batches_;
        UINT width = frame.width, height = frame.height;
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
            } else if (overlay) {
                destination = &overlays_;
            }
        }
        if (!draw.index_count) continue;
        D3D12_RECT rect{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        if (draw.width && draw.height) {
            if (draw.x >= width || draw.y >= height) continue;
            rect.left = static_cast<LONG>(draw.x);
            rect.top = static_cast<LONG>(draw.y);
            rect.right = static_cast<LONG>(draw.x + std::min(draw.width, width - draw.x));
            rect.bottom = static_cast<LONG>(draw.y + std::min(draw.height, height - draw.y));
        }
        auto srv = views_->GetGPUDescriptorHandleForHeapStart();
        srv.ptr += static_cast<UINT64>(texture.size) * stride_;
        destination->push_back({&draw, &vb, &ib, srv, rect});
    }
}

void Renderer::draw(const Frame& frame, const Slot& slot) {
    auto* cmd = commands_.Get();
    ID3D12DescriptorHeap* heaps[] = {views_.Get()};
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetGraphicsRootSignature(pipelines_.root.Get());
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
    if (!frame.effects) {
        viewport(width_, height_);
        begin_color(slot.view, depth_, frame.clear);
        draw_batches(batches_, pipelines_.classic);
        return;
    }

    const auto& effects = *frame.effects;
    cmd->SetGraphicsRootConstantBufferView(2, slot.environment.gpu->GetGPUVirtualAddress());
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto render = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr auto depth_write = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    if (effects.shadow_count) {
        transition(cmd, shadow_.image.Get(), sampled, depth_write);
        viewport(shadow_size_, shadow_size_);
        cmd->OMSetRenderTargets(0, nullptr, FALSE, &shadow_.attachment);
        cmd->ClearDepthStencilView(shadow_.attachment, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        draw_batches(casters_, pipelines_.shadow);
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
        draw_batches(reflected_, pipelines_.surface);
        transition(cmd, mirror_.image.Get(), render, sampled);
        cmd->SetGraphicsRootDescriptorTable(4, mirror_.sample);
    }

    transition(cmd, scene_.image.Get(), sampled, render);
    viewport(width_, height_);
    begin_color(scene_.attachment, depth_, linear);
    draw_batches(batches_, pipelines_.surface);
    transition(cmd, scene_.image.Get(), render, sampled);

    cmd->OMSetRenderTargets(1, &slot.view, FALSE, nullptr);
    transition(cmd, depth_.image.Get(), depth_write, sampled);
    cmd->SetGraphicsRootDescriptorTable(3, depth_.sample);
    cmd->SetGraphicsRootDescriptorTable(5, scene_.sample);
    cmd->SetPipelineState(pipelines_.post.Get());
    const D3D12_RECT full{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd->RSSetScissorRects(1, &full);
    cmd->DrawInstanced(3, 1, 0, 0);
    transition(cmd, depth_.image.Get(), sampled, depth_write);
    if (!overlays_.empty()) {
        cmd->OMSetRenderTargets(1, &slot.view, FALSE, &depth_.attachment);
        draw_batches(overlays_, pipelines_.classic);
    }
}

void Renderer::draw_batches(const std::vector<Batch>& batches, const Modes& modes) {
    auto* cmd = commands_.Get();
    const Batch* previous = nullptr;
    ID3D12PipelineState* bound = nullptr;
    for (const auto& batch : batches) {
        const auto& item = *batch.draw;
        auto* pipeline = modes[static_cast<UINT>(item.blend)].Get();
        if (&modes == &pipelines_.surface && item.blend == Blend::Additive) {
            if (item.light[15] == 11.0f) pipeline = pipelines_.fire.Get();
            if (item.light[15] == 12.0f) pipeline = pipelines_.spell.Get();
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
        if (!previous || previous->texture.ptr != batch.texture.ptr)
            cmd->SetGraphicsRootDescriptorTable(1, batch.texture);
        cmd->RSSetScissorRects(1, &batch.clip);
        // Most zone batches share both the camera and the time-of-day lighting.
        if (!previous || std::memcmp(previous->draw->transform, item.transform, sizeof(item.transform)))
            cmd->SetGraphicsRoot32BitConstants(0, 16, item.transform, 0);
        if (!previous || std::memcmp(previous->draw->light, item.light, sizeof(item.light)))
            cmd->SetGraphicsRoot32BitConstants(0, 16, item.light, 16);
        cmd->DrawIndexedInstanced(item.index_count, 1, item.first_index, item.vertex_offset, 0);
        previous = &batch;
    }
}

Status Renderer::submit(const Frame& frame) {
    if (!frame.width || !frame.height) return Status::Skip;
    if (!valid_size(frame.width, frame.height)) fail("invalid frame dimensions");
    // Reject bad handles or ranges before opening a command list. A corrected frame can still use pending uploads.
    prepare(frame);
    targets(frame.width, frame.height);
    const UINT index = swapchain_->GetCurrentBackBufferIndex();
    auto& slot = slots_[index];
    retire(slot);
    if (frame.effects) modern_targets(*frame.effects, slot);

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
    draw(frame, slot);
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
        const auto row = static_cast<std::size_t>(width_) * 4;
        for (std::size_t y = 0; y < height_; ++y)
            std::memcpy(frame.capture + y * row,
                        static_cast<const std::byte*>(mapped) + y * footprint.Footprint.RowPitch, row);
        D3D12_RANGE no_write{};
        readback->Unmap(0, &no_write);
    }
    check(present, "present");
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

constexpr Backend kBackend{kAbi, sizeof(Backend), "dx12", create, destroy, Surface::Native};

} // namespace
} // namespace hailstone::render::d3d12

extern "C" __declspec(dllexport) const hailstone::render::rhi::Backend* hailstone_renderer_v2() {
    return &hailstone::render::d3d12::kBackend;
}
