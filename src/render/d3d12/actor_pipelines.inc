// Included by backend.cpp after flora_pipelines.inc. The characters (rhi::Actors): actor.vert / actor.frag,
// actor_shadow.vert / .frag, actor_point_shadow.vert / .frag (its clip y turned up, HAILSTONE_CLIP_Y_UP) and
// actor_mirror.vert / .frag from the same GLSL as the Vulkan renderer's (the fragment
// shaders built with HAILSTONE_ACTOR_IMAGES and the classic scene's HAILSTONE_DISPLAY_CLASSIC), through SPIRV-Cross at
// shader model 5.1 (cmake/D3D12Shaders.cmake). The registers are the Vulkan sets' bindings, a space a set:
//   b0              the push block (render::ActorPush, 8 words)
//   b0 space3       the view's record (render::ActorView), a root constant buffer at the record
//   t0..t2 space0   the bones, the lighting and surface table, Character Lamp Light's records: raw buffers
//   t3.. space0     the textures (Actors::kMaxTextures images), s4 their sampler
//   t0 space1       the sun's shadow cascades (the atlas as a one-slice array, as the flora reads it), s0 a comparison;
//                   t3 the water map (a null view here) and t4 the lights' shadow cubes (the lamp map; a null view
//                   without it)
//   t1..t6 space2   the zone's light grid (shaders/light_grid.glsl): lights, cells, light numbers, (t4 unused), each
//                   light's shadow entry, the lamp constants
//   TEXCOORD0..6    the vertex (render::ActorVertex)
#include "dx12/actor_vs.h"
#include "dx12/actor_shadow_vs.h"
#include "dx12/actor_mirror_vs.h"
#include "dx12/actor_shadow_ps.h"
#include "dx12/actor_point_vs.h"
#include "dx12/actor_point_ps.h"
#include "dx12/actor_mirror_ps.h"
#include "dx12/actor_opaque1.h"
#include "dx12/actor_opaque2.h"
#include "dx12/actor_opaque4.h"
#include "dx12/actor_blended.h"
#include "dx12/actor_additive.h"
#include "dx12/actor_opaque1_lamps.h"
#include "dx12/actor_opaque2_lamps.h"
#include "dx12/actor_opaque4_lamps.h"
#include "dx12/actor_blended_lamps.h"
#include "dx12/actor_additive_lamps.h"

// A view's record in its slot's table: constant buffers start at multiples of 256 bytes.
constexpr UINT kActorViewStride = 256;
static_assert(Actors::kViewBytes <= kActorViewStride);

struct ActorPipelines {
    // The root parameters, in order.
    enum : UINT { Push, View, Buffers, Images, Shadows, Grid, Parameters };
    static constexpr UINT kBuffers = 3, kShadowViews = 5, kGridViews = 6;
    ComPtr<ID3D12RootSignature> root;
    // The colour passes by pass (opaque, blended, additive), Character Lamp Light's records (without, with), scene
    // format (classic UNORM, modern HDR), sample count (1, 2, 4) and culling (cull()).
    std::array<ComPtr<ID3D12PipelineState>, 3 * 2 * 2 * 3 * 3> programs;
    ComPtr<ID3D12PipelineState> shadow, mirror;
    ComPtr<ID3D12PipelineState> lamp; // the lights' shadow cubes' faces (ensure_lamp)

