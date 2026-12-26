// The lighting math (render/scene_lighting.h) shared by the zone, actor and object shaders, classic and modern.
// Each shader declares where its SceneLighting data lives; these functions take the values.

#include "shadow_filter.glsl"

// A comparison in a shadow map: hardware filtered, as texture() gives it. With HAILSTONE_SHADOW_LEVEL_ZERO (the Direct3D
// 12 module's characters, cmake/D3D12Shaders.cmake) at level zero (GL_EXT_texture_shadow_lod): FXC refuses a comparison
// that takes derivatives (SampleCmp) in a loop of varying length, such as the lamps', and the maps have one level, so
// the result is the same. The includer enables the extension.
#ifdef HAILSTONE_SHADOW_LEVEL_ZERO
#define SHADOW_COMPARE(map, coord) textureLod(map, coord, 0.0)
#else
#define SHADOW_COMPARE(map, coord) texture(map, coord)
#endif

#ifdef HAILSTONE_OPENGL
#define DEPTH_MAP float               // no map of raw depths here (nothing the host sets asks for one): always far
#define DEPTH_READ(map, at) (map)
#else
#define DEPTH_MAP sampler2DArray
#define DEPTH_READ(map, at) textureLod(map, at, 0.0).r
#endif

// render::kMaxSceneLights: the scene's lights (SCENE_LIGHTING_FIELDS lights[]).
const int kMaxSceneLights = 128;

// color.w: which of the shadowed lights (the SceneLighting point shadow fields) it is, plus 1; 0 none. The scene's
// lights carry the entry itself (render::tag_shadowed_lights); the zone's lights.wld lights their shadow key
// (render::point_shadow_keys), which an entry's slot.z holds.
struct PointLightGpu {
    vec4 position_radius; // xyz world position, w radius
    vec4 color;
};

// render/scene_lighting.h SceneLighting, as a block's members (the zone's Scene uniform block, the actor and object
// Lighting buffers).
#define SCENE_LIGHTING_FIELDS                                                                                          \
    vec4 ambient; /* w: 1 the smooth classic lighting (ZoneRenderer::set_classic_smooth) */                            \
    vec4 special_ambient;                                                                                              \
    vec4 directional;                                                                                                  \
    vec4 direction;                                                                                                    \
    vec4 bounce;                                                                                                       \
    vec4 params; /* x: 1 modern, y: light count, z: dynamic lights, w: the light floor */                              \
    vec4 to_light; /* the modern mode's daylight; w: Armor Minimum Brightness (actor.frag), 0 off */                   \
    vec4 light;                                                                                                        \
    vec4 sky; /* w: the share of the zone's baked colour kept (render::Daylight::baked) */                             \
    vec4 ground; /* w: the share of the baked colour's lamp light kept (render::Daylight::baked_lamps) */              \
    mat4 shadow_view_proj[4];                                                                                          \
    vec4 shadow_splits;                                                                                                \
    vec4 shadow_texel;                                                                                                 \
    vec4 shadow_params; /* x: 1 shadows drawn, y: 1 / map size, z: soft edges, w: daylight fill */                     \
    vec4 shadow_origin;                                                                                                \
    vec4 shadow_forward;                                                                                               \
    vec4 haze; /* x: 1 / length, y: 1 / height scale, z: 1 on, w: the sun's glow */                                    \
    vec4 haze_color;                                                                                                   \
    vec4 camera;                                                                                                       \
    vec4 screen; /* x, y: view depth = y / (d + x); z, w: 1 / the target's size (set_screen) */                       \
    vec4 time;   /* x: seconds, wrapped every 1024; y: the last frame's (the zone's motion), w: an actor's own */      \
    vec4 wind;   /* xy: the way it blows, z: strength, w: the gusts' strength */                                         \
    vec4 cover;  /* the cover map (render/cover_map.h): x, y its corner, z: 1 / its size, w: its top */                \
    vec4 cover_params; /* x: 1 / its depth, y: 1 the cover map on, z: 1 the water map on */                            \
    vec4 weather; /* render/weather_renderer.h set_weather: x wet, y snow, z rain falling, w puddles */               \
    vec4 cloth;  /* render/weather_look.h ClothSway: x, y the flags' strength and speed, z, w the banners' */          \
    vec4 cloth_run;    /* WeatherLook::cloth_run: the flags' and banners' seconds, z what a storm adds to these */     \
    vec4 cloth_before; /* the same a frame ago (the zone's motion) */                                                  \
    vec4 vision;  /* rgb the infravision / ultravision raise, linear (modern); w the zone lamps' pools (lamp_light) */\
    vec4 probe;   /* render/ambient_probe.h: the baked light where the player stands, w 1 + the sky's share (0 none) */ \
    vec4 reveal_origin; /* game/iso_occlusion.h IsoReveal: xyz the camera, w strength (0 off) */                      \
    vec4 reveal_axis;   /* xyz the way to the player, w their distance */                                             \
    vec4 reveal_shape;  /* x radius at the player, y the height it starts at, z depth margin, w soft share */        \
    vec4 reveal_roof;   /* x the height it cuts above, y its flat radius, z its soft edge, w strength (0 off) */      \
    vec4 carried;       /* x: how many of the first lights are carried, y: their stacking (add_scene_light) */       \
    vec4 point_shadow_light[8]; /* render/point_shadows.h: xyz the light, w its radius */                              \
    vec4 point_shadow_slot[8];  /* x: its cube's first layer, y: strength */                                           \
    vec4 point_shadow_params;   /* x: count, y: 1 / face size, z: the face scale, w: the near distance */              \
    vec4 ray_origin;                                                                                                   \
    vec4 ray_samples[225];                                                                                             \
    vec4 local_origin;                                                                                                 \
    vec4 detail;                                                                                                       \
    vec4 local_light[147];                                                                                             \
    vec4 marks[8];                                                                                                     \
    vec4 mark_axes[8];                                                                                                 \
    PointLightGpu lights[128]; /* render::kMaxSceneLights */                                                           \
    vec4 light_reach[32]; /* each light's radius squared, 0 none, four a vec4 (scene_light_reach) */

