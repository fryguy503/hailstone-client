// Noise, heat and element colours from fire.frag and spell_fx.frag, adapted
// for the shared GLSL/HLSL scene. Local coordinates and seed arrive in normalSky.
// HDR additive blending scales the light by its alpha.
float fxFall(float outer, float inner, float x) { return 1.0 - smoothstep(inner, outer, x); }

float hash12(vec2 p) {
    vec3 p3 = fract(p.xyx * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float fxNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + vec2(1.0, 0.0)), u.x),
               mix(hash12(i + vec2(0.0, 1.0)), hash12(i + vec2(1.0, 1.0)), u.x), u.y);
}

float fbm(vec2 p) {
    float sum = 0.0, amp = 0.5;
    for (int i = 0; i < 4; ++i) {
        sum += fxNoise(p) * amp;
        p = p * 2.03 + vec2(1.7, 9.2);
        amp *= 0.5;
    }
    return sum / 0.9375;
}

// The colour of the fire at a heat of 0 (its edge) to 1 (its core).
vec3 fire_color(float h) {
    vec3 c = mix(vec3(0.7, 0.06, 0.01), vec3(1.0, 0.3, 0.04), smoothstep(0.05, 0.4, h));
    c = mix(c, vec3(1.0, 0.62, 0.2), smoothstep(0.4, 0.8, h));
    return mix(c, vec3(1.0, 0.88, 0.62), smoothstep(0.85, 1.0, h));
}

vec3 fxFlame(vec2 size, vec4 tint, vec4 local, float t) {
    float seed = local.z;
    float x = local.x, y = local.y;
    // The rising turbulence, and the sway.
    float n = fbm(vec2(x * 1.1, y * 1.8 - t * 2.1) + seed * 13.1);
    float fine = fbm(vec2(x * 2.8, y * 4.2 - t * 3.9) + seed * 7.7 + 5.0);
    float sway = (fxNoise(vec2(t * 0.8, seed * 3.0)) - 0.5) * 0.8 * y * y;
    float bend = x - sway - (n - 0.5) * 0.9 * y;
    // The teardrop's half-width at this height: full a little above the foot, a point at one height.
    // Narrow where it burns from, widest a fifth of the way up, drawn out to its tip.
    float width = 0.9 * pow(clamp(1.0 - y * 0.85, 0.0, 1.0), 0.7) * (0.35 + 0.65 * smoothstep(-0.1, 0.22, y));
    float body = clamp(1.0 - abs(bend) / max(width, 1e-3), -1.0, 1.0);
    // Heat: the body, cooler going up, the fine noise breaking it into tongues that tear off near the top.
    float heat = body * max(1.2 - y, 0.0) + (fine - 0.5) * 0.9 - (1.0 - n) * y * 1.1;
    heat = clamp(heat, 0.0, 1.0) * smoothstep(-0.05, 0.14, y);
    vec3 light = fire_color(heat) * smoothstep(0.05, 0.3, heat) * (0.3 + 2.0 * heat * heat * heat);

    // Embers: sparks that rise out of the flame on their own paths and die out.
    float half_width = size.x, height = size.y;
    for (int i = 0; i < 6; ++i) {
        float fi = float(i);
        float h = hash12(vec2(seed * 31.0 + fi, fi * 7.3));
        float period = 1.4 + h * 1.6;
        float cycle = t / period + h * 5.0;
        float age = fract(cycle);
        float id = floor(cycle);
        float start = (hash12(vec2(id, fi + seed)) - 0.5) * 1.0;
        vec2 at = vec2(start + sin(t * 2.1 + fi * 1.7) * 0.18 * age, 0.35 + age * 1.3);
        vec2 d = vec2((x - at.x) * half_width, (y - at.y) * height);
        float r = 0.05 + 0.03 * h;
        float spark = (1.0 - smoothstep(0.0, r, length(d))) * (1.0 - age) * step(0.4, hash12(vec2(id * 1.3, fi)));
        light += vec3(1.0, 0.42, 0.08) * spark * 3.0;
    }

    // A magic flame (blue, green...): the fire's brightness in its hue, its hottest parts going white.
    if (tint.w > 0.0) {
        float lum = dot(light, vec3(0.3, 0.55, 0.15));
        vec3 magic = tint.rgb * lum * 2.8 + max(lum - 2.0, 0.0) * 0.3;
        light = mix(light, magic, tint.w);
    }

    return light * local.w;
}

