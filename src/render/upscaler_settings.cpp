#include "render/upscaler_provider.h"

#include <algorithm>
#include <system_error>

#include "core/addon_manifest.h"
#include "core/path_utf8.h"

namespace hailstone::render {

bool upscaler_provider_name_ok(std::string_view name) {
    return addon_name_ok(name) && name != "fsr1" && name != "taa" && name != "fsr3" && name != "off" && name != "fast";
}

std::filesystem::path upscaler_provider_library(const std::filesystem::path& upscalers_dir, std::string_view name) {
    const std::string file = std::string(name) + std::string(platform::shared_library_suffix());
    return upscalers_dir / std::filesystem::path(std::u8string(name.begin(), name.end())) /
           std::filesystem::path(std::u8string(file.begin(), file.end()));
}

std::vector<std::string> installed_upscaler_providers(const std::filesystem::path& upscalers_dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(upscalers_dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        const std::string name = path_utf8(it->path().filename());
        if (upscaler_provider_name_ok(name) &&
            std::filesystem::is_regular_file(upscaler_provider_library(upscalers_dir, name), ec))
            out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> upscaler_choices_after_client(const std::vector<BuiltInUpscaler>& built_in,
                                                       const std::vector<std::string>& installed) {
    std::vector<std::string> out;
    for (const auto& own : built_in) out.push_back(own.name);
    for (const auto& name : installed)
        if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
    return out;
}

Upscaler upscaler_from_setting(std::string_view name) {
    const Upscaler u = parse_upscaler(name);
    if (u == Upscaler::Fsr1 && name != upscaler_name(Upscaler::Fsr1) && upscaler_provider_name_ok(name))
        return Upscaler::External;
    return u;
}

} // namespace hailstone::render
