// Included by backend.cpp after actor_pipelines.inc. The zone (rhi::Zone): zone.vert / zone.frag, zone_shadow.vert /
// .frag, zone_point_shadow.vert / .frag (its clip y turned up, HAILSTONE_CLIP_Y_UP) and zone_mirror.vert / .frag
// from the same GLSL as the Vulkan renderer's (the fragment shaders built with
// HAILSTONE_ZONE_IMAGES, zone.frag with the classic scene's HAILSTONE_DISPLAY_CLASSIC and HAILSTONE_SHADOW_LEVEL_ZERO),
// through SPIRV-Cross at shader model 5.1 (cmake/D3D12Shaders.cmake). The registers are the Vulkan sets' bindings, a
// space a set:
//   b0              the push block (render::ZonePush, 32 words)
//   t0.. space0     the textures (Zone::kMaxTextures images), s1 their sampler
//   b0 space1       the Scene block (view_proj, fog, camera, render::SceneLighting)
//   t1..t6 space1   the light grid (lights, cells, light numbers), the motion rows (t4, zone.vert's), each light's
//                   shadow entry, the lamp constants
//   t0..t4 space2   the sun's cascades (the atlas as a one-slice array, s0 a comparison), the copies of the opaque
//                   scene's colour (s1, linear) and reversed depth (s2, nearest), the water map (s3, a null view
//                   here) and the lights' shadow cubes (the lamp map's every face, s4 a comparison; a null view
//                   without it)
//   t0..t2 space3   the clouds' shade (s0), the zone light pass's light (s1, read by kZonePassFetched's
//                   zone_fetched1, kLightFetched; a null view without a light pass) and the ground's detail layers
//                   (Zone::ground_layers, read by zone.frag's kGroundLayers; a null view without them)
//   TEXCOORD0..6, 15  the vertex (render::ZoneGpuVertex); TEXCOORD8..14 the instance (render::ZoneGpuInstance)
#include "dx12/zone_vs.h"
#include "dx12/zone_shadow_vs.h"
#include "dx12/zone_point_vs.h"
#include "dx12/zone_point_ps.h"
#include "dx12/zone_mirror_vs.h"
#include "dx12/zone_shadow_ps.h"
#include "dx12/zone_mirror_ps.h"
#include "dx12/zone_opaque1.h"
#include "dx12/zone_opaque2.h"
#include "dx12/zone_opaque4.h"
#include "dx12/zone_blended1.h"
#include "dx12/zone_blended2.h"
#include "dx12/zone_blended4.h"
#include "dx12/zone_additive1.h"
#include "dx12/zone_additive2.h"
#include "dx12/zone_additive4.h"
#include "dx12/zone_depth1.h"
#include "dx12/zone_depth2.h"
#include "dx12/zone_depth4.h"
#include "dx12/zone_light1.h"
#include "dx12/zone_fetched1.h"

// The Scene block's copy in a slot: constant buffers start at multiples of 256 bytes.
constexpr UINT kZoneSceneStride = (Zone::kMaxSceneBytes + 255) & ~255u;

#ifdef HAILSTONE_ZONE_DXIL
// Built with DXC (cmake/D3D12Shaders.cmake): the zone's shaders are DXIL at shader model 6.0. Why this device cannot
// draw them, or null. Asked when the device is made, as a pipeline would refuse them only at the zone's first draw:
// a device without shader model 6.0, or a shader without the validator's signature (its container's hash all zero, a
// DXC that had no validator beside it), which Direct3D 12 does not take.
inline const char* zone_dxil_refusal(ID3D12Device* device) {
    D3D12_FEATURE_DATA_SHADER_MODEL model{D3D_SHADER_MODEL_6_0};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) ||
        model.HighestShaderModel < D3D_SHADER_MODEL_6_0)
        return "the zone's shaders need shader model 6.0, which this device does not have";
    const D3D12_SHADER_BYTECODE shaders[] = {
        code(dxbc_zone_vs), code(dxbc_zone_shadow_vs), code(dxbc_zone_point_vs), code(dxbc_zone_point_ps),
        code(dxbc_zone_mirror_vs), code(dxbc_zone_shadow_ps), code(dxbc_zone_mirror_ps), code(dxbc_zone_opaque1),
        code(dxbc_zone_opaque2), code(dxbc_zone_opaque4), code(dxbc_zone_blended1), code(dxbc_zone_blended2),
        code(dxbc_zone_blended4), code(dxbc_zone_additive1), code(dxbc_zone_additive2), code(dxbc_zone_additive4),
        code(dxbc_zone_depth1), code(dxbc_zone_depth2), code(dxbc_zone_depth4), code(dxbc_zone_light1),
        code(dxbc_zone_fetched1)};
    for (const auto& s : shaders) {
        // The container: "DXBC", then its 16-byte hash.
        const auto* bytes = static_cast<const BYTE*>(s.pShaderBytecode);
        if (s.BytecodeLength < 20 || std::all_of(bytes + 4, bytes + 20, [](BYTE b) { return b == 0; }))
            return "the zone's shaders are not signed (DXC without its validator, dxil.dll, beside it)";
    }
    return nullptr;
}
#endif

