#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "app/addon_install.h"
#include "plugin/policy.h"

namespace hailstone::app {

// Check the installed folder before Apply and the loaded folder at admission or after recovery. An opted-in server
// refuses entry if the active provider is disallowed, changed, or different from a required provider. The loaded
// folder may be a copy: checking only the current installation would accept an update that is not running yet.
std::string addon_upscaler_problem(const plugin::AddonRules& rules, const AddonRegistry& registry,
                                  std::string_view active_name, const std::filesystem::path& loaded_folder);

} // namespace hailstone::app
