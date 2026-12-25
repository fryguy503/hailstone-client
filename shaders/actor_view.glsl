// The character shaders' constants (render/actor_constants.h): what changes from draw to draw in the push block
// (ActorPush), what a view's draws share in its record of the frame's table, set 3 at the record's offset (ActorView).

layout(push_constant) uniform Push {
    uint texture_index; // the colour slot (the colour pass: a texture pack's roughness map slot in the high 16 bits)
    uint bone_offset;
    uint tint;          // 0xAARRGGBB, high byte 0 = none; the point shadows: the cube face
    uint texture2;      // SkinMeshLuclin's second texture (s_SamplerDiffuse1); 0xffffffff = none;
                        // the point shadows drawn in layers: the layer
    vec4 material;      // x alpha_ref, y opacity, z surface token, w 1: the view's fog range, 0: none;
                        // the point shadows: y the distance from the light within which it casts none
} pc;

layout(std140, set = 3, binding = 0) uniform ActorView {
    mat4 view_proj;
    vec4 fog_color;  // the scene: a the fog density; the mirror: daylight, height; point shadows: light, radius
    vec4 fog;        // the view's fog start and end, then the no-fog start and end
    vec4 camera_pos; // point shadows: the face scale
} actor_view;

// The fog start and end a draw takes: the view's, or none (kNoFogStart, kNoFogEnd) for a part drawn without fog
// (render::actor_part_flags bit 0).
vec2 actor_fog_range() {
    return (uint(pc.material.w) & 1u) != 0u ? actor_view.fog.xy : actor_view.fog.zw;
}