// The isometric camera's cut through what stands between it and the player (game/iso_occlusion.h, Hailstone's own):
// how much of world point `p` is cut away, 0..1: the cone round the line to the player, or the roof over them.
// game::iso_reveal_cut, line for line.
float reveal_cut(vec3 p, vec4 origin, vec4 axis, vec4 shape, vec4 roof) {
    float cone = 0.0;
    if (origin.w > 0.0) {
        vec3 v = p - origin.xyz;
        float t = dot(v, axis.xyz);
        if (t > 0.0 && t < axis.w - shape.z) {
            float lateral = length(v - t * axis.xyz) * axis.w / t;
            float edge = 1.0 - smoothstep(shape.x * (1.0 - shape.w), shape.x, lateral);
            float height = smoothstep(shape.y, shape.y + 3.0, p.z);                       // kIsoRevealRise
            float depth = 1.0 - smoothstep(axis.w - shape.z - 6.0, axis.w - shape.z, t);  // kIsoRevealDepthFade
            cone = origin.w * edge * height * depth;
        }
    }
    float over = 0.0;
    if (roof.w > 0.0) {
        vec3 player = origin.xyz + axis.xyz * axis.w;
        float flat_d = length(p.xy - player.xy);
        float edge = 1.0 - smoothstep(roof.y - roof.z, roof.y, flat_d);
        over = roof.w * edge * smoothstep(roof.x, roof.x + 1.5, p.z);                      // kIsoRoofRise
    }
    return max(cone, over);
}

// Whether the pixel at `frag` (gl_FragCoord.xy) of world point `p` is dropped: the cut against a 4x4 ordered dither,
// so its edge thins out without blending (and the pass stays opaque).
bool reveal_discard(vec3 p, vec2 frag, vec4 origin, vec4 axis, vec4 shape, vec4 roof) {
    if (origin.w <= 0.0 && roof.w <= 0.0) return false;
    float cut = reveal_cut(p, origin, axis, shape, roof);
    if (cut <= 0.0) return false;
    ivec2 i = ivec2(frag) & 3;
#ifdef HAILSTONE_FXC
    // The same 4x4 pattern from its bits (Direct3D 12's build, cmake/D3D12Shaders.cmake): FXC keeps a local table in
    // indexable memory and fills it for every pixel, cut or not.
    int x = i.x ^ i.y;
    float b = float(((x & 1) << 3) | ((i.y & 1) << 2) | (x & 2) | ((i.y >> 1) & 1));
    return cut > (b + 0.5) / 16.0;
#else
    const float bayer[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);
    return cut > (bayer[i.y * 4 + i.x] + 0.5) / 16.0;
#endif
}

// The region shaders' scene light (RegionC1 vs_1_1) at a normal, for geometry without a lit vertex colour:
// ambient + special ambient + the sun or moon (directional, from -Dn) + the bounce light (from Dn).
vec3 scene_light(vec3 n, vec3 ambient, vec3 special, vec3 directional, vec3 dn, vec3 bounce) {
    return ambient + special + directional * max(dot(n, -dn), 0.0) + bounce * max(dot(n, dn), 0.0);
}

// One point light at a surface point: colour x Lambert x (1 - d^2 / r^2), as game::point_light_term. `wrap` softens
// the falloff around the terminator (0 = plain Lambert), for rounded shapes like bodies.
vec3 point_light(PointLightGpu l, vec3 p, vec3 n, float wrap) {
    float r = l.position_radius.w;
    if (r <= 0.0) return vec3(0.0);
    vec3 d = l.position_radius.xyz - p;
    float dist2 = dot(d, d);
    float atten = 1.0 - min(dist2 / (r * r), 1.0);
    if (atten <= 0.0) return vec3(0.0);
    float ndl = dot(n, d * inversesqrt(max(dist2, 1e-6)));
    float lambert = clamp((ndl + wrap) / (1.0 + wrap), 0.0, 1.0);
    return l.color.rgb * lambert * atten;
}

#include "classic_light.glsl"

// Display (sRGB) values to linear: textures, vertex colours, the fog colour and the classic results are stored that
// way; the scene target is linear (render/vk_context.h).
#ifdef HAILSTONE_HALF
// In 16 bits (docs/graphics.md "16-bit maths"): most of a surface's shading calls this, several times a pixel.
vec3 to_linear(vec3 display) {
    f16vec3 c = f16vec3(max(display, vec3(0.0)));
    return vec3(mix(c * float16_t(1.0 / 12.92), pow(c * float16_t(1.0 / 1.055) + float16_t(0.055 / 1.055), f16vec3(2.4)),
                    greaterThan(c, f16vec3(0.04045))));
}
#else
vec3 to_linear(vec3 c) {
    c = max(c, vec3(0.0));
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045)));
}
#endif

// What a classic result is written as. The Direct3D 12 module's classic scene (HAILSTONE_DISPLAY_CLASSIC) holds
// display values with no linear stage after it, so there a linear result is turned back into display values.
#ifdef HAILSTONE_DISPLAY_CLASSIC
vec3 classic_output(vec3 c) {
    c = max(c, vec3(0.0));
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, greaterThan(c, vec3(0.0031308)));
}
#else
#define classic_output(c) (c)
#endif

// The zones' baked light (vertex colours, the special ambient, the MPL term) to linear. Its builders tinted it on a
// display, in display values; converted channel by channel a tinted light grows far more saturated (befallen's
// grey-blue (60, 60, 140) became a vivid pure blue), so most of the conversion scales the colour as a whole by its
// grey's, keeping the tint's balance as it was seen; a share converts as is, for some of linear light's richness.
vec3 baked_to_linear(vec3 c) {
    c = max(c, vec3(0.0));
    float y = dot(c, vec3(0.2126, 0.7152, 0.0722));
    vec3 kept = c * (to_linear(vec3(y)).r / max(y, 1e-4));
    return mix(to_linear(c), kept, 0.7);
}

// A torch's flicker at `seconds` (SceneLighting time.x): warm lights waver by up to 12 %, each on its own (by its
// number); others hold steady.
float lamp_flicker(uint index, vec3 color, float seconds) {
    if (color.r < color.b * 1.3 || color.r < 0.2) return 1.0;
    float t = seconds * 7.0 + float(index) * 17.31;
    float f = sin(t) * 0.5 + sin(t * 2.37 + 1.3) * 0.3 + sin(t * 5.11 + 2.1) * 0.2;
    return 1.0 - 0.06 * (f + 1.0);
}

// The light a character or door takes from the place it stands in (SceneLighting::probe, render/ambient_probe.h):
// the zone's baked colour there as the zone keeps it (`baked` Daylight::baked), and how much of the open sky's light
// reaches it (`sky_share`, 1 with no probe; never under a quarter, so a figure under a roof still reads).
vec3 probe_light(vec4 probe, float baked, out float sky_share) {
    sky_share = 1.0;
    if (probe.w < 0.5) return vec3(0.0);
    sky_share = max(probe.w - 1.0, 0.25);
    return baked_to_linear(probe.rgb * baked) * 0.8;
}