struct ZonePipelines {
    // The root parameters, in order.
    enum : UINT { Push, Scene, Images, Grid, Copies, Shade, Parameters };
    static constexpr UINT kGridViews = 6, kCopyViews = 5, kShadeViews = 3;
    ComPtr<ID3D12RootSignature> root;
    // The scene's passes by pass (opaque, blended, additive, the depth pre-pass's: rhi::kZonePassDepth,
    // kZonePassDepthSolid and kZonePassEqual, and the light pass's: kZonePassLight and kZonePassFetched, with one
    // sample alone), ground overlay (rhi::ZoneRun::ground_overlay), scene format (classic UNORM, modern HDR), sample
    // count (1, 2, 4) and culling (cull()).
    std::array<ComPtr<ID3D12PipelineState>, kZonePasses * 2 * 2 * 3 * 3> programs;
    ComPtr<ID3D12PipelineState> shadow;
    ComPtr<ID3D12PipelineState> lamp; // the lights' shadow cubes' faces
    // The reflection's, by a run's culling (cull()).
    std::array<ComPtr<ID3D12PipelineState>, 3> mirror;

    void create(ID3D12Device* device) {
        if (root) return;
        D3D12_DESCRIPTOR_RANGE images{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, Zone::kMaxTextures, 0, 0, 0};
        D3D12_DESCRIPTOR_RANGE grid{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kGridViews, 1, 1, 0};
        D3D12_DESCRIPTOR_RANGE copies{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kCopyViews, 0, 2, 0};
        D3D12_DESCRIPTOR_RANGE shade{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kShadeViews, 0, 3, 0};
        D3D12_ROOT_PARAMETER params[Parameters]{};
        params[Push].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[Push].Constants = {0, 0, 32};
        params[Push].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[Scene].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[Scene].Descriptor = {0, 1};
        params[Scene].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        const std::pair<UINT, const D3D12_DESCRIPTOR_RANGE*> tables[] = {
            {Images, &images}, {Grid, &grid}, {Copies, &copies}, {Shade, &shade}};
        for (const auto& [index, range] : tables) {
            params[index].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[index].DescriptorTable = {1, range};
            // The motion rows are in the grid's table, zone.vert's; the shadow pass reads a texture's alpha.
            params[index].ShaderVisibility = index == Grid ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_STATIC_SAMPLER_DESC samplers[8]{};
        // The textures: ZoneRenderer's sampler (trilinear, repeating, up to 8x anisotropic).
        samplers[0].ShaderRegister = 1;
        samplers[0].Filter = D3D12_FILTER_ANISOTROPIC;
        samplers[0].AddressU = samplers[0].AddressV = samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[0].MaxAnisotropy = 8;
        samplers[0].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        // The sun's shadow, as the flora's and the characters': the atlas holds conventional depth (1 far).
        auto& sun = samplers[1];
        sun = samplers[0];
        sun.ShaderRegister = 0;
        sun.RegisterSpace = 2;
        sun.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        sun.AddressU = sun.AddressV = sun.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sun.MaxAnisotropy = 1;
        sun.MaxLOD = 0.0f;
        sun.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        // The colour copy (VkContext's water sampler: linear, clamped) and the depth copy (nearest, clamped).
        samplers[2] = sun;
        samplers[2].ShaderRegister = 1;
        samplers[2].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[2].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        samplers[3] = samplers[2];
        samplers[3].ShaderRegister = 2;
        samplers[3].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        // The water map's (linear; a null view here) and the lights' cubes' (a comparison).
        samplers[4] = samplers[2];
        samplers[4].ShaderRegister = 3;
        samplers[5] = sun;
        samplers[5].ShaderRegister = 4;
        // The clouds' shade (linear, clamped) and the light pass's light (nearest).
        samplers[6] = samplers[2];
        samplers[6].ShaderRegister = 0;
        samplers[6].RegisterSpace = 3;
        samplers[7] = samplers[3];
        samplers[7].ShaderRegister = 1;
        samplers[7].RegisterSpace = 3;
        D3D12_ROOT_SIGNATURE_DESC signature{Parameters, params, static_cast<UINT>(std::size(samplers)), samplers,
                                            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
              "serialize zone signature");
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)),
              "create zone signature");
    }

    // A run's culling, as ZoneRenderer::bind_draw sets it per draw: 0 none (two-sided), 1 the back faces with the front
    // clockwise (kEqFrontFace), 2 counter-clockwise (an EQG mesh's, ZoneRun::front_ccw). As the objects'
    // (object_pipelines.inc ObjectPipelines::cull): Vulkan's flipped scene viewport and this module's clip space put a
    // triangle on the target the same way.
    static UINT cull(const ZoneRun& run) { return run.two_sided ? 0u : run.front_ccw ? 2u : 1u; }
    static UINT slot(UINT pass, bool overlay, bool modern, UINT samples, UINT culling) {
        return (((pass * 2 + (overlay ? 1u : 0u)) * 2 + (modern ? 1u : 0u)) * 3 + samples / 2) * 3 + culling;
    }

    static D3D12_GRAPHICS_PIPELINE_STATE_DESC descriptor(ID3D12RootSignature* root, D3D12_SHADER_BYTECODE vs,
                                                         D3D12_SHADER_BYTECODE ps) {
        // ZoneRenderer::create_pipelines's locations: the vertex in slot 0, the instance in slot 1. The shadow and
        // mirror shaders read some of them.
        constexpr auto vertex = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        constexpr auto instance = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
        static constexpr D3D12_INPUT_ELEMENT_DESC input[] = {
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, vertex, 0},     // position
            {"TEXCOORD", 1, DXGI_FORMAT_R16G16_SNORM, 0, 12, vertex, 0},       // normal, octahedral
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, 16, vertex, 0},       // uv
            {"TEXCOORD", 3, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, vertex, 0},     // colour
            {"TEXCOORD", 4, DXGI_FORMAT_R32G32_FLOAT, 0, 28, vertex, 0},       // uv2
            {"TEXCOORD", 5, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 36, vertex, 0},     // colour2
            {"TEXCOORD", 6, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 40, vertex, 0}, // light or sway
            {"TEXCOORD", 15, DXGI_FORMAT_R8G8B8A8_SNORM, 0, 56, vertex, 0},    // tangent
            {"TEXCOORD", 8, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, instance, 1},  // the placement's rows
            {"TEXCOORD", 9, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, instance, 1},
            {"TEXCOORD", 10, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, instance, 1},
            {"TEXCOORD", 11, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, instance, 1}, // the normal matrix's rows
            {"TEXCOORD", 12, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 64, instance, 1},
            {"TEXCOORD", 13, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 80, instance, 1},
            {"TEXCOORD", 14, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 96, instance, 1}, // the tint
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root;
        desc.InputLayout = {input, static_cast<UINT>(std::size(input))};
        desc.VS = vs;
        desc.PS = ps;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        // No culling here: the shadow pipeline draws both sides as Vulkan's (thin walls and cards shadow from either
        // side); ensure and ensure_mirror set the scene's and the reflection's per run.
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        // Conventional depth here (Vulkan's zone tests reverse Z with greater-or-equal).
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        desc.DSVFormat = kDepth;
        desc.SampleDesc.Count = 1;
        desc.SampleMask = UINT32_MAX;
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        return desc;
    }

    static D3D12_SHADER_BYTECODE pixel(UINT pass, UINT samples) {
        // zone.frag's constants: the opaque pass's coverage over the scene's samples, a level of detail's fade by them
        // in every pass. The pre-pass's zone_depth.frag takes the opaque pass's, so an edge covers the same samples;
        // its solid draws have no pixel shader, and the colour over it is the opaque pass's.
        static const D3D12_SHADER_BYTECODE table[4][3] = {
            {code(dxbc_zone_opaque1), code(dxbc_zone_opaque2), code(dxbc_zone_opaque4)},
            {code(dxbc_zone_blended1), code(dxbc_zone_blended2), code(dxbc_zone_blended4)},
            {code(dxbc_zone_additive1), code(dxbc_zone_additive2), code(dxbc_zone_additive4)},
            {code(dxbc_zone_depth1), code(dxbc_zone_depth2), code(dxbc_zone_depth4)}};
        if (pass == kZonePassDepthSolid) return {};
        // The light pass (one sample): zone.frag built without its sample mask (HAILSTONE_ZONE_LIGHT, which a coarse
        // rate needs) with kLightOnly, and the opaque pass's with kLightFetched.
        if (pass == kZonePassLight) return code(dxbc_zone_light1);
        if (pass == kZonePassFetched) return code(dxbc_zone_fetched1);
        return table[pass == kZonePassEqual ? 0u : pass][samples / 2];
    }

    ID3D12PipelineState* ensure(ID3D12Device* device, UINT pass, bool overlay, bool modern, UINT samples,
                                UINT culling) {
        auto& program = programs[slot(pass, overlay, modern, samples, culling)];
        if (program) return program.Get();
        create(device);
        auto desc = descriptor(root.Get(), code(dxbc_zone_vs), pixel(pass, samples));
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = modern ? kHdr : kColor;
        desc.SampleDesc.Count = samples;
        desc.RasterizerState.MultisampleEnable = samples > 1;
        desc.RasterizerState.CullMode = culling ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
        desc.RasterizerState.FrontCounterClockwise = culling == 2 ? TRUE : FALSE;
        auto& color = desc.BlendState.RenderTarget[0];
        if (pass == kZonePassDepth || pass == kZonePassDepthSolid) {
            // ZoneRenderer::create_pipelines's pre-pass: depth alone, with the colour target bound and written none.
            color.RenderTargetWriteMask = 0;
        } else if (pass == kZonePassEqual || pass == kZonePassFetched || pass == kZonePassLight) {
            // The colour over it, and the light pass's light (into the light target, RGBA16F as the HDR scene): the
            // depth is already the nearest, so test equal and write none.
            desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_EQUAL;
        } else if (pass != 0) {
            // ZoneRenderer::create_pipelines: blended straight alpha, additive one plus one; neither writes depth.
            desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            color.BlendEnable = TRUE;
            color.SrcBlend = pass == 1 ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_ONE;
            color.DestBlend = pass == 1 ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ONE;
            color.BlendOp = D3D12_BLEND_OP_ADD;
            // The scene's alpha is the AO's share (ao_share.glsl): both take from it what they cover, a layer of the
            // ground keeps what its base wrote.
            color.SrcBlendAlpha = D3D12_BLEND_ZERO;
            color.DestBlendAlpha = overlay ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
            color.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&program)), "create zone pipeline");
        return program.Get();
    }

    // The sun's cascades: depth alone into the atlas, as the characters' casters.
    ID3D12PipelineState* ensure_shadow(ID3D12Device* device, DXGI_FORMAT sun_depth) {
        if (shadow) return shadow.Get();
        create(device);
        auto desc = descriptor(root.Get(), code(dxbc_zone_shadow_vs), code(dxbc_zone_shadow_ps));
        desc.NumRenderTargets = 0;
        desc.DSVFormat = sun_depth;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&shadow)), "create zone shadow pipeline");
        return shadow.Get();
    }

    // A light's shadow cube (ZoneRenderer::create_shadow_pipeline's point pipeline): its distance alone into a face of
    // the lamp map, both sides drawn, no depth bias (the shader writes the distance), the plants at rest.
    ID3D12PipelineState* ensure_lamp(ID3D12Device* device) {
        if (lamp) return lamp.Get();
        create(device);
        auto desc = descriptor(root.Get(), code(dxbc_zone_point_vs), code(dxbc_zone_point_ps));
        desc.NumRenderTargets = 0;
        desc.DSVFormat = kLampDepth;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&lamp)), "create zone lamp shadow pipeline");
        return lamp.Get();
    }

    // The reflection: opaque into the mirror's HDR target and its depth, one sample, its back faces culled per run
    // (the scene's culling, cull()). The mirror (a reflection through the water's plane) turns every triangle's winding
    // round, so a run's front faces are wound the other way here: the scene's front face, culled, hid the room's own
    // walls and ceiling (/debug_framedump's mirror_depth showed what lay beyond them).
    ID3D12PipelineState* ensure_mirror(ID3D12Device* device, UINT culling) {
        auto& program = mirror[culling];
        if (program) return program.Get();
        create(device);
        auto desc = descriptor(root.Get(), code(dxbc_zone_mirror_vs), code(dxbc_zone_mirror_ps));
        desc.RasterizerState.CullMode = culling ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
        desc.RasterizerState.FrontCounterClockwise = culling == 1 ? TRUE : FALSE; // the scene's turned round
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = kHdr;
        check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&program)), "create zone mirror pipeline");
        return program.Get();
    }
};
