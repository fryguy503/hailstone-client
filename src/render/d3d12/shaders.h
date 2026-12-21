#pragma once

#include <rhi_shared_shader.h>

namespace hailstone::render::d3d12 {

inline constexpr char kClassicShader[] = R"(
cbuffer Draw : register(b0) {
    column_major float4x4 transform;
    float4 ambient;
    float4 special;
    float4 bounce;
    float4 directional;
}
Texture2D<float4> tex : register(t0);
SamplerState repeatSampler : register(s0);
struct Pixel {
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
    float4 color : COLOR;
};
Pixel vertex(float3 position : POSITION, float2 uv : TEXCOORD, float4 color : COLOR, float4 normalSky : NORMAL) {
    Pixel result;
    result.position = mul(transform, float4(position, 1.0));
    result.uv = uv;
    float n = dot(normalSky.xyz, float3(ambient.w, special.w, bounce.w));
    float3 sky = ambient.rgb + bounce.rgb * max(n, 0.0) + directional.rgb * max(-n, 0.0);
    result.color = float4(saturate(color.rgb + special.rgb + normalSky.w * sky), color.a);
    return result;
}
float4 pixel(Pixel p) : SV_Target {
    return tex.Sample(repeatSampler, p.uv) * p.color;
}
float4 cutout(Pixel p) : SV_Target {
    float4 c = tex.Sample(repeatSampler, p.uv) * p.color;
    clip(c.a - 0.5);
    return c;
}
void shadowCutout(Pixel p) {
    clip(tex.Sample(repeatSampler, p.uv).a * p.color.a - 0.5);
}
)";

// Appended to the classic program when creating the HDR pipelines. The same surface and post
// functions are compiled into every module, with the API-specific sampling routines below.
inline constexpr char kModernShader[] = R"(
cbuffer Effects : register(b1) { float4 env[64]; }
Texture2D<float> shadowTarget : register(t1);
Texture2D<float4> mirrorTarget : register(t2);
Texture2D<float4> sceneTarget : register(t3);
SamplerState nearestClamp : register(s1);
SamplerState linearClamp : register(s2);
float readShadow(float2 uv) { return shadowTarget.SampleLevel(nearestClamp, uv, 0); }
float3 readMirror(float2 uv) { return mirrorTarget.SampleLevel(linearClamp, uv, 0).rgb; }
float3 readScene(float2 uv) { return sceneTarget.SampleLevel(linearClamp, uv, 0).rgb; }
#define vec2 float2
#define vec3 float3
#define vec4 float4
#define mix lerp
#define fract frac
#define inversesqrt rsqrt
#define HAILSTONE_SEPARATE_FX
)" RHI_SHARED_SHADER R"(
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
    result.position = mul(transform, float4(position, 1.0));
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
    float4 sampled = tex.Sample(repeatSampler, p.uv);
    if (p.kind <= 0.0) return sampled * p.tint;
    return shadeSurface(sampled, p.tint, p.world, p.normalSky, p.kind);
}
float4 surfaceCutout(SurfacePixel p) : SV_Target {
    float4 sampled = tex.Sample(repeatSampler, p.uv);
    clip(sampled.a * p.tint.a - 0.5);
    if (p.kind <= 0.0) return sampled * p.tint;
    return shadeSurface(sampled, p.tint, p.world, p.normalSky, p.kind);
}
// Evaluate PortableFx's two-texel ramp directly. The shared shader still
// owns the shape, light, animation and haze of both procedural passes.
float4 firePixel(SurfacePixel p) : SV_Target {
    return shadeFx(float4(p.uv * 2.0 - 0.5, 0, 1), p.tint, p.world, p.normalSky, 11.0);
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
float4 screenPixel(ScreenPixel p) : SV_Target {
    return float4(finishScene(p.uv), 1.0);
}
)";

} // namespace hailstone::render::d3d12