// ---- A texture pack's maps (tools/texpack) ----

// The normal of a normal map texel `xy` (BC5, -1..1, green toward +v) on the surface of normal `n` at `world`,
// texture coordinates `uv`: on a frame built from their screen derivatives, for a mesh without tangents (Schüler,
// "Normal Mapping Without Precomputed Tangents"). PACK_NORMAL takes the derivatives (fragment shaders only; this file
// is in the vertex shaders too); use it where the whole quad takes the same branch.
//
// Schüler's frame is the gradients of u and v times the signed area dot(dp1, cross(dp2, n)), which is positive where
// the window's y runs up (OpenGL). Vulkan's runs down, so a surface facing the camera has a negative area and the
// frame came out as -u, -v: every normal map turned half round, its bumps lit as dents. frame_side gives the sign
// that puts it back on +u, +v, as the meshes' tangents (assets/mesh_tangents.h) have it.
float frame_side(vec3 dp1, vec3 dp2, vec3 n) {
    return dot(dp1, cross(dp2, n)) < 0.0 ? -1.0 : 1.0;
}
#define PACK_NORMAL(n, world, uv, xy) pack_normal(n, dFdx(world), dFdy(world), dFdx(uv), dFdy(uv), xy)
vec3 pack_normal(vec3 n, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2, vec2 xy) {
    vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
    float scale = inversesqrt(max(max(dot(t, t), dot(b, b)), 1e-20)) * frame_side(dp1, dp2, n);
    float z = sqrt(max(1.0 - dot(xy, xy), 0.0));
    vec3 m = t * scale * xy.x + b * scale * xy.y + n * z;
    float len = length(m);
    return len > 1e-6 ? m / len : n;
}

// ---- Mesh tangents (assets/mesh_tangents.h) ----

// The tangent frame a mesh's vertices carry, at a pixel of normal `n`: `tangent` interpolated (xyz the texture's u
// direction, w its handedness, +1 or -1). False where the triangle has none: one of its vertices has none (w 0, so
// the interpolated |w| falls under 1) or it lies along the normal. The bitangent runs along +v.
bool tangent_frame(vec3 n, vec4 tangent, out vec3 t, out vec3 b) {
    t = vec3(0.0);
    b = vec3(0.0);
    if (abs(tangent.w) < 0.99) return false;
    vec3 along = tangent.xyz - n * dot(n, tangent.xyz);
    float l2 = dot(along, along);
    if (!(l2 > 1e-8)) return false;
    t = along * inversesqrt(l2);
    b = cross(n, t) * sign(tangent.w);
    return true;
}

// A texture pack's normal map texel `xy` on the vertices' tangent frame where the triangle has one, else on the
// screen derivatives' (pack_normal). The derivatives are taken either way, outside the branch.
#define PACK_NORMAL_T(n, tangent, world, uv, xy) \
    pack_normal_t(n, tangent, dFdx(world), dFdy(world), dFdx(uv), dFdy(uv), xy)
vec3 pack_normal_t(vec3 n, vec4 tangent, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2, vec2 xy) {
    vec3 t, b;
    if (!tangent_frame(n, tangent, t, b)) return pack_normal(n, dp1, dp2, duv1, duv2, xy);
    float z = sqrt(max(1.0 - dot(xy, xy), 0.0));
    vec3 m = t * xy.x + b * xy.y + n * z;
    float len = length(m);
    return len > 1e-6 ? m / len : n;
}

// The highlight of the light `light` from direction `l` on a dielectric (F0 0.04) seen from `v`: GGX with Schlick's
// Fresnel and Smith's visibility, times n.l. A pack's roughness map is taken into 0.5..1 by the callers: the game's
// surfaces are stone, wood, earth, cloth and skin, never polished.
vec3 pack_specular(vec3 n, vec3 v, vec3 l, vec3 light, float roughness) {
    vec3 h = normalize(v + l);
    float nl = max(dot(n, l), 0.0), nv = max(dot(n, v), 1e-3), nh = max(dot(n, h), 0.0);
    float a = max(roughness * roughness, 0.002), a2 = a * a;
    float d = nh * nh * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * d * d);
    float k = a * 0.5;
    float vis = 0.25 / ((nl * (1.0 - k) + k) * (nv * (1.0 - k) + k));
    float F = 0.04 + 0.96 * pow(1.0 - max(dot(v, h), 0.0), 5.0);
    return light * (D * vis * F * nl);
}

// The modern mode (render/scene_lighting.h Daylight): ambient from the sky above and the ground below.
vec3 hemisphere(vec3 n, vec3 sky, vec3 ground) {
    return mix(ground, sky, clamp(n.z * 0.5 + 0.5, 0.0, 1.0));
}

// How a modern point light falls off at squared distance `d2` (1 at the light): as the inverse square past a core
// of a fifth of its radius (8 to 16 units), so the light pools round a lamp however far its radius reaches (the big
// city lights, 70 to 200 units, would otherwise light a whole square evenly), and windowed to zero at the radius.
float light_pool(float d2, float r) {
    float window = 1.0 - min(d2 / (r * r), 1.0);
    float core = clamp(r * 0.2, 8.0, 16.0);
    return window * core * core / (core * core + d2);
}

// Light `i`'s share `c` at a pixel, into the sum: a carried light (the first carried.x, render::SceneLighting::carried)
// into its own sum and brightest, which carried_light_total combines; every other light straight into `light`.
void add_scene_light(inout vec3 light, inout vec3 carried_sum, inout vec3 carried_top, vec4 carried, int i, vec3 c) {
    if (float(i) + 0.5 < carried.x) {
        carried_sum += c;
        carried_top = max(carried_top, c);
    } else {
        light += c;
    }
}

// The carried lights at a pixel: the brightest, and carried.y of what the others add (1 all of it, as every light;
// 0 the brightest alone, so a crowd of torches lights no more than one).
vec3 carried_light_total(vec3 carried_sum, vec3 carried_top, vec4 carried) {
    return carried_top + (carried_sum - carried_top) * carried.y;
}

// How much a surface of normal `n` faces a point light `d` from it (`dist2` that squared), 0..1: Lambert, softened
// round the terminator by `wrap` as point_light.
float modern_light_facing(vec3 d, float dist2, vec3 n, float wrap) {
    float ndl = dot(n, d * inversesqrt(max(dist2, 1e-6)));
    return clamp((ndl + wrap) / (1.0 + wrap), 0.0, 1.0);
}

