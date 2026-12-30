// Included by backend.cpp after ring_pipelines.inc. The flora and the lawn (rhi::Flora): flora.vert / flora.frag and
// lawn.vert / lawn.frag from the same source as the Vulkan renderer's (the fragment shaders built with
// HAILSTONE_FLORA_TEXTURES and HAILSTONE_DISPLAY_CLASSIC, the vertex shaders as they are), through SPIRV-Cross at
// shader model 5.1:
//   b0              the push block (render::FloraPush)
//   t0, t1 space0   the lighting (render::SceneLighting) and the frame (render::FloraFrame), raw buffers
//   t2..t65 space0  the pictures (flora.frag), s3 their sampler
//   t0..t4 space1   the sun's shadow cascades as an array (the atlas, one slice: the host's cascade matrices land in
//                   its quarters), s0 space1 its comparison sampler; t1..t3 unread (null views); the lights' shadow
//                   cubes (the lamp map, read by the vertex shaders: plant_shadowed_light), s4 space1 a comparison
//   TEXCOORD0..3    the instance (render::FloraPlant)
#include "dx12/flora_portable.h"
#include "dx12/flora_vs.h"
#include "dx12/lawn_cull.h"
#include "dx12/lawn_cull_ms.h"
#include "dx12/lawn_portable.h"
#include "dx12/lawn_vs.h"

// Skipping hidden grass (render/lawn_cull.h, shaders/lawn_cull.comp as Vulkan's, over the module's conventional depth):
//   b0 the push block, t0 the scene's depth (Texture2DMS in lawn_cull_ms), u1 the tiles, t2 the plants, u3 those kept,
//   u4 the draws' commands
struct LawnCullPipelines {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> programs[2];    // one sample, more
    ComPtr<ID3D12CommandSignature> commands[2]; // plain, indexed (render::LawnCommand)

    void ensure(ID3D12Device* device, bool multisampled) {
        if (!root) {
            D3D12_DESCRIPTOR_RANGE depth{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
            D3D12_ROOT_PARAMETER params[6]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            params[0].Constants = {0, 0, sizeof(render::LawnCullPush) / 4};
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1].DescriptorTable = {1, &depth};
            for (UINT i = 2; i < 6; ++i) {
                params[i].ParameterType = i == 3 ? D3D12_ROOT_PARAMETER_TYPE_SRV : D3D12_ROOT_PARAMETER_TYPE_UAV;
                params[i].Descriptor = {i - 1, 0};
            }
            D3D12_STATIC_SAMPLER_DESC point{};
            point.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
            point.AddressU = point.AddressV = point.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            point.MaxAnisotropy = 1;
            point.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            D3D12_ROOT_SIGNATURE_DESC desc{6, params, 1, &point, D3D12_ROOT_SIGNATURE_FLAG_NONE};
            ComPtr<ID3DBlob> blob;
            check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
                  "serialize lawn cull signature");
            check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
                  "create lawn cull signature");
            for (UINT i = 0; i < 2; ++i) {
                D3D12_INDIRECT_ARGUMENT_DESC argument{};
                argument.Type = i ? D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED : D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
                D3D12_COMMAND_SIGNATURE_DESC command{};
                command.ByteStride = sizeof(render::LawnCommand);
                command.NumArgumentDescs = 1;
                command.pArgumentDescs = &argument;
                check(device->CreateCommandSignature(&command, nullptr, IID_PPV_ARGS(&commands[i])),
                      "create lawn command signature");
            }
        }
        auto& program = programs[multisampled];
        if (program) return;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = root.Get();
        if (multisampled) pso.CS = {dxbc_lawn_cull_ms, sizeof(dxbc_lawn_cull_ms)};
        else pso.CS = {dxbc_lawn_cull, sizeof(dxbc_lawn_cull)};
        check(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&program)), "create lawn cull");
    }
};

struct FloraPipelines {
    static constexpr UINT kShadowViews = 5; // t0..t4 space1
    ComPtr<ID3D12RootSignature> root;
    // By kind (plants, lawn), scene format (classic UNORM, modern HDR) and sample count (1, 2, 4).
    std::array<ComPtr<ID3D12PipelineState>, 2 * 2 * 3> programs;

    void create(ID3D12Device* device) {
        if (root) return;
        D3D12_DESCRIPTOR_RANGE buffers{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
        D3D12_DESCRIPTOR_RANGE pictures{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, Flora::kMaxTextures, 2, 0, 0};
        D3D12_DESCRIPTOR_RANGE shadow{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kShadowViews, 0, 1, 0};
        D3D12_ROOT_PARAMETER params[4]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 32};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        const D3D12_DESCRIPTOR_RANGE* ranges[] = {&buffers, &pictures, &shadow};
        for (UINT i = 0; i < 3; ++i) {
            params[i + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i + 1].DescriptorTable = {1, ranges[i]};
            // The pictures are the pixels'; the shadows both stages' (the lamps' read per plant).
            params[i + 1].ShaderVisibility = i == 1 ? D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_ALL;
        }
        D3D12_STATIC_SAMPLER_DESC samplers[3]{};
        // The pictures: linear, mipmapped, clamped (FloraRenderer's sampler).
        samplers[0].ShaderRegister = 3;
        samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[0].AddressU = samplers[0].AddressV = samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[0].MaxAnisotropy = 1;
        samplers[0].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        // The shadow: one bilinear comparison (blade_shadow). The atlas holds conventional depth (1 far): a blade is
        // lit where its depth is no further than the caster's.
        samplers[1] = samplers[0];
        samplers[1].ShaderRegister = 0;
        samplers[1].RegisterSpace = 1;
        samplers[1].Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        samplers[1].MaxLOD = 0.0f;
        samplers[1].ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        // The lamps' cubes, the same comparison, read by the vertex shaders.
        samplers[2] = samplers[1];
        samplers[2].ShaderRegister = 4;
        samplers[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        D3D12_ROOT_SIGNATURE_DESC signature{4, params, 3, samplers,
                                            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize flora signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create flora signature");
    }

    static UINT slot(bool lawn, bool modern, UINT samples) {
        return (lawn ? 6u : 0u) + (modern ? 3u : 0u) + samples / 2;
    }

    ID3D12PipelineState* ensure(ID3D12Device* device, const Pipelines& base, bool lawn, bool modern, UINT samples) {
        auto& program = programs[slot(lawn, modern, samples)];
        if (program) return program.Get();
        create(device);
        static constexpr D3D12_INPUT_ELEMENT_DESC input[] = {
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 2, DXGI_FORMAT_R32_UINT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
            {"TEXCOORD", 3, DXGI_FORMAT_R32_UINT, 0, 36, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
        };
        auto desc = base.descriptor(lawn ? code(dxbc_lawn_vs) : code(dxbc_flora_vs));
        desc.pRootSignature = root.Get();
        desc.InputLayout = {input, 4};
        desc.PS = lawn ? code(dxbc_lawn_portable) : code(dxbc_flora_portable);
        desc.RTVFormats[0] = modern ? kHdr : kColor;
        desc.SampleDesc.Count = samples;
        desc.RasterizerState.MultisampleEnable = samples > 1;
        // Opaque, writing depth (the Vulkan pipeline's, conventional depth here); the plants' cut is the shader's.
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        desc.BlendState.RenderTarget[0].BlendEnable = FALSE;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&program)), "create flora pipeline");
        return program.Get();
    }
};
