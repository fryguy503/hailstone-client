// OpenGL 3.3 and WebGL 2 have no storage buffers: the frame's bone matrices live in an RGBA32F texture, 2048 texels
// across (four columns a bone, 512 bones a row), read with texelFetch.
uniform highp sampler2D actor_bones;
uniform uint actor_bone_count;

mat4 bone_at(uint i) {
    i = min(i, actor_bone_count - 1u);
    ivec2 at = ivec2(int((i & 511u) * 4u), int(i >> 9u));
    return mat4(texelFetch(actor_bones, at, 0),
                texelFetch(actor_bones, at + ivec2(1, 0), 0),
                texelFetch(actor_bones, at + ivec2(2, 0), 0),
                texelFetch(actor_bones, at + ivec2(3, 0), 0));
}