// A point light's colour as the modern mode adds it: in linear, x 2.5 so a torch reads against daylight. The zone's
// pixels take the scene lights' from zone_lamps.comp, which works it out once a frame with this very expression.
vec3 modern_light_linear(vec3 color) {
    return baked_to_linear(color) * 2.5;
}

// The modern mode's point light of colour `linear` (modern_light_linear) inside its radius `r`, at squared distance
// `dist2`, facing it by `lambert` (modern_light_facing): falling off as light_pool instead of the classic linear
// window.
vec3 modern_light_pooled(vec3 linear, float dist2, float r, float lambert) {
    return linear * lambert * light_pool(dist2, r);
}

// The same for light `l`, its colour worked out here.
vec3 modern_light_color(PointLightGpu l, float dist2, float lambert) {
    return modern_light_pooled(modern_light_linear(l.color.rgb), dist2, l.position_radius.w, lambert);
}

// The modern mode's point light at world point `p` (modern_light_color; nothing past its radius).
vec3 point_light_modern(PointLightGpu l, vec3 p, vec3 n, float wrap) {
    float r = l.position_radius.w;
    if (r <= 0.0) return vec3(0.0);
    vec3 d = l.position_radius.xyz - p;
    float dist2 = dot(d, d);
    if (dist2 >= r * r) return vec3(0.0);
    return modern_light_color(l, dist2, modern_light_facing(d, dist2, n, wrap));
}

// The average of a 3 x 3 grid of hardware-filtered comparisons one texel apart round `uv`, on layer `layer` of a map
// `inv_size` across, against `ref`: in four lookups (shaders/shadow_filter.glsl).
float shadow_pcf(sampler2DArrayShadow map, vec2 uv, float layer, float ref, float inv_size) {
    ShadowTaps t = shadow_taps(uv, inv_size);
    return (t.near_w.x * t.near_w.y * SHADOW_COMPARE(map, vec4(t.near_uv, layer, ref)) +
            t.far_w.x * t.near_w.y * SHADOW_COMPARE(map, vec4(t.far_uv.x, t.near_uv.y, layer, ref)) +
            t.near_w.x * t.far_w.y * SHADOW_COMPARE(map, vec4(t.near_uv.x, t.far_uv.y, layer, ref)) +
            t.far_w.x * t.far_w.y * SHADOW_COMPARE(map, vec4(t.far_uv, layer, ref))) /
           9.0;
}

// The shaders define these once their scene block is in scope (light_grid.glsl for fragments).
// Passing the arrays by value makes SPIRV-Cross copy four matrices or sixteen vectors into
// thread storage per lookup, including for lights rejected before reaching the shadow map.
mat4 shadow_projection(int cascade);
vec3 point_shadow_data(int entry); // first layer, fade, radius

// The sun's or moon's shadow at world point `p` (render/shadows.h; the SceneLighting shadow fields): 1 lit, 0 in
// shadow. The point moves 1.5 texels along the normal `n` first, against acne; a 3 x 3 grid of hardware-filtered
// comparisons softens the edge (shadow_pcf); the shadow fades out over the last 15 % of the shadow distance.
float shadow_visibility(sampler2DArrayShadow map, DEPTH_MAP depths, vec4 splits, vec4 texel, vec4 params,
                        vec4 origin, vec4 forward, vec3 p, vec3 n) {
    if (params.x < 0.5) return 1.0;
    float depth = dot(p - origin.xyz, forward.xyz);
    int c = depth < splits.x ? 0 : depth < splits.y ? 1 : depth < splits.z ? 2 : depth < splits.w ? 3 : 4;
    if (c > 3) return 1.0;
    mat4 projection = shadow_projection(c);
    vec4 s = projection * vec4(p + n * (texel[c] * 1.5), 1.0);
    vec3 q = s.xyz / s.w;
    vec2 uv = q.xy * 0.5 + 0.5;
    float radius = 1.0;
    if (params.z > 0.5 && c < 2) {
        // Estimate the penumbra from the mean separation of the blockers and receiver.
        // Convert orthographic depth to world units before scaling by the sun's angular radius.
        vec3 z = vec3(projection[0].z, projection[1].z, projection[2].z);
        float scale = max(length(z) * texel[c], 1e-7);
        float separation = 0.0, count = 0.0;
        for (int i = 0; i < 4; ++i) {
            vec2 tap = vec2(i & 1, i >> 1) * 2.0 - 1.0;
            float gap = q.z - DEPTH_READ(depths, vec3(uv + tap * (2.0 * params.y), float(c)));
            if (gap > scale * 2.5) {
                separation += gap;
                count += 1.0;
            }
        }
        float spread = separation / (scale * max(count, 1.0));
        float fade = 1.0 - smoothstep(splits.y * 0.8, splits.y, depth);
        radius = mix(1.0, clamp(0.72 + spread * 0.012, 0.72, 2.3), fade);
    }
    float visibility = shadow_pcf(map, uv, float(c), q.z, params.y * radius);
    if (params.w > 0.0 && c < 2) {
        // A fixed outer ring keeps the soft edge stable as the camera moves. Ease it
        // out before the third cascade and where blocker filtering is already wider.
        float weight = params.w * (1.0 - smoothstep(0.7 * splits.y, splits.y, depth)) *
                       (1.0 - smoothstep(1.0, 2.0, radius));
        vec2 tap = vec2(1.65, 1.65) * params.y;
        float ring = texture(map, vec4(uv + tap, float(c), q.z)) +
                     texture(map, vec4(uv - tap, float(c), q.z)) +
                     texture(map, vec4(uv + vec2(tap.x, -tap.y), float(c), q.z)) +
                     texture(map, vec4(uv + vec2(-tap.x, tap.y), float(c), q.z));
        visibility = mix(visibility, ring * 0.25, 0.45 * weight);
    }
    return mix(visibility, 1.0, smoothstep(splits.w * 0.85, splits.w, depth));
}

// The zone lights' shadows (render/point_shadows.h). The face a direction `d` from the light falls on (0..5: +x,
// -x, +y, -y, +z, -z) and the point on it, -1..1 each way: the face's other two axes over the distance along its
// own, times `scale` (kPointShadowFaceScale). render::point_shadow_face is the same.
uint point_shadow_face(vec3 d, float scale, out vec2 ndc) {
    vec3 a = abs(d);
    if (a.x >= a.y && a.x >= a.z) {
        ndc = d.yz / max(a.x, 1e-6) * scale;
        return d.x >= 0.0 ? 0u : 1u;
    }
    if (a.y >= a.z) {
        ndc = d.xz / max(a.y, 1e-6) * scale;
        return d.y >= 0.0 ? 2u : 3u;
    }
    ndc = d.xy / max(a.z, 1e-6) * scale;
    return d.z >= 0.0 ? 4u : 5u;
}

