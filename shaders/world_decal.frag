#version 450
#extension GL_GOOGLE_include_directive : require

#include "reactive.glsl"

layout(set = 0, binding = 2) uniform sampler2D scene_depth;

layout(push_constant) uniform Push {
    mat4 view_projection;
    mat4 inverse_view_projection;
} pc;

layout(location = 0) flat in vec4 v_placement;
layout(location = 1) flat in vec4 v_dimensions;
layout(location = 2) flat in vec4 v_surface;
layout(location = 3) flat in vec4 v_fill;
layout(location = 4) flat in vec4 v_edge;
layout(location = 5) flat in uvec2 v_style;
layout(location = 6) flat in float v_progress;

layout(location = 0) out vec4 o_color;
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 2) out float o_reactive;
#endif

const uint kDonut = 1u;
const uint kCone = 2u;
const uint kBox = 3u;
const uint kFill = 1u;
const uint kOutline = 2u;
const uint kStriped = 4u;
const float kPi = 3.14159265359;

vec2 to_uv(vec2 ndc) { return vec2(ndc.x, -ndc.y) * 0.5 + 0.5; }

float box_dist(vec2 p, vec2 half_size) {
    vec2 d = abs(p) - half_size;
    return length(max(d, vec2(0.0))) + min(max(d.x, d.y), 0.0);
}

float shape_dist(vec2 p) {
    if (v_style.x == kBox) return box_dist(p, v_dimensions.zw);
    if (v_style.x > kBox) {
        // A cross is the union of the two perpendicular rectangles.
        vec2 q = abs(p);
        float width = min(v_dimensions.z, v_dimensions.w);
        float lengthwise = max(v_dimensions.z, v_dimensions.w);
        if (max(q.x, q.y) < width) {
            // In the shared center the nearest boundary is either a corner
            // between the arms or an outer tip.
            return -min(length(vec2(width) - q), lengthwise - max(q.x, q.y));
        }
        return min(box_dist(p, v_dimensions.zw), box_dist(p, v_dimensions.wz));
    }
    float radial = length(p);
    float d = radial - v_dimensions.x;
    if (v_style.x == kDonut || (v_style.x == kCone && v_dimensions.y > 0.0))
        d = max(d, v_dimensions.y - radial);
    if (v_style.x != kCone || v_surface.z >= kPi) return d;

    // Fold the symmetric sector about its facing axis. The signed nearest
    // side distance works for cones wider than a semicircle, too.
    vec2 ray = vec2(cos(v_surface.z), sin(v_surface.z));
    vec2 q = vec2(p.x, abs(p.y));
    float along = clamp(dot(q, ray), v_dimensions.y, v_dimensions.x);
    float side = length(q - ray * along);
    if (q.x * ray.y - q.y * ray.x >= 0.0) side = -side;
    return max(d, side);
}

bool overhang(vec3 p) {
    const float drop = 0.4;
    // A lower point in solid ground is hidden by the surface. A lower point
    // visible from this camera indicates a top face over open air.
    vec4 below = pc.view_projection * vec4(p.xy, p.z - drop, 1.0);
    if (below.w <= 0.0) return false;
    vec3 ndc = below.xyz / below.w;
    vec2 uv = to_uv(ndc.xy);
    if (ndc.z < 0.0 || ndc.z > 1.0 || any(lessThan(uv, vec2(0.0))) ||
        any(greaterThanEqual(uv, vec2(1.0)))) return false;
    float depth = textureLod(scene_depth, uv, 0.0).r;
    return ndc.z > depth + max(1e-6, abs(ndc.z) * 1e-4);
}

vec3 srgb_to_linear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c));
}

void main() {
    vec2 size = vec2(textureSize(scene_depth, 0));
    float depth = texelFetch(scene_depth, ivec2(gl_FragCoord.xy), 0).r;
    vec2 uv = gl_FragCoord.xy / size;
    vec4 h = pc.inverse_view_projection * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    vec3 p = h.xyz / max(h.w, 1e-7);
    // Framebuffer y runs down. The negated cross is the normal facing the
    // camera, so underside pixels cannot be taken for upward ground.
    vec3 normal = -cross(dFdx(p), dFdy(p));
    vec2 forward = v_placement.zw;
    vec2 offset = p.xy - v_placement.xy;
    vec2 local = vec2(dot(offset, forward), dot(offset, vec2(-forward.y, forward.x)));
    float d = shape_dist(local);
    float aa = clamp(0.5 * fwidth(d), 1e-4, max(v_surface.w, 0.15));
    float stripe_pitch = max(v_surface.w * 4.0, 1.3);
    float stripe = (local.x + local.y) / stripe_pitch;
    float stripe_aa = clamp(fwidth(stripe), 1e-4, 0.20);
    float wipe;
    if (v_style.x >= kBox) {
        vec2 radial = abs(local) / v_dimensions.zw;
        wipe = max(radial.x, radial.y);
        if (v_style.x > kBox) {
            radial = abs(local) / v_dimensions.wz;
            wipe = min(wipe, max(radial.x, radial.y));
        }
    } else {
        wipe = (length(local) - v_dimensions.y) / (v_dimensions.x - v_dimensions.y);
    }
    float wipe_aa = max(fwidth(wipe), 1e-4);
    if (depth <= 0.0 || depth > 1.0 || !(h.w > 1e-7) ||
        any(isnan(p)) || any(isinf(p)) || p.z < v_surface.x || p.z > v_surface.y ||
        !(normal.z > 0.48 * length(normal)) || d >= aa || overhang(p)) discard;

    float footprint = 1.0 - smoothstep(-aa, aa, d);
    float fill = 0.0;
    vec3 fill_color = srgb_to_linear(v_fill.rgb);
    if ((v_style.y & kFill) != 0u) {
        fill = v_fill.a * footprint;
        if ((v_style.y & kStriped) != 0u)
            fill *= mix(0.46, 1.0, smoothstep(0.19 - stripe_aa, 0.19 + stripe_aa, abs(fract(stripe) - 0.5)));
        // The progress accent leaves the baseline fill and exact danger edge in place.
        float elapsed = step(1e-4, v_progress) *
            (1.0 - smoothstep(v_progress - wipe_aa, v_progress + wipe_aa, wipe));
        float luminance = dot(fill_color, vec3(0.2126, 0.7152, 0.0722));
        vec3 accent = luminance >= 0.9 ? fill_color * 0.85 : mix(fill_color, vec3(1.0), 0.16);
        fill_color = mix(fill_color, accent, elapsed);
    }
    float edge = 0.0;
    if ((v_style.y & kOutline) != 0u)
        edge = v_edge.a * footprint * smoothstep(-v_surface.w - aa, -v_surface.w + aa, d);
    o_color = vec4(srgb_to_linear(v_edge.rgb) * edge + fill_color * fill * (1.0 - edge),
                   edge + fill * (1.0 - edge));
#ifdef HAILSTONE_SCENE_MOTION
    o_reactive = reactive_of(o_color);
#endif
}
