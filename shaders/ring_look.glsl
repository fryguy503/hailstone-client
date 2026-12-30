// The target ring's look (docs/graphics.md "The target ring"), for target_ring.frag's decal and ground_rings.glsl. A
// ring is render::ring_instance's rows: feet (w the radius), shape (x the half width, y spin + 8 * pattern, z the
// facing, w the height range) and cues (x the pulse, y the sweep, z the x-ray, w the glow).

const float kRingTau = 6.28318530718;

float ring_gauss(float x) { return exp(-x * x); }

// How far from the feet anything shows: the sweep (from 1.6 radii in), the halo and the facing notch.
float ring_reach(vec4 feet, vec4 shape) { return feet.w * 1.7 + shape.x * 8.0; }

// Difficulty marks stay still relative to the facing chevron. Only the inner track turns with attack speed.
// Each segment runs from -0.5 to 0.5. Fade the halo in the gaps so it cannot fill them in.
float ring_segments(int pattern, float turn, float widths) {
    if (pattern == 1) { // Trivial: round dots, spaced a few band widths apart
        float count = clamp(floor(widths * 1.5), 16.0, 48.0);
        float offset = fract(turn * count + 0.5) - 0.5;
        return ring_gauss(offset * kRingTau * widths / count * 1.3);
    }
    if (pattern == 2) // Very Easy: short dashes
        return 1.0 - smoothstep(0.16, 0.23, abs(fract(turn * 16.0 + 0.5) - 0.5));
    float offset = abs(fract(turn * 8.0 + 0.5) - 0.5);
    if (pattern == 3) return 1.0 - smoothstep(0.32, 0.38, offset); // Easy: long dashes
    // Fairly Easy: alternate dashes and dots.
    return 1.0 - smoothstep(0.18, 0.23, offset) + smoothstep(0.39, 0.45, offset);
}

// The ring's cover at `d` from the feet (world units, level): x the band's core (the bright part), y everything.
vec2 ring_cover(vec2 d, vec4 feet, vec4 shape, vec4 cues) {
    int pattern = int(shape.y * 0.125);
    float radius = feet.w, w = shape.x, spin = shape.y - float(pattern) * 8.0, facing = shape.z;
    float pulse = cues.x, sweep = cues.y;
    float dist = length(d);
    float a = atan(d.y, d.x) - facing;
    float e = (dist - radius) / w;
    float core = ring_gauss(e * 1.3);
    float halo = ring_gauss(e * 0.35) * (0.28 + 0.25 * pulse);
    // Fair Match (5) and unpatterned rings keep the solid band.
    if (pattern > 0 && pattern < 5) {
        float mask = ring_segments(pattern, a / kRingTau, radius / w);
        core *= mask;
        halo *= mask;
    } else if (pattern == 6) { // Difficult: double band
        core = ring_gauss((abs(e) - 0.95) * 1.8);
        halo *= 0.6;
    } else if (pattern == 7) { // Deadly: eight outward points with a gap at the chevron
        float offset = abs(fract(a / kRingTau * 8.0) - 0.5);
        float mask = 1.0 - smoothstep(0.36, 0.42, offset);
        float spike = smoothstep(-0.3, 0.0, e) * (1.0 - smoothstep(2.6, 3.0, e + offset * 14.0));
        core = max(core * mask, spike);
        halo *= mask;
    }
    core *= 1.0 + 0.5 * pulse;
    // The inner track's dashes: about one a world unit and a half round, turning.
    float count = clamp(floor(radius * 2.2), 12.0, 48.0);
    float f = fract((a + spin) / kRingTau * count);
    float dash = smoothstep(0.0, 0.08, f) * smoothstep(0.62, 0.54, f);
    float track = ring_gauss((dist - (radius - 2.6 * w)) / (0.5 * w)) * dash * 0.6;
    // The facing notch: a chevron just outside the band pointing the way the target faces.
    float along = dist * cos(a), across = abs(dist * sin(a));
    float t = (along - (radius + 1.6 * w)) / (2.6 * w);
    float notch = 0.0;
    if (t > 0.0 && t < 1.0) {
        float edge = 2.2 * w * (1.0 - t) - across;
        notch = smoothstep(0.0, 0.25 * w, edge) * smoothstep(0.0, 0.15, t) * 0.9;
    }
    // The sweep: a ring closing in from 1.6 radii as it fades.
    float swept = sweep > 0.0 ? ring_gauss((dist - radius * (1.0 + 0.6 * sweep)) / (1.5 * w)) * sweep : 0.0;
    float all = core + halo + track + notch + swept;
    return vec2(core + notch * 0.5 + swept, all);
}

// The core past 1 by the glow so the bloom finds it; the rest the plain colour (linear).
vec3 ring_light(vec3 color, vec4 cues, vec2 cover) { return color * (1.0 + cues.w * clamp(cover.x, 0.0, 1.5)); }

// What the haze between the ring at `dv` from the eye and the eye lets through (as the spell bolts').
float ring_through_haze(vec3 dv, vec4 haze) {
    if (haze.z <= 0.5) return 1.0;
    float dist = length(dv) * haze.x;
    return exp(-3.5 * dist * dist * exp(-max(dv.z, 0.0) * haze.y));
}
