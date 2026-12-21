// Shared by all portable vertex shaders. These draws use the light slots for
// wind and elapsed time. Stock buildings, trees and actors retain their own
// transforms. Only the cached PortableFoliage tiles carry these attributes.
void moveFoliage(inout vec3 p, inout vec4 normalSky, vec2 uv, vec4 wind, vec4 motion) {
    float sec = motion.x;
    if (motion.y < 0.0) {
        // flora.vert. A negative frequency marks a root, zero a still tip.
        float up = step(0.0, normalSky.w);
        if (normalSky.w > 0.0)
            p.xy += normalSky.xy * sin(normalSky.w * sec + normalSky.z);
        normalSky = vec4(0.0, 0.0, 1.0, -1.0 - up);
        return;
    }

    // lawn.vert's blade_at. The growth worker baked the unbent strip,
    // shoulder and twist. Only its bend, rise and face depend on this frame.
    float up = 0.5 * floor(uv.y);
    float farShape = 2.0 * fract(uv.y);
    float height = normalSky.z;
    float phase = normalSky.w;
    float roll = dot(p.xy, wind.xy) * 0.02;
    float gust = 0.5 + 0.5 * sin(sec * 1.1 - roll) * sin(sec * 0.43 - roll * 0.7 + 1.3);
    float flutter = sin(sec * 2.7 + phase) * 0.5 + sin(sec * 4.1 + phase * 1.7) * 0.25;
    float strength = wind.z * (0.35 + wind.w * gust);
    vec2 bend = normalSky.xy + wind.xy * (strength * height * 0.6) +
                vec2(cos(phase), sin(phase)) * (flutter * height * (0.04 + 0.08 * wind.z));
    float reach = length(bend);
    if (reach > height * 0.9) bend *= height * 0.9 / reach;
    float fraction = min(0.9, reach / max(height, 0.00001));
    float rise = height * (1.0 - 0.5 * fraction * fraction);
    p.xy += bend * mix(up * up, up, farShape);
    p.z += (rise - height) * up;
    vec3 across = vec3(cos(uv.x), sin(uv.x), 0.0);
    vec3 along = vec3(bend * mix(2.0 * up, 1.0, farShape), max(rise, 0.01));
    normalSky = vec4(normalize(cross(across, along)), (motion.y > 1.5 ? 4.0 : 2.0) + up);
}
