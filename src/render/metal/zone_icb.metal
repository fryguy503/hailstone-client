#include <metal_stdlib>
#include <metal_command_buffer>
using namespace metal;

// The fixed-length output of zone_visibility.comp, in VkDrawIndexedIndirectCommand order.
struct ZoneDraw {
    uint count, instances, first;
    int base_vertex;
    uint base;
};

struct ZoneList {
    command_buffer list [[id(0)]];
};

// Each thread replaces its slot, including slots visible on the last use of this frame buffer.
// Only the draw is indirect. All the material's state and buffers come from the render encoder.
kernel void hs_zone_icb(uint slot [[thread_position_in_grid]],
                        device const ZoneDraw* draws [[buffer(0)]],
                        device uint* indices [[buffer(1)]],
                        device ZoneList* output [[buffer(2)]],
                        constant uint& capacity [[buffer(3)]]) {
    render_command command(output->list, slot);
    command.reset();
    const ZoneDraw draw = draws[slot];
    if (!draw.instances || !draw.count || draw.first > capacity || draw.count > capacity - draw.first) return;
    command.draw_indexed_primitives(primitive_type::triangle, draw.count, indices + draw.first,
                                    draw.instances, draw.base_vertex, draw.base);
}
