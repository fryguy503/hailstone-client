#include "app/addon_upscaler_policy.h"
#include "app/client_app_internal.h"

namespace hailstone::app::client_internal {

std::string ClientApp::proposed_upscaler_problem(std::string_view provider) const {
    if (!conn_) return {};
    const auto& rules = conn_->server_rules();
    if (!rules || rules->provisional || !rules->addons.enabled) return {};
    const auto folder = provider.empty() ? std::filesystem::path{}
                                         : render::upscaler_provider_library(platform::upscalers_dir(), provider).parent_path();
    return addon_upscaler_problem(rules->addons, read_addon_registry(platform::data_dir()), provider, folder);
}

std::string ClientApp::upscaler_addon_problem(const plugin::Rules& rules) const {
    if (!rules.addons.enabled) return {};
    const auto* provider = display_.upscaler_provider();
    return addon_upscaler_problem(rules.addons, read_addon_registry(platform::data_dir()),
                                 provider ? std::string_view(provider->name()) : std::string_view{},
                                 provider ? provider->loaded_folder() : std::filesystem::path{});
}

} // namespace hailstone::app::client_internal
