#include "assets/zone_hooks.h"

#include <exception>

#include "assets/zone.h"
#include "core/hook_list.h"
#include "core/log.h"

namespace hailstone::assets {

namespace {

core::HookList<ZoneHook, 8>& zone_hooks() {
    static core::HookList<ZoneHook, 8> list;
    return list;
}

} // namespace

bool register_zone_hook(ZoneHook hook) { return hook && zone_hooks().add(hook); }

std::size_t zone_hook_count() { return zone_hooks().size(); }

void truncate_zone_hooks_for_tests(std::size_t count) { zone_hooks().truncate_for_tests(count); }

std::size_t run_zone_hooks(Zone& zone) {
    std::size_t ran = 0;
    for (ZoneHook hook : zone_hooks().entries()) {
        try {
            hook(zone);
            ++ran;
        } catch (const std::exception& e) {
            log::warn("{}: an extension's zone hook failed: {}", zone.name, e.what());
        }
    }
    return ran;
}

} // namespace hailstone::assets
