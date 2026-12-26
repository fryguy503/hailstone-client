#include "app/addon_upscaler_policy.h"

#include <algorithm>
#include <format>

#include "core/ascii_case.h"
#include "render/temporal.h"
#include "render/upscaler_provider.h"

namespace hailstone::app {

namespace {

bool loaded_files_match(const InstalledAddon& addon, const std::filesystem::path& folder) {
    if (addon.files.empty() || folder.empty()) return false;
    for (const auto& file : addon.files) {
        const std::filesystem::path relative(
            std::u8string(reinterpret_cast<const char8_t*>(file.path.data()), file.path.size()));
        // Registries are checked when read, but keep this helper safe for a caller's own records too.
        if (relative.empty() || relative.is_absolute() || relative.has_root_name()) return false;
        for (const auto& part : relative)
            if (part == "..") return false;
        // Remembered by size and time: a provider's vendor libraries can be tens of MB, checked at each zone-in.
        if (!addon_file_matches(folder / relative, file.size, file.sha256)) return false;
    }
    return true;
}

} // namespace

std::string upscaler_setting_when_on(std::string_view setting, const AddonSwitches& off) {
    if (render::upscaler_provider_name_ok(setting) && off.off(AddonKind::Upscaler, setting)) {
        // The renderer's own fallback for a provider that is not there (render::provider_fallback, as
        // render/vk_context.cpp takes it): the best built-in upscaler, FSR 3.1, which the renderer makes TAA where
        // the GPU lacks it. Frame generation then runs as it does with a missing provider.
        return std::string(render::upscaler_name(render::provider_fallback(false, true)));
    }
    return std::string(setting);
}

std::vector<std::string> upscaler_providers_on(std::vector<std::string> names, const AddonSwitches& off) {
    std::erase_if(names, [&](const std::string& p) { return off.off(AddonKind::Upscaler, p); });
    return names;
}

std::string addon_upscaler_problem(const plugin::AddonRules& rules, const AddonRegistry& registry,
                                  std::string_view active_name, const std::filesystem::path& loaded_folder) {
    if (!rules.enabled) return {};
    if (!rules.error.empty()) return rules.error;
    const InstalledAddon* active = nullptr;
    for (const auto& addon : registry.addons)
        if (addon.kind == AddonKind::Upscaler && iequals(addon.name, active_name)) active = &addon;
    if (!active_name.empty()) {
        const bool unreadable = std::any_of(registry.unreadable.begin(), registry.unreadable.end(),
                                           [&](const UnreadableAddon& addon) {
                                               return iequals(addon.name, active_name) &&
                                                      (!addon.kind || *addon.kind == AddonKind::Upscaler);
                                           });
        if (unreadable)
            return std::format("The '{}' upscaler has an unreadable add-on record. Reinstall it, then use Apply "
                               "or restart Hailstone.", active_name);
        const std::string_view source = active ? std::string_view(active->source) : std::string_view{};
        if (!plugin::addon_allowed(rules, source) || (!rules.default_allow && !active))
            return std::format("This server does not allow the '{}' upscaler. Choose an allowed upscaler "
                               "in Graphics, then use Apply or restart Hailstone.", active_name);
        if (active && !loaded_files_match(*active, loaded_folder))
            return std::format("The '{}' upscaler files do not match the add-on record. Reinstall it if "
                               "needed, then use Apply or restart Hailstone.", active_name);
    }
    for (const auto& addon : registry.addons) {
        if (addon.kind != AddonKind::Upscaler || !plugin::addon_required(rules, addon.source)) continue;
        if (!addon_enabled(addon))
            return std::format("This server requires the '{}' upscaler, which is switched off in Add-ons. Switch it on "
                               "there, select it in Graphics, then use Apply or restart Hailstone.", addon.name);
        if (!iequals(addon.name, active_name))
            return std::format("This server requires the '{}' upscaler to run. Select it in Graphics, then "
                               "use Apply or restart Hailstone.", addon.name);
    }
    return {};
}

} // namespace hailstone::app
