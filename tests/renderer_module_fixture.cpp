#include "render/rhi.h"

namespace {
using namespace hailstone::render::rhi;

Device* create(const DeviceOptions&, Error& error) {
    // A call into the library after the module has moved must still reach this function.
    error.text[0] = '!';
    return nullptr;
}

void destroy(Device*) {}

const Backend fixture{kAbi, sizeof(Backend), "fixture", create, destroy, Surface::Native};
} // namespace

extern "C"
#if defined(_WIN32)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const hailstone::render::rhi::Backend* hailstone_renderer_v1() {
    return &fixture;
}
