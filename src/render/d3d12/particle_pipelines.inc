// Included by backend.cpp after object_pipelines.inc. The particles (rhi::Particles): particle.vert / particle.frag from
// the same SPIR-V as the Vulkan renderer's (the fragment shader built with HAILSTONE_PARTICLE_IMAGES,
// HAILSTONE_DISPLAY_CLASSIC and HAILSTONE_CONVENTIONAL_DEPTH), through SPIRV-Cross at shader model 5.1:
//   b0              the push block (render::ParticlePush, 24 words)
//   t0.. space0     the textures (Particles::kMaxTextures), s1 their sampler
//   t2 space1       the opaque scene's depth, reverse Z (rhi_reverse.frag's copy), s2 space1 its sampler
//   TEXCOORD0..5    the vertex (render::ParticleVertex)
#include "dx12/particle_ps.h"
#include "dx12/particle_vs.h"

struct ParticlePipelines {
    ComPtr<ID3D12RootSignature> root;
    // By pass (0 the modern stream, 1 classic blended, 2 classic additive) and sample count (1, 2, 4); the modern
    // stream draws into the HDR scene, the classic quads into the classic one.
    std::array<ComPtr<ID3D12PipelineState>, 3 * 3> programs;

    void create(ID3D12Device* device) {
        if (root) return;
        D3D12_DESCRIPTOR_RANGE images{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, Particles::kMaxTextures, 0, 0, 0};
        D3D12_DESCRIPTOR_RANGE depth{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 1, 0};
        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 24};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        const D3D12_DESCRIPTOR_RANGE* ranges[] = {&images, &depth};
        for (UINT i = 0; i < 2; ++i) {
            params[i + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i + 1].DescriptorTable = {1, ranges[i]};
            params[i + 1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_STATIC_SAMPLER_DESC samplers[2]{};
        // The textures: linear, mipmapped, clamped (ParticleRenderer's sampler; a repeating layer wraps in the shader).
        samplers[0].ShaderRegister = 1;
        samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[0].AddressU = samplers[0].AddressV = samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[0].MaxAnisotropy = 1;
        samplers[0].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        // The depth copy: read texel by texel.
        samplers[1] = samplers[0];
        samplers[1].ShaderRegister = 2;
        samplers[1].RegisterSpace = 1;
        samplers[1].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        samplers[1].MaxLOD = 0.0f;
        D3D12_ROOT_SIGNATURE_DESC signature{3, params, 2, samplers,
                                            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize particle signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create particle signature");
    }

    static UINT slot(UINT pass, UINT samples) { return pass * 3 + samples / 2; }

    ID3D12PipelineState* ensure(ID3D12Device* device, const Pipelines& base, UINT pass, UINT samples) {
        auto& program = programs[slot(pass, samples)];
        if (program) return program.Get();
        create(device);
        static constexpr D3D12_INPUT_ELEMENT_DESC input[] = {
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R32_UINT, 0, 36, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 40, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 56, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };
        static_assert(Particles::kVertexBytes == 72);
        auto desc = base.descriptor(code(dxbc_particle_vs));
        desc.pRootSignature = root.Get();
        desc.InputLayout = {input, 6};
        desc.PS = code(dxbc_particle_ps);
        desc.RTVFormats[0] = pass == 0 ? kHdr : kColor;
        desc.SampleDesc.Count = samples;
        desc.RasterizerState.MultisampleEnable = samples > 1;
        // ParticleRenderer::create_pipelines: tested against the scene's depth, never written (conventional here).
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        // The modern stream premultiplied (an additive particle gives alpha 0); the classic quads straight alpha,
        // the additive ones one over. The scene's alpha is the AO's share (ao_share.glsl): the modern stream and the
        // blended quads take from it what they cover (an additive particle of the modern stream gives alpha 0 and
        // keeps it), the classic additive quads keep it.
        auto& color = desc.BlendState.RenderTarget[0];
        color.BlendEnable = TRUE;
        color.SrcBlend = pass == 0 ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA;
        color.DestBlend = pass == 2 ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
        color.BlendOp = D3D12_BLEND_OP_ADD;
        color.SrcBlendAlpha = D3D12_BLEND_ZERO;
        color.DestBlendAlpha = pass == 2 ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
        color.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&program)), "create particle pipeline");
        return program.Get();
    }
};
