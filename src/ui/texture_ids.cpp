#include "ui/texture_ids.h"

namespace hailstone::ui {

// The host validates Lua handles and the renderer registers and retires them.
// Keep a single registry across the shared-library boundary.
std::unordered_set<const void*>& live_texture_ids() {
    static std::unordered_set<const void*> ids;
    return ids;
}
void texture_id_added(const void* id) {
    if (id) live_texture_ids().insert(id);
}
std::uint64_t& texture_id_removals() {
    static std::uint64_t removals = 0;
    return removals;
}
void texture_id_removed(const void* id) {
    if (live_texture_ids().erase(id)) ++texture_id_removals();
}
bool texture_id_live(const void* id) { return id && live_texture_ids().contains(id); }

} // namespace hailstone::ui