// Drawing into face `face` of a light reaching `radius`: the clip position of a point `d` from the light, its x and
// y point_shadow_face's; depth is clipped from a quarter unit out to the radius (the casters write their distance).
vec4 point_shadow_clip(vec3 d, uint face, float scale, float radius) {
    float along = face == 0u ? d.x : face == 1u ? -d.x : face == 2u ? d.y : face == 3u ? -d.y : face == 4u ? d.z : -d.z;
    vec2 xy = face < 2u ? d.yz : face < 4u ? d.xz : d.xy;
    const float kNear = 0.25;
    return vec4(xy * scale, (along - kNear) * radius / max(radius - kNear, 1e-3), along);
}

// How much of the light at `light` (its position and radius), shadowed entry `i` (-1 none: 1), reaches world point
// `p` (normal `n`) past what stands between: 1 lit, 0 in shadow. The point moves 1.5 texels along the normal, towards
// the light's side, first; a 3 x 3 grid of hardware-filtered comparisons softens the edge (shadow_pcf). The slot's
// strength fades the shadow in and out.
float point_shadow_at(sampler2DArrayShadow map, vec4 params, int i, vec4 light, vec3 p, vec3 n) {
    if (i < 0) return 1.0;
    vec3 data = point_shadow_data(i);
    if (data.y == 0.0) return 1.0;
    vec3 d = p - light.xyz;
    float dist = length(d);
    // A texel's world size there: the face spans twice the distance along its axis.
    float texel = 2.0 * dist * params.y / params.z;
    // Further along the normal the more the surface turns from the light (where acne starts).
    float facing = abs(dot(n, d)) / max(dist, 1e-4);
    vec3 q = d + n * (dot(n, d) <= 0.0 ? 1.0 : -1.0) * texel * (1.5 + 2.5 * (1.0 - facing));
    vec2 ndc;
    uint face = point_shadow_face(q, params.z, ndc);
    float ref = (length(q) - texel * 1.5) / data.z;
    if (ref >= 1.0) return 1.0; // past the cube's reach it holds nothing
    float layer = data.x + float(face);
    return mix(1.0, shadow_pcf(map, ndc * 0.5 + 0.5, layer, ref, params.y), data.y);
}

// A scene light's shadow (its entry in color.w, render::tag_shadowed_lights).
float scene_light_shadow(sampler2DArrayShadow map, vec4 params, PointLightGpu l, vec3 p, vec3 n) {
    return point_shadow_at(map, params, int(l.color.w + 0.5) - 1, l.position_radius, p, n);
}

// The lamps' shadows on the grass and the plants (lawn.vert, flora.vert): looked up once a blade or plant, this far
// over its root, clear of ground a little higher than the slope it stands on. They fade out between these distances
// from the camera, so no line shows where they end.
const float kPlantShadowLift = 0.5;
const float kPlantShadowFade = 60.0;
const float kPlantShadowEnd = 90.0;

// The share of a lamp's shadow a plant takes at distance `d` from the camera: 1 near, 0 from kPlantShadowEnd.
float plant_shadow_share(float d) {
    return 1.0 - smoothstep(kPlantShadowFade, kPlantShadowEnd, d);
}

// Scene light `l`'s light `c` on a plant rooted at `root`, less `share` (plant_shadow_share) of what its shadow takes.
// No lookup where the light adds nothing, has no shadow, or the plant is too far off.
vec3 plant_shadowed_light(vec3 c, sampler2DArrayShadow map, vec4 params, PointLightGpu l, vec3 root, float share) {
    if (share <= 0.0 || l.color.w < 0.5 || c == vec3(0.0)) return c;
    const vec3 up = vec3(0.0, 0.0, 1.0);
    return c * mix(1.0, scene_light_shadow(map, params, l, root + up * kPlantShadowLift, up), share);
}

// Scene light `i`'s radius squared (SceneLighting::light_reach, filled with it in make_scene_lighting; 0 none), from
// the light_reach array of `block`.
#define scene_light_reach(block, i) (block).light_reach[(i) >> 2][(i) & 3]

// How much scene light `l` lights a pixel at `p` of normal `sn`: its facing (modern_light_facing), and `dist2` its
// squared distance. 0 out of its squared reach `reach` (scene_light_reach), at the cost of a distance and a compare.
float scene_light_facing(PointLightGpu l, float reach, vec3 p, vec3 sn, float wrap, out float dist2) {
    vec3 d = l.position_radius.xyz - p;
    dist2 = dot(d, d);
    if (dist2 >= reach) return 0.0;
    return modern_light_facing(d, dist2, sn, wrap);
}

// Scene light `l` (number `i`), its light `c` at the pixel, into the sums as add_scene_light takes it, stopped where
// something stands in its way: the shadow looked up at `shadow_p`, normal `shadow_n`.
void add_shadowed_scene_light(inout vec3 light, inout vec3 carried_sum, inout vec3 carried_top, vec4 carried, int i,
                              PointLightGpu l, vec3 c, sampler2DArrayShadow map,
                              vec4 params, vec3 shadow_p, vec3 shadow_n) {
    add_scene_light(light, carried_sum, carried_top, carried, i,
                    c * scene_light_shadow(map, params, l, shadow_p, shadow_n));
}

// Scene light `l` (number `i`) into the sums, shadowed: the same light as point_light_modern, rejected first on its
// squared reach `reach` (scene_light_facing), and a surface facing away costs no colour or shadow. A light that
// reaches and faces adds as before (a colour that came out 0 all the same adds 0 x the shadow, which leaves every sum
// as it was). `p` and `sn` are lit, `shadow_p` and `shadow_n` are what the shadow is looked up at.
void add_modern_scene_light(inout vec3 light, inout vec3 carried_sum, inout vec3 carried_top, vec4 carried, int i,
                            PointLightGpu l, float reach, vec3 p, vec3 sn, float wrap, sampler2DArrayShadow map,
                            vec4 params, vec3 shadow_p, vec3 shadow_n) {
    float dist2;
    float lambert = scene_light_facing(l, reach, p, sn, wrap, dist2);
    if (lambert <= 0.0) return;
    add_shadowed_scene_light(light, carried_sum, carried_top, carried, i, l, modern_light_color(l, dist2, lambert),
                             map, params, shadow_p, shadow_n);
}

