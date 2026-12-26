// The Direct3D 12 renderer's own scene shaders. cmake/D3D12Shaders.cmake compiles each entry point with FXC and puts the
// bytecode in the module. The material, foliage and effect code is shared with the other renderers (shaders/rhi_*.glsl, a
// subset of GLSL that HLSL reads too); this file supplies what differs: registers, sampling and the entry points.
// Defines: HAILSTONE_WATER_CAPTURE (waterPixel), HAILSTONE_MSAA_WATER and HAILSTONE_MSAA_POST (multisampled depth).

cbuffer Draw : register(b0) {
    column_major float4x4 transform;
    float4 ambient;
    float4 special;
    float4 bounce;
    float4 directional;
}
Texture2D<float4> tex : register(t0);
SamplerState repeatSampler : register(s0);
// shaders/scene_clip.glsl's, for this file's constants.
float4 sceneClip(float4 p) {
    float4 clip = mul(transform, p);
    clip.z = clip.w - dot(transform[3] - transform[2], p);
    return clip;
}
struct Pixel {
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
    float4 color : COLOR;
};
Pixel vertex(float3 position : POSITION, float2 uv : TEXCOORD, float4 color : COLOR, float4 normalSky : NORMAL) {
    Pixel result;
    result.position = sceneClip(float4(position, 1.0));
    result.uv = uv;
    float n = dot(normalSky.xyz, float3(ambient.w, special.w, bounce.w));
    float3 sky = ambient.rgb + bounce.rgb * max(n, 0.0) + directional.rgb * max(-n, 0.0);
    result.color = float4(saturate(color.rgb + special.rgb + normalSky.w * sky), color.a);
    return result;
}
float4 pixel(Pixel p) : SV_Target {
    return tex.Sample(repeatSampler, p.uv) * p.color;
}
// Match coverage.glsl and sample_coverage.glsl. The ramp stays narrow on
// minified foliage, and neighbouring pixels rotate their covered samples.
uint cutoutMask(float alpha, float2 frag) {
    uint count = GetRenderTargetSampleCount();
    if (count == 1) return alpha >= 0.5 ? 1u : 0u;
    float a = saturate((alpha - 0.5) / clamp(fwidth(alpha), 0.0001, 0.05) + 0.5);
    float n = frac(52.9829189 * frac(dot(frag.yx + float2(17, 53), float2(0.06711056, 0.00583715))));
    uint keep = min(count, uint(a * float(count) + n));
    uint mask = (1u << keep) - 1u;
    uint turn = uint(frac(n * 7.0) * float(count)) & (count - 1u);
    return ((mask << turn) | (mask >> (count - turn))) & ((1u << count) - 1u);
}
float4 cutout(Pixel p, out uint coverage : SV_Coverage) : SV_Target {
    float4 c = tex.Sample(repeatSampler, p.uv) * p.color;
    coverage = cutoutMask(c.a, p.position.xy);
    if (!coverage) discard;
    return c;
}
float4 shadowVertex(float3 position : POSITION) : SV_Position {
    return mul(transform, float4(position, 1.0));
}
struct Caster {
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
    float alpha : COLOR;
};
Caster maskedVertex(float3 position : POSITION, float2 uv : TEXCOORD, float4 color : COLOR) {
    Caster result;
    result.position = shadowVertex(position);
    result.uv = uv;
    result.alpha = color.a;
    return result;
}
void shadowCutout(Caster p) {
    clip(tex.Sample(repeatSampler, p.uv).a * p.alpha - 0.5);
}

