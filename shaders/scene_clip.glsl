// World point `p` through `m` to clip space.
//
// The Vulkan renderer's depth is reverse Z and exact far away. The portable modules' (HAILSTONE_CONVENTIONAL_DEPTH) is
// w less that: through m's z row, z and w are two sums of a zone's coordinates (thousands) that differ by about one
// unit, and each is rounded by itself. In a zone's far parts that put two close surfaces in the wrong order for a
// frame: a character's skin through its armour. The difference of the two rows is small, so its product rounds little,
// and z follows from w. The place is the same as through m, so these surfaces meet those of a shader that uses m.
vec4 scene_clip(mat4 m, vec4 p) {
    vec4 clip = m * p;
#ifdef HAILSTONE_CONVENTIONAL_DEPTH
    vec4 from_far = vec4(m[0].w - m[0].z, m[1].w - m[1].z, m[2].w - m[2].z, m[3].w - m[3].z);
    clip.z = clip.w - dot(from_far, p);
#endif
    return clip;
}
