// Bloom's two filters (bloom_down.frag, bloom_up.frag and both in bloom.comp), reading the sampler `source`.

float bloom_karis(vec3 c) { return 1.0 / (1.0 + dot(c, vec3(0.2126, 0.7152, 0.0722))); }

// `over`: laid over the four taps' mean, rgb added and the mean times a (the zone's fog).
vec3 bloom_group(vec3 a, vec3 b, vec3 c, vec3 d, bool first, vec4 over, out float w) {
    vec3 s = (a + b + c + d) * 0.25 * over.a + over.rgb;
    w = first ? bloom_karis(s) : 1.0;
    return s * w;
}

// The 13-tap filter round `uv`; `t` is one texel of the source.
vec3 bloom_smaller(vec2 uv, vec2 t, bool first, vec4 over) {
    vec3 a = textureLod(source, uv + t * vec2(-2.0, -2.0), 0.0).rgb;
    vec3 b = textureLod(source, uv + t * vec2(0.0, -2.0), 0.0).rgb;
    vec3 c = textureLod(source, uv + t * vec2(2.0, -2.0), 0.0).rgb;
    vec3 d = textureLod(source, uv + t * vec2(-2.0, 0.0), 0.0).rgb;
    vec3 e = textureLod(source, uv, 0.0).rgb;
    vec3 f = textureLod(source, uv + t * vec2(2.0, 0.0), 0.0).rgb;
    vec3 g = textureLod(source, uv + t * vec2(-2.0, 2.0), 0.0).rgb;
    vec3 h = textureLod(source, uv + t * vec2(0.0, 2.0), 0.0).rgb;
    vec3 i = textureLod(source, uv + t * vec2(2.0, 2.0), 0.0).rgb;
    vec3 j = textureLod(source, uv + t * vec2(-1.0, -1.0), 0.0).rgb;
    vec3 k = textureLod(source, uv + t * vec2(1.0, -1.0), 0.0).rgb;
    vec3 l = textureLod(source, uv + t * vec2(-1.0, 1.0), 0.0).rgb;
    vec3 m = textureLod(source, uv + t * vec2(1.0, 1.0), 0.0).rgb;
    // The centre box counts half, the four corner boxes an eighth each.
    float w0, w1, w2, w3, w4;
    vec3 sum = bloom_group(j, k, l, m, first, over, w0) * 0.5 + bloom_group(a, b, d, e, first, over, w1) * 0.125 +
               bloom_group(b, c, e, f, first, over, w2) * 0.125 + bloom_group(d, e, g, h, first, over, w3) * 0.125 +
               bloom_group(e, f, h, i, first, over, w4) * 0.125;
    float weight = w0 * 0.5 + (w1 + w2 + w3 + w4) * 0.125;
    // Guard against NaN or infinity from the scene (a single bad pixel would spread over the whole chain).
    vec3 color = sum / weight;
    if (any(isnan(color)) || any(isinf(color))) color = vec3(0.0);
    return min(color, vec3(256.0));
}

// The 3 x 3 tent round `uv`.
vec3 bloom_spread(vec2 uv, vec2 t) {
    vec3 c = textureLod(source, uv, 0.0).rgb * 4.0;
    c += (textureLod(source, uv + vec2(-t.x, 0.0), 0.0).rgb + textureLod(source, uv + vec2(t.x, 0.0), 0.0).rgb +
          textureLod(source, uv + vec2(0.0, -t.y), 0.0).rgb + textureLod(source, uv + vec2(0.0, t.y), 0.0).rgb) * 2.0;
    c += textureLod(source, uv - t, 0.0).rgb + textureLod(source, uv + t, 0.0).rgb +
         textureLod(source, uv + vec2(t.x, -t.y), 0.0).rgb + textureLod(source, uv + vec2(-t.x, t.y), 0.0).rgb;
    return c / 16.0;
}
