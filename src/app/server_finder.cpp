#include "app/server_finder.h"

#include <algorithm>

namespace hailstone::app {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string host_key(std::string_view host) {
    while (!host.empty() && (host.front() == ' ' || host.front() == '\t')) host.remove_prefix(1);
    while (!host.empty() && (host.back() == ' ' || host.back() == '\t' || host.back() == '.')) host.remove_suffix(1);
    return lower(host);
}

bool same_address(const ServerProfile& p, const ServerIndexEntry& s) {
    return p.port == s.port && host_key(p.host) == host_key(s.host);
}

} // namespace

std::vector<ServerFinderEntry> server_finder_entries(const ServerIndex& index, const AddonIndex* addon_index,
                                                     const std::vector<ServerProfile>& profiles,
                                                     const AddonsHad& had) {
    std::vector<ServerFinderEntry> out;
    out.reserve(index.servers.size());
    for (const ServerIndexEntry& s : index.servers) {
        ServerFinderEntry e;
        e.server = s;
        const ServerProfile* mine = nullptr;
        for (const auto& p : profiles)
            if (!mine && p.index_id == s.id) mine = &p;
        if (mine) {
            e.moved = !same_address(*mine, s);
        } else {
            for (const auto& p : profiles)
                if (!mine && same_address(p, s)) mine = &p;
        }
        if (mine) e.profile = mine->id;
        for (const ServerIndexAddon& a : s.addons) {
            ServerFinderAddon fa;
            fa.name = a.name;
            fa.required = a.required;
            if (addon_index)
                for (const auto& listed : addon_index->addons)
                    if (fa.source.empty() && lower(listed.name) == lower(a.name)) {
                        fa.source = listed.source;
                        fa.key = listed.key;
                    }
            const bool by_name = std::any_of(had.names.begin(), had.names.end(),
                                             [&](const std::string& n) { return lower(n) == lower(a.name); });
            const std::string repo = addon_repo_key(fa.source);
            const bool by_repo = !repo.empty() && std::any_of(had.sources.begin(), had.sources.end(),
                                                              [&](const std::string& src) {
                                                                  return addon_repo_key(src) == repo;
                                                              });
            fa.state = by_name || by_repo     ? ServerFinderAddon::State::Installed
                       : !fa.source.empty()   ? ServerFinderAddon::State::Missing
                                              : ServerFinderAddon::State::Unlisted;
            e.addons.push_back(std::move(fa));
        }
        out.push_back(std::move(e));
    }
    return out;
}

ServerProfile server_finder_profile(const ServerIndexEntry& server, const std::filesystem::path& servers) {
    ServerProfile p;
    p.id = make_profile_id(server.name, servers);
    p.name = server.name;
    p.host = server.host;
    p.port = server.port;
    p.index_id = server.id;
    return p;
}

std::vector<const ServerFinderAddon*> server_finder_missing_required(const ServerFinderEntry& entry) {
    std::vector<const ServerFinderAddon*> out;
    for (const auto& a : entry.addons)
        if (a.required && a.state == ServerFinderAddon::State::Missing) out.push_back(&a);
    return out;
}

} // namespace hailstone::app
