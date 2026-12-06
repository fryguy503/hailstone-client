// Find servers (docs/server-index.md): the server index's servers on the login screen, a Hailstone feature with no
// original counterpart. The add-on manager fetches the index (AddonManager::refresh_server_index); this builds the
// view from it, the saved servers and the add-ons the player has, and does what its buttons ask.

#include "app/client_app_internal.h"
#include "app/server_finder.h"
#include "core/ascii_case.h"
#include "core/log.h"
#include "platform/open_folder.h"

namespace hailstone::app {

namespace client_internal {

namespace {

const char* addon_state(ServerFinderAddon::State s) {
    switch (s) {
    case ServerFinderAddon::State::Installed: return "installed";
    case ServerFinderAddon::State::Missing: return "missing";
    case ServerFinderAddon::State::Unlisted: return "unlisted";
    }
    return "unlisted";
}

} // namespace

void ClientApp::update_server_index_view(const AddonsStatus& st) {
    ui::ServerIndexView& v = login_view_.server_index;
    v.fetching = st.server_index_fetching;
    v.loaded = st.server_index.has_value();
    v.error = st.server_index_error;
    // What the player has: installed (or being installed), and put in by hand.
    AddonsHad had;
    for (const AddonStatus& a : st.addons) {
        had.names.push_back(a.addon.name);
        had.sources.push_back(a.addon.source);
    }
    for (const ManualAddon& m : manual_addons_) had.names.push_back(m.name);
    server_finder_ = st.server_index ? server_finder_entries(*st.server_index, st.index ? &*st.index : nullptr,
                                                             login_view_.profiles, had)
                                     : std::vector<ServerFinderEntry>{};
    v.servers.clear();
    v.servers.reserve(server_finder_.size());
    for (const ServerFinderEntry& e : server_finder_) {
        ui::ServerIndexItemView item;
        item.id = e.server.id;
        item.name = e.server.name;
        item.host = e.server.host;
        item.port = e.server.port;
        item.description = e.server.description;
        item.discord = e.server.discord;
        item.website = e.server.website;
        item.profile = e.profile;
        item.moved = e.moved;
        for (const ServerFinderAddon& a : e.addons) {
            ui::ServerIndexAddonView av{a.name, a.required, addon_state(a.state), {}};
            // What it is, from its manifest as the store fetched it (Find servers fetches the store's list too).
            for (const AddonCatalogEntry& c : st.catalog)
                if (c.manifest && iequals(c.addon.name, a.name)) av.description = c.manifest->description;
            item.addons.push_back(std::move(av));
        }
        item.missing_required = static_cast<int>(server_finder_missing_required(e).size());
        v.servers.push_back(std::move(item));
    }
}

void ClientApp::server_index_login_action(ui::LoginAction action) {
    using A = ui::LoginAction;
    ui::ServerIndexView& v = login_view_.server_index;
    if (action == A::ServerIndexRefresh) {
        if (addons_) addons_->refresh_server_index(true);
        return;
    }
    const ServerFinderEntry* entry = nullptr;
    for (const auto& e : server_finder_)
        if (e.server.id == v.choice) entry = &e;
    if (!entry) return;
    const ServerIndexEntry& server = entry->server;
    // The install card of an add-on the add-on index lists, held to its name and key as a suggestion's is.
    auto expect_of = [](const ServerFinderAddon& a) { return AddonExpect{a.name, a.key.value_or(Ed25519PublicKey{})}; };
    switch (action) {
    case A::ServerIndexAdd: {
        if (login_view_.busy) break;
        if (!entry->profile.empty()) {
            // Saved already (added from here, or by hand at the same address): picked, not saved again.
            if (const ServerProfile* p = find_profile(login_view_.profiles, entry->profile)) {
                ui::select_profile(login_view_, static_cast<int>(p - login_view_.profiles.data()));
                config_.set("login.profile", p->id);
                config_.save(config_path_);
                login_view_.status = {p->name + " is in your servers already.", false};
            }
        } else {
            const ServerProfile p = server_finder_profile(server, login_view_.servers_dir);
            if (std::string why = ui::add_login_profile(login_view_, config_, p); !why.empty()) {
                login_view_.status = {why, true};
                break;
            }
            config_.save(config_path_);
            log::info("Servers: added {} ({}:{}) from the server index", server.name, server.host, server.port);
            login_view_.status = {"Added " + server.name + ".", false};
        }
        // Its required add-ons the player does not have, a card each: nothing installs without its own yes.
        const auto missing = server_finder_missing_required(*entry);
        if (!missing.empty() && addons_) {
            std::vector<AddonManager::Card> cards;
            for (const ServerFinderAddon* a : missing) cards.push_back({a->source, expect_of(*a)});
            addons_->inspect_for(server.name, std::move(cards)); // (each UI shows the cards where Find servers is)
        }
        addons_listed_ = {}; // the view again: it is saved now
        break;
    }
    case A::ServerIndexMove: {
        if (login_view_.busy || !entry->moved || entry->profile.empty()) break;
        if (std::string why = ui::move_login_profile(login_view_, entry->profile, server.host, server.port);
            !why.empty()) {
            login_view_.status = {why, true};
            break;
        }
        log::info("Servers: {} moved to {}:{} (the server index)", server.name, server.host, server.port);
        login_view_.status = {server.name + " now logs in at " + server.host + ":" + std::to_string(server.port) + ".",
                              false};
        addons_listed_ = {};
        break;
    }
    case A::ServerIndexAddon:
    case A::ServerIndexAddonAll: {
        // Its install card (Install), or a card for each of its add-ons the player does not have, required ones
        // first (Install all): each is installed only on its own yes. The cards show where Find servers is, so the
        // player stays on the list.
        if (!addons_) break;
        std::vector<AddonManager::Card> cards;
        for (bool required : {true, false})
            for (const ServerFinderAddon& a : entry->addons)
                if (a.state == ServerFinderAddon::State::Missing && a.required == required &&
                    (action == A::ServerIndexAddonAll || a.name == v.choice_arg))
                    cards.push_back({a.source, expect_of(a), a.required});
        if (!cards.empty()) addons_->inspect_for(server.name, std::move(cards));
        break;
    }
    case A::ServerIndexOpen: {
        const std::string& url = v.choice_arg == "discord" ? server.discord
                                 : v.choice_arg == "web"   ? server.website
                                                           : std::string();
        if (!url.empty() && !platform::open_url(url)) login_view_.status = {"Could not open " + url, true};
        break;
    }
    default: break;
    }
}

} // namespace client_internal

} // namespace hailstone::app
