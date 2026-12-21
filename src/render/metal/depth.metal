#include <metal_stdlib>
using namespace metal;

// The common shader reads a plain sampler2D. A depth attachment requires
// depth2d in MSL, so publish its exact values through an R32Float texture.
kernel void rhi_depth(depth2d<float, access::read> source [[texture(0)]],
                      texture2d<float, access::write> target [[texture(1)]],
                      uint2 pixel [[thread_position_in_grid]]) {
    if (pixel.x < target.get_width() && pixel.y < target.get_height())
        target.write(float4(source.read(pixel)), pixel);
}
