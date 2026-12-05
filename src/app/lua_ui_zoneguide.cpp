#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string>

#include "app/lua_ui_windows.h"
#include "game/zone_names.h"
#include "game/zone_routes.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

std::string zone_guide_name(const net::GameConnection& conn, std::uint32_t zone) {
    if (conn.zone_guide()) {
        if (const auto* entry = conn.zone_guide()->find(zone); entry && !entry->name.empty()) return entry->name;
    }
    auto name = game::zone_long_name(zone);
    if (name.empty() && zone) name = "Zone " + std::to_string(zone);
    return name;
}

class FindLocationWindow final : public StockWindow {
public:
    FindLocationWindow() : StockWindow("FindLocationWnd", false) {}

    bool shown(UiHost& host) override { return host.in_game && host.find_open; }
    void set_shown(UiHost& host, bool show) override { host.find_open = show; }

    const ListData* list(UiHost& host, std::string_view id) override {
        if (id != "FLW_FindLocationList" || !host.in_game || !host.conn || !host.find_open) return nullptr;
        auto& conn = *host.conn;
        conn.request_find_locations();
        if (host.conn != &conn || !host.in_game) return nullptr;
        const auto context = conn.zone_action_context();
        if (context != context_ || conn.find_locations_revision() != revision_ ||
            conn.zone_guide_revision() != guide_revision_) {
            context_ = context;
            revision_ = conn.find_locations_revision();
            guide_revision_ = conn.zone_guide_revision();
            rows_ = ListData{2, -1, {}, {"Location", "Type"}, {170, 120}};
            refs_.clear();
            const auto& locations = conn.find_locations();
            for (std::size_t i = 0; i < locations.size(); ++i) {
                const auto& entry = locations[i];
                if (entry.name.empty() || !entry.id || entry.id > std::numeric_limits<std::uint16_t>::max()) continue;
                rows_.rows.push_back(ListRow{{entry.name, entry.description}});
                refs_.push_back({false, i});
            }
            const auto& connections = conn.find_zone_connections();
            for (std::size_t i = 0; i < connections.size(); ++i) {
                const auto& entry = connections[i];
                if (!entry.destination || !can_find(entry)) continue;
                auto name = zone_guide_name(conn, entry.destination);
                if (entry.number) name += " - " + std::to_string(entry.number);
                rows_.rows.push_back(ListRow{{std::move(name), "Zone connection"}});
                refs_.push_back({true, i});
            }
        }
        return &rows_;
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (id == "FLW_FindPathButton") {
            const auto* conn = current(host);
            out.enabled = conn && rows_.selected >= 0;
        }
    }

    bool list_click(UiHost& host, std::string_view id, int row, bool right, int) override {
        if (id != "FLW_FindLocationList" || right || !current(host)) return false;
        rows_.selected = row >= 0 && static_cast<std::size_t>(row) < refs_.size() ? row : -1;
        return true;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (id != "FLW_FindPathButton" || button != "left" || rows_.selected < 0) return false;
        auto* conn = current(host);
        if (!conn) return false;
        const auto ref = refs_[static_cast<std::size_t>(rows_.selected)];
        return conn->find_server_location(ref.connection, ref.index, revision_);
    }

private:
    struct FindRow { bool connection; std::size_t index; };
    ListData rows_;
    std::vector<FindRow> refs_;
    std::uint64_t context_ = 0, revision_ = 0, guide_revision_ = 0;

    static bool can_find(const net::FindZoneConnection& row) {
        const auto kind = static_cast<game::FindKind>(row.kind);
        if (kind == game::FindKind::Switch)
            return row.switch_id != 0 && row.switch_id <= std::numeric_limits<std::uint16_t>::max();
        return kind == game::FindKind::Point && std::isfinite(row.point.x) &&
               std::isfinite(row.point.y) && std::isfinite(row.point.z);
    }

    net::GameConnection* current(UiHost& host) const {
        if (!host.in_game || !host.find_open || !host.conn ||
            context_ != host.conn->zone_action_context() || revision_ != host.conn->find_locations_revision() ||
            guide_revision_ != host.conn->zone_guide_revision()) return nullptr;
        return host.conn;
    }
};

struct ZoneGuideView {
    const net::GameConnection* owner = nullptr;
    std::uint64_t revision = 0;
    std::uint32_t current = 0, selected = 0, destination = 0;
    bool path_open = false;
    ListData zones, path;
    std::vector<std::uint32_t> ids;

