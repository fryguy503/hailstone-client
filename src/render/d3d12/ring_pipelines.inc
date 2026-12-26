// Included by backend.cpp after post_pipelines.inc. The target rings (rhi::Rings): target_ring.vert and
// target_ring.frag from the same SPIR-V as the Vulkan renderer's (the fragment shader built with
// HAILSTONE_CONVENTIONAL_DEPTH), through SPIRV-Cross: Vulkan's push constants become b0, the snapshot's combined image
// sampler at binding 2 becomes t2 / s2, and the instance attributes at locations 0..3 become TEXCOORD0..3.
#include "dx12/target_ring_conventional.h"
#include "dx12/target_ring_vs.h"

// target_ring.vert / target_ring.frag's push block (render/target_ring_renderer.cpp's Push).
struct RingPush {
    float view_proj[16];
    float camera_msaa[4]; // xyz the camera, w 1 with MSAA
    float screen[4];      // x, y the depth terms, zw the texel size
    float haze[4];
    float forward[4];     // xyz the camera's forward, w 1 for the hidden pass
};
static_assert(sizeof(RingPush) == 128);

struct RingPipelines {
    ComPtr<ID3D12RootSignature> root;
    // By scene format (classic UNORM, modern HDR), sample count (1, 2, 4) and pass (visible, x-ray).
    std::array<ComPtr<ID3D12PipelineState>, 2 * 3 * 2> programs;

    void create(ID3D12Device* device) {
        if (root) return;
        D3D12_DESCRIPTOR_RANGE snapshot{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, 0};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, sizeof(RingPush) / 4};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1, &snapshot};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.ShaderRegister = 2;
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxAnisotropy = 1;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC signature{2, params, 1, &sampler,
                                            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize ring signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create ring signature");
    }

    static UINT slot(bool modern, UINT samples, bool hidden) {
        return (modern ? 6u : 0u) + (samples / 2) * 2 + (hidden ? 1u : 0u);
    }

    ID3D12PipelineState* ensure(ID3D12Device* device, const Pipelines& base, bool modern, UINT samples, bool hidden) {
        auto& program = programs[slot(modern, samples, hidden)];
        if (program) return program.Get();
        create(device);
        static constexpr D3D12_INPUT_ELEMENT_DESC input[] = {
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Ring, feet), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Ring, color), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Ring, shape), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Ring, cues), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
        };
        auto desc = base.descriptor(code(dxbc_target_ring_vs));
        desc.pRootSignature = root.Get();
        desc.InputLayout = {input, 4};
        desc.PS = code(dxbc_target_ring_conventional);
        desc.RTVFormats[0] = modern ? kHdr : kColor;
        desc.SampleDesc.Count = samples;
        desc.RasterizerState.MultisampleEnable = samples > 1;
        // No culling: the fragment shader keeps the box's far faces and supplies the depth the live test compares.
        // Conventional depth: the Vulkan pass's greater-or-equal is less-or-equal here, its x-ray pass's less greater.
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.DepthStencilState.DepthFunc = hidden ? D3D12_COMPARISON_FUNC_GREATER : D3D12_COMPARISON_FUNC_LESS_EQUAL;
        // Premultiplied: the ring tints what it lies on (target_ring_renderer.cpp's blend), and takes what it covers
        // from the AO's share in the alpha.
        auto& color = desc.BlendState.RenderTarget[0];
        color.BlendEnable = TRUE;
        color.SrcBlend = D3D12_BLEND_ONE;
        color.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        color.BlendOp = D3D12_BLEND_OP_ADD;
        color.SrcBlendAlpha = D3D12_BLEND_ZERO;
        color.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        color.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&program)), "create ring pipeline");
        return program.Get();
    }
};