    void create(ID3D12Device* device) {
        if (root) return;
        D3D12_DESCRIPTOR_RANGE buffers{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kBuffers, 0, 0, 0};
        D3D12_DESCRIPTOR_RANGE images{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, Actors::kMaxTextures, 3, 0, 0};
        D3D12_DESCRIPTOR_RANGE shadows{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kShadowViews, 0, 1, 0};
        D3D12_DESCRIPTOR_RANGE grid{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kGridViews, 1, 2, 0};
        D3D12_ROOT_PARAMETER params[Parameters]{};
        params[Push].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[Push].Constants = {0, 0, 8};
        params[Push].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[View].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[View].Descriptor = {0, 3};
        params[View].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        const std::pair<UINT, const D3D12_DESCRIPTOR_RANGE*> tables[] = {
            {Buffers, &buffers}, {Images, &images}, {Shadows, &shadows}, {Grid, &grid}};
        for (const auto& [index, range] : tables) {
            params[index].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[index].DescriptorTable = {1, range};
            // The bones are the vertex shaders'; everything else the pixel shaders'.
            params[index].ShaderVisibility = index == Buffers ? D3D12_SHADER_VISIBILITY_ALL
                                                              : D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_STATIC_SAMPLER_DESC samplers[4]{};
        // The textures: ActorRenderer's sampler (trilinear, repeating, up to 8x anisotropic).
        samplers[0].ShaderRegister = 4;
        samplers[0].Filter = D3D12_FILTER_ANISOTROPIC;
        samplers[0].AddressU = samplers[0].AddressV = samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[0].MaxAnisotropy = 8;
        samplers[0].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        // The sun's shadow, as the flora's (flora_pipelines.inc): the atlas holds conventional depth (1 far).
        samplers[1] = samplers[0];
        samplers[1].ShaderRegister = 0;
        samplers[1].RegisterSpace = 1;
        samplers[1].Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        samplers[1].AddressU = samplers[1].AddressV = samplers[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[1].MaxAnisotropy = 1;
        samplers[1].MaxLOD = 0.0f;
        samplers[1].ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        // The water map's (a null view here) and the lights' cubes': plain bilinear, and a comparison.
        samplers[2] = samplers[1];
        samplers[2].ShaderRegister = 3;
        samplers[2].Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        samplers[2].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplers[3] = samplers[1];
        samplers[3].ShaderRegister = 4;
        D3D12_ROOT_SIGNATURE_DESC signature{Parameters, params, 4, samplers,
                                            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize actor signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create actor signature");
    }

    // A part's culling, as ActorRenderer's colour passes set it per part: 0 none (two-sided), 1 the back faces with the
    // front clockwise (kEqFrontFace), 2 counter-clockwise (an EQG model's). As the zone's and the objects'
    // (zone_pipelines.inc ZonePipelines::cull): Vulkan's flipped scene viewport and this module's clip space put a
    // triangle on the target the same way.
    static UINT cull(const ActorPart& part) { return part.two_sided ? 0u : part.front_ccw ? 2u : 1u; }
    static UINT slot(UINT pass, bool lamps, bool modern, UINT samples, UINT culling) {
        return (((pass * 2 + (lamps ? 1u : 0u)) * 2 + (modern ? 1u : 0u)) * 3 + samples / 2) * 3 + culling;
    }

    static D3D12_GRAPHICS_PIPELINE_STATE_DESC descriptor(ID3D12RootSignature* root, D3D12_SHADER_BYTECODE vs,
                                                         D3D12_SHADER_BYTECODE ps) {
        // actor.vert's locations, as ActorRenderer::create_pipelines binds them; the shadow and mirror shaders read
        // the position, texture coordinates and skin alone.
        static constexpr D3D12_INPUT_ELEMENT_DESC input[] = {
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R16G16B16A16_UINT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 40, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 5, DXGI_FORMAT_R32G32_FLOAT, 0, 56, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 6, DXGI_FORMAT_R8G8B8A8_SNORM, 0, 64, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root;
        desc.InputLayout = {input, static_cast<UINT>(std::size(input))};
        desc.VS = vs;
        desc.PS = ps;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        // No culling here: the shadow and mirror pipelines draw both sides, as Vulkan's; ensure sets the scene's per
        // part.
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        // Conventional depth here (Vulkan's actors test reverse Z with greater-or-equal).
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        desc.DSVFormat = kDepth;
        desc.SampleDesc.Count = 1;
        desc.SampleMask = UINT32_MAX;
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        return desc;
    }

    static D3D12_SHADER_BYTECODE pixel(UINT pass, bool lamps, UINT samples) {
        if (pass == 1) return lamps ? code(dxbc_actor_blended_lamps) : code(dxbc_actor_blended);
        if (pass == 2) return lamps ? code(dxbc_actor_additive_lamps) : code(dxbc_actor_additive);
        // The opaque pass's alpha test is coverage over the scene's samples (actor.frag kAlphaToCoverage).
        if (samples == 4) return lamps ? code(dxbc_actor_opaque4_lamps) : code(dxbc_actor_opaque4);
        if (samples == 2) return lamps ? code(dxbc_actor_opaque2_lamps) : code(dxbc_actor_opaque2);
        return lamps ? code(dxbc_actor_opaque1_lamps) : code(dxbc_actor_opaque1);
    }

    ID3D12PipelineState* ensure(ID3D12Device* device, UINT pass, bool lamps, bool modern, UINT samples, UINT culling) {
        auto& program = programs[slot(pass, lamps, modern, samples, culling)];
        if (program) return program.Get();
        create(device);
        auto desc = descriptor(root.Get(), code(dxbc_actor_vs), pixel(pass, lamps, samples));
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = modern ? kHdr : kColor;
        desc.SampleDesc.Count = samples;
        desc.RasterizerState.MultisampleEnable = samples > 1;
        desc.RasterizerState.CullMode = culling ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
        desc.RasterizerState.FrontCounterClockwise = culling == 2 ? TRUE : FALSE;
        auto& color = desc.BlendState.RenderTarget[0];
        if (pass != 0) {
            // ActorRenderer::create_pipelines: blended straight alpha, additive one plus one; neither writes depth.
            desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            color.BlendEnable = TRUE;
            color.SrcBlend = pass == 1 ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_ONE;
            color.DestBlend = pass == 1 ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ONE;
            color.BlendOp = D3D12_BLEND_OP_ADD;
            // The scene's alpha is the AO's share (ao_share.glsl): both take from it what they cover.
            color.SrcBlendAlpha = D3D12_BLEND_ZERO;
            color.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            color.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&program)), "create actor pipeline");
        return program.Get();
    }

    // The sun's cascades: depth alone, into the atlas (Pipelines::create_modern's casters' format), no bias (as this
    // module's own casters; Vulkan's actor shadows take its cascades' slope bias).
    ID3D12PipelineState* ensure_shadow(ID3D12Device* device, DXGI_FORMAT sun_depth) {
        if (shadow) return shadow.Get();
        create(device);
        auto desc = descriptor(root.Get(), code(dxbc_actor_shadow_vs), code(dxbc_actor_shadow_ps));
        desc.NumRenderTargets = 0;
        desc.DSVFormat = sun_depth;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow)), "create actor shadow pipeline");
        return shadow.Get();
    }

    // A light's shadow cube (ActorRenderer's point pipeline): the distance alone into a face of the lamp map, both
    // sides drawn, no depth bias (the shader writes the distance).
    ID3D12PipelineState* ensure_lamp(ID3D12Device* device) {
        if (lamp) return lamp.Get();
        create(device);
        auto desc = descriptor(root.Get(), code(dxbc_actor_point_vs), code(dxbc_actor_point_ps));
        desc.NumRenderTargets = 0;
        desc.DSVFormat = kLampDepth;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&lamp)), "create actor lamp shadow pipeline");
        return lamp.Get();
    }

    // The reflection: opaque into the mirror's HDR target and its depth, one sample.
    ID3D12PipelineState* ensure_mirror(ID3D12Device* device) {
        if (mirror) return mirror.Get();
        create(device);
        auto desc = descriptor(root.Get(), code(dxbc_actor_mirror_vs), code(dxbc_actor_mirror_ps));
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = kHdr;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&mirror)), "create actor mirror pipeline");
        return mirror.Get();
    }
};
