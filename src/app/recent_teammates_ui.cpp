#include "app/recent_teammates_ui.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <map>
#include <utility>

#include "core/ascii_case.h"
#include "game/eq_names.h"
#include "net/game_connection.h"
#include "ui/lua/paint_tracking.h"

namespace hailstone::app {

namespace {

std::int64_t now_seconds(UiHost& host) {
    return host.unix_time ? host.unix_time() : static_cast<std::int64_t>(std::time(nullptr));
}

std::string age(std::int64_t now, std::int64_t when, std::int64_t& refresh) {
    if (when <= 0) return {};
    const auto seconds = std::max<std::int64_t>(0, now - when);
    const int unit = seconds < 3600 ? 60 : seconds < 86400 ? 3600 : 86400;
    refresh = std::min(refresh, now + unit - seconds % unit);
    if (seconds < 60) return "Just now";
    return std::to_string(seconds / unit) + (unit == 60 ? "m ago" : unit == 3600 ? "h ago" : "d ago");
}

struct ByName {
    bool operator()(std::string_view a, std::string_view b) const { return icompare(a, b) < 0; }
};

} // namespace

void RecentTeammatesUi::cancel() {
    dialog_.clear();
    title_.clear();
    note_.clear();
    party_ = {};
    selected_.clear();
    dirty_ = true;
}

std::string RecentTeammatesUi::action(const net::GameConnection& conn, const std::string& name) const {
    if (conn.group().has_member(name) || iequals(name, conn.character_name())) return "Grouped";
    for (const auto& sent : sent_)
        if (iequals(sent.name, name)) return "Invited";
    return slots_ > 0 ? "Invite" : "";
}

void RecentTeammatesUi::refresh(UiHost& host) {
    const auto& conn = *host.conn;
    const auto& history = conn.recent_teammates();
    if (character_ != history.character_id()) {
        *this = {};
        character_ = history.character_id();
    }
    const auto now = now_seconds(host);
    const auto& group = conn.group();
    const auto expired = std::erase_if(sent_, [&](const Invitation& sent) {
        return sent.until <= now || group.has_member(sent.name);
    });
    // Leave room for invitations sent from this page during its short re-send delay.
    const bool leader = !group.active || group.is_leader(conn.character_name());
    const int occupied = group.active ? std::max(1, group.count()) : 1;
    const int available = leader && group.inviter.empty()
        ? std::max(0, game::kGroupSlots - occupied - static_cast<int>(sent_.size())) : 0;
    for (std::size_t i = 0; i < members_.size(); ++i) {
        if (members_[i] == group.slots[i].name) continue;
        members_[i] = group.slots[i].name;
        dirty_ = true;
    }
    if (dirty_ || expired || slots_ != available || revision_ != history.revision() ||
        classes_ != game::class_names_revision() || now >= next_refresh_) {
        if (dialog_ == "note" && !history.contains(title_)) cancel();
        revision_ = history.revision();
        classes_ = game::class_names_revision();
        slots_ = available;
        next_refresh_ = now + 86400;
        for (const auto& sent : sent_) next_refresh_ = std::min(next_refresh_, sent.until);
        rebuild(conn, now);
        dirty_ = false;
    }
    if (!history.groups().empty())
        ui::lua::paint::note_redraw_in(std::chrono::seconds(next_refresh_ - now));
}

void RecentTeammatesUi::rebuild(const net::GameConnection& conn, std::int64_t now) {
    const auto& history = conn.recent_teammates();
    for (auto* d : {&groups_, &players_, &guilds_, &picks_}) {
        d->rows.clear();
        d->columns = d == &picks_ ? 13 : 12;
    }
    group_indices_.clear();
    const auto zone = [](const game::RecentGroup& group) {
        return group.zone.empty() ? std::string("Unknown zone") : group.zone;
    };
    auto player = [&](const game::RecentTeammate& m, const game::RecentGroup& group, const std::string& key) {
        std::string portrait;
        if (game::is_playable_race(m.race) && m.gender <= 1)
            portrait = game::race_name(m.race) + (m.gender == 0 ? "MaleIcon" : "Icon");
        return ListRow{{"player", m.name, m.level ? std::to_string(m.level) : "",
                        m.class_id ? game::class_name(m.class_id) : "", m.class_id ? std::to_string(m.class_id) : "",
                        portrait, m.guild, zone(group), age(now, group.when, next_refresh_), history.note(m.name),
                        action(conn, m.name), key}, {1, 1, 1}, std::nullopt};
    };

    // The newest occurrence of each player supplies the two flat indexes, even
    // when the group they came from is collapsed. Never infer a missing guild.
    std::set<std::string, ByName> seen;
    std::map<std::string, std::vector<std::size_t>, ByName> guilds;
    const auto& groups = history.groups();
    for (std::size_t i = 0; i < groups.size(); ++i) {
        const auto& g = groups[i];
        const auto key = "g/" + std::to_string(g.when) + "/" + std::to_string(groups.size() - i);
        const bool open = !closed_.contains(key);
        const auto first = groups_.rows.size();
        groups_.rows.push_back({{"group", zone(g), std::to_string(g.members.size()), open ? "open" : "closed",
                                 "", "", "", zone(g), age(now, g.when, next_refresh_), "", "", key},
                                {1, 1, 1}, std::nullopt});
        for (const auto& m : g.members) {
            auto row = player(m, g, m.name);
            if (row.texts[10] == "Invite") groups_.rows[first].texts[10] = "Regroup";
            if (seen.insert(m.name).second) {
                guilds[m.guild].push_back(players_.rows.size());
                players_.rows.push_back(row);
            }
            if (open) {
                row.texts[11] = key + "/" + m.name;
                groups_.rows.push_back(std::move(row));
            }
        }
        group_indices_.resize(groups_.rows.size(), i);
    }
    auto append_guild = [&](const auto& entry) {
        const auto& [name, indices] = entry;
        const auto key = "guild/" + name;
        const bool open = !closed_.contains(key);
        guilds_.rows.push_back({{"guild", name.empty() ? "Guild unknown" : name, std::to_string(indices.size()),
                                 open ? "open" : "closed", "", "", "", "", "", "", "", key},
                                {1, 1, 1}, std::nullopt});
        if (open)
            for (auto index : indices) guilds_.rows.push_back(players_.rows[index]);
    };
    guild_count_ = 0;
    for (const auto& g : guilds) {
        if (g.first.empty()) continue;
        append_guild(g);
        ++guild_count_;
    }
    if (auto unknown = guilds.find(""); unknown != guilds.end()) append_guild(*unknown);

    // Keep the original choices while the roster changes, never substituting
    // someone new under an already checked row.
    int left = slots_;
    for (const auto& m : party_.members) {
        if (!history.contains(m.name)) {
            selected_.erase(m.name);
            continue;
        }
        auto row = player(m, party_, m.name);
        if (row.texts[10] != "Invite" || !left) selected_.erase(m.name);
        const bool checked = selected_.contains(m.name);
        if (checked) --left;
        row.texts.push_back(checked ? "1" : "0");
        picks_.rows.push_back(std::move(row));
    }
}

const ListData* RecentTeammatesUi::list(UiHost& host, std::string_view id) {
    if (!host.conn) return nullptr;
    refresh(host);
    if (id == "RecentGroups") return &groups_;
    if (id == "RecentPlayers") return &players_;
    if (id == "RecentGuilds") return &guilds_;
    if (id == "RecentPicks") return &picks_;
    return nullptr;
}

std::string RecentTeammatesUi::text(UiHost& host, std::string_view id) {
    if (!host.conn) return {};
    refresh(host);
    if (id == "RecentGroups") return std::to_string(host.conn->recent_teammates().groups().size());
    if (id == "RecentPlayers") return std::to_string(players_.rows.size());
    if (id == "RecentGuilds") return std::to_string(guild_count_);
    if (id == "RecentDialog") return dialog_;
    if (id == "RecentTitle") return title_;
    if (id == "RecentNote") return note_;
    if (id == "RecentSlots") return std::to_string(slots_);
    return {};
}

bool RecentTeammatesUi::set_note(UiHost& host, const std::string& text) {
    if (!host.conn || !game::RecentTeammates::valid_note(text)) return false;
    refresh(host);
    if (dialog_ != "note") return false;
    note_ = text;
    return true;
}

bool RecentTeammatesUi::invite(UiHost& host, const std::string& name) {
    if (slots_ <= 0 || !host.conn->invite_teammate(name)) return false;
    sent_.push_back({name, now_seconds(host) + 30});
    --slots_;
    dirty_ = true;
    return true;
}

bool RecentTeammatesUi::activate(UiHost& host, std::string_view id, int row, int column) {
    const auto* data = list(host, id);
    if (!data || row < 0 || static_cast<std::size_t>(row) >= data->rows.size()) return false;
    const auto index = static_cast<std::size_t>(row);
    const auto& t = data->rows[index].texts;
    const auto& name = t[1];
    if (data == &picks_) {
        if (column != 0 || t[10] != "Invite") return false;
        if (!selected_.erase(name)) {
            if (static_cast<int>(selected_.size()) >= slots_) return false;
            selected_.insert(name);
        }
    } else if (!dialog_.empty()) return false;
    else if (column == 0 && t[0] == "player") {
        dialog_ = "note";
        title_ = name;
        note_ = t[9];
    } else if (column == 0) {
        if (!closed_.erase(t[11])) closed_.insert(t[11]);
    } else if (column == 1 && t[10] == "Invite") {
        return invite(host, name);
    } else if (column == 1 && t[10] == "Regroup") {
        dialog_ = "regroup";
        title_ = name;
        party_ = host.conn->recent_teammates().groups()[group_indices_[index]];
        for (const auto& m : party_.members)
            if (action(*host.conn, m.name) == "Invite" && static_cast<int>(selected_.size()) < slots_)
                selected_.insert(m.name);
    } else return false;
    dirty_ = true;
    return true;
}

bool RecentTeammatesUi::click(UiHost& host, std::string_view id) {
    if (!host.conn) return false;
    refresh(host);
    if (id == "RecentSave" && dialog_ == "note") {
        if (!host.conn->recent_teammates().set_note(title_, note_)) return false;
    } else if (id == "RecentSend" && dialog_ == "regroup") {
        bool sent = false;
        for (const auto& row : picks_.rows)
            if (row.texts[12] == "1" && invite(host, row.texts[1])) sent = true;
        if (!sent) return false;
    } else if (id != "RecentCancel") return false;
    cancel();
    return true;
}

} // namespace hailstone::app
