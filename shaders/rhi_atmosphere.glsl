// Same atmosphere as atmosphere.frag with shorter view and light marches.
// The surface shader also uses it to colour open water beyond the mirror.
float skyHash(vec2 p) {
    // Keep the hash integral over the cloud domain on float-only drivers.
    vec2 cell = p - floor(p / 251.0) * 251.0;
    float v = cell.x * 47.0 + cell.y * 119.0;
    v -= floor(v / 251.0) * 251.0;
    return fract(v * (v + 13.0) / 251.0);
}

float skyNoise(vec2 p) {
    vec2 a = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(skyHash(a), skyHash(a + vec2(1.0, 0.0)), f.x),
               mix(skyHash(a + vec2(0.0, 1.0)), skyHash(a + 1.0), f.x), f.y);
}

float airLength(vec3 p, vec3 dir) {
    float b = dot(p, dir);
    return sqrt(max(b * b + (6420.0 * 6420.0 - dot(p, p)), 0.0)) - b;
}

vec3 airLight(vec3 dir, vec3 sun) {
    vec3 rayleigh = vec3(0.0058, 0.0135, 0.0331);
    vec3 extinction = rayleigh + vec3(0.002, 0.0056, 0.00025);
    vec3 origin = vec3(0.0, 0.0, 6360.05);
    float ds = airLength(origin, dir) / 8.0;
    float mu = clamp(dot(dir, sun), -1.0, 1.0);
    float phaseR = 0.059683 * (1.0 + mu * mu);
    float phaseM = 0.019562 * (1.0 + mu * mu) / pow(1.5776 - 1.52 * mu, 1.5);
    vec2 depth = vec2(0.0, 0.0);
    vec3 radiance = vec3(0.0, 0.0, 0.0);
    for (int i = 0; i < 8; ++i) {
        vec3 p = origin + dir * (ds * (float(i) + 0.5));
        vec2 stepDepth = exp((6360.0 - length(p)) * vec2(0.125, 0.833333)) * ds;
        depth += stepDepth;
        float b = dot(p, sun);
        if (b < 0.0 && b * b > dot(p, p) - 6360.0 * 6360.0) continue;
        float dt = airLength(p, sun) / 3.0;
        vec2 optical = depth;
        for (int j = 0; j < 3; ++j) {
            vec3 q = p + sun * (dt * (float(j) + 0.5));
            optical += exp(min(6360.0 - length(q), 0.0) * vec2(0.125, 0.833333)) * dt;
        }
        vec3 atten = exp(-extinction * optical.x - 0.0231 * optical.y);
        radiance += atten * (rayleigh * phaseR * stepDepth.x + 0.021 * phaseM * stepDepth.y);
    }
    return radiance * 12.0;
}

vec3 atmosphereColor(vec3 ray) {
    vec3 sun = env[49].xyz;
    float storm = env[49].w;
    float night = 1.0 - smoothstep(-0.2, 0.05, sun.z);
    vec3 d = normalize(vec3(ray.xy, max(0.002, ray.z)));
    vec3 color = airLight(d, sun) + vec3(0.0015, 0.0025, 0.006) * (1.0 + 2.0 * exp(-5.0 * d.z));
    color += env[2].rgb * 6.0 * smoothstep(0.99986, 0.99991, dot(ray, sun));
    vec3 moon = env[50].xyz;
    float disc = smoothstep(0.99965, 0.99972, dot(ray, moon));
    vec3 face = normalize(ray - moon + moon * 0.014);
    color += disc * mix(vec3(0.52, 0.59, 0.7), vec3(0.72, 0.1, 0.04), env[50].w)
           * (0.04 + max(dot(face, -sun), 0.0));
    if (night > 0.0) {
        vec2 star = ray.xy * 390.0 / (0.35 + d.z);
        vec2 f = fract(star) - 0.5;
        float magnitude = skyHash(floor(star));
        color += smoothstep(0.987, 1.0, magnitude) * exp(-30.0 * dot(f, f)) * night * 0.35;
    }
    float greySky = min(grey(color), 2.0) * 0.6;
    color = mix(color, vec3(greySky, greySky, greySky), storm * 0.8);
    vec2 cloud = ray.xy * 1.45 / (0.065 + d.z) + vec2(0.014, -0.008) * env[0].w;
    float noise = skyNoise(cloud) * 0.6 + skyNoise(cloud * 2.37) * 0.28 + skyNoise(cloud * 6.21) * 0.12;
    float cover = smoothstep(0.65 - storm * 0.49, 0.76 - storm * 0.45, noise);
    vec3 cloudLight = (env[3].rgb + env[2].rgb * 0.45) * (1.45 - noise) * (1.0 - storm * 0.72);
    color = mix(color, cloudLight, cover * mix(0.73, 0.55, night));
    float horizon = 1.0 - smoothstep(-0.02, 0.12, ray.z);
    return mix(color * (1.0 - 0.58 * storm), env[5].rgb, horizon * horizon) + vec3(0.8, 0.85, 1.0) * env[4].w;
}