// The same for a character's pixel, `even` of the light's facing lifted to 1 (shaders/carried_even.glsl: a carried light
// at the character lights it evenly). `even` 0 is add_modern_scene_light itself.
void add_modern_scene_light(inout vec3 light, inout vec3 carried_sum, inout vec3 carried_top, vec4 carried, int i,
                            PointLightGpu l, float reach, vec3 p, vec3 sn, float wrap, sampler2DArrayShadow map,
                            vec4 params, vec3 shadow_p, vec3 shadow_n, float even) {
    float dist2;
    float lambert = scene_light_facing(l, reach, p, sn, wrap, dist2);
    if (dist2 >= reach) return;
    lambert = mix(lambert, 1.0, even);
    if (lambert <= 0.0) return;
    add_shadowed_scene_light(light, carried_sum, carried_top, carried, i, l, modern_light_color(l, dist2, lambert),
                             map, params, shadow_p, shadow_n);
}

// How far above a point the cover map's top surface still shelters it (render/cover_map.h kShelterReach). Higher up,
// it is a tower's top or an ornament floating over a square (freeportwest's academy), not a roof over the point.
const float kShelterReach = 250.0;

// Whether the sky is open above world point `p` (render/cover_map.h; the SceneLighting cover fields): 1 open, 0 under
// something the cover map holds within kShelterReach. A point a little under the top surface still counts as on it;
// a 2 x 2 grid of hardware-filtered comparisons softens the edge. Outside the map, or with no map, everything is open.
float sky_open(sampler2DArrayShadow map, vec4 cover, vec4 params, float texel, vec3 p) {
    if (params.y < 0.5) return 1.0;
    vec2 uv = (p.xy - cover.xy) * cover.z;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return 1.0;
    float z = (cover.w - p.z - 2.0) * params.x;
    if (z <= 0.0) return 1.0;
    float reach = max((cover.w - p.z - kShelterReach) * params.x, 0.0);
    float sum = 0.0;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) {
            vec2 at = uv + (vec2(x, y) - 0.5) * texel;
            sum += min(SHADOW_COMPARE(map, vec4(at, 4.0, z)) + 1.0 - SHADOW_COMPARE(map, vec4(at, 4.0, reach)), 1.0);
        }
    return sum * 0.25;
}

// How deep world point `p` lies under the water the water map (render/cover_map.h; the shadow map's layer 5, read
// as depths) shows above it, in world units: 0 with no water above it, outside the map or with no map. The map fades
// out over the last tenth of its reach (`edge`, 1 inside).
float water_depth(DEPTH_MAP map, vec4 cover, vec4 params, vec3 p, out float edge) {
    edge = 0.0;
    if (params.z < 0.5) return 0.0;
    vec2 uv = (p.xy - cover.xy) * cover.z;
    vec2 inside = min(uv, 1.0 - uv);
    if (min(inside.x, inside.y) <= 0.0) return 0.0;
    float d = DEPTH_READ(map, vec3(uv, 5.0));
    if (d >= 1.0) return 0.0;
    edge = smoothstep(0.0, 0.1, min(inside.x, inside.y));
    return max(cover.w - d / params.x - p.z, 0.0);
}

float caustic_hash(vec2 p) {
    p = fract(p * vec2(0.1031, 0.1030));
    p += dot(p, p.yx + 33.33);
    return fract((p.x + p.y) * p.x);
}

// Smooth value noise, 0..1.
float caustic_noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return mix(mix(caustic_hash(i), caustic_hash(i + vec2(1, 0)), u.x),
               mix(caustic_hash(i + vec2(0, 1)), caustic_hash(i + vec2(1, 1)), u.x), u.y);
}

// Caustics: the sunlight the waves focus on what lies under them, a web of bright lines drifting and changing, at
// world point `p` (xy) and time `t`. Two ridged noise fields over a slowly warped plane, their crests where the noise
// crosses its middle; 0 .. about 2. The ridges lie in 0 .. 1; max says so to FXC, which warns of a pow of a negative
// value (X3571) where it cannot prove the base is not one.
float caustics(vec2 p, float t) {
    vec2 q = p * 0.07;
    q += 0.8 * vec2(caustic_noise(q * 0.6 + vec2(t * 0.05, 0.0)), caustic_noise(q * 0.6 + vec2(5.2, -t * 0.04)));
    float a = max(1.0 - abs(caustic_noise(q + vec2(t * 0.13, t * 0.07)) * 2.0 - 1.0), 0.0);
    float b = max(1.0 - abs(caustic_noise(q * 1.43 + vec2(3.7 - t * 0.09, t * 0.11)) * 2.0 - 1.0), 0.0);
    return pow(a, 7.0) + pow(b, 7.0);
}

// Under water (the water map over world point `p`): how the sun's (or moon's) light that reaches `p` compares with the
// light above (`sun`, the factor for the sun term) and the sky's (`sky`): both absorbed with the depth, and the sun's
// gathered by the waves into the caustics' web, 0.3 of it between the lines and up to about 4 times on them, its
// pattern taken where the light entered the surface. 1 and 1 out of the water.
void underwater_light(DEPTH_MAP map, vec4 cover, vec4 params, vec3 p, vec4 to_light, float t, out float sun,
                      out float sky) {
    sun = 1.0;
    sky = 1.0;
    float edge;
    float depth = water_depth(map, cover, params, p, edge);
    if (depth <= 0.05) return;
    float under = smoothstep(0.05, 1.5, depth) * edge;
    float c = to_light.z > 0.05 ? caustics(p.xy + to_light.xy / to_light.z * depth, t) : 0.0;
    sun = mix(1.0, (0.3 + 1.8 * c) * exp(-depth * 0.03), under);
    sky = mix(1.0, exp(-depth * 0.015), under);
}

