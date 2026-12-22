#include "core/frame_sections.h"

namespace hailstone::core::frame_sections {

// The renderer and UI contribute timings to the same frame on the main thread.
std::vector<Entry>& current() {
    static std::vector<Entry> entries;
    return entries;
}

const char* intern(std::string_view name) {
    static std::set<std::string, std::less<>> names;
    auto it = names.find(name);
    if (it == names.end()) it = names.emplace(name).first;
    return it->c_str();
}

std::vector<Bytes>& current_bytes() {
    static std::vector<Bytes> entries;
    return entries;
}

} // namespace hailstone::core::frame_sections
