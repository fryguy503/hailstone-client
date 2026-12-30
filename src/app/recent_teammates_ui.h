#pragma once

// The Recent page of FriendsWindow. Both packs read the same lists and use the
// same note editor and selection of people to invite from a previous group.

#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/lua_ui_windows.h"
#include "game/group.h"

namespace hailstone::app {

class RecentTeammatesUi {
public:
    const ListData* list(UiHost& host, std::string_view id);
    std::string text(UiHost& host, std::string_view id);
    bool set_note(UiHost& host, const std::string& text);
    bool activate(UiHost& host, std::string_view id, int row, int column);
    bool click(UiHost& host, std::string_view id);
    void cancel();

private:
    struct Invitation {
        std::string name;
        std::int64_t until;
    };
    void refresh(UiHost& host);
    void rebuild(const net::GameConnection& conn, std::int64_t now);
    std::string action(const net::GameConnection& conn, const std::string& name) const;
    bool invite(UiHost& host, const std::string& name);

    std::uint64_t character_ = 0, revision_ = 0, classes_ = 0;
    std::int64_t next_refresh_ = 0;
    bool dirty_ = true;
    int slots_ = 0, guild_count_ = 0;
    std::array<std::string, game::kGroupSlots> members_;
    std::vector<Invitation> sent_;
    std::set<std::string> closed_;

    ListData groups_, players_, guilds_, picks_;
    std::vector<std::size_t> group_indices_;
    std::string dialog_, title_, note_;
    game::RecentGroup party_;
    std::set<std::string> selected_;
};

} // namespace hailstone::app