// Under water (the camera under the water map's surface): the light shafts in the water between the camera and `p`,
// where the sun (`to_light`, `light`) comes down through the waves. Eight steps along the view, each lit as much as
// a slow pattern of the surface above lets light in where the ray to the sun meets it, fading with the depth there
// and the distance from the eye, strongest looking towards the sun; tinted by `water` (the haze colour under water). `jitter` (0..1, per pixel) offsets
// the steps, so their spacing does not show as bands.
vec3 underwater_shafts(DEPTH_MAP map, vec4 cover, vec4 params, vec3 camera, vec3 p, vec4 to_light, vec4 light,
                       vec3 water, float t, float jitter) {
    float edge;
    float camera_depth = water_depth(map, cover, params, camera, edge);
    if (to_light.z <= 0.05 || camera_depth <= 0.0) return vec3(0.0);
    // Past the map's reach the surface is taken to go on level with the one over the camera.
    float surface = camera.z + camera_depth;
    vec3 d = p - camera;
    float len = min(length(d), 160.0);
    vec3 dir = d / max(length(d), 1e-4);
    float sum = 0.0;
    for (int i = 0; i < 8; ++i) {
        float s = (float(i) + jitter) / 8.0 * len;
        vec3 q = camera + dir * s;
        float e;
        float h = water_depth(map, cover, params, q, e);
        h = mix(max(surface - q.z, 0.0), h, e);
        if (h <= 0.0) continue;
        vec2 entry = q.xy + to_light.xy / to_light.z * h;
        float beam = caustic_noise(entry * 0.06 + vec2(t * 0.03, -t * 0.02));
        beam = smoothstep(0.5, 0.8, beam);
        sum += beam * exp(-h * 0.025) * exp(-s * 0.012);
    }
    // Water scatters mostly forward: the shafts show most looking towards the sun.
    float toward = max(dot(dir, to_light.xyz), 0.0);
    float phase = 0.35 + 2.0 * toward * toward * toward;
    return light.rgb * (water + 0.15) * (sum / 8.0 * len * 0.006 * phase);
}

// The wind's push on a vertex of a plant (render/zone_renderer.cpp, ZoneRenderer::build): `sway` xy the plant's foot,
// z how far this vertex bends at full strength (world units, 0 at the roots), w how much it flutters (its leaves).
// `wind` is SceneLighting::wind. The plant leans with the wind, rocks as gusts roll across the zone in the wind's
// direction, and its leaves shiver on their own.
// An instanced replacement model's placement (render/zone_renderer.cpp GpuInstance; the zone's own geometry has the
// identity, which leaves every value as it is): a point moved by the rows of its 3 x 4 transform, a normal by the
// normal matrix's rows, and a plant's sway (sway_plant measured it in the model's own space, its foot at the origin)
// to where the placement stands, its distances scaled with it.
vec3 instance_point(vec3 p, vec4 row0, vec4 row1, vec4 row2) {
    vec4 h = vec4(p, 1.0);
    return vec3(dot(row0, h), dot(row1, h), dot(row2, h));
}
vec3 instance_normal(vec3 n, vec4 row0, vec4 row1, vec4 row2) {
    vec3 m = vec3(dot(row0.xyz, n), dot(row1.xyz, n), dot(row2.xyz, n));
    return dot(m, m) > 0.0 ? normalize(m) : n;
}
// A tangent (assets/mesh_tangents.h) through an instance's placement: its direction by the placement's own rows (not
// the normal's), its handedness turned where the placement mirrors. None stays none.
vec4 instance_tangent(vec4 t, vec4 row0, vec4 row1, vec4 row2) {
    if (abs(t.w) < 0.5) return vec4(0.0);
    vec3 d = vec3(dot(row0.xyz, t.xyz), dot(row1.xyz, t.xyz), dot(row2.xyz, t.xyz));
    float l2 = dot(d, d);
    if (!(l2 > 0.0)) return vec4(0.0);
    float det = dot(row0.xyz, cross(row1.xyz, row2.xyz));
    return vec4(d * inversesqrt(l2), det < 0.0 ? -t.w : t.w);
}
vec4 instance_sway(vec4 sway, vec4 row0, vec4 row1, float scale) {
    return vec4(sway.xy + vec2(row0.w, row1.w), sway.zw * scale);
}

// A flag's cloth rippling from its pole to its free edge (render/zone_geometry.h wave_flag, whose `sway` has z below 0):
// x how far the point goes across the cloth, yz that distance's slope along the cloth and up it, w the share of its
// length the cloth draws back towards the pole, so the ripple does not stretch it. Two waves, the larger 1.4 to the
// cloth's length, their height growing from nothing at the pole; a large flag's go slower. The wind's strength and
// gusts raise and hurry them. render/zone_build.cpp sway_reach bounds it.
// `cloth` and `run` are the scene's cloth and cloth_run. A pace may change only by such a sum: the seconds times the wind
// or the setting of now would throw the waves about as it changes. The gusts' share is summed here: `hurry` is the
// integral over time of sin x sin in `gust`, which is taken at the pole for the whole cloth.
vec4 banner_wave(vec3 p, vec4 sway, vec4 wind, float t, vec4 cloth, vec4 run);
vec4 flag_wave(vec3 p, vec4 sway, vec4 wind, float t, vec4 cloth, vec4 run) {
    if (sway.z <= -2.0) return banner_wave(p, sway, wind, t, cloth, run);
    float size = max(sway.w, 1e-3), s = min(-sway.z, 1.0);
    float phase = (length(sway.xy) - 1.0) * 6.2832;
    vec2 across = normalize(sway.xy);
    float roll = dot(p.xy - vec2(across.y, -across.x) * (s * size), wind.xy) * 0.012;
    float gust = 0.5 + 0.5 * sin(t * 0.9 - roll) * sin(t * 0.37 - roll * 0.6 + 1.3);
    float hurry = sin(t * 0.53 - roll * 0.4 - 1.3) / 1.06 - sin(t * 1.27 - roll * 1.6 + 1.3) / 2.54;
    float high = cloth.x * (0.046 + 0.035 * wind.z * (0.6 + wind.w * gust));
    float pace = (run.x + 0.5 * cloth.y * wind.w * hurry) * clamp(3.4 * sqrt(24.0 / size), 1.7, 6.8);
    float up = p.z / size;
    float a = 8.8 * s - pace + phase + 0.8 * up;
    float b = 14.5 * s - 1.7 * pace + 2.1 * phase - 1.1 * up;
    float grow = s * (1.6 - 0.6 * s);
    float wave = 0.78 * sin(a) + 0.22 * sin(b);
    float along = (1.6 - 1.2 * s) * wave + grow * (6.864 * cos(a) + 3.19 * cos(b));
    float rise = grow * (0.624 * cos(a) - 0.242 * cos(b));
    float slope = 8.8 * high;
    float drawn = 1.0 - inversesqrt(1.0 + 0.21 * slope * slope);
    return vec4(size * high * grow * wave, high * along, high * rise, drawn * s);
}
// The same of a cloth hanging by its top edge: a slow swing, and ripples running down it. yz as flag_wave's; w the share
// of its height the cloth lifts. It keeps to the room it has on either side, and one with little open air about it only
// stirs (render/zone_geometry.h wave_flag packs both into `sway`; render/cloth_room.h measures them).
vec4 banner_wave(vec3 p, vec4 sway, vec4 wind, float t, vec4 cloth, vec4 run) {
    float size = max(sway.w, 1e-3);
    float spare = length(sway.xy) - 1.0, open = floor(spare);
    float phase = (spare - open) * 6.2832;
    open = (open + 1.0) * 0.125;
    float code = -sway.z - 2.0, sides = floor(code * 0.5);
    float s = min(code - 2.0 * sides, 1.0);
    float back = floor(sides / 16.0), front = sides - 16.0 * back;
    float lean = 0.006 * (front - back), swing = 0.006 * (front + back);
    vec2 across = normalize(sway.xy);
    // The gusts reach the whole cloth at once.
    float roll = dot(p.xy, across) * dot(across, wind.xy) * 0.012;
    float gust = 0.5 + 0.5 * sin(t * 0.9 - roll) * sin(t * 0.37 - roll * 0.6 + 1.3);
    float hurry = sin(t * 0.53 - roll * 0.4 - 1.3) / 1.06 - sin(t * 1.27 - roll * 1.6 + 1.3) / 2.54;
    // At most 1, whatever the setting: all the room it has.
    float push = min(cloth.z * open * (0.3 + 0.37 * open * wind.z * (0.5 + wind.w * gust)), 1.0);
    float pace = (run.y + open * (run.z + 0.5 * cloth.w * wind.w * hurry)) * clamp(1.5 * sqrt(20.0 / size), 0.9, 3.0);
    float a = s - pace + phase;
    float b = 7.0 * s - 2.4 * pace + 2.1 * phase + 1.7 * dot(p.xy, vec2(across.y, -across.x)) / size;
    float grow = s * (1.3 - 0.3 * s);
    float moved = lean + swing * (0.6 * sin(a) + 0.4 * sin(b));
    float down = (1.3 - 0.6 * s) * moved + grow * swing * (0.6 * cos(a) + 2.8 * cos(b));
    float slope = push * (abs(lean) + 2.2 * swing);
    return vec4(size * push * grow * moved, push * grow * swing * 0.68 * cos(b), -push * down, 0.2 * slope * slope * s);
}
// The normal `n` of a point the wind moves: a flag's turns with its ripple, on the side of the cloth it is on. A
// plant's stays.
vec3 wind_normal(vec3 p, vec3 n, vec4 sway, vec4 wind, float t, vec4 cloth, vec4 run) {
    if (wind.z <= 0.0 || sway.z >= 0.0) return n;
    vec2 across = normalize(sway.xy);
    vec4 wave = flag_wave(p, sway, wind, t, cloth, run);
    vec3 turned = normalize(vec3(across - vec2(across.y, -across.x) * wave.y, -wave.z));
    return dot(n.xy, across) < 0.0 ? -turned : turned;
}