// GLSL and HLSL use different two-argument arctangent intrinsics.
float fxAngle(vec2 v) {
    float a = acos(clamp(v.x / max(length(v), 0.0001), -1.0, 1.0));
    return v.y < 0.0 ? -a : a;
}

// game::SpellElement. Avoid global variables which become HLSL uniforms.
#define kFire 0
#define kCold 1
#define kMagic 2
#define kLightning 3
#define kPoison 4
#define kDisease 5
#define kCorruption 6
#define kChromatic 7
#define kEarth 8

vec3 hue(float h) {
    return clamp(abs(fract(h + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0, 0.0, 1.0);
}

// The element's colour at a heat of 0 (its edge) to 1 (its core).
vec3 palette(int e, float h, float seed) {
    vec3 edge, mid, core;
    if (e == kFire) { edge = vec3(0.7, 0.06, 0.01); mid = vec3(1.0, 0.36, 0.05); core = vec3(1.0, 0.88, 0.6); }
    else if (e == kCold) { edge = vec3(0.08, 0.25, 0.9); mid = vec3(0.35, 0.72, 1.0); core = vec3(0.92, 0.97, 1.0); }
    else if (e == kLightning) { edge = vec3(0.25, 0.3, 1.0); mid = vec3(0.55, 0.75, 1.0); core = vec3(1.0, 1.0, 1.0); }
    else if (e == kPoison) { edge = vec3(0.05, 0.35, 0.02); mid = vec3(0.3, 0.9, 0.1); core = vec3(0.85, 1.0, 0.55); }
    else if (e == kDisease) { edge = vec3(0.3, 0.25, 0.02); mid = vec3(0.7, 0.62, 0.12); core = vec3(0.98, 0.95, 0.6); }
    else if (e == kCorruption) { edge = vec3(0.25, 0.0, 0.04); mid = vec3(0.75, 0.04, 0.14); core = vec3(1.0, 0.45, 0.5); }
    else if (e == kEarth) { edge = vec3(0.35, 0.12, 0.02); mid = vec3(0.85, 0.45, 0.15); core = vec3(1.0, 0.85, 0.55); }
    else if (e == kChromatic) {
        vec3 c = hue(env[0].w * 0.6 + h * 0.3 + seed * 0.1);
        edge = c * 0.4; mid = c; core = mix(c, vec3(1.0, 1.0, 1.0), 0.7);
    } else { edge = vec3(0.25, 0.05, 0.75); mid = vec3(0.7, 0.3, 1.0); core = vec3(0.98, 0.88, 1.0); }
    vec3 col = mix(edge, mid, smoothstep(0.0, 0.5, h));
    return mix(col, core, smoothstep(0.55, 1.0, h));
}

// The heat in an orb (a bolt's head, a comet) at `uv` (-1..1 over its quad).
float orb_heat(int e, vec2 uv, float t, float seed) {
    float d = length(uv);
    float a = fxAngle(uv);
    float body = 1.0 - d / 0.6;
    if (e == kFire || e == kEarth) {
        float n = fbm(uv * 3.2 + vec2(seed, -t * 3.0)) - 0.5;
        float lick = fbm(vec2(a * 2.0 + seed, d * 3.0 - t * 5.0)) - 0.5;
        float h = body + n * 0.7 + lick * 0.6 * d;
        if (e == kEarth) h = max(h, fxFall(0.3, 0.2, d + (fxNoise(uv * 9.0 + seed) - 0.5) * 0.08) * 0.75);
        return h;
    }
    if (e == kCold) {
        float star = pow(max(cos(a * 3.0 + seed), 0.0), 18.0) + pow(max(cos(a * 3.0 + seed + 0.52), 0.0), 30.0) * 0.6;
        float facet = fxNoise(vec2(floor(a * 3.0 + seed) * 7.0, floor(d * 6.0)));
        return fxFall(0.42, 0.12, d) * (0.85 + 0.25 * facet) + star * (1.0 - d) * 1.1 + body * 0.35;
    }
    if (e == kMagic || e == kChromatic) {
        float swirl = sin(a * 3.0 + d * 14.0 + t * 7.0 + seed) * 0.5 + 0.5;
        return body + (swirl - 0.5) * 0.5 * (1.0 - d) + fxFall(0.25, 0.0, d) * 0.6;
    }
    if (e == kLightning) {
        float frame = floor(t * 24.0);
        float n = fbm(uv * 5.0 + vec2(frame * 3.1, seed));
        float arcs = fxFall(0.08, 0.0, abs(n - 0.5)) * fxFall(1.0, 0.3, d);
        return fxFall(0.35, 0.05, d) + arcs * 1.1;
    }
    if (e == kPoison || e == kDisease) {
        float n = fbm(uv * 2.5 + vec2(seed, t * 1.3));
        float bubble = smoothstep(0.62, 0.7, fxNoise(uv * 7.0 + vec2(t * 2.0, seed))) * (1.0 - d);
        return body * 1.1 + (n - 0.5) * 0.6 + bubble * 0.5;
    }
    // Corruption: bright at the rim, dark at the heart.
    float n = fbm(uv * 3.0 + vec2(seed, -t * 2.0));
    float rim = smoothstep(0.25, 0.48, d + (n - 0.5) * 0.2) * fxFall(0.62, 0.5, d + (n - 0.5) * 0.2);
    return rim * 1.0 + body * 0.25;
}

vec3 fxSpell(vec2 size, vec4 tint, vec4 local, float t) {
    int flags = int(tint.r * 255.0 + 0.5);
    int kind = flags & 7;
    int e = int(tint.g * 255.0 + 0.5);
    float age = tint.b;
    float seed = local.z;
    vec2 v_local = local.xy;
    vec3 light = vec3(0.0, 0.0, 0.0);

    if (kind == 0) {
        // An orb: flying, waiting at its target (pulsing), or fizzling out (shrinking and breaking up).
        vec2 uv = v_local;
        float phase = float(flags / 8);
        float pulse = phase > 0.5 && phase < 1.5 ? 0.85 + 0.15 * sin(t * 18.0) : 1.0;
        if (phase > 1.5) uv /= max(1.0 - age * 0.8, 0.05);
        float h = orb_heat(e, uv / pulse, t, seed);
        if (phase > 1.5) h -= age * (0.6 + fxNoise(uv * 6.0 + seed) * 0.8);
        h = clamp(h, 0.0, 1.0);
        float d = length(v_local);
        light = palette(e, h, seed) * smoothstep(0.02, 0.25, h) * (0.4 + 2.6 * h * h * h);
        light += palette(e, 0.45, seed) * exp(-d * d * 7.0) * 0.35 * fxFall(1.0, 0.8, d); // its glow in the air
    } else if (kind == 1 || kind == 2) {
        // A trail (or a spark's streak): hottest at the head, thinning and cooling to the tail, the noise in it
        // streaming back.
        float len = max(local.w, 1e-3);
        float s = clamp(v_local.x / len, 0.0, 1.0);
        float r = mix(size.x, size.y, s);
        // Rounded ends: the distance from the segment.
        float along = v_local.x < 0.0 ? -v_local.x : max(v_local.x - len, 0.0);
        float dist = length(vec2(along, v_local.y)) / max(r, 1e-3);
        float body = clamp(1.0 - dist, 0.0, 1.0);
        if (kind == 2) {
            // A spark: a hot point with a soft falloff (dimmer than it is hot, so it does not clip flat).
            float h = body * body * body;
            light = palette(e, 0.35 + 0.65 * body, seed) * h * 1.3;
        } else {
            float n = fbm(vec2(v_local.x * 0.45 - t * 9.0, v_local.y * 1.8) + seed);
            float h = body * (0.35 + 0.65 * s) + (n - 0.5) * 0.7 * body;
            if (e == kCold || e == kPoison || e == kDisease) {
                // Mist: softer, dimmer, with glints (frost) or drops in it.
                h *= 0.75;
                vec2 cell = floor(vec2(v_local.x * 2.0 - t * 2.0, v_local.y * 2.0) + seed);
                float glint = step(0.93, hash12(cell)) * (0.5 + 0.5 * sin(t * 20.0 + hash12(cell + 3.0) * 30.0));
                light += palette(e, 1.0, seed) * glint * body * 1.5;
            }
            if (e == kCorruption) h = body * (0.6 * s) + (n - 0.4) * 0.8 * body;
            h = clamp(h, 0.0, 1.0) * smoothstep(0.0, 0.25, s);
            light += palette(e, h, seed) * smoothstep(0.05, 0.3, h) * (0.3 + 2.0 * h * h);
        }
    } else if (kind == 3) {
        // A burst: the head blown out, a flash and a ball swelling and burning away.
        vec2 uv = v_local;
        float d = length(uv);
        float grow = 0.35 + 0.65 * sqrt(age);
        // Torn: coarse and fine noise eat into it more as it ages, so it breaks into licks and wisps.
        float n = fbm(uv * 2.6 + vec2(seed, -t * 2.0)) - 0.5;
        float fine = fbm(uv * 7.0 + vec2(seed * 1.7, t * 3.0)) - 0.5;
        float h = (1.0 - d / (0.9 * grow)) + n * (0.8 + age) + fine * 0.5 - age * 1.1;
        if (e == kCold) h += pow(max(cos(fxAngle(uv) * 4.0 + seed), 0.0), 20.0) * (1.0 - d) * (1.0 - age);
        if (e == kLightning) h += fxFall(0.07, 0.0, abs(fbm(uv * 4.0 + floor(t * 24.0)) - 0.5)) * (1.0 - age);
        h = clamp(h, 0.0, 1.0);
        float flash = exp(-age * 16.0) * exp(-d * d * 6.0) * 0.9;
        light = palette(e, h, seed) * smoothstep(0.05, 0.35, h) * (0.25 + 1.5 * h * h * h) + palette(e, 0.9, seed) * flash;
        light *= 0.7 * (1.0 - smoothstep(0.6, 1.0, age)) * fxFall(1.0, 0.75, d);
    } else if (kind == 4) {
        // A shockwave: a ring racing out over the ground, breaking up as it goes.
        float d = length(v_local);
        float edge = age;
        float w = 0.05 + 0.08 * age;
        float n = fxNoise(vec2(fxAngle(v_local) * 6.0 + seed, age * 4.0));
        float ring = (1.0 - smoothstep(0.0, w, abs(d - edge))) * (0.5 + 0.7 * n);
        float glow = (1.0 - smoothstep(0.0, max(edge, 0.0001), d)) * 0.25 * (1.0 - age);
        light = palette(e, 0.6, seed) * (ring + glow) * (1.0 - age) * (1.0 - age) * 2.0;
    } else {
        // Lightning: a forked zigzag from the hands to the head, jumping to a new shape 24 times a second.
        float len = max(local.w, 1e-3);
        float s = clamp(v_local.x / len, 0.0, 1.0);
        float frame = floor(t * 24.0);
        float bow = sin(s * 3.14159265);
        float swing = min(len * 0.09, 3.5);
        float path = (fbm(vec2(v_local.x * 0.12, frame * 1.7 + seed)) - 0.5) * 2.0 * swing * bow;
        float fork = (fbm(vec2(v_local.x * 0.2 + 9.0, frame * 2.3 + seed)) - 0.5) * 2.6 * swing * bow;
        float d1 = abs(v_local.y - path), d2 = abs(v_local.y - fork);
        float core = exp(-d1 * d1 / 0.02) + exp(-d2 * d2 / 0.01) * 0.45 * step(0.4, s);
        float halo = exp(-d1 * d1 / 0.12) * 0.3;
        float flicker = 0.6 + 0.4 * hash12(vec2(frame, seed));
        light = (palette(e, 1.0, seed) * core * 2.5 + palette(e, 0.5, seed) * halo) * flicker;
        light *= smoothstep(0.0, 0.05, s) * smoothstep(-0.3, 0.0, len - v_local.x + 0.0);
    }

    return light * tint.a;
}

#undef kFire
#undef kCold
#undef kMagic
#undef kLightning
#undef kPoison
#undef kDisease
#undef kCorruption
#undef kChromatic
#undef kEarth

vec4 shadeFx(vec4 sampled, vec4 tint, vec3 world, vec4 normalSky, float kind) {
    vec2 size = sampled.rg / max(1.0 - sampled.rg, vec2(0.001, 0.001));
    float t = env[0].w;
    vec3 light;
    if (kind == 11.0) light = fxFlame(size, tint, normalSky, t);
    else light = fxSpell(size, tint, normalSky, t);
    vec3 delta = world - env[0].xyz;
    float dist = length(delta) * env[5].w;
    float through = exp(-3.5 * dist * dist * exp(-max(delta.z, 0.0) * env[21].y));
    return vec4(light * 2.5, through);
}
