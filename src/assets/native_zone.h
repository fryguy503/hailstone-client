#pragma once

#include <filesystem>

#include "assets/zone.h"

namespace hailstone::assets {

// An original zone uses a versioned, self-contained ZIP. No entry is extracted to disk.
Zone load_native_zone(const std::filesystem::path& path, std::string_view name, const ZoneLoadCancel& cancel = {});

} // namespace hailstone::assets