// Modern lighting.
#define HAILSTONE_BLOOM_CHAIN
cbuffer Effects : register(b1) { float4 env[64]; float4 postSettings; }
#define HAILSTONE_CLOUD_SHADE
Texture2D<float4> cloudShade : register(t5);
#ifdef HAILSTONE_MSAA_POST
// Resolve depth at the post taps only. The native Vulkan path uses sample
// zero, including on partially covered edges. Match point-clamp addressing.
Texture2DMS<float> sceneDepth : register(t1);
float readShadow(float2 uv) {
    uint w, h, samples;
    sceneDepth.GetDimensions(w, h, samples);
    int2 size = int2(w, h);
    return sceneDepth.Load(clamp(int2(uv * float2(size)), int2(0, 0), size - 1), 0);
}
#else
Texture2D<float> shadowTarget : register(t1);
SamplerState nearestClamp : register(s1);
float readShadow(float2 uv) { return shadowTarget.SampleLevel(nearestClamp, uv, 0); }
#endif
Texture2D<float4> mirrorTarget : register(t2);
Texture2D<float4> sceneTarget : register(t3);
SamplerState linearClamp : register(s2);
float3 readMirror(float2 uv) { return mirrorTarget.SampleLevel(linearClamp, uv, 0).rgb; }
#define HAILSTONE_MIRROR_COVERAGE
float4 readCoveredMirror(float2 uv) { return mirrorTarget.SampleLevel(linearClamp, uv, 0); }
float readCloudShade(float2 uv) { return cloudShade.SampleLevel(linearClamp, uv, 0).r; }
float3 readScene(float2 uv) { return sceneTarget.SampleLevel(linearClamp, uv, 0).rgb; }
float3 readWaterAverage() { return tex.SampleLevel(repeatSampler, float2(0.5, 0.5), 14.0).rgb; }
#ifdef HAILSTONE_WATER_CAPTURE
float4 waterClip(float4 p) { return mul(transform, p); }
#ifdef HAILSTONE_MSAA_WATER
Texture2DMS<float> opaqueDepth : register(t4);
float readOpaqueDepth(float2 uv) {
    uint w, h, samples;
    opaqueDepth.GetDimensions(w, h, samples);
    int2 size = int2(w, h);
    return opaqueDepth.Load(clamp(int2(uv * float2(size)), int2(0, 0), size - 1), 0);
}
#else
Texture2D<float> opaqueDepth : register(t4);
float readOpaqueDepth(float2 uv) { return opaqueDepth.SampleLevel(nearestClamp, uv, 0); }
#endif
#define dFdxFine ddx_fine
#define dFdyFine ddy_fine
#endif
#define vec2 float2
#define vec3 float3
#define vec4 float4
#define mix lerp
#define fract frac
#define inversesqrt rsqrt
#define HAILSTONE_SEPARATE_FX
#include "rhi_shared.glsl"
struct SurfacePixel {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float3 world : TEXCOORD1;
    float4 normalSky : TEXCOORD2;
    nointerpolation float kind : TEXCOORD3;
    float4 tint : COLOR;
};
SurfacePixel surfaceVertex(float3 position : POSITION, float2 uv : TEXCOORD, float4 color : COLOR,
                           float4 normalSky : NORMAL) {
    SurfacePixel result;
    result.position = sceneClip(float4(position, 1.0));
    result.uv = uv;
    result.world = position;
    result.normalSky = normalSky;
    result.kind = directional.w;
    if (result.kind == 10.0 || result.kind == 26.0) {
        float4 p = float4(position, 1.0);
        float3 n = result.normalSky.xyz;
        result.world = float3(dot(ambient, p), dot(special, p), dot(bounce, p));
        result.normalSky.xyz = float3(dot(ambient.xyz, n), dot(special.xyz, n), dot(bounce.xyz, n));
    }
    result.tint = color;
    if (result.kind <= 0.0) result.tint = vertex(position, uv, color, normalSky).color;
    return result;
}
float4 surfacePixel(SurfacePixel p) : SV_Target {
    // Preserve transparent black for open air in the mirror, as the
    // native water pass does. The water shader supplies the reflected sky.
    if (p.kind == 23.0) return float4(0, 0, 0, 0);
    float4 sampled = tex.Sample(repeatSampler, p.uv);
    if (p.kind <= 0.0) return sampled * p.tint;
    float4 color = shadeSurface(sampled, p.tint, p.world, p.normalSky, p.kind);
    if (p.kind > 16.0) color.a = 1.0;
    return color;
}
#ifdef HAILSTONE_WATER_CAPTURE
float4 waterPixel(SurfacePixel p) : SV_Target {
    float4 sampled = tex.Sample(repeatSampler, p.uv);
    return shadeSurface(sampled, p.tint, p.world, p.normalSky, 3.0);
}
#endif
float4 surfaceCutout(SurfacePixel p, out uint coverage : SV_Coverage) : SV_Target {
    float4 sampled = tex.Sample(repeatSampler, p.uv);
    coverage = cutoutMask(sampled.a * p.tint.a, p.position.xy);
    if (!coverage) discard;
    if (p.kind <= 0.0) return sampled * p.tint;
    float4 color = shadeSurface(sampled, p.tint, p.world, p.normalSky, p.kind);
    if (p.kind > 16.0) color.a = 1.0;
    return color;
}
// Evaluate PortableFx's two-texel ramp directly. The shared shader still
// owns the shape, light, animation and haze of both procedural passes.
// In the water's reflection (surface 27, PortableEffects::compose) a flame is cut at the water and holds a quarter of
// its light, as the module's zone mirror holds it (zone_mirror.frag) for zone.frag to read back four times over.
float4 firePixel(SurfacePixel p) : SV_Target {
    bool mirror = p.kind > 16.0;
    if (mirror && p.world.z < env[6].x) discard;
    float4 color = shadeFx(float4(p.uv * 2.0 - 0.5, 0, 1), p.tint, p.world, p.normalSky, 11.0);
    if (mirror) color.rgb *= 0.25;
    return color;
}
float4 spellPixel(SurfacePixel p) : SV_Target {
    return shadeFx(float4(p.uv * 2.0 - 0.5, 0, 1), p.tint, p.world, p.normalSky, 12.0);
}
struct ScreenPixel {
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
};
ScreenPixel screenVertex(uint id : SV_VertexID) {
    ScreenPixel result;
    result.uv = float2((id << 1) & 2, id & 2);
    result.position = float4(result.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return result;
}
// Same triangular dither as fsr_rcas.frag when no sharpening pass follows.
float ditherNoise(float2 p) {
    float3 v = frac(p.xyx * 0.1031);
    v += dot(v, v.yzx + 33.33);
    return frac((v.x + v.y) * v.z);
}
float4 screenPixel(ScreenPixel p) : SV_Target {
    float3 color = finishScene(p.uv);
    if (postSettings.w > 0.0) {
        float2 q = p.position.xy + (postSettings.w - 1.0) * float2(17.0, 29.0);
        color += (ditherNoise(q) + ditherNoise(q + 71.3) - 1.0) / 255.0;
    }
    return float4(color, 1.0);
}
