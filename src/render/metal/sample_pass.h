#pragma once

// What a multisampled rendering leaves in memory. An Apple GPU keeps a tile's samples on the chip while it draws, so
// they cost memory traffic only when a rendering stores or loads them: at 4K with four samples, hundreds of megabytes
// each way. Metal lets an encoder choose at its end, when the scene knows what comes next (VkContext::
// copy_opaque_scene, begin_overlay), so nothing is stored for a rendering that only might be split.

#include <volk.h>

namespace hailstone::render::metal {

enum class SampleUse {
    AsBegun, // as its VkRenderingInfo asked
    Resumed, // the next rendering loads the samples again; of the resolves only the depth's is read before that
    Done,    // nothing reads the samples again, only what they resolve to
};

// Whether an attachment stores its samples and whether it resolves them.
struct SampleStore {
    bool store = false, resolve = false;
    bool operator==(const SampleStore&) const = default;
};

constexpr SampleStore sample_store(SampleStore begun, SampleUse use, bool depth) {
    switch (use) {
    case SampleUse::AsBegun: return begun;
    case SampleUse::Resumed: return {true, depth && begun.resolve};
    case SampleUse::Done: return {false, begun.resolve};
    }
    return begun;
}

// Says what the open rendering's samples are for, before vkCmdEndRendering. Renderings that say nothing end AsBegun.
void end_samples(VkCommandBuffer cmd, SampleUse use);

} // namespace hailstone::render::metal
