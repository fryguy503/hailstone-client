// Shared by GLSL and HLSL. See portable_effects.cpp for the uniform layout.
// The driver supplies readShadow (point clamp), readMirror and readScene (linear clamp).
float grey(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

vec3 decodeColor(vec3 c) {
    c = max(c, 0.0);
    vec3 p = pow((c + 0.055) / 1.055, vec3(2.4, 2.4, 2.4));
    return mix(c / 12.92, p, step(0.04045, c));
}

vec3 bakedLight(vec3 c) {
    float y = grey(c);
    float scale = decodeColor(vec3(y, y, y)).r / max(0.0001, y);
    return mix(decodeColor(c), c * scale, 0.7);
}

#include "rhi_atmosphere.glsl"
#include "rhi_fx.glsl"

// Same cascade selection and normal offset as lighting.glsl. The atlas has
// no border texels. Clamp each tap to its tile so a neighbour cannot leak in.
float shadowAt(vec3 world, vec3 normal, float facing, bool blade) {
    float texel = env[1].w;
    if (texel <= 0.0 || facing <= 0.0) return 1.0;
    float distanceAlongView = dot(world - env[0].xyz, env[12].xyz);
    vec4 splits = env[10];
    if (distanceAlongView >= splits.w) return 1.0;
    int c = distanceAlongView < splits.x ? 0 : distanceAlongView < splits.y ? 1 : distanceAlongView < splits.z ? 2 : 3;
    vec4 p = vec4(world + normal * (1.5 * env[11][c]), 1.0);
    int row = 52 + c * 3;
    vec3 ndc = vec3(dot(env[row], p), dot(env[row + 1], p), dot(env[row + 2], p));
    if (max(abs(ndc.x), abs(ndc.y)) >= 1.0 || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;
    float depth = ndc.z - max(0.000001, env[13][c] * 0.15);
    vec2 origin = vec2(float(c & 1), float(c >> 1)) * 0.5;
    vec2 uv = origin + ndc.xy * vec2(0.25, -0.25) + 0.25;
    vec2 low = origin + 0.5 * texel;
    vec2 high = origin + 0.5 - 0.5 * texel;
    if (blade) {
        // lawn.frag and flora.frag use a single bilinear comparison sample.
        // Reconstruct it from the portable point sampler inside this cascade.
        vec2 base = floor(uv / texel - 0.5) + 0.5;
        vec2 f = uv / texel - base;
        vec2 a = clamp(base * texel, low, high);
        vec2 b = clamp((base + 1.0) * texel, low, high);
        float lo = mix(step(depth, readShadow(a)), step(depth, readShadow(vec2(b.x, a.y))), f.x);
        float hi = mix(step(depth, readShadow(vec2(a.x, b.y))), step(depth, readShadow(b)), f.x);
        return mix(mix(lo, hi, f.y), 1.0, smoothstep(0.85 * splits.w, splits.w, distanceAlongView));
    }
    // A three-tap separable tent, centred to sub-texel precision.
    vec2 f = fract(uv / texel) - 0.5;
    vec2 center = uv - texel * f;
    float visibility = 0.0;
    for (int i = -1; i <= 1; ++i) {
        for (int j = -1; j <= 1; ++j) {
            vec2 tap = vec2(float(i), float(j));
            vec2 weight = max(1.5 - abs(tap - f), 0.0);
            vec2 coord = clamp(center + texel * tap, low, high);
            visibility += weight.x * weight.y * step(depth, readShadow(coord));
        }
    }
    visibility /= (2.5 - abs(f.x)) * (2.5 - abs(f.y));
    return mix(visibility, 1.0, smoothstep(0.85 * splits.w, splits.w, distanceAlongView));
}

vec3 skyColor(vec3 ray) {
    float up = clamp(ray.z, 0.0, 1.0);
    float sun = max(dot(ray, env[1].xyz), 0.0);
    vec3 zenith = env[3].rgb * vec3(0.34, 0.66, 1.15);
    vec3 c = mix(env[5].rgb, zenith, 1.0 - exp(-up * 3.5));
    c += env[2].rgb * (0.08 * pow(sun, 8.0) + 0.23 * pow(sun, 120.0)
                      + 5.0 * smoothstep(0.99981, 0.99986, sun));
    return c * (1.0 - 0.56 * env[49].w) + env[4].w;
}

// zone.frag's noise_grad, keeping only the two slope components.
vec2 waterGradient(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float a = hash12(i), b = hash12(i + vec2(1.0, 0.0));
    float c = hash12(i + vec2(0.0, 1.0)), d = hash12(i + 1.0);
    return du * (vec2(b - a, c - a) + (a - b - c + d) * u.yx);
}

// Match wind_at and zone.frag's twelve overlapping waves. Stop once the
// wavelength falls below four pixels, including for the distant horizon.
vec2 waterSlope(vec2 p, float t, float footprint) {
    if (footprint >= 4.5) return vec2(0.0, 0.0);
    float heading = 0.8 + 0.5 * sin(t * 0.011) + 0.2 * sin(t * 0.037 + 1.0);
    vec2 wind = vec2(cos(heading), sin(heading));
    vec2 across = vec2(-wind.y, wind.x);
    vec2 q = p + 10.0 * vec2(fxNoise(p * 0.033 + vec2(t * 0.01, 3.1)),
                              fxNoise(p * 0.031 + vec2(7.7, -t * 0.012)));
    float gust = smoothstep(0.25, 0.8, fxNoise(p * 0.035 - wind * t * 0.06));
    vec2 slope = vec2(0.0, 0.0);
    for (int i = 0; i < 12; ++i) {
        float fi = float(i);
        float len = 18.0 * pow(0.73, fi);
        if (footprint * 4.0 >= len) break;
        float angle = (fract(fi * 0.618034 + 0.31) - 0.5) * 2.4 + (i % 4 == 3 ? 1.4 : 0.0);
        vec2 d = wind * cos(angle) + across * sin(angle);
        float k = 6.2831853 / len;
        float fade = 1.0 - smoothstep(0.25, 1.0, footprint * 4.0 / len);
        float steep = 0.05 * pow(0.95, fi) * mix(mix(0.35, 1.6, gust), 1.0, smoothstep(2.0, 8.0, len));
        float phase = k * dot(d, q) - sqrt(16.0 * k) * t + hash12(vec2(fi, 17.0)) * 6.2831853;
        slope += d * (steep * cos(phase) * fade);
    }
    if (footprint < 0.5) {
        float chop = (1.0 - smoothstep(0.1, 0.5, footprint)) * mix(0.3, 1.0, gust);
        vec2 a = waterGradient(p * 0.9 + wind * t * 0.8);
        vec2 b = waterGradient(p * 1.7 - across * t * 0.6 + 13.0);
        slope += (a * 0.9 + b * 1.7) * (0.012 * chop);
    }
    return slope * (0.55 + 0.7 * (0.3 + 0.7 * clamp(env[49].w, 0.0, 1.0)));
}

#ifdef HAILSTONE_WATER_CAPTURE
// zone.frag's opaque colour and depth pass with the RHI's forward depth.
// The depth clear value is 1. The colour and depth share a top-left origin.
vec2 waterUV(vec4 p) { return p.xy * vec2(0.5, -0.5) / max(0.0001, p.w) + 0.5; }

float floorDepth(vec2 uv) {
    float d = readOpaqueDepth(uv);
    return d < 1.0 ? -env[48].y / max(1e-7, -env[48].x - d) : 1e5;
}

vec3 refractedWater(vec3 world, vec3 normal, vec3 albedo, vec3 deep, float verticalView, float footprint,
                    out vec3 seen, out float vertical, out float rise) {
    vec4 p = waterClip(vec4(world, 1.0));
    vec2 uv = waterUV(p);
    float floor0 = floorDepth(uv);
    float thick = max(floor0 - p.w, 0.0);
    // Ignore silhouettes between us and the water when measuring bank slope.
    vec2 pair = vec2(thick * verticalView, floor0 < p.w ? 1.0 : 0.0);
    vec2 dx = dFdxFine(pair), dy = dFdyFine(pair);
    rise = length(vec2(dx.y == 0.0 ? dx.x : 0.0, dy.y == 0.0 ? dy.x : 0.0)) / max(footprint, 0.001);
    float distanceToEye = max(length(env[0].xyz - world), 0.001);
    vec2 offset = normal.xy * 0.05 * clamp(thick / 12.0, 0.0, 1.0) * clamp(30.0 / distanceToEye, 0.2, 1.0);
    vec2 bent = uv + offset;
    float floor1 = floorDepth(bent);
    if (floor1 < p.w) {
        bent = uv;
        floor1 = floor0;
    }
    thick = max(floor1 - p.w, 0.0);
    vertical = thick * verticalView;
    seen = readScene(bent);
    vec3 absorb = (1.0 - clamp(albedo * 2.0, 0.0, 1.0)) * 0.09 + 0.012;
    return mix(deep, seen, exp(-absorb * min(thick, 400.0)));
}

// Project the origin and direction once. The affine combination remains
// exact until the perspective divide, including during the five refinements.
vec3 waterReflection(vec3 world, vec3 ray, vec3 fallback) {
    vec4 start = waterClip(vec4(world + vec3(0.0, 0.0, 0.05), 1.0));
    vec4 direction = waterClip(vec4(ray, 0.0));
    float t = 1.0, previous = 0.0;
    for (int i = 0; i < 40; ++i) {
        vec4 p = start + direction * t;
        vec2 uv = waterUV(p);
        if (p.w <= 0.5 || min(uv.x, uv.y) < 0.0 || max(uv.x, uv.y) > 1.0) break;
        float z = floorDepth(uv);
        if (p.w > z) {
            if (p.w - z >= max(t - previous, 2.0) * 2.0) break;
            float lo = previous, hi = t;
            for (int j = 0; j < 5; ++j) {
                float mid = 0.5 * (lo + hi);
                vec4 q = start + direction * mid;
                if (q.w > floorDepth(waterUV(q))) hi = mid;
                else lo = mid;
            }
            p = start + direction * hi;
            uv = waterUV(p);
            // Reject hits across a silhouette, leaving the planar mirror in place.
            if (abs(p.w - floorDepth(uv)) > 0.2 + 0.006 * p.w) break;
            vec2 edge = min(uv, 1.0 - uv);
            return mix(fallback, readScene(uv), smoothstep(0.0, 0.08, min(edge.x, edge.y)));
        }
        previous = t;
        t = t * 1.15 + 1.0;
    }
    return fallback;
}

vec3 waterShore(vec3 world, vec3 color, vec3 lighting, vec3 seen, float vertical, float rise, float footprint) {
    float band = clamp(footprint * 2.0, 4.0, 10.0);
    float shore = (1.0 - smoothstep(0.0, band, vertical)) * smoothstep(0.015, 0.1, rise) *
                  (1.0 - smoothstep(1500.0, 3000.0, length(env[0].xyz - world)));
    if (shore > 0.0) {
        float t = env[0].w;
        float noise = fxNoise(world.xy * 0.9 + vec2(t * 0.15, t * 0.05)) * 0.6
                    + fxNoise(world.xy * 2.3 - vec2(t * 0.1, -t * 0.12)) * 0.4;
        float patches = smoothstep(0.8 - shore * 0.45, 0.95 - shore * 0.4, noise);
        float foam = mix(patches, 0.25, smoothstep(0.4, 2.0, footprint)) * shore;
        color = mix(color, lighting * 0.75, foam * 0.6);
    }
    return mix(seen, color, smoothstep(0.0, 0.5, vertical));
}
#endif

vec3 waterColor(vec3 world, vec3 viewDir, vec3 sampled, vec3 lighting, float shadow, inout float alpha) {
    // The last mip supplies the material colour, with some of the moving surface retained.
    vec3 albedo = decodeColor(mix(readWaterAverage(), sampled, 0.3));
    vec3 deep = albedo * lighting * 0.5;
    bool below = viewDir.z < 0.0;
    float footprint = length(fwidth(world.xy));
    vec2 slope = waterSlope(world.xy, env[0].w, footprint);
    vec3 n = normalize(vec3(-slope * (below ? 0.25 : 1.0), 1.0));
#ifdef HAILSTONE_WATER_CAPTURE
    alpha = 1.0;
    vec3 seen;
    float vertical, rise;
    vec3 body = refractedWater(world, n, albedo, deep, abs(viewDir.z), footprint, seen, vertical, rise);
#else
    vec3 body = deep;
#endif
    if (below) {
        // Snell's window above the swimmer. Outside the window the surface
        // reflects the dimmer water, never the sky or the planar reflection.
        vec3 r = refract(-viewDir, -n, 1.33);
        float window = smoothstep(0.0, 0.3, r.z);
        vec3 above = env[3].rgb * 1.6 + env[2].rgb * pow(max(dot(r, env[1].xyz), 0.0), 48.0) * 4.0;
        vec3 inside = env[21].z > 1.5 ? env[5].rgb * 0.55 : deep;
        return mix(inside, above * (0.75 + albedo * 0.5), window);
    }
    vec3 ray = reflect(-viewDir, n);
    ray = normalize(vec3(ray.xy, max(ray.z, 0.02)));
    float alignment = clamp(dot(ray, env[1].xyz), 0.0, 1.0);
    float h = grey(env[5].rgb), s = grey(env[3].rgb);
    vec3 zenith = s > 0.00001 ? env[3].rgb * (h * 0.8 / s) : env[5].rgb;
    vec3 reflected = mix(env[5].rgb, zenith, 0.75 * pow(smoothstep(0.0, 0.7, ray.z), 0.6));
    reflected += env[2].rgb * (pow(alignment, 8.0) * 0.06 + pow(alignment, 64.0) * 0.12) * min(h * 8.0, 1.0);
#ifdef HAILSTONE_WATER_CAPTURE
    // As in zone.frag, sample the actual sky only where the reflected
    // direction is on screen and the opaque depth is still clear.
    vec4 skyClip = waterClip(vec4(ray, 0.0));
    if (skyClip.w > 0.0001) {
        vec2 skyUV = waterUV(skyClip);
        vec2 edge = min(skyUV, 1.0 - skyUV);
        float coverage = smoothstep(0.0, 0.1, min(edge.x, edge.y));
        if (coverage > 0.0 && readOpaqueDepth(skyUV) >= 1.0)
            reflected = mix(reflected, readScene(skyUV), coverage);
    }
#endif
    if (env[6].y > 0.0 && abs(world.z - env[6].x) < 0.5) {
        vec4 p = vec4(world, 1.0);
        float w = dot(env[17], p);
        vec2 uv = vec2(dot(env[14], p), dot(env[15], p)) * vec2(0.5, -0.5) / max(0.001, w) + 0.5;
        uv += n.xy * 0.02;
        vec2 border = min(uv, 1.0 - uv);
        float valid = smoothstep(0.0, 0.05, min(border.x, border.y));
        if (w > 0.0 && valid > 0.0) {
#ifdef HAILSTONE_MIRROR_COVERAGE
            // The HDR mirror has full radiance and premultiplied coverage.
            vec4 plane = readCoveredMirror(uv);
            reflected = reflected * (1.0 - plane.a * valid) + plane.rgb * valid;
#else
            reflected = mix(reflected, readMirror(uv), valid);
#endif
        }
    }
    float fresnel = 0.02 + 0.98 * pow(1.0 - clamp(dot(n, viewDir), 0.0, 1.0), 5.0);
    alpha = max(alpha, fresnel);
    float glint = pow(alignment, 400.0) * 40.0 + pow(alignment, 60.0);
#ifdef HAILSTONE_WATER_CAPTURE
    if (env[6].y > 0.0) reflected = waterReflection(world, ray, reflected);
#endif
    vec3 color = mix(body, reflected, fresnel) + env[2].rgb * (glint * shadow);
#ifdef HAILSTONE_WATER_CAPTURE
    return waterShore(world, color, lighting, seen, vertical, rise, footprint);
#else
    return color;
#endif
}

vec4 shadeSurface(vec4 sampled, vec4 tint, vec3 world, vec4 normalSky, float kind) {
    bool mirror = kind > 16.0;
    if (mirror) kind -= 16.0;
    if (mirror && kind != 7.0 && kind != 8.0 && world.z < env[6].x - 0.04) discard;
    vec4 texel = sampled * tint;
    if (kind == 1.0 || kind == 6.0 || (kind == 4.0 && normalSky.w < 0.5))
        return vec4(decodeColor(texel.rgb) * (kind == 6.0 ? 2.5 : 1.0), texel.a);
    if (kind == 7.0) return vec4(atmosphereColor(normalize(world)), 1.0);
#ifndef HAILSTONE_SEPARATE_FX
    if (kind == 11.0 || kind == 12.0) return shadeFx(sampled, tint, world, normalSky, kind);
#endif
    if (kind == 13.0) return vec4(ridgeColor(world, normalSky, tint.r), 1.0);
    if (kind == 8.0) return vec4(decodeColor(texel.rgb) * (env[3].rgb + env[2].rgb * 0.32), texel.a);
    vec3 delta = env[0].xyz - world;
    float distanceToEye = max(length(delta), 0.001);
    vec3 viewDir = delta / distanceToEye;
    vec3 n = normalSky.xyz;
    n = dot(n, n) > 0.00001 ? normalize(n) : vec3(0.0, 0.0, 1.0);
    // Classic zones use coincident upper and lower sheets for a lake.
    // Both are visible in a two-sided pass. Light the surface from above
    // regardless of which sheet wins, as waterColor does for the waves.
    if (kind == 3.0 && n.z < -0.6) n = -n;
    bool foliage = kind == 5.0;
    bool lawn = foliage && normalSky.w > 1.5;
    bool plant = foliage && normalSky.w < -0.5;
    vec3 face = n;
    if (lawn || plant) n = vec3(0.0, 0.0, 1.0);
    float facing = dot(n, env[1].xyz);
    facing = foliage ? abs(facing) * 0.75 + 0.25 : max(facing, 0.0);
    if (plant) facing = clamp(env[1].z * 0.6 + 0.4, 0.0, 1.0);
    vec3 ambient = mix(env[4].rgb, env[3].rgb, 0.5 + 0.5 * n.z) + env[19].rgb;
    vec3 biasNormal = dot(n, env[1].xyz) < 0.0 && !(lawn || plant) ? -n : n;
    float shadow = shadowAt(world, biasNormal, facing, lawn || plant);
#ifdef HAILSTONE_CLOUD_SHADE
    // Project to the same six-kilometre field as zone.frag's cloud_light_at.
    if (postSettings.x > 0.0 && env[1].z > 0.02) {
        vec2 uv = 0.5 + (delta.z * env[1].xy / max(env[1].z, 0.1) - delta.xy) / 6000.0;
        float edge = max(abs(uv.x - 0.5), abs(uv.y - 0.5));
        float weight = (1.0 - smoothstep(0.4, 0.5, edge)) * smoothstep(0.02, 0.18, env[1].z);
        shadow *= mix(1.0, cloudShade.SampleLevel(linearClamp, uv, 0.0).r, 0.35 * weight);
    }
#endif
    vec3 sunlight = env[2].rgb * ((lawn ? 0.0 : facing) * shadow);
    bool region = kind == 2.0 || kind == 3.0;
    float sky = region ? normalSky.w : 1.0;
    vec3 baked = region ? tint.rgb * env[2].w : vec3(0.0, 0.0, 0.0);
    if (min(min(tint.r, tint.g), min(tint.b, sky)) > 0.998) baked *= 0.0;
    vec3 lighting = bakedLight(baked + env[18].rgb) + sky * (ambient + sunlight + env[4].w);
    bool smoke = kind == 14.0;
    if (smoke) lighting = mix(env[4].rgb, env[3].rgb, 0.65) + env[2].rgb * 0.3 + decodeColor(env[18].rgb);
    vec3 held = vec3(0.0, 0.0, 0.0);
    vec3 brightest = held;
    for (int i = 0; i < min(13, int(env[9].x)); ++i) {
        vec4 lamp = env[22 + i * 2];
        vec3 v = lamp.xyz - world;
        float d2 = max(dot(v, v), 0.0001);
        float r2 = lamp.w * lamp.w;
        if (d2 < r2) {
            float q = d2 / r2;
            float core = clamp(lamp.w * 0.2, 8.0, 16.0);
            float a = (1.0 - q) * core * core / (core * core + d2);
            float diffuse = max(0.0, dot(n, v) * inversesqrt(d2));
            vec3 pool = env[23 + i * 2].rgb * a * (smoke ? 0.2 : 0.15 + 0.85 * diffuse);
            if (i < int(env[9].z)) {
                held += pool;
                brightest = max(brightest, pool);
            } else lighting += pool;
        }
    }
    lighting += mix(brightest, held, env[9].w);
    vec3 albedo;
    if (lawn) {
        // As in lawn.frag, the grass inherits ground hue, with warmer
        // tips and less saturation and contrast in the distance.
        bool meadow = normalSky.w > 3.5;
        float up = clamp(normalSky.w - (meadow ? 4.0 : 2.0), 0.0, 1.0);
        float distant = smoothstep(40.0, 250.0, distanceToEye);
        vec3 ground = decodeColor(tint.rgb);
        float lum = max(grey(ground), 0.0001);
        ground = mix(vec3(lum, lum, lum), ground, mix(0.98, 0.74, distant)) * (clamp(lum, 0.045, 0.1) / lum);
        float shade = tint.a * 1.5;
        vec3 warmth = mix(vec3(1.0, 1.0, 1.0), vec3(1.06, 1.04, 0.8), up * up);
        albedo = mix(ground * mix(0.85, 1.35, up) * warmth * shade, ground, 0.55 * distant);
        float roots = mix(mix(0.42, 1.0, smoothstep(0.0, 0.72, up)), 0.88, distant);
        // Use the upward normal for local lights, the bent face for sun
        // and the light that passes through from behind.
        if (dot(face, viewDir) < 0.0) face = -face;
        float ndl = max(dot(normalize(mix(face, n, 0.7)), env[1].xyz), 0.0);
        float through = max(dot(-face, env[1].xyz), 0.0) * 0.35 * up;
        vec3 transmission = vec3(through, through, through);
        if (meadow) {
            transmission *= vec3(1.38, 1.23, 0.78);
            albedo *= mix(vec3(0.96, 1.02, 0.98), vec3(1.09, 1.01, 0.86), smoothstep(0.9, 1.18, shade));
        }
        ndl = mix(ndl, max(env[1].z, 0.0), distant * 0.8);
        vec3 sun = (ndl * 0.85 + transmission * (1.0 - 0.7 * distant)) * shadow;
        lighting = (lighting + env[2].rgb * sun) * roots;
        texel.a = 1.0;
    } else if (plant) {
        albedo = decodeColor(sampled.rgb) * tint.rgb * (255.0 / 128.0);
        lighting *= mix(0.65, 1.0, clamp(-normalSky.w - 1.0, 0.0, 1.0));
    } else albedo = decodeColor(region ? sampled.rgb : texel.rgb);
    if (!region) lighting = max(lighting, env[18].w);
    float openUp = kind == 2.0 ? sky * smoothstep(0.35, 0.9, n.z) : 0.0;
    albedo *= 1.0 - 0.25 * env[6].z * openUp;
    albedo = mix(albedo, vec3(0.78, 0.84, 0.9), env[6].w * openUp);
    vec3 color = albedo * lighting;
    if (openUp * env[6].z > 0.0) {
        vec3 ray = reflect(-viewDir, n);
        float wet = env[6].z * openUp;
        float puddle = smoothstep(0.52, 0.62, skyNoise(world.xy * 0.13)) * smoothstep(0.96, 1.0, n.z);
        float sheen = pow(1.0 - clamp(dot(n, viewDir), 0.0, 1.0), 4.0);
        color = mix(color, skyColor(ray), wet * (0.025 + 0.32 * puddle) * (0.25 + 0.75 * sheen));
    }
    if (kind == 3.0) color = waterColor(world, viewDir, sampled.rgb, lighting, shadow, texel.a);
    if (kind == 9.0) color += decodeColor(texel.rgb) * (1.6 + 0.35 * sin(world.x + env[0].w));
    if (env[21].z > 1.5) color *= exp(-distanceToEye * vec3(0.018, 0.006, 0.004));
    float x = distanceToEye * env[5].w;
    float haze = 1.0 - exp(-3.5 * x * x * exp(-max(-delta.z, 0.0) * env[21].y));
    float glow = pow(max(0.0, dot(-viewDir, env[1].xyz)), 6.0);
    color = mix(color, env[5].rgb + env[2].rgb * (glow * env[19].w), haze);
    return vec4(color, texel.a);
}

// The same AgX transform and contrast fit as post.frag (Sobotka / Wrensch).
vec3 toneAgx(vec3 c) {
    c = c.r * vec3(0.842479, 0.042328, 0.042376) + c.g * vec3(0.078434, 0.878469, 0.078434)
      + c.b * vec3(0.079224, 0.079166, 0.879143);
    vec3 x = clamp((log2(max(c, 1e-10)) + 12.47393) / 16.5, 0.0, 1.0);
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    c = 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
    c = max(grey(c) + 1.2 * (c - grey(c)), 0.0);
    c = c.r * vec3(1.196879, -0.052897, -0.052972) + c.g * vec3(-0.098021, 1.151903, -0.098043)
      + c.b * vec3(-0.099030, -0.098961, 1.151074);
    return pow(max(c, 0.0), vec3(2.2, 2.2, 2.2));
}

// During post, the nearest sampler contains the opaque scene depth.
float viewDepth(vec2 uv) {
#ifdef HAILSTONE_CLOUD_SHADE
    // Contact and shore taps still read this frame's jittered depth.
    uv += postSettings.yz;
#endif
    return -env[48].y / max(1e-7, -env[48].x - readShadow(uv));
}

float contact(vec2 uv, vec2 offset, float z) {
    float a = z - viewDepth(uv - offset);
    float b = z - viewDepth(uv + offset);
    // Reject linear depth ramps and discontinuities across empty space.
    float d = max(0.0, min(a + b, max(a, b)));
    return smoothstep(0.025, 0.32, d) * (1.0 - smoothstep(0.6, 3.6, d));
}

float waterRay(vec2 uv) {
    return dot(env[51].xy, uv * vec2(2.0, -2.0) + vec2(-1.0, 1.0)) + env[51].z;
}

vec3 finishScene(vec2 uv) {
    vec3 c = readScene(uv);
    vec2 pixelSize = env[7].xy;
    float z = env[48].y < 0.0 ? viewDepth(uv) : 0.0;
    if (env[48].z > 0.0 && z > 0.0 && z < 280.0) {
        vec2 r = pixelSize * clamp(360.0 / z, 1.5, 10.0);
        float occ = contact(uv, vec2(r.x, 0.0), z) + contact(uv, vec2(0.0, r.y), z)
                  + contact(uv, r * 0.45, z) + contact(uv, vec2(r.x, -r.y) * 0.45, z);
        c *= 1.0 - occ * 0.115 * env[48].z * (1.0 - smoothstep(140.0, 280.0, z));
    }
    // Find opaque shores at the selected surface, fading the shallow edge
    // toward the adjacent beach colour over the last few screen pixels.
    if (env[51].w > 0.5 && z > 0.0 && z < 1500.0) {
        float height = env[0].z - env[6].x;
        float epsilon = 0.025 + z * z * 0.00000045;
        if (abs(height + z * waterRay(uv)) < epsilon) {
            vec3 bank = vec3(0.0, 0.0, 0.0);
            float weight = 0.0;
            for (int i = 0; i < 4; ++i) {
                vec2 offset = i < 2 ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
                vec2 p = uv + offset * pixelSize * ((i == 0 || i == 2) ? 9.0 : -9.0);
                float dy = height + viewDepth(p) * waterRay(p);
                float w = smoothstep(epsilon, epsilon + 0.4, dy) * (1.0 - smoothstep(2.0, 8.0, dy));
                bank += readScene(p) * w;
                weight += w;
            }
            if (weight > 0.0) c = mix(c, bank / weight + 0.16, min(0.7, weight * 0.38));
        }
    }
    if (env[9].y > 0.0 || env[48].w > 0.0) {
        vec2 dx = vec2(pixelSize.x, 0.0);
        vec2 dy = vec2(0.0, pixelSize.y);
        vec3 x = (readScene(uv - dx) + readScene(uv + dx)) * 0.5;
        vec3 y = (readScene(uv - dy) + readScene(uv + dy)) * 0.5;
        float gx = abs(grey(x - c));
        float gy = abs(grey(y - c));
        float edge = smoothstep(0.012, 0.15, max(gx, gy) / (0.2 + grey(c)));
        c = mix(c, mix(x, y, (gx + 0.001) / (gx + gy + 0.002)), edge * 0.45 * env[9].y);
        c = mix(c, (x + y) * 0.5, smoothstep(100.0, 550.0, z) * 0.55 * env[48].w);
    }
    if (env[7].w > 0.0) {
#ifdef HAILSTONE_BLOOM_CHAIN
        // post.frag mixes the sum of six half-sized levels in linear light.
        c = mix(c, readMirror(uv) / 6.0, 0.08 * min(env[7].w, 1.0));
#else
        vec2 d = pixelSize * 3.5;
        vec3 blur = readScene(uv + d) + readScene(uv - d)
                  + readScene(uv + vec2(d.x, -d.y)) + readScene(uv + vec2(-d.x, d.y));
        c += max(blur * 0.25 - 0.7, 0.0) * (0.22 * env[7].w);
#endif
    }
    c *= env[7].z * env[20].rgb;
    if (env[8].w == 1.0) c = toneAgx(c);
    else if (env[8].w == 2.0) c = clamp(c * (2.51 * c + 0.03) / (c * (2.43 * c + 0.59) + 0.14), 0.0, 1.0);
    else if (env[8].w == 3.0) c = min(c, 0.64) + 0.36 * (1.0 - exp(-max(c - 0.64, 0.0) / 0.36));
    c = clamp(c, 0.0, 1.0);
    c = mix(c * 12.92, 1.055 * pow(c, vec3(0.41666667, 0.41666667, 0.41666667)) - 0.055, step(0.0031308, c));
    c = max(grey(c) + (c - grey(c)) * env[20].w, 0.0);
    c = pow(c, env[8].zzz);
    return clamp((c - 0.5) * env[8].y + 0.5 + env[8].x, 0.0, 1.0);
}