vec3 wind_offset(vec3 p, vec4 sway, vec4 wind, float t, vec4 cloth, vec4 run) {
    if (wind.z > 0.0 && sway.z < 0.0) {
        vec2 across = normalize(sway.xy);
        vec4 wave = flag_wave(p, sway, wind, t, cloth, run);
        if (sway.z <= -2.0) return vec3(across * wave.x, wave.w * sway.w);
        return vec3(across * wave.x - vec2(across.y, -across.x) * (wave.w * sway.w), 0.0);
    }
    if (wind.z <= 0.0 || sway.z + sway.w <= 0.0) return vec3(0.0);
    float phase = fract(dot(sway.xy, vec2(0.0131, 0.0173))) * 6.2832;
    float roll = dot(sway.xy, wind.xy) * 0.012;
    float gust = 0.5 + 0.5 * sin(t * 0.9 - roll) * sin(t * 0.37 - roll * 0.6 + 1.3);
    float rock = 0.25 * sin(t * 1.7 + phase) + 0.1 * sin(t * 3.3 + phase * 2.1);
    vec2 lean = wind.xy * wind.z * (0.35 + wind.w * gust + rock) * sway.z;
    float shiver = sin(t * 9.0 + dot(p, vec3(0.73, 1.11, 0.57))) * sin(t * 4.3 + dot(p, vec3(1.37, 0.41, 0.93)));
    vec3 leaf = vec3(wind.xy * 0.6 + vec2(-wind.y, wind.x) * 0.3, 0.4) * shiver * sway.w * wind.z * (0.5 + gust);
    // Leaning, it dips a little, so the plant keeps its length.
    float dip = dot(lean, lean) / max(sway.z * 12.0, 1.0);
    return vec3(lean, -dip) + leaf;
}

// What apply_haze's last call let through of the surface: the haze's transmittance times the water's absorption
// (ao_share.glsl).
vec3 g_haze_through = vec3(1.0);

// The modern mode's haze (render/scene_lighting.h set_haze) over a lit colour at world point `p`: transmittance
// exp(-3.5 (d / length)^2), thinner for points above the camera, towards the haze colour with a glow around the sun.
// Under water (haze.z 2, set_underwater) the light is also absorbed on the way, red first, then green, then blue.
vec3 apply_haze(vec3 color, vec3 p, vec4 camera, vec4 haze, vec4 haze_color, vec4 to_light, vec4 light, vec4 detail, float time) {
    if (haze.z < 0.5) return color;
    vec3 d = p - camera.xyz;
    float dist = length(d);
    vec3 absorbed = vec3(1.0);
    if (haze.z > 1.5) {
        absorbed = exp(-dist * vec3(0.018, 0.006, 0.004));
        color *= absorbed;
    }
    float x = dist * haze.x;
    float tau = 3.5 * x * x * exp(-max(d.z, 0.0) * haze.y);
    // Integrate drifting pockets of mist in world space. Use the zone's
    // extinction distance and colour so clear weather stays clear.
    if (detail.y > 0.5 && detail.z > 0.5 && haze.z < 1.5) {
        float density = 0.0;
        float phase = time * (6.2831853 / 1024.0);
        vec2 drift = 1.8 * vec2(sin(phase * 3.0), cos(phase * 2.0));
        for (int i = 0; i < 3; ++i) {
            vec3 q = camera.xyz + d * ((float(i) + 0.5) / 3.0);
            float bank = caustic_noise(q.xy * 0.012 + drift);
            density += smoothstep(0.43, 0.86, bank) * exp(-abs(q.z * 0.018 - bank));
        }
        tau += 0.22 * min(x, 1.0) * density;
    }
    float t = exp(-tau);
    g_haze_through = t * absorbed;
    vec3 dir = d / max(dist, 1e-4);
    float glow = pow(max(dot(dir, to_light.xyz), 0.0), 6.0) * haze.w;
    return mix(haze_color.rgb + light.rgb * glow * 0.25, color, t);
}
