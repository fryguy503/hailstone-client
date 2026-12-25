// Bloom's two filters (bloom_down.frag, bloom_up.frag and both in bloom.comp), reading the sampler `source`.

#include "half.glsl"

// A tap. In 16 bits four of them must add up under 65504: nothing in the scene shines as bright as 8192 (the sun's
// disc is 600).
#ifdef HAILSTONE_HALF
#define BLOOM_TAP(uv) min(real3(textureLod(source, uv, 0.0).rgb), real(8192.0))
#else
#define BLOOM_TAP(uv) textureLod(source, uv, 0.0).rgb
#endif

real bloom_karis(real3 c) { return real(1.0) / (real(1.0) + dot(c, real3(0.2126, 0.7152, 0.0722))); }

// `over`: laid over the four taps' mean, rgb added and the mean times a (the zone's fog).
real3 bloom_group(real3 a, real3 b, real3 c, real3 d, bool first, real4 over, out real w) {
    real3 s = (a + b + c + d) * real(0.25) * over.a + over.rgb;
    w = first ? bloom_karis(s) : real(1.0);
    return s * w;
}

// The 13-tap filter round `uv`; `t` is one texel of the source.
real3 bloom_smaller(vec2 uv, vec2 t, bool first, real4 over) {
    real3 a = BLOOM_TAP(uv + t * vec2(-2.0, -2.0));
    real3 b = BLOOM_TAP(uv + t * vec2(0.0, -2.0));
    real3 c = BLOOM_TAP(uv + t * vec2(2.0, -2.0));
    real3 d = BLOOM_TAP(uv + t * vec2(-2.0, 0.0));
    real3 e = BLOOM_TAP(uv);
    real3 f = BLOOM_TAP(uv + t * vec2(2.0, 0.0));
    real3 g = BLOOM_TAP(uv + t * vec2(-2.0, 2.0));
    real3 h = BLOOM_TAP(uv + t * vec2(0.0, 2.0));
    real3 i = BLOOM_TAP(uv + t * vec2(2.0, 2.0));
    real3 j = BLOOM_TAP(uv + t * vec2(-1.0, -1.0));
    real3 k = BLOOM_TAP(uv + t * vec2(1.0, -1.0));
    real3 l = BLOOM_TAP(uv + t * vec2(-1.0, 1.0));
    real3 m = BLOOM_TAP(uv + t * vec2(1.0, 1.0));
    // The centre box counts half, the four corner boxes an eighth each.
    const real eighth = real(0.125);
    real w0, w1, w2, w3, w4;
    real3 sum = bloom_group(j, k, l, m, first, over, w0) * real(0.5) + bloom_group(a, b, d, e, first, over, w1) * eighth +
                bloom_group(b, c, e, f, first, over, w2) * eighth + bloom_group(d, e, g, h, first, over, w3) * eighth +
                bloom_group(e, f, h, i, first, over, w4) * eighth;
    real weight = w0 * real(0.5) + (w1 + w2 + w3 + w4) * eighth;
    // Guard against NaN or infinity from the scene (a single bad pixel would spread over the whole chain).
    real3 color = sum / weight;
    if (any(isnan(color)) || any(isinf(color))) color = real3(0.0);
    return min(color, real3(256.0));
}

// The 3 x 3 tent round `uv`.
real3 bloom_spread(vec2 uv, vec2 t) {
    real3 c = BLOOM_TAP(uv) * real(4.0);
    c += (BLOOM_TAP(uv + vec2(-t.x, 0.0)) + BLOOM_TAP(uv + vec2(t.x, 0.0)) +
          BLOOM_TAP(uv + vec2(0.0, -t.y)) + BLOOM_TAP(uv + vec2(0.0, t.y))) * real(2.0);
    c += BLOOM_TAP(uv - t) + BLOOM_TAP(uv + t) +
         BLOOM_TAP(uv + vec2(t.x, -t.y)) + BLOOM_TAP(uv + vec2(-t.x, t.y));
    return c / real(16.0);
}