    void build_path(const net::GameConnection& conn) {
        path = {};
        path.labels = {"Zone"};
        if (conn.zone_guide() && destination && destination != current) {
            const auto& guide = *conn.zone_guide();
            const auto expansions = conn.profile() ? std::optional(conn.profile()->expansions) :
                conn.world_expansions() ? std::optional(conn.world_expansions()) : std::nullopt;
            std::vector<game::ZoneRoutes::Link> links;
            for (const auto& zone : guide.zones) {
                for (const auto& exit : zone.exits) {
                    if (expansions && exit.expansions && (*expansions & exit.expansions) == 0) continue;
                    if (guide.find(exit.destination)) links.emplace_back(zone.id, exit.destination);
                }
            }
            game::ZoneRoutes routes;
            routes.set_server(std::move(links));
            for (const auto id : routes.route(current, destination).zones)
                path.rows.push_back(ListRow{{zone_guide_name(conn, id)}});
        }
        if (path.rows.empty()) path_open = false;
    }

    void update(UiHost& host) {
        if (owner != host.conn) {
            *this = {};
            owner = host.conn;
        }
        const auto* conn = host.conn;
        if (!conn || !host.in_game || !conn->in_zone_before_exit()) return;
        if (revision == conn->zone_guide_revision() && current == conn->zone_id()) return;
        revision = conn->zone_guide_revision();
        current = conn->zone_id();
        zones = {};
        zones.labels = {"Destination"};
        ids.clear();
        if (conn->zone_guide()) {
            for (const auto& record : conn->zone_guide()->zones)
                if (record.id != current) ids.push_back(record.id);
            for (const auto id : ids) zones.rows.push_back(ListRow{{zone_guide_name(*conn, id)}});
        } else {
            selected = destination = 0;
        }
        const auto row = std::find(ids.begin(), ids.end(), selected);
        if (row == ids.end()) selected = 0;
        else zones.selected = static_cast<int>(row - ids.begin());
        build_path(*conn);
    }

    bool current_rows(UiHost& host) const {
        return host.in_game && host.conn && host.conn == owner && revision == host.conn->zone_guide_revision() &&
               current == host.conn->zone_id();
    }
};

class ZoneGuideWindow final : public StockWindow {
public:
    explicit ZoneGuideWindow(std::shared_ptr<ZoneGuideView> view)
        : StockWindow("ZoneGuideWnd", false), view_(std::move(view)) {}

    const ListData* list(UiHost& host, std::string_view id) override {
        if (id != "ZGW_Zones_ListBox" || !host.in_game) return nullptr;
        view_->update(host);
        return &view_->zones;
    }

    bool list_click(UiHost& host, std::string_view id, int row, bool right, int) override {
        if (id != "ZGW_Zones_ListBox" || right || !view_->current_rows(host)) return false;
        auto& v = *view_;
        v.zones.selected = row >= 0 && static_cast<std::size_t>(row) < v.ids.size() ? row : -1;
        v.selected = v.zones.selected >= 0 ? v.ids[static_cast<std::size_t>(row)] : 0;
        return true;
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        view_->update(host);
        const auto& v = *view_;
        if (id == "ZGW_FindPath_Btn") out.enabled = v.selected != 0;
        else if (id == "ZGW_ClearPath_Btn") out.enabled = v.destination != 0;
        else if (id == "ZGW_DataAvailable") out.enabled = !v.ids.empty();
        else if (id == "ZGW_RouteStatus" && v.destination && v.path.rows.empty())
            out.text = v.current == v.destination ? "You have arrived." : "No route from your current zone.";
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (button != "left" || !view_->current_rows(host)) return false;
        if (id == "ZGW_FindPath_Btn" && view_->selected) {
            view_->destination = view_->selected;
            view_->build_path(*host.conn);
            view_->path_open = !view_->path.rows.empty();
            return true;
        }
        if (id == "ZGW_ClearPath_Btn") {
            view_->destination = 0;
            view_->path.rows.clear();
            view_->path_open = false;
            return true;
        }
        return false;
    }

private:
    std::shared_ptr<ZoneGuideView> view_;
};

class ZonePathWindow : public StockWindow {
public:
    explicit ZonePathWindow(std::shared_ptr<ZoneGuideView> view)
        : StockWindow("ZonePathWnd", false), view_(std::move(view)) {}

    bool shown(UiHost& host) override {
        view_->update(host);
        return host.in_game && view_->path_open;
    }

    void set_shown(UiHost& host, bool show) override {
        view_->update(host);
        if (show && view_->path.rows.empty()) {
            if (host.conn) host.conn->show_eqstr(5468, {}, 0xd);
            return;
        }
        view_->path_open = show;
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        if (id != "ZPW_ZoneList" || !host.in_game) return nullptr;
        view_->update(host);
        return &view_->path;
    }

private:
    std::shared_ptr<ZoneGuideView> view_;
};

} // namespace

void add_zone_guide_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    auto guide = std::make_shared<ZoneGuideView>();
    out.push_back(std::make_unique<FindLocationWindow>());
    out.push_back(std::make_unique<ZoneGuideWindow>(guide));
    out.push_back(std::make_unique<ZonePathWindow>(std::move(guide)));
}

} // namespace hailstone::app
