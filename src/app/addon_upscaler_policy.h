#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "app/addon_install.h"
#include "plugin/policy.h"

namespace hailstone::app {

// Check the installed folder before Apply and the loaded folder at admission or after recovery. An opted-in server
// refuses entry if the active provider is disallowed, changed, or different from a required provider. The loaded
// folder may be a copy: checking only the current installation would accept an update that is not running yet.
std::string addon_upscaler_problem(const plugin::AddonRules& rules, const AddonRegistry& registry,
                                  std::string_view active_name, const std::filesystem::path& loaded_folder);

// The upscaler setting (display.upscaler) as the client loads it. A provider the player switched off is loaded as the
// renderer's fallback for a missing provider (FSR 3.1, or TAA where the GPU lacks it); the saved setting itself is not
// changed, so switching the provider on again brings it back. Any other setting is returned as it is.
std::string upscaler_setting_when_on(std::string_view setting, const AddonSwitches& off);

// The installed upscaler providers (`names`) that are not switched off, in the same order.
std::vector<std::string> upscaler_providers_on(std::vector<std::string> names, const AddonSwitches& off);

} // namespace hailstone::app
