// The social windows: FriendsWindow (CFriendsWnd), GuildManagementWnd (CGuildMgmtWnd), RaidWindow (CRaidWnd) over
// the client's social state (game/social.h). Lists have the stock XML's columns; the buttons run the slash
// commands the C++ windows (app/social_ui.cpp) ran. What the windows do beyond that is listed in docs/unknowns.md.

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <format>
#include <functional>
#include <string>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui_windows.h"
#include "app/recent_teammates_ui.h"
#include "app/ui_input.h"
#include "core/ascii_case.h"
#include "core/file_writer.h"
#include "core/process_serial.h"
#include "core/web_url.h"
#include "game/eq_names.h"
#include "game/fellowship_categories.h"
#include "game/guild_notes.h"
#include "game/guild_ranks.h"
#include "game/quantity_dialog.h"
#include "game/zone_names.h"
#include "mq/commands.h"
#include "net/game_connection.h"
#include "net/social_packets.h"
#include "plugin/lua_keep.h"
#include "ui/ui_ini.h"

namespace hailstone::app {

namespace {

std::string eqstr(UiHost& host, std::uint32_t id, std::vector<std::string> args = {}) {
    return host.conn ? host.conn->strings().format(id, args) : std::string();
}

// A button's command line, sent as it is: no ${...} expansion (mq::LiteralLine). Its text is what other players and
// the server wrote (a guild's URL, channel or MOTD, a member's name), never typed by the player as a command; the
// original has no ${...} at all.
void send_literal(net::GameConnection& c, const std::string& line) {
    mq::LiteralLine literal;
    c.send_command(line);
}

std::string strip_server(const std::string& s) {
    auto dot = s.rfind('.');
    return dot == std::string::npos ? s : s.substr(dot + 1);
}

ListData make_list(std::initializer_list<std::pair<const char*, int>> cols) {
    ListData d;
    d.columns = static_cast<int>(cols.size());
    for (auto [l, w] : cols) {
        d.labels.emplace_back(l);
        d.widths.push_back(w);
    }
    return d;
}

class FriendsWindow : public StockWindow {
public:
    FriendsWindow() : StockWindow("FriendsWindow", false) {}

    void set_shown(UiHost& host, bool show) override {
        StockWindow::set_shown(host, show);
        if (!show) {
            recent_.cancel();
            if (page_ == 2) page_ = 0;
        }
    }
    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn) return nullptr;
        if (id.starts_with("Recent")) return recent_.list(host, id);
        const auto& s = host.conn->social();
        if (id == "FriendsList") {
            friends_ = make_list({{"", 144}});
            friends_.selected = sel_friend_;
            for (const auto& f : s.friends) friends_.rows.push_back({{f}, {1, 1, 1}, std::nullopt});
            return &friends_;
        }
        if (id == "IgnoreList") {
            ignored_ = make_list({{"", 144}});
            ignored_.selected = sel_ignore_;
            for (const auto& i : s.ignored) ignored_.rows.push_back({{strip_server(i)}, {1, 1, 1}, std::nullopt});
            return &ignored_;
        }
        return nullptr;
    }
    RowIdentity list_identity(UiHost& host, const ListData& list, std::size_t) const override {
        if (!host.conn || &list == &friends_ || &list == &ignored_) return {};
        const auto& history = host.conn->recent_teammates();
        return {history.character_id(), history.revision()};
    }
    bool list_click(UiHost& host, std::string_view id, int row, bool right, int column) override {
        if (id.starts_with("Recent")) return !right && recent_.activate(host, id, row, column);
        if (id == "FriendsList") sel_friend_ = row;
        else if (id == "IgnoreList") sel_ignore_ = row;
        else return false;
        return true;
    }
    void child(UiHost& host, std::string_view id, Child& out) override {
        if (id.starts_with("Recent")) out.text = recent_.text(host, id);
        else if (id == "NameInput") out.text = name_;
        else if (id == "IgnoreNameInput") out.text = ignore_name_;
    }
    bool set_text(UiHost& host, std::string_view id, const std::string& text) override {
        if (id == "RecentNote") return recent_.set_note(host, text);
        if (id == "NameInput") name_ = text;
        else if (id == "IgnoreNameInput") ignore_name_ = text;
        else return false;
        return true;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        if (id.starts_with("Recent")) return recent_.click(host, id);
        auto& c = *host.conn;
        auto selected = [](const ListData& d, int sel) {
            return sel >= 0 && sel < static_cast<int>(d.rows.size()) ? d.rows[static_cast<std::size_t>(sel)].texts[0] : std::string();
        };
        // /friends and /ignore toggle a name on or off the list.
        if (id == "AddButton" && !name_.empty()) send_literal(c, "/friends " + name_), name_.clear();
        else if (id == "DeleteButton") {
            if (auto n = selected(friends_, sel_friend_); !n.empty()) send_literal(c, "/friends " + n);
        } else if (id == "IgnoreAddButton" && !ignore_name_.empty()) send_literal(c, "/ignore " + ignore_name_), ignore_name_.clear();
        else if (id == "IgnoreDeleteButton") {
            if (auto n = selected(ignored_, sel_ignore_); !n.empty()) send_literal(c, "/ignore " + n);
        } else if (id == "WhoButton") {
            if (auto n = selected(friends_, sel_friend_); !n.empty()) send_literal(c, "/who all " + n);
        } else return false;
        return true;
    }
    std::optional<int> tab_page(UiHost&, std::string_view id) override { return id == "Subwindows" ? std::optional<int>(page_) : std::nullopt; }
    void set_tab_page(UiHost&, std::string_view id, int page) override {
        if (id != "Subwindows") return;
        if (page != page_) recent_.cancel();
        page_ = page;
    }

private:
    ListData friends_, ignored_;
    RecentTeammatesUi recent_;
    int sel_friend_ = -1, sel_ignore_ = -1, page_ = 0;
    std::string name_, ignore_name_;
};

// GuildManagementWnd (CGuildMgmtWnd). One selected member across the member,
// note and tribute lists (+0x104), which show the members the ShowOffline / HideAlts toggles let through (ini keys of
// those names, default on). The buttons are WndNotification's: Invite, Remove, Make Leader, Promote and Demote run
// /guildinvite, /guildremove, /guildleader and Send_OP_GuildPromote / Send_OP_GuildDemote on the member; Alt sets its
// alt flag (Send_OP_GuildManageBanker); the Notes page's Update its public note (permission 12); the Information
// page the MOTD (permission 0x12), the guild's web page (0x12) and chat channel (the leader), View (/url) and Join
// (/join). The Access page lists the ranks with their names (OP_GuildUpdate action 4) and the permissions per rank;
// a click on a rank's cell flips the permission (action 5) given permission 5 over a lower rank holding it yourself
// (CGuildMgmtWnd_RefreshRanksPage's checkboxes). A double click on a rank (the ranks view) renames it (text entry
// 7657, OP_GuildUpdate action 4) given permission 6 over a lower rank (or as the leader); the members view gives
// each member a combo box of the ranks you may move it to (CGuildMgmtWnd_UpdateRankListMember), which promotes or
// demotes it. The personal notes are the Notes page's third column (game/guild_notes.h, the character's
// GuildNotes.txt); Dump writes /outputfile guild's file. The Tribute page lists each member's tribute and trophy
// tribute states, donations and last donation (CGuildMgmtWnd_UpdateTributeListMember); its two buttons opt the
// selected member out (UpdateButtons: the member opted in, and yourself or permission 22 / 24); the favour label
// is EQType 122. Banner kits and the active banner come from the server. This window owns the list selection,
// filter and unsaved appearance, shared by the Modern and Gamepad packs.
class GuildWindow : public StockWindow {
public:
    GuildWindow() : StockWindow("GuildManagementWnd", false) {}

    // Except for the retained roster, lists are built once a frame, and again after the window changes (a click, a toggle, a
    // selection): a sorted or filtered list reads every row (hs.ListRow), each read asking for the list again, so
    // building it on every ask cost the roster's size squared a frame.
    void frame(UiHost& host) override {
        ++generation_;
        sync_banner(host);
        if (open_ && banner_open_pending_) open_banner(host);
    }

    void set_shown(UiHost& host, bool show) override {
        if (show == open_) return;
        open_ = show;
        if (show) {
            sync_banner(host);
            banner_open_pending_ = true;
            open_banner(host);
        } else {
            if (host.conn) host.conn->guild_banner_close();
            banner_open_pending_ = false;
            cancel_banner_edit(host);
        }
    }

    void ini_loaded(UiHost&, ui::UiIni& ini, const std::filesystem::path&) override {
        ++generation_;
        ini_ = &ini;
        auto read = [&](const char* key) {
            auto v = ini.get("GuildManagementWnd", key);
            char c = v && !v->empty() ? (*v)[0] : '1';
            return c == '1' || c == 't' || c == 'T';
        };
        show_offline_ = read("ShowOffline");
        hide_alts_ = read("HideAlts");
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        const auto& c = *host.conn;
        const auto& g = c.guild();
        bool motd_perm = c.has_guild_permission(kPermMotd);
        const game::GuildMemberInfo* m = selected_member(host);
        if (id == "GuildName") out.text = g.name_of(g.guild_id);
        else if (id == "PlayerCount") out.text = std::to_string(g.members.size());
        else if (id == "Hailstone_GuildRoster") {
            refresh_members(host);
            out.text = roster_summary_;
        } else if (id == "MOTDViewer") {
            out.text = g.motd;
            out.shown = !motd_perm; // UpdateButtons: the viewer for those who may not set it
        } else if (id == "MOTDAuthorLabel") out.text = g.motd_set_by;
        else if (id == "MOTDInput") {
            out.text = motd_.value_or(g.motd);
            out.enabled = motd_perm;
            out.shown = motd_perm;
        } else if (id == "UpdateMOTDButton") out.enabled = out.shown = motd_perm;
        else if (id == "PublicInput") {
            out.text = public_;
            out.enabled = m && c.has_guild_permission(kPermPublicNote);
        } else if (id == "UpdatePublicButton") out.enabled = m && c.has_guild_permission(kPermPublicNote) && public_ != m->public_note;
        // UpdateButtons: the personal note's input with a member selected, its Update while it differs from the
        // member's note.
        else if (id == "PersonalInput") {
            out.text = personal_;
            out.enabled = m != nullptr;
        } else if (id == "UpdatePersonalButton") out.enabled = m && personal_ != personal_note(host, m->name);
        else if (id.rfind("GT_Member_List:", 0) == 0) {
            if (const game::GuildMemberInfo* who = access_member(host, id)) out.enabled = rank_choices(host, *who).enabled;
        } else if (id == "URLInput") {
            out.text = url_.value_or(g.url);
            out.enabled = motd_perm;
        } else if (id == "UpdateURL") out.enabled = motd_perm;
        else if (id == "ChannelInput") {
            out.text = channel_.value_or(g.channel);
            out.enabled = g.rank == 1;
        } else if (id == "UpdateChannel") out.enabled = g.rank == 1;
        else if (id == "ShowOfflineButton") out.checked = show_offline_;
        else if (id == "HideAltButton") out.checked = hide_alts_;
        else if (id == "GT_Member_List") out.shown = !view_ranks_;
        else if (id == "GT_Rank_List") out.shown = view_ranks_;
        else if (id == "AltFlagButton") {
            out.enabled = member_button(host, id);
            out.checked = m && m->alt;
        } else if (id == "PromoteButton" || id == "DemoteButton" || id == "MakeLeaderButton" || id == "RemoveButton")
            out.enabled = member_button(host, id);
        else if (id == "InviteButton") // CGuildMgmtWnd's update (every 500 ms): a target and permission 7
            out.enabled = c.world().target_id != 0 && c.has_guild_permission(game::kGuildPermInvite);
        // UpdateButtons: a tribute opt-out for a selected member opted in, yourself (strcmp with your name) or
        // with permission 0x16 (0x18 for the trophy tribute).
        else if (id == "TributeOptOutButton")
            out.enabled = m && m->tribute_on && (m->name == c.character_name() || c.has_guild_permission(kPermTributeOthers));
        else if (id == "TrophyTributeOptOutButton")
            out.enabled = m && m->trophy_on && (m->name == c.character_name() || c.has_guild_permission(kPermTrophyOthers));
        else banner_child(host, id, out);
    }
    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn) return nullptr;
        const auto& g = host.conn->guild();
        auto fresh = [this](std::uint64_t& built) {
            if (built == generation_) return true;
            built = generation_;
            return false;
        };
        if (id == "MemberList") {
            refresh_members(host);
            return &members_;
        }
        if (id == "NoteList") {
            if (fresh(notes_built_)) return &notes_;
            rebuild_names(host);
            // CGuildMgmtWnd_UpdateNoteListMember: the name, the public note and the personal note (member +0x2a0,
            // from LoadPersonalNotes' file); both notes grey for an offline member.
            notes_ = make_list({{"Name", 100}, {"Public Note", 240}, {"Personal Note", 200}});
            for (const auto* m : shown_) {
                if (m->name == selected_name_) notes_.selected = static_cast<int>(notes_.rows.size());
                ListRow r{{m->name, m->public_note, personal_note(host, m->name)}, {1, 1, 1}, std::nullopt};
                if (!m->online()) r.cell_colors = {std::nullopt, argb_to_rgb(0xffc0c0c0), argb_to_rgb(0xffc0c0c0)};
                notes_.rows.push_back(std::move(r));
            }
            return &notes_;
        }
        if (id == "TributeList") {
            if (fresh(tribute_built_)) return &tribute_;
            rebuild_names(host);
            // CGuildMgmtWnd_UpdateTributeListMember @0x682830: the name, the tribute and trophy states (string
            // 0x3292 + on), the donations and the last donation ("%02d/%02d/%02d", empty for 0); the states white
            // with the member's flag (+0x10), else yellow; the other cells grey for an offline member.
            tribute_ = make_list({{"Name", 100}, {"Tribute Status", 100}, {"Trophy Tribute Status", 140}, {"Donations", 85},
                                  {"Last Donation", 130}});
            for (const auto* m : shown_) {
                if (m->name == selected_name_) tribute_.selected = static_cast<int>(tribute_.rows.size());
                ListRow r{{m->name, eqstr(host, kStrOff + (m->tribute_on ? 1u : 0u)), eqstr(host, kStrOff + (m->trophy_on ? 1u : 0u)),
                           std::to_string(m->donations), last_on(m->last_donation)},
                          {1, 1, 1},
                          std::nullopt};
                Rgb online = m->online() ? Rgb{1, 1, 1} : argb_to_rgb(0xffc0c0c0);
                Rgb state = m->tribute_flag ? Rgb{1, 1, 1} : argb_to_rgb(0xffffff00);
                r.cell_colors = {online, state, state, online, online};
                tribute_.rows.push_back(std::move(r));
            }
            return &tribute_;
        }
        if (id == "BannerKitList") {
            sync_banner(host);
            if (fresh(banners_built_)) return &banner_kits_;
            const auto& banner = host.conn->guild_banner();
            banner_kits_ = make_list({{"", 0}, {"Banner", 400}});
            if (banner.status && banner.status->active()) {
                std::string name = banner.status->name;
                if (name.empty()) name = eqstr(host, 634);
                if (name.empty()) name = "Currently active banner";
                const auto color = banner.status->can_remove() ? 0xff00ff00u : 0xffffff00u;
                banner_kits_.rows.push_back({{"", std::move(name)}, argb_to_rgb(color), std::nullopt});
                if (active_banner_selected_) banner_kits_.selected = 0;
            }
            for (const auto& kit : banner.kits) {
                if (selected_banner_kit_ == kit.id) banner_kits_.selected = static_cast<int>(banner_kits_.rows.size());
                banner_kits_.rows.push_back({{"", kit.name}, kit.available ? Rgb{1, 1, 1} : argb_to_rgb(0xff404040), std::nullopt});
            }
            return &banner_kits_;
        }
        if (id == "GT_Rank_List") {
            if (fresh(ranks_built_)) return &ranks_;
            // CGuildMgmtWnd_RefreshRanksPage: each rank's number, name (0x7d89e0) and how many members hold it.
            ranks_ = make_list({{"", 16}, {"Name", 140}, {"#", 30}});
            for (std::uint32_t r = 1; r <= 8; ++r) {
                int n = 0;
                for (const auto& m : g.members) n += m.rank == r ? 1 : 0;
                ranks_.rows.push_back({{std::to_string(r), g.rank_name(r), std::to_string(n)}, {1, 1, 1}, std::nullopt});
            }
            return &ranks_;
        }
        if (id == "GT_Member_List") {
            // CGuildMgmtWnd_UpdateRankListMember: the members the toggles let through, each with the name and a combo
            // box of ranks in column 2 (the child "GT_Member_List:<row>").
            if (fresh(access_built_)) return &access_;
            rebuild_names(host);
            access_ = make_list({{"", 16}, {"Name", 130}, {"Group", 110}, {"", 10}});
            access_.combo_column = 2;
            for (const auto* m : shown_) {
                access_.rows.push_back({{"", m->name, g.rank_name(m->rank), ""}, {1, 1, 1}, std::nullopt});
            }
            return &access_;
        }
        if (id == "GT_Permissions_List") {
            if (fresh(permissions_built_)) return &permissions_;
            // The permissions 1..30 (names: table 0xb617f8), a column per rank 1..8, ticked where the rank has it;
            // a cell you may not change is greyed.
            permissions_ = make_list({{"Permission", 200}, {"1", 20}, {"2", 20}, {"3", 20}, {"4", 20}, {"5", 20},
                                      {"6", 20}, {"7", 20}, {"8", 20}});
            for (std::int32_t p = 1; p <= 30; ++p) {
                ListRow row;
                row.texts.push_back(kPermissionNames[p - 1]);
                row.cell_colors.push_back(std::nullopt);
                for (std::int32_t r = 1; r <= 8; ++r) {
                    row.texts.push_back(g.permissions.has(r, p) ? "X" : "");
                    row.cell_colors.push_back(can_change(host, r, p) ? std::nullopt : std::optional<Rgb>(kGrey));
                }
                permissions_.rows.push_back(std::move(row));
            }
            return &permissions_;
        }
        return nullptr;
    }
    const ListRow& list_row(UiHost& host, const ListData& data, std::size_t index) override {
        if (&data != &members_) return data.rows[index];
        auto& r = members_.rows[index];
        if (!r.texts.empty() || !host.conn) return r;
        const auto& g = host.conn->guild();
        const auto i = member_indices_[index];
        if (i >= g.members.size() || g.roster_revision != member_inputs_.revision) return r;
        // CGuildMgmtWnd::UpdateListMember @0x6842b0: last on in local time, zone for an online member
        // (eqstr 3122 ANONYMOUS for an anonymous one), offline rows 0xc0c0c0.
        const auto& m = g.members[i];
        r.texts = {m.name, std::to_string(m.level), host.conn->guild_member_class(m.class_),
                   g.rank_name(m.rank), m.alt ? "A" : "", last_on(m.last_on),
                   game::guild_member_zone(m, host.conn->strings()), m.public_note, "", ""};
        r.color = m.online() ? Rgb{1, 1, 1} : argb_to_rgb(0xffc0c0c0);
        const auto mask = host.conn->server_ext().guild_member_classes(*host.conn, m.class_);
        const auto class_id = mask ? static_cast<std::uint32_t>(std::countr_zero(mask) + 1) : m.class_;
        if (const auto color = class_rgb(host, class_id))
            r.cell_colors = {std::nullopt, std::nullopt, color};
        return r;
    }
    bool list_click(UiHost& host, std::string_view id, int row, bool right, int column) override {
        ++generation_;
        if (!host.conn) return false;
        if (id == "MemberList" || id == "NoteList" || id == "TributeList") {
            if (right) return true;
            rebuild_names(host);
            if (row < 0 || row >= static_cast<int>(shown_.size())) return true;
            // The member is selected in all the lists; its public and personal notes go to the Notes page's inputs.
            selected_name_ = shown_[static_cast<std::size_t>(row)]->name;
            refresh_members(host);
            members_.selected = row;
            public_ = shown_[static_cast<std::size_t>(row)]->public_note;
            personal_ = personal_note(host, selected_name_);
            return true;
        }
        if (id == "GT_Permissions_List") {
            std::int32_t p = row + 1, r = column;
            if (right || p < 1 || p > 30 || r < 1 || r > 8 || !can_change(host, r, p)) return true;
            host.conn->guild_set_rank_permission(static_cast<std::uint32_t>(r), static_cast<std::uint32_t>(p),
                                                 !host.conn->guild().permissions.has(r, p));
            return true;
        }
        if (id == "BannerKitList") {
            if (right || row < 0) return true;
            sync_banner(host);
            if (banner_draft_) return true;
            const auto& banner = host.conn->guild_banner();
            const bool active = banner.status && banner.status->active();
            if (active && row == 0) {
                selected_banner_kit_.reset();
                active_banner_selected_ = true;
            } else {
                const auto index = static_cast<std::size_t>(row - (active ? 1 : 0));
                if (index < banner.kits.size()) {
                    selected_banner_kit_ = banner.kits[index].id;
                    active_banner_selected_ = false;
                }
            }
            return true;
        }
        return id == "GT_Rank_List" || id == "GT_Member_List";
    }
    bool list_double_click(UiHost& host, std::string_view id, int row, int) override {
        ++generation_;
        // WndNotification 4 on the rank list: with permission 6, as a GM, over a rank below yours or as the leader,
        // CTextEntryWnd::Activate(this, 0, eqstr 7657, 1, 50, the rank's name); OK (0x26, 1) sends OP_GuildUpdate
        // action 4 with the rank and the text.
        if (id != "GT_Rank_List" || !host.conn) return false;
        auto& c = *host.conn;
        auto rank = static_cast<std::int32_t>(row + 1);
        auto mine = static_cast<std::int32_t>(c.guild().rank);
        const game::Spawn* me = c.world().player();
        if (row < 0 || row > 7 || !c.has_guild_permission(kPermRankNames) ||
            !((me && me->gm) || game::guild_rank_above(mine, rank) || mine == 1))
            return true;
        UiHost::TextEntry e;
        e.prompt = eqstr(host, 7657);
        e.min_chars = 1;
        e.max_chars = 50;
        e.text = c.guild().rank_name(static_cast<std::uint32_t>(rank));
        e.done = [&host, rank](const std::string& text) {
            if (host.conn) host.conn->guild_rename_rank(static_cast<std::uint32_t>(rank), text.substr(0, 99));
        };
        host.text_entry = std::move(e);
        return true;
    }
    const ComboData* combo(UiHost& host, std::string_view id) override {
        if (id == "BannerFilter") {
            load_banner_categories(host);
            return &banner_filter_;
        }
        const game::GuildMemberInfo* m = host.conn ? access_member(host, id) : nullptr;
        if (!m) return nullptr;
        RankChoices r = rank_choices(host, *m);
        rank_combo_.choices.clear();
        for (std::int32_t rank : r.ranks) rank_combo_.choices.push_back(host.conn->guild().rank_name(static_cast<std::uint32_t>(rank)));
        rank_combo_.selected = r.selected;
        return &rank_combo_;
    }
    bool combo_select(UiHost& host, std::string_view id, int index) override {
        ++generation_;
        if (id == "BannerFilter") {
            load_banner_categories(host);
            if (host.conn && !banner_draft_ && index >= 0 && index < static_cast<int>(banner_filter_.choices.size()) &&
                index != banner_filter_.selected) {
                banner_filter_.selected = index;
                refresh_banners(host);
            }
            return true;
        }
        const game::GuildMemberInfo* m = host.conn ? access_member(host, id) : nullptr;
        if (!m) return false;
        // The choice's data is its rank: a promotion or demotion when allowed, else the box keeps the member's rank.
        RankChoices r = rank_choices(host, *m);
        if (index >= 0 && index < static_cast<int>(r.ranks.size()) && r.enabled)
            host.conn->guild_change_member_rank(m->name, static_cast<std::uint32_t>(r.ranks[static_cast<std::size_t>(index)]));
        return true;
    }
    bool set_text(UiHost&, std::string_view id, const std::string& text) override {
        ++generation_;
        if (id == "PersonalInput") personal_ = text.substr(0, 255);
        else if (id == "PublicInput") public_ = text.substr(0, 255);
        else if (id == "MOTDInput") motd_ = text;
        else if (id == "URLInput") url_ = text.substr(0, 0xfff);
        else if (id == "ChannelInput") channel_ = text.substr(0, 0xfff);
        else return false;
        return true;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        ++generation_;
        if (!host.conn || button != "left") return false;
        auto& c = *host.conn;
        const auto& g = c.guild();
        const game::GuildMemberInfo* m = selected_member(host);
        if (id == "InviteButton") send_literal(c, "/guildinvite");
        else if (id == "RemoveButton" || id == "MakeLeaderButton" || id == "PromoteButton" || id == "DemoteButton") {
            if (m)
                send_literal(c, (id == "RemoveButton" ? "/guildremove " : id == "MakeLeaderButton" ? "/guildleader "
                                : id == "PromoteButton" ? "/guildpromote " : "/guilddemote ") + m->name);
        } else if (id == "AltFlagButton") {
            if (m) c.guild_set_alt(m->name, !m->alt);
        } else if (id == "UpdatePublicButton") {
            if (m && c.has_guild_permission(kPermPublicNote)) c.guild_set_public_note(m->name, public_);
        } else if (id == "UpdatePersonalButton") {
            // SetPersonalNote, the member's +0x2a0, then SavePersonalNotes.
            if (m) {
                load_notes(host);
                notes_file_.set(m->name, personal_, static_cast<std::uint32_t>(std::time(nullptr)));
                save_notes();
            }
        } else if (id == "DumpButton") {
            // DumpToFile(0, "\t"): /outputfile guild's file under its default name.
            if (host.submit_chat) host.submit_chat("/outputfile guild");
        } else if (id == "UpdateMOTDButton") {
            // Sent by a member of rank 1..8 (Send_OP_SetGuildMOTD).
            if (g.rank >= 1 && g.rank <= 8) send_literal(c, "/guildmotd " + motd_.value_or(g.motd));
            motd_.reset();
        } else if (id == "UpdateURL") {
            c.guild_set_url(url_.value_or(g.url));
            url_.reset();
        } else if (id == "UpdateChannel") {
            c.guild_set_channel(channel_.value_or(g.channel));
            channel_.reset();
        } else if (id == "GotoURL") {
            // The guild's URL is what a guild officer set: only an http(s) page is opened (one without a scheme as
            // /www does, http://). A deliberate difference: what the original opens is not traced (docs/browser.md).
            if (!g.url.empty()) {
                std::string url = g.url.find(':') == std::string::npos ? "http://" + g.url : g.url;
                if (web::url_allowed(url, {})) send_literal(c, "/url " + url);
                else c.ui_message(url + " is not an http or https address.");
            }
        } else if (id == "JoinChannel") {
            if (!g.channel.empty()) send_literal(c, "/join " + g.channel);
        } else if (id == "ShowOfflineButton" || id == "HideAltButton") {
            bool& v = id == "ShowOfflineButton" ? show_offline_ : hide_alts_;
            v = !v;
            if (ini_) ini_->put("GuildManagementWnd", id == "ShowOfflineButton" ? "ShowOffline" : "HideAlts", v ? "1" : "0");
        } else if (id == "TributeOptOutButton" || id == "TrophyTributeOptOutButton") {
            // WndNotification: Send_OP_GuildOptInOut / Send_OP_GuildTrophyOptInOut(the selected member, 0), sent
            // as the button is (the original does not check its state again).
            if (m) {
                if (id == "TributeOptOutButton") c.guild_tribute_opt_out(m->name);
                else c.guild_trophy_opt_out(m->name);
            }
        } else if (id == "GT_ViewMembers_Btn") view_ranks_ = false;
        else if (id == "GT_ViewRanks_Btn") view_ranks_ = true;
        else return click_banner(host, id);
        return true;
    }
    std::optional<int> tab_page(UiHost&, std::string_view id) override { return id == "Subwindows" ? std::optional<int>(page_) : std::nullopt; }
    void set_tab_page(UiHost& host, std::string_view id, int page) override {
        ++generation_;
        if (id != "Subwindows" || page == page_) return;
        if (page_ == kBannerPage) cancel_banner_edit(host);
        page_ = page;
        if (open_ && page_ == kBannerPage) refresh_banners(host);
    }

private:
    static constexpr int kBannerPage = 4;

    void sync_banner(UiHost& host) {
        const auto guild_id = host.conn ? host.conn->guild().guild_id : 0;
        const auto revision = host.conn ? host.conn->guild_banner_revision() : 0;
        if (host.conn != banner_connection_ || guild_id != banner_guild_id_ || revision != banner_context_revision_) {
            banner_connection_ = host.conn;
            banner_guild_id_ = guild_id;
            banner_context_revision_ = revision;
            banner_open_pending_ = true;
            selected_banner_kit_.reset();
            active_banner_selected_ = false;
            cancel_banner_edit(host);
        }
        if (!host.conn) return;
        const auto& banner = host.conn->guild_banner();
        if (active_banner_selected_ && (!banner.status || !banner.status->active())) {
            active_banner_selected_ = false;
            cancel_banner_edit(host);
        }
        if (selected_banner_kit_ && !selected_banner_kit(*host.conn)) {
            selected_banner_kit_.reset();
            cancel_banner_edit(host);
        }
        if (banner_draft_ && !host.conn->guild_banner_can_edit()) cancel_banner_edit(host);
    }

    void open_banner(UiHost& host) {
        if (!host.conn || !host.conn->in_zone_before_exit()) return;
        banner_open_pending_ = false;
        load_banner_categories(host, true);
        host.conn->guild_banner_open();
        if (page_ == kBannerPage) refresh_banners(host);
    }

    const net::GuildBannerKit* selected_banner_kit(const net::GameConnection& c) const {
        if (!selected_banner_kit_) return nullptr;
        const auto& kits = c.guild_banner().kits;
        const auto it = std::find_if(kits.begin(), kits.end(), [&](const auto& kit) { return kit.id == *selected_banner_kit_; });
        return it != kits.end() ? &*it : nullptr;
    }

    std::optional<std::uint32_t> plant_kit(const net::GameConnection& c) const {
        if (const auto* kit = selected_banner_kit(c)) return kit->id;
        const auto& status = c.guild_banner().status;
        if (active_banner_selected_ && status && status->active()) return status->kit_id;
        return std::nullopt;
    }

    void banner_child(UiHost& host, std::string_view id, Child& out) {
        const auto& c = *host.conn;
        const auto& banner = c.guild_banner();
        const auto& status = banner.status;
        const bool editing = banner_draft_.has_value();
        const auto* style = editing ? &*banner_draft_ : status ? &status->style : nullptr;
        if (id == "TimeRemainingValueLabel") {
            const auto remaining = c.guild_banner_remaining_seconds();
            if (remaining >= 0) out.text = std::format("{:02}:{:02}:{:02}", remaining / 3600, (remaining / 60) % 60, remaining % 60);
            else {
                out.text = eqstr(host, 636);
                if (out.text->empty()) out.text = "No active banner";
            }
        } else if (id == "BannerData") {
            out.shown = banner.received();
        } else if (id == "BannerDescription") {
            const auto* kit = selected_banner_kit(c);
            const auto description = kit ? kit->description_id : active_banner_selected_ && status ? status->description_id : 0;
            out.text = description ? c.strings().db_string(description, 0) : std::string();
        } else if (id == "BannerFilter" || id == "RefreshBannerListButton") {
            out.enabled = !editing;
        } else if (id == "ShowAllPossibleBannersButton") {
            out.enabled = !editing;
            out.checked = show_all_banners_;
        } else if (id == "PlantBannerButton") {
            const auto item = plant_kit(c);
            out.enabled = !editing && item && c.guild_banner_can_plant(*item, active_banner_selected_);
        } else if (id == "RemoveBannerButton") {
            out.enabled = !editing && active_banner_selected_ && c.guild_banner_can_remove();
        } else if (id == "EditBannerButton") {
            out.enabled = !editing && style && c.guild_banner_can_edit();
        } else if (id == "SaveBannerSettings" || id == "CancelEditBanner") {
            out.enabled = out.shown = editing;
        } else if (id == "Layer1TextureNext" || id == "Layer1TexturePrev") {
            out.shown = editing;
            out.enabled = editing && banner.background_count > 1;
        } else if (id == "Layer2TextureNext" || id == "Layer2TexturePrev") {
            out.shown = editing;
            out.enabled = editing && banner.emblem_count > 1;
        } else if (id == "Layer1ColorBtn" || id == "Layer2ColorBtn") {
            out.enabled = out.shown = editing;
            if (editing) out.color = argb_to_rgb(id == "Layer1ColorBtn" ? style->background_color : style->emblem_color);
        } else if (id == "BannerBackgroundPattern" || id == "BannerEmblemPattern") {
            if (style) out.text = std::to_string(id == "BannerBackgroundPattern" ? style->background : style->emblem);
        } else if (id == "BannerBackgroundPreview" || id == "BannerEmblemPreview") {
            const bool background = id == "BannerBackgroundPreview";
            if (style) banner_preview(host, out, background, *style);
            out.shown = out.decal.kind == ChildArt::Image;
        }
    }

    static void banner_preview(UiHost& host, Child& out, bool background, const net::GuildBannerStyle& style) {
        if (!host.textures) return;
        const auto pattern = background ? style.background : style.emblem;
        const auto path = std::format("uifiles/default/gdb_{}_{:02}.dds", background ? "background" : "logo", pattern);
        if (const auto* image = host.textures->game_file(path)) {
            out.decal.kind = ChildArt::Image;
            out.decal.cell.id = image->id;
            const auto rgb = argb_to_rgb(background ? style.background_color : style.emblem_color);
            out.tint = std::array{rgb[0], rgb[1], rgb[2], 1.f};
        }
    }

    bool click_banner(UiHost& host, std::string_view id) {
        auto& c = *host.conn;
        sync_banner(host);
        Child state;
        banner_child(host, id, state);
        if (state.enabled == false) return true;
        const auto& banner = c.guild_banner();
        if (id == "ShowAllPossibleBannersButton") {
            show_all_banners_ = !show_all_banners_;
            refresh_banners(host);
        } else if (id == "RefreshBannerListButton") {
            refresh_banners(host);
        } else if (id == "PlantBannerButton") {
            if (const auto item = plant_kit(c)) c.guild_banner_plant(*item, active_banner_selected_);
        } else if (id == "RemoveBannerButton") {
            c.guild_banner_remove();
        } else if (id == "EditBannerButton") {
            if (banner.status) {
                banner_draft_ = banner.status->style;
                c.guild_banner_set_editing(true);
            }
        } else if (id == "SaveBannerSettings") {
            if (c.guild_banner_save(*banner_draft_)) cancel_banner_edit(host);
        } else if (id == "CancelEditBanner") {
            cancel_banner_edit(host);
        } else if (id == "Layer1TextureNext" || id == "Layer1TexturePrev") {
            cycle_banner_pattern(banner_draft_->background, banner.background_count, id == "Layer1TextureNext");
        } else if (id == "Layer2TextureNext" || id == "Layer2TexturePrev") {
            cycle_banner_pattern(banner_draft_->emblem, banner.emblem_count, id == "Layer2TextureNext");
        } else if (id == "Layer1ColorBtn" || id == "Layer2ColorBtn") {
            const auto layer = id == "Layer1ColorBtn" ? &net::GuildBannerStyle::background_color : &net::GuildBannerStyle::emblem_color;
            host.pick_color((*banner_draft_).*layer, [this, &host, layer](std::uint32_t color) {
                sync_banner(host);
                if (banner_draft_) (*banner_draft_).*layer = color;
            }, this);
        } else return false;
        return true;
    }

    static void cycle_banner_pattern(std::uint32_t& index, std::uint32_t count, bool next) {
        if (next) index = index < count - 1 ? index + 1 : 0;
        else index = index > 0 && index < count ? index - 1 : count - 1;
    }

    void cancel_banner_edit(UiHost& host) {
        if (banner_draft_ && host.conn) host.conn->guild_banner_set_editing(false);
        banner_draft_.reset();
        if (host.color_pick && host.color_pick->caller == this) host.color_pick.reset();
    }

    void refresh_banners(UiHost& host) {
        if (!open_ || !host.conn) return;
        load_banner_categories(host);
        const auto choice = static_cast<std::size_t>(banner_filter_.selected);
        const auto id = choice == 0 ? 0 : banner_categories_[choice - 1].id;
        host.conn->guild_banner_refresh(id, show_all_banners_);
    }

    void load_banner_categories(UiHost& host, bool reload = false) {
        if (!reload && banner_categories_loaded_ && banner_category_game_ == host.game) return;
        const auto choice = static_cast<std::size_t>(banner_filter_.selected);
        const auto previous = choice == 0 ? 0 : banner_categories_[choice - 1].id;
        banner_category_game_ = host.game;
        banner_categories_loaded_ = true;
        banner_categories_ = host.game ? game::load_kit_categories(*host.game, "Resources/BannerCategories.txt")
                                       : std::vector<game::KitCategory>{};
        banner_filter_.choices = {"None - show all"};
        banner_filter_.selected = 0;
        for (const auto& category : banner_categories_) {
            banner_filter_.choices.push_back(category.name);
            if (category.id == previous) banner_filter_.selected = static_cast<int>(banner_filter_.choices.size()) - 1;
        }
    }

    static constexpr std::int32_t kPermPublicNote = 12, kPermMotd = 0x12, kPermRankPermissions = 5, kPermRankNames = 6,
                                  kPermTributeOthers = 0x16, kPermTrophyOthers = 0x18;
    static constexpr std::uint32_t kStrOff = 0x3292; // "off"; + 1 "on"

    static constexpr Rgb kGrey{0.5f, 0.5f, 0.5f};
    static constexpr const char* kPermissionNames[30] = {
        "Banner: Change", "Banner: Plant", "Banner: Remove", "Display Guild Name", "Ranks: Change Permissions",
        "Ranks: Change Rank Names", "Members: Invite", "Members: Promote", "Members: Demote", "Members: Remove",
        "Edit Recruiting Settings", "Edit Public Notes", "Bank: Deposit Items", "Bank: Withdraw Items", "Bank: View Items",
        "Bank: Promote Items", "Bank: Change Item Permissions", "Change the MOTD", "Guild Chat: See",
        "Guild Chat: Speak In", "Send the Whole Guild E-Mail", "Tribute: Change for Others",
        "Tribute: Change Active Benefit", "Trophy Tribute: Change for Others", "Trophy Tribute: Change Active Benefit",
        "Members: Change Alt Flag for Others", "Real Estate: Guild Plot - Buy", "Real Estate: Guild Plot - Sell",
        "Real Estate: Modify Trophies", "Members: Demote Self"};

    // CGuildMgmtWnd_UpdateRankListMember's combo box for a member: the ranks 1..8 it may be given (the
    // template's eight with the rank names, pruned), the one showing the member's rank, and whether it is enabled.
    struct RankChoices {
        std::vector<std::int32_t> ranks;
        int selected = -1;
        bool enabled = false;
    };
    RankChoices rank_choices(UiHost& host, const game::GuildMemberInfo& m) const {
        const auto& c = *host.conn;
        const game::Spawn* me = c.world().player();
        // the local rank (1 for a GM, the PcClient's virtual +0x90)
        std::int32_t mine = me && me->gm ? 1 : static_cast<std::int32_t>(c.guild().rank);
        auto rank = static_cast<std::int32_t>(m.rank);
        bool own = iequals_ascii(m.name, c.character_name());
        auto may = [&](std::int32_t p) { return c.has_guild_permission(p); };
        RankChoices r;
        if (rank >= 1 && rank <= 8) {
            bool promote = game::guild_rank_above(mine, rank);
            for (std::int32_t choice = 1; choice <= 8; ++choice) {
                bool keep;
                if (choice == rank) keep = true;
                else if (rank == 1 || choice == 1 || game::guild_rank_above(choice, mine)) keep = false;
                else {
                    bool above = game::guild_rank_above(rank, choice);
                    if (own && above) keep = true;
                    else if (!promote) keep = false;
                    else keep = may(above ? game::kGuildPermDemote : game::kGuildPermPromote);
                }
                if (keep) r.ranks.push_back(choice);
            }
            // FindChoiceByText(the rank's name)
            std::string name = c.guild().rank_name(static_cast<std::uint32_t>(rank));
            for (std::size_t i = 0; i < r.ranks.size(); ++i)
                if (c.guild().rank_name(static_cast<std::uint32_t>(r.ranks[i])) == name) {
                    r.selected = static_cast<int>(i);
                    break;
                }
        }
        r.enabled = rank != 1 && !(own && !may(game::kGuildPermDemoteSelf)) &&
                    (may(game::kGuildPermPromote) || may(game::kGuildPermDemote));
        return r;
    }
    // The member behind a combo box child "GT_Member_List:<row>" (the access list's rows are the members the toggles
    // let through).
    const game::GuildMemberInfo* access_member(UiHost& host, std::string_view id) {
        constexpr std::string_view kPrefix = "GT_Member_List:";
        if (id.substr(0, kPrefix.size()) != kPrefix) return nullptr;
        int row = std::atoi(std::string(id.substr(kPrefix.size())).c_str());
        rebuild_names(host);
        if (row < 0 || row >= static_cast<int>(shown_.size())) return nullptr;
        return shown_[static_cast<std::size_t>(row)];
    }
    static bool iequals_ascii(std::string_view a, std::string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
               });
    }
    // LoadPersonalNotes, once per character (the original: when the window is made and at each guild refresh), then
    // AddMember's lookup (sub_00682450) for each member.
    void load_notes(UiHost& host) {
        auto files = host.conn->own_files();
        std::filesystem::path path = files.empty() ? std::filesystem::path() : files.guild_notes();
        if (path == notes_path_) return;
        notes_path_ = path;
        notes_file_ = {};
        if (path.empty()) return;
        core::file_writer().settle(path);
        std::ifstream in(path, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto now = static_cast<std::uint32_t>(std::time(nullptr)); // Util::FastTime
        notes_file_.parse(text, now);
        for (const auto& m : host.conn->guild().members) notes_file_.find(m.name, now);
    }
    // SavePersonalNotes ("%08X %s %s\n" lines).
    void save_notes() {
        if (notes_path_.empty()) return;
        core::file_writer().replace(notes_path_, notes_file_.format()); // (Hailstone: on the file thread)
    }
    std::string personal_note(UiHost& host, const std::string& name) {
        load_notes(host);
        const std::string* n = notes_file_.get(name);
        return n ? *n : std::string();
    }

    // The Information page needs only counts. Keep indices, never pointers into the packet-owned roster,
    // and leave the cell strings empty until ListRow, an export or an add-on reads them.
    struct MemberInputs {
        const net::GameConnection* conn = nullptr;
        std::uint32_t guild = 0;
        std::size_t size = 0;
        std::uint64_t revision = 0, colors = 0, classes = 0, extensions = 0;
        bool offline = false, alts = false;
        bool operator==(const MemberInputs&) const = default;
    } member_inputs_;
    std::vector<std::size_t> member_indices_;
    std::string roster_summary_;
    void refresh_members(UiHost& host) {
        const auto& g = host.conn->guild();
        const MemberInputs inputs{host.conn, g.guild_id, g.members.size(), g.roster_revision,
                                  host.class_colors.revision(), game::class_names_revision(),
                                  host.conn->server_ext().lifecycle_revision(*host.conn), show_offline_, hide_alts_};
        if (inputs == member_inputs_) return;
        member_inputs_ = inputs;
        member_indices_.clear();
        members_ = make_list({{"Name", 100}, {"Lvl", 45}, {"Class", 60}, {"Rank", 45}, {"Alt", 15}, {"Last On", 80},
                              {"Zone", 100}, {"Public Note", 120}, {"", 15}, {"", 10}});
        std::size_t online = 0;
        for (std::size_t i = 0; i < g.members.size(); ++i) {
            const auto& m = g.members[i];
            if (!show_member(m)) continue;
            if (m.name == selected_name_) members_.selected = static_cast<int>(member_indices_.size());
            member_indices_.push_back(i);
            if (m.online()) ++online;
        }
        members_.rows.resize(member_indices_.size());
        roster_summary_ = std::format("{},{},{}", member_indices_.size(), online, core::next_process_identity());
    }
    bool show_member(const game::GuildMemberInfo& m) const {
        return (!m.alt || !hide_alts_) && (m.online() || show_offline_);
    }
    // CleanAndRefillListWnd's filter: alts only without HideAlts, offline members only with ShowOffline.
    void rebuild_names(UiHost& host) {
        shown_.clear();
        for (const auto& m : host.conn->guild().members)
            if (show_member(m)) shown_.push_back(&m);
    }
    // A permission checkbox's state (RefreshRanksPage): permission 5, a rank below yours, and the permission yours.
    bool can_change(UiHost& host, std::int32_t rank, std::int32_t permission) const {
        const auto& c = *host.conn;
        auto mine = static_cast<std::int32_t>(c.guild().rank);
        return c.has_guild_permission(kPermRankPermissions) && game::guild_rank_above(mine, rank) &&
               c.guild().permissions.has(mine, permission);
    }
    // CGuildMgmtWnd::UpdateButtons @0x67fef0 for the selected member: `manage` when the local rank is above the
    // member's (0x7d7360), or a GM's over anyone but the leader. MakeLeader: the leader, another member;
    // Promote: manage, permission 8, the member below rank 2; Demote: (yourself, not the leader, permission 0x1e)
    // or (manage, permission 9), the member above rank 8; Remove: yourself, or manage and permission 0xa; Alt:
    // yourself, or manage and permission 0x1a.
    bool member_button(UiHost& host, std::string_view id) const {
        const game::GuildMemberInfo* m = selected_member(host);
        if (!m) return false;
        const auto& c = *host.conn;
        const std::int32_t mine = static_cast<std::int32_t>(c.guild().rank);
        const std::int32_t theirs = static_cast<std::int32_t>(m->rank);
        const game::Spawn* me = c.world().player();
        bool self = m->name == c.character_name();
        bool manage = game::guild_rank_above(mine, theirs) || (me && me->gm && theirs != 1);
        if (id == "MakeLeaderButton") return mine == 1 && !self;
        if (id == "PromoteButton") return manage && c.has_guild_permission(game::kGuildPermPromote) && game::guild_rank_above(2, theirs);
        if (id == "DemoteButton")
            return ((self && mine != 1 && c.has_guild_permission(game::kGuildPermDemoteSelf)) ||
                    (manage && c.has_guild_permission(game::kGuildPermDemote))) &&
                   game::guild_rank_above(theirs, 8);
        if (id == "RemoveButton") return self || (manage && c.has_guild_permission(0xa));
        return self || (manage && c.has_guild_permission(game::kGuildPermBanker)); // AltFlagButton
    }
    const game::GuildMemberInfo* selected_member(UiHost& host) const {
        if (selected_name_.empty()) return nullptr;
        const auto& members = host.conn->guild().members;
        if (selected_index_ < members.size() && members[selected_index_].name == selected_name_)
            return &members[selected_index_];
        for (std::size_t i = 0; i < members.size(); ++i)
            if (members[i].name == selected_name_) {
                selected_index_ = i;
                return &members[i];
            }
        return nullptr;
    }
    static std::string last_on(std::uint32_t t) {
        if (t == 0) return {};
        std::time_t tt = static_cast<std::time_t>(t);
        std::tm* tm = std::localtime(&tt);
        if (!tm) return {};
        return std::format("{:02d}/{:02d}/{:02d}", tm->tm_mon + 1, tm->tm_mday, tm->tm_year % 100);
    }
    ui::UiIni* ini_ = nullptr;
    ListData members_, notes_, tribute_, ranks_, access_, permissions_, banner_kits_;
    std::uint64_t generation_ = 1; // the lists' generation (frame and changes); each list's when it was built
    std::uint64_t notes_built_ = 0, tribute_built_ = 0, ranks_built_ = 0, access_built_ = 0,
                  permissions_built_ = 0, banners_built_ = 0;
    ComboData rank_combo_;
    ComboData banner_filter_{{"None - show all"}, 0};
    std::vector<game::KitCategory> banner_categories_;
    const GameDir* banner_category_game_ = nullptr;
    const net::GameConnection* banner_connection_ = nullptr;
    std::uint32_t banner_guild_id_ = 0;
    std::uint64_t banner_context_revision_ = 0;
    std::optional<std::uint32_t> selected_banner_kit_;
    std::optional<net::GuildBannerStyle> banner_draft_;
    std::vector<const game::GuildMemberInfo*> shown_;
    game::GuildPersonalNotes notes_file_;
    std::filesystem::path notes_path_;
    int page_ = 0;
    bool show_offline_ = true, hide_alts_ = true, view_ranks_ = false;
    bool show_all_banners_ = false, active_banner_selected_ = false, banner_categories_loaded_ = false, banner_open_pending_ = false;
    std::string public_, personal_, selected_name_;
    mutable std::size_t selected_index_ = 0;
    std::optional<std::string> motd_, url_, channel_; // what is being typed (none: the guild's)
};

class RaidWindow : public StockWindow {
public:
    RaidWindow() : StockWindow("RaidWindow", false) {}

    // CRaid_HandleInvite: an invitation opens the window ("click the accept button in the raid window").
    bool shown(UiHost& host) override {
        bool invited = host.conn && !host.conn->raid().inviter.empty();
        if (invited && !was_invited_) open_ = true;
        was_invited_ = invited;
        return open_;
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        const auto& r = host.conn->raid();
        bool invited = !r.inviter.empty();
        // CRaidWnd::UpdateButtons @0x728f10: the invitation's pair while invited (enabled unlocked), else Invite
        // (unlocked; with a player target, only when it is someone else, and in a raid only for its leader under 72
        // members) and Leave (in a raid); the group moves only for the leader of a locked raid, Lock for the
        // leader of an unlocked one, Unlock for a locked one's; Options in a raid; the looters for the leader.
        bool leader = r.active && r.leader == host.conn->character_name();
        bool locked_leader = r.locked && leader;
        if (id == "RAID_AcceptButton" || id == "RAID_DeclineButton") out.shown = invited, out.enabled = !r.locked;
        else if (id == "RAID_InviteButton") {
            out.shown = !invited;
            bool enabled = !r.locked;
            const auto& w = host.conn->world();
            auto t = w.spawns.find(w.target_id);
            if (!r.locked && t != w.spawns.end() && !t->second.is_npc && !t->second.is_corpse) {
                bool other = t->first != w.player_id;
                if (!r.active) enabled = other;
                else if (leader && r.members.size() < 72) enabled = other;
            }
            out.enabled = enabled;
        } else if (id == "RAID_DisbandButton") out.shown = !invited, out.enabled = r.active;
        else if (id == "RAID_LockButton") out.shown = !locked_leader, out.enabled = !r.locked && leader;
        else if (id == "RAID_UnlockButton") out.shown = locked_leader, out.enabled = locked_leader;
        else if (id == "RAID_OptionsButton") out.enabled = r.active;
        else if (id == "RAID_PlayerCountLabel") out.text = std::to_string(r.members.size());
        else if (id == "RAID_LevelAverageLabel") {
            int sum = 0;
            for (const auto& m : r.members) sum += m.level;
            out.text = r.members.empty() ? std::string("0") : std::to_string(sum / static_cast<int>(r.members.size()));
        } else if (id == "MOTDViewer") out.text = r.motd;
        else if (id == "MOTDInput") out.text = motd_, out.shown = leader, out.enabled = leader;
        // The MOTD button: the leader's, enabled when the typed MOTD differs from the shown one.
        else if (id == "UpdateMOTDButton") out.shown = leader, out.enabled = leader && motd_ != r.motd;
        else if (id.rfind("RAID_Group", 0) == 0 || id == "RAID_NoGroupButton" || id == "RAID_RemoveLeaderButton")
            out.enabled = locked_leader;
        else if (id == "RAID_AddLooterButton" || id == "RAID_RemoveLooterButton") out.enabled = leader;
        else if (id == "RAID_MakeLeaderButton") {
            // Enabled for the leader of an unlocked raid with another player targeted.
            const auto& w = host.conn->world();
            auto t = w.spawns.find(w.target_id);
            out.enabled = !r.locked && leader && t != w.spawns.end() && !t->second.is_npc && !t->second.is_corpse &&
                          t->first != w.player_id;
        }
        // The leadership abilities: Main Assist and Mark NPC for the leader with 0x13 / 0x14 active, Find PC in a
        // raid with 0x1c active (Gates of Discord in each).
        else if (id == "RAID_MainAssistButton")
            out.enabled = leader && !host.conn->interface_locked() && host.conn->leadership_ability_active(0x13, 1);
        else if (id == "RAID_MarkNPCButton")
            out.enabled = leader && !host.conn->interface_locked() && host.conn->leadership_ability_active(0x14, 1);
        else if (id == "RAID_FindPCButton") out.enabled = r.active && host.conn->leadership_ability_active(0x1c, 1);
        else if (id == "RAID_MemberActionsButton") {
            out.text = "Member actions";
            out.tooltip = "Actions for the selected raid member";
            out.enabled = host.conn->in_zone() && !host.conn->interface_locked() && host.context_menus() && r.active &&
                          member(host, r.target) != nullptr;
        }
        else if (id == "RAID_InviteExpedButton" || id == "RAID_InviteTaskButton") {
            const bool can_invite = host.conn->in_zone() && !host.conn->interface_locked() && !r.locked &&
                                    (!r.active || leader) && r.members.size() < 72;
            out.enabled = can_invite && (id == "RAID_InviteExpedButton"
                                            ? host.conn->expedition().info.assigned && !host.conn->expedition().members.empty()
                                            : !host.conn->tasks().shared_members.empty());
            out.tooltip = id == "RAID_InviteExpedButton" ? "Invite expedition members who are missing from the raid."
                                                       : "Invite shared task members who are missing from the raid.";
        }
        // The note page (UpdateButtons): the note input is editable for the leader with a note list row selected;
        // Update is the leader's while the input differs from that row's note.
        else if (id == "NoteEdit") {
            const game::RaidMember* m = note_member(host);
            follow_note(m);
            out.text = note_edit_;
            out.enabled = leader && m;
        } else if (id == "NoteUpdateButton") {
            const game::RaidMember* m = note_member(host);
            follow_note(m);
            out.enabled = leader && m && note_edit_ != m->note;
        }
    }
    bool set_text(UiHost&, std::string_view id, const std::string& text) override {
        if (id == "NoteEdit") {
            note_edit_ = text.substr(0, 63);
            return true;
        }
        if (id != "MOTDInput") return false;
        motd_ = text;
        return true;
    }
    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn) return nullptr;
        const auto& r = host.conn->raid();
        if (id == "RAID_NoteList") {
            // CRaidWnd::AddPlayertoList's note row for each member, in the order they joined: the group (group + 1,
            // empty for none), the name, the note (CRaidWnd_SetMemberNote).
            notes_ = make_list({{"Grp", 30}, {"Name", 100}, {"Note", 200}});
            for (const auto& m : r.members) {
                if (m.name == note_name_) notes_.selected = static_cast<int>(notes_.rows.size());
                notes_.rows.push_back({{m.group < 12 ? std::to_string(m.group + 1) : std::string(), m.name, m.note},
                                       {1, 1, 1},
                                       std::nullopt});
            }
            return &notes_;
        }
        bool grouped = id == "RAID_PlayerList";
        if (!grouped && id != "RAID_NotInGroupPlayerList") return nullptr;
        ListData& d = grouped ? grouped_ : ungrouped_;
        d = make_list({{"Grp", 30}, {"Player Name", 100}, {"Lvl", 30}, {"Class", 100}, {"Role", 50}, {"Raid Rank", 80},
                       {"Exped Missing", 20}, {"Task Missing", 20}});
        (grouped ? grouped_names_ : ungrouped_names_).clear();
        for (const auto& m : r.members) {
            bool in = m.group < 12;
            if (in != grouped) continue;
            if (m.name == r.target) d.selected = static_cast<int>(d.rows.size());
            (grouped ? grouped_names_ : ungrouped_names_).push_back(m.name);
            std::string rank = m.name == r.leader ? "Raid Leader" : m.group_leader ? "Group Leader" : "";
            // The Role column (CRaidWnd_SetMemberAssistMarkerFlags): "A" a main assist, then "M" a marker.
            std::string role = std::string(m.main_assist ? "A" : "") + (m.marker ? "M" : "");
            ListRow row{{in ? std::to_string(m.group + 1) : std::string(), m.name, std::to_string(m.level),
                         m.class_ ? game::class_name(m.class_) : std::string(), role, rank, "", ""},
                        {1, 1, 1},
                        std::nullopt};
            // CRaidWnd_SetRowClassColor: the class column in the class's colour.
            if (const auto color = class_rgb(host, m.class_))
                row.cell_colors = {std::nullopt, std::nullopt, std::nullopt, color};
            d.rows.push_back(std::move(row));
        }
        return &d;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        // CRaidWnd::WndNotification @0x72d180: the member buttons
        // act on the raid target (a click in the lists).
        if (!host.conn || button != "left") return false;
        auto& c = *host.conn;
        const auto& r = c.raid();
        const bool leader = r.active && r.leader == c.character_name();
        if (id == "RAID_InviteButton") send_literal(c, "/raidinvite");
        else if (id == "RAID_DisbandButton") c.raid_leave();
        else if (id == "RAID_AcceptButton") c.answer_raid_invite(true);
        else if (id == "RAID_DeclineButton") c.answer_raid_invite(false);
        else if (id == "RAID_LockButton") c.raid_lock(true);
        else if (id == "RAID_UnlockButton") c.raid_lock(false);
        else if (id == "RAID_OptionsButton") c.set_raid_options_open(!c.raid_options().open);
        else if (id == "UpdateMOTDButton") c.raid_set_motd(motd_);
        else if (id == "NoteUpdateButton") {
            // The note list's selected row (its name) with the note input's text.
            if (const game::RaidMember* m = note_member(host)) c.raid_set_note(m->name, note_edit_);
        } else if (id == "RAID_DumpButton") {
            // CRaidWnd_DumpRosterToFile(0): /outputfile raid's file under its default name.
            if (host.submit_chat) host.submit_chat("/outputfile raid");
        }
        else if (id == "RAID_MakeLeaderButton") c.raid_send_leadership_change(std::nullopt);
        else if (id == "RAID_AddLooterButton") c.raid_add_looter();
        else if (id == "RAID_RemoveLooterButton") c.raid_remove_looter();
        else if (id == "RAID_MainAssistButton") c.raid_delegate_ability(3, r.target);
        else if (id == "RAID_MarkNPCButton") c.raid_delegate_ability(4, r.target);
        else if (id == "RAID_FindPCButton") c.raid_find_path_to_target();
        else if (id == "RAID_MemberActionsButton") return open_member_menu(host, r.target);
        else if (id == "RAID_InviteExpedButton") c.raid_invite_expedition();
        else if (id == "RAID_InviteTaskButton") c.raid_invite_shared_task();
        else if (id == "RAID_RemoveLeaderButton") {
            if (leader && !r.target.empty()) c.raid_remove_group_leader(r.target);
        } else if (id == "RAID_NoGroupButton") {
            if (leader && !r.target.empty()) c.raid_move_group(r.target, -1);
        } else if (id.rfind("RAID_Group", 0) == 0 && id.size() > 16) {
            // RAID_Group1Button .. RAID_Group12Button: groups 0..11.
            int n = std::atoi(std::string(id.substr(10, id.size() - 16)).c_str());
            if (leader && !r.target.empty() && n >= 1 && n <= 12) c.raid_move_group(r.target, n - 1);
        } else return false;
        return true;
    }
    bool list_click(UiHost& host, std::string_view id, int row, bool right, int) override {
        if (id == "RAID_NoteList") {
            // The row's member becomes the raid target and its note goes to the note input.
            if (!host.conn || row < 0 || row >= static_cast<int>(host.conn->raid().members.size())) return true;
            const game::RaidMember& m = host.conn->raid().members[static_cast<std::size_t>(row)];
            note_name_ = m.name;
            note_edit_ = note_seen_ = m.note;
            host.conn->set_raid_target(m.name);
            return true;
        }
        const auto& names = id == "RAID_PlayerList" ? grouped_names_ : ungrouped_names_;
        if (id != "RAID_PlayerList" && id != "RAID_NotInGroupPlayerList") return false;
        // CRaid::SetTargetRaidPlayer with the row's name.
        if (host.conn && row >= 0 && row < static_cast<int>(names.size())) {
            const std::string name = names[static_cast<std::size_t>(row)];
            host.conn->set_raid_target(name);
            if (right) return open_member_menu(host, name);
        }
        return true;
    }
    std::optional<int> tab_page(UiHost&, std::string_view id) override { return id == "Subwindows" ? std::optional<int>(page_) : std::nullopt; }
    void set_tab_page(UiHost&, std::string_view id, int page) override {
        if (id == "Subwindows") page_ = page;
    }

private:
    enum class MemberAction { Assist, Marker, Looter, Find, Leader, RemoveGroupLeader, Move, Ungroup };

    static const game::RaidMember* member(const UiHost& host, const std::string& name) {
        if (!host.conn || name.empty()) return nullptr;
        for (const auto& entry : host.conn->raid().members)
            if (::hailstone::iequals(entry.name, name)) return &entry;
        return nullptr;
    }

    static bool looter(const game::RaidState& raid, const std::string& name) {
        return ::hailstone::iequals(raid.leader, name) ||
               std::any_of(raid.looters.begin(), raid.looters.end(), [&](const auto& n) { return ::hailstone::iequals(n, name); });
    }

    static bool allowed(const UiHost& host, const std::string& name, MemberAction action, int group = -1) {
        const auto* m = member(host, name);
        if (!m || !host.conn->in_zone() || host.conn->interface_locked() || !host.context_menus() ||
            !host.conn->raid().active) return false;
        const auto& c = *host.conn;
        const auto& raid = c.raid();
        const bool leader = ::hailstone::iequals(raid.leader, c.character_name());
        switch (action) {
        case MemberAction::Assist: return leader && c.leadership_ability_active(19, 1);
        case MemberAction::Marker: return leader && c.leadership_ability_active(20, 1);
        case MemberAction::Looter:
            return leader && raid.loot_type == 3 && !::hailstone::iequals(raid.leader, m->name);
        case MemberAction::Find: return c.leadership_ability_active(28, 1);
        case MemberAction::Leader: return leader && !raid.locked && !::hailstone::iequals(m->name, c.character_name());
        case MemberAction::RemoveGroupLeader: return leader && raid.locked && m->group_leader;
        case MemberAction::Ungroup: return leader && raid.locked && m->group < 12;
        case MemberAction::Move:
            if (!leader || !raid.locked) return false;
            if (group < 0) return true;
            if (group >= 12 || m->group == static_cast<std::uint32_t>(group)) return false;
            return std::count_if(raid.members.begin(), raid.members.end(), [group](const auto& entry) {
                return entry.group == static_cast<std::uint32_t>(group);
            }) < 6;
        }
        return false;
    }

    static std::function<void()> member_action(UiHost& host, const std::string& name, MemberAction action,
                                                bool desired = false, int group = -1) {
        return [&host, connection = host.conn, raid_id = host.conn ? host.conn->raid().id : 0u,
                raid_generation = host.conn ? host.conn->raid().generation : 0u, name, action, desired, group] {
            if (!host.conn || host.conn != connection || host.conn->raid().id != raid_id ||
                host.conn->raid().generation != raid_generation ||
                !allowed(host, name, action, group)) return;
            const auto* m = member(host, name);
            auto& c = *host.conn;
            switch (action) {
            case MemberAction::Assist:
                if (m->main_assist != desired) c.raid_delegate_ability(3, m->name);
                return;
            case MemberAction::Marker:
                if (m->marker != desired) c.raid_delegate_ability(4, m->name);
                return;
            case MemberAction::Leader: {
                UiHost::Confirm question;
                question.text = "Make " + m->name + " the raid leader?";
                question.done = [&host, connection, raid_id, raid_generation, name](bool yes) {
                    if (!yes || !host.conn || host.conn != connection || host.conn->raid().id != raid_id ||
                        host.conn->raid().generation != raid_generation ||
                        !allowed(host, name, MemberAction::Leader)) return;
                    if (const auto* selected = member(host, name))
                        host.conn->raid_send_leadership_change(selected->name);
                };
                host.confirm = std::move(question);
                return;
            }
            case MemberAction::RemoveGroupLeader:
                c.raid_remove_group_leader(m->name);
                return;
            case MemberAction::Move:
                c.raid_move_group(m->name, group);
                return;
            case MemberAction::Ungroup:
                c.raid_move_group(m->name, -1);
                return;
            case MemberAction::Find:
                c.set_raid_target(m->name);
                c.raid_find_path_to_target();
                return;
            case MemberAction::Looter:
                if (looter(c.raid(), m->name) == desired) return;
                c.set_raid_target(m->name);
                if (desired) c.raid_add_looter();
                else c.raid_remove_looter();
                return;
            }
        };
    }

    static bool open_member_menu(UiHost& host, const std::string& name) {
        const auto* m = member(host, name);
        if (!m || !host.conn->in_zone() || host.conn->interface_locked() || !host.context_menus() ||
            !host.conn->raid().active) return false;
        // Hailstone's member menu shares the existing packet senders with the native buttons. Capture names,
        // not row indexes or the mutable raid/world target; every action rechecks its current permissions.
        const std::string selected = m->name;
        std::vector<UiHost::MenuRow> rows;
        UiHost::MenuRow heading;
        heading.text = selected;
        heading.enabled = false;
        rows.push_back(std::move(heading));
        // Hailstone's own, first: a member a box plays that this window can show is attached to.
        if (auto attach = box_attach_menu_row(host, selected)) rows.push_back(std::move(*attach));
        auto add = [&](const char* text, MemberAction action, bool check = false) {
            UiHost::MenuRow row;
            row.text = text;
            row.check = check;
            row.enabled = allowed(host, selected, action);
            row.act = member_action(host, selected, action, !check);
            rows.push_back(std::move(row));
        };
        add("Main Assist", MemberAction::Assist, m->main_assist);
        add("Mark NPC", MemberAction::Marker, m->marker);
        add("Looter", MemberAction::Looter, looter(host.conn->raid(), selected));
        add("Find PC", MemberAction::Find);
        UiHost::MenuRow separator;
        separator.separator = true;
        rows.push_back(std::move(separator));
        add("Make Raid Leader", MemberAction::Leader);
        add("Remove Group Leader", MemberAction::RemoveGroupLeader);
        UiHost::MenuRow moves;
        moves.text = "Move to Group";
        moves.enabled = allowed(host, selected, MemberAction::Move);
        moves.submenu = [&host, selected, connection = host.conn, raid_id = host.conn->raid().id,
                         raid_generation = host.conn->raid().generation] {
            std::vector<UiHost::MenuRow> groups;
            if (!host.conn || host.conn != connection || host.conn->raid().id != raid_id ||
                host.conn->raid().generation != raid_generation) return groups;
            const auto* current = member(host, selected);
            for (int group = 0; group < 12; ++group) {
                UiHost::MenuRow row;
                row.text = "Group " + std::to_string(group + 1);
                row.check = current && current->group == static_cast<std::uint32_t>(group);
                row.enabled = allowed(host, selected, MemberAction::Move, group);
                row.act = member_action(host, selected, MemberAction::Move, false, group);
                groups.push_back(std::move(row));
            }
            return groups;
        };
        rows.push_back(std::move(moves));
        add("Ungroup", MemberAction::Ungroup);
        ImVec2 pos = ui_mouse_pos();
        if (!ui_mouse_pos_valid(&pos) || !ImGui::IsMouseClicked(ImGuiMouseButton_Right)) { // (no ImGui: no mouse)
            const auto& rect = host.click_rect;
            if (rect[2] >= 0) pos = ImVec2(rect[2], (rect[1] + rect[3]) / 2);
            else if (!ui_mouse_pos_valid(&pos)) pos = ImVec2(ui_display_size().x / 2, ui_display_size().y / 2);
        }
        host.open_menu(pos.x, pos.y, std::move(rows));
        return true;
    }

    const game::RaidMember* note_member(UiHost& host) const {
        if (!host.conn || note_name_.empty()) return nullptr;
        for (const auto& m : host.conn->raid().members)
            if (m.name == note_name_) return &m;
        return nullptr;
    }
    // CRaidWnd_SetMemberNote: a note arriving for the selected row replaces the input's text.
    void follow_note(const game::RaidMember* m) {
        if (m && m->note != note_seen_) note_edit_ = note_seen_ = m->note;
    }

    ListData grouped_, ungrouped_, notes_;
    std::vector<std::string> grouped_names_, ungrouped_names_;
    std::string motd_, note_name_, note_edit_, note_seen_;
    bool was_invited_ = false;
    int page_ = 0;
};


// RaidOptionsWindow (CRaidOptionsWnd): UpdateComponents (on showing and every
// 250 ms) enables Set Loot Type in a raid for its leader and shows the loot type as a number ("%d") with the combo box
// on it; picking a type sends it as /setloottype does (CRaid::SetLootType with itoa(choice + 1)). The looter list is
// CRaid::UpdateOptionsWindow's: the leader, then the group leaders (type 2) or the raid looters (type 3), or only
// "Entire Raid" (type 4). The sixteen class buttons open the colour picker on their colour (CRNormal); the colour
// picked updates the shared class palette.
class RaidOptionsWindow : public StockWindow {
public:
    RaidOptionsWindow() : StockWindow("RaidOptionsWindow", false) {}

    bool shown(UiHost& host) override { return host.conn && host.conn->raid_options().open && host.conn->raid().active; }
    void set_shown(UiHost& host, bool show) override {
        if (host.conn) host.conn->set_raid_options_open(show);
    }
    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        const auto& r = host.conn->raid();
        if (id == "RAIDOPTIONS_CurrentLootType") {
            if (r.active) out.text = std::to_string(r.loot_type);
        } else if (id == "RAIDOPTIONS_SetLootTypeCombo") out.enabled = r.active && is_leader(host);
        else if (const auto class_id = button_class(id)) out.color = class_rgb(host, class_id);
    }
    const ComboData* combo(UiHost& host, std::string_view id) override {
        if (!host.conn || id != "RAIDOPTIONS_SetLootTypeCombo") return nullptr;
        // The XML's choices; CComboWnd::SetChoice(loot type - 1) in a raid.
        types_.choices = {"Leader Only", "Leader and Group Leaders", "Leader Selected", "Entire Raid"};
        std::uint32_t t = host.conn->raid().loot_type;
        if (host.conn->raid().active) types_.selected = t >= 1 && t <= 4 ? static_cast<int>(t) - 1 : -1;
        return &types_;
    }
    bool combo_select(UiHost& host, std::string_view id, int index) override {
        if (!host.conn || id != "RAIDOPTIONS_SetLootTypeCombo") return false;
        if (index >= 0 && index < 4) host.conn->raid_set_loot_type(std::to_string(index + 1));
        return true;
    }
    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn || id != "RAIDOPTIONS_LooterList") return nullptr;
        const auto& r = host.conn->raid();
        looters_ = {};
        auto add = [&](const std::string& n) { looters_.rows.push_back(ListRow{{n}}); };
        if (!r.leader.empty()) add(r.leader);
        if (r.loot_type == 2) {
            for (const auto& m : r.members)
                if (m.group_leader && !iequals(m.name, r.leader)) add(m.name);
        } else if (r.loot_type == 3) {
            for (const auto& n : r.looters) add(n);
        } else if (r.loot_type == 4) {
            looters_.rows.clear();
            add("Entire Raid");
        }
        return &looters_;
    }
    bool list_click(UiHost&, std::string_view id, int, bool, int) override { return id == "RAIDOPTIONS_LooterList"; }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        return button == "left" && host.pick_class_color(button_class(id));
    }

private:
    static bool is_leader(UiHost& host) { return iequals(host.conn->raid().leader, host.conn->character_name()); }
    static bool iequals(const std::string& a, const std::string& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
               });
    }
    static std::uint32_t button_class(std::string_view id) {
        constexpr std::string_view kPrefix = "RAIDOPTIONS_ClassColor";
        if (!id.starts_with(kPrefix)) return 0;
        const std::string_view n = id.substr(kPrefix.size());
        std::size_t v = 0;
        const auto [ptr, err] = std::from_chars(n.data(), n.data() + n.size(), v);
        const auto& classes = ClassColors::kRaidButtonClasses;
        return err == std::errc{} && ptr == n.data() + n.size() && v < classes.size() ? classes[v] : 0;
    }
    ComboData types_;
    ListData looters_;
};

// LFGuildWnd (TOGGLE_LFGUILDWIN; CLFGuildWnd is not decoded, this follows its XML over EQEmu's OP_LFGuild): our
// player entry (comment, time zone, on / off, Update), the guild's (the classes and levels it wants, a minimum AA
// count, comment, time zone, on / off, Update), and the two searches with their matches (a selected match's comment
// below them). The time zone list is this client's: index 0 none, then UTC-12 .. UTC+14.
class LFGuildWindow : public StockWindow {
public:
    LFGuildWindow() : StockWindow("LFGuildWnd", false) {}

    bool shown(UiHost& host) override { return host.conn && host.conn->lfguild().open; }
    void set_shown(UiHost& host, bool show) override {
        if (!host.conn) return;
        host.conn->set_lfguild_open(show);
        if (show) {
            const auto& l = host.conn->lfguild();
            player_comment_ = l.player.comment;
            player_tz_.selected = static_cast<int>(l.player.time_zone);
            guild_ = l.guild;
            guild_tz_.selected = static_cast<int>(l.guild.time_zone);
        }
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        const auto& l = host.conn->lfguild();
        const auto* me = host.conn->world().player();
        if (id == "PLFG_CommentsEdit") out.text = player_comment_;
        else if (id == "PLFG_LevelClassLabel") {
            out.text = me ? std::format("Level {} {}", me->level, game::class_name(me->class_id)) : std::string();
            if (me) out.color = class_rgb(host, me->class_id);
        } else if (id == "PLFG_OnButton") out.checked = l.player.on;
        else if (id == "PLFG_OffButton") out.checked = !l.player.on;
        else if (id == "PLFG_ExpireLabel") out.text = posted(l.player.on, l.player.posted);
        else if (id == "GLFP_CommentsEdit") out.text = guild_.comment;
        else if (id == "GLFP_LevelRangeMinEditbox") out.text = std::to_string(guild_.from_level);
        else if (id == "GLFP_LevelRangeMaxEditbox") out.text = std::to_string(guild_.to_level);
        else if (id == "GLFP_MinAACountEdit") out.text = std::to_string(guild_.aa);
        else if (id == "GLFP_OnButton" || id == "GLFP_OffButton") {
            out.checked = (id == "GLFP_OnButton") == l.guild.on;
            out.enabled = host.conn->guild().in_guild();
        } else if (id == "GLFP_ExpireLabel") out.text = posted(l.guild.on, l.guild.posted);
        else if (id == "GLFP_UpdateButton") out.enabled = host.conn->guild().in_guild();
        else if (int c = class_box(id, "GLFP_"); c >= 0) out.checked = (guild_.classes >> c) & 1;
        else if (int d = class_box(id, "GSFP_"); d >= 0) out.checked = (search_classes_ >> d) & 1;
        else if (id == "GSFP_LevelRangeMinEditbox") out.text = std::to_string(search_from_);
        else if (id == "GSFP_LevelRangeMaxEditbox") out.text = std::to_string(search_to_);
        else if (id == "GSFP_MinAACountEdit") out.text = std::to_string(search_aa_);
        else if (id == "PSFG_LevelEdit") out.text = std::to_string(guild_search_level_ ? guild_search_level_ : (me ? me->level : 1));
        else if (id == "PSFG_AACountEdit") out.text = std::to_string(guild_search_aa_);
        else if (id == "GSFP_Comment") {
            const auto& m = l.players;
            out.text = player_sel_ >= 0 && player_sel_ < static_cast<int>(m.size())
                           ? stml_escape(m[static_cast<std::size_t>(player_sel_)].comment) : std::string();
        } else if (id == "PSFG_Comment") {
            const auto& m = l.guilds;
            out.text = guild_sel_ >= 0 && guild_sel_ < static_cast<int>(m.size())
                           ? stml_escape(m[static_cast<std::size_t>(guild_sel_)].comment) : std::string();
        }
    }
    bool set_text(UiHost&, std::string_view id, const std::string& text) override {
        auto num = [&](std::uint32_t& v) { v = static_cast<std::uint32_t>(std::max(0, std::atoi(text.c_str()))); };
        if (id == "PLFG_CommentsEdit") player_comment_ = text.substr(0, 255);
        else if (id == "GLFP_CommentsEdit") guild_.comment = text.substr(0, 255);
        else if (id == "GLFP_LevelRangeMinEditbox") num(guild_.from_level);
        else if (id == "GLFP_LevelRangeMaxEditbox") num(guild_.to_level);
        else if (id == "GLFP_MinAACountEdit") num(guild_.aa);
        else if (id == "GSFP_LevelRangeMinEditbox") num(search_from_);
        else if (id == "GSFP_LevelRangeMaxEditbox") num(search_to_);
        else if (id == "GSFP_MinAACountEdit") num(search_aa_);
        else if (id == "PSFG_LevelEdit") num(guild_search_level_);
        else if (id == "PSFG_AACountEdit") num(guild_search_aa_);
        else return false;
        return true;
    }
    const ComboData* combo(UiHost&, std::string_view id) override {
        ComboData* c = id == "PLFG_TimeZoneCombo" ? &player_tz_ : id == "GLFP_TimeZoneCombo" ? &guild_tz_
                     : id == "GSFP_TimeZoneCombo" ? &search_tz_ : id == "PSFG_TimeZoneCombo" ? &guild_search_tz_ : nullptr;
        if (c) {
            c->choices = {"None"};
            for (int h = -12; h <= 14; ++h) c->choices.push_back(std::format("UTC{:+}", h));
            if (c->selected < 0 || c->selected >= static_cast<int>(c->choices.size())) c->selected = 0;
            return c;
        }
        if (id == "PSFG_ClassCombo") {
            class_.choices.clear();
            for (std::uint32_t k = 1; k <= 16; ++k) class_.choices.push_back(game::class_name(k));
            if (class_.selected < 0) class_.selected = 0;
            return &class_;
        }
        return nullptr;
    }
    bool combo_select(UiHost& host, std::string_view id, int index) override {
        // One of the combo's own choices only: the time zone and the class go into the packets as they are.
        const ComboData* c = combo(host, id);
        if (c && (index < 0 || index >= static_cast<int>(c->choices.size()))) return true;
        if (id == "PLFG_TimeZoneCombo") player_tz_.selected = index;
        else if (id == "GLFP_TimeZoneCombo") guild_tz_.selected = index;
        else if (id == "GSFP_TimeZoneCombo") search_tz_.selected = index;
        else if (id == "PSFG_TimeZoneCombo") guild_search_tz_.selected = index;
        else if (id == "PSFG_ClassCombo") class_.selected = index;
        else return false;
        return true;
    }
    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn) return nullptr;
        const auto& l = host.conn->lfguild();
        if (id == "GSFP_SearchResultList") {
            players_ = {};
            players_.columns = 4;
            players_.labels = {"Name", "Level", "Class", "AA"};
            players_.widths = {120, 45, 110, 45};
            for (const auto& m : l.players) {
                ListRow row{{m.name, std::to_string(m.level), game::class_name(m.class_), std::to_string(m.aa)}};
                if (const auto color = class_rgb(host, m.class_))
                    row.cell_colors = {std::nullopt, std::nullopt, color};
                players_.rows.push_back(std::move(row));
            }
            players_.selected = player_sel_;
            return &players_;
        }
        if (id == "PSFG_SearchResultList") {
            guilds_ = {};
            guilds_.columns = 2;
            guilds_.labels = {"Guild", "Time Zone"};
            guilds_.widths = {200, 80};
            for (const auto& m : l.guilds) guilds_.rows.push_back(ListRow{{m.name, zone_text(m.time_zone)}});
            guilds_.selected = guild_sel_;
            return &guilds_;
        }
        return nullptr;
    }
    bool list_click(UiHost&, std::string_view id, int row, bool, int) override {
        if (id == "GSFP_SearchResultList") player_sel_ = row;
        else if (id == "PSFG_SearchResultList") guild_sel_ = row;
        else return false;
        return true;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        auto& c = *host.conn;
        auto post_player = [&](bool on) {
            net::LFGuildPlayer p;
            p.comment = player_comment_;
            p.time_zone = static_cast<std::uint32_t>(std::max(0, player_tz_.selected));
            p.on = on;
            c.lfguild_post_player(p);
        };
        auto post_guild = [&](bool on) {
            net::LFGuildGuild g = guild_;
            g.time_zone = static_cast<std::uint32_t>(std::max(0, guild_tz_.selected));
            g.on = on;
            c.lfguild_post_guild(g);
        };
        if (id == "PLFG_UpdateButton") post_player(c.lfguild().player.on);
        else if (id == "PLFG_OnButton") post_player(true);
        else if (id == "PLFG_OffButton") post_player(false);
        else if (id == "GLFP_UpdateButton") post_guild(c.lfguild().guild.on);
        else if (id == "GLFP_OnButton") post_guild(true);
        else if (id == "GLFP_OffButton") post_guild(false);
        else if (id == "GLFP_SelectAllRolesButton") guild_.classes = 0xffff;
        else if (id == "GLFP_DeselectAllRolesButton") guild_.classes = 0;
        else if (id == "GSFP_SelectAllRolesButton") search_classes_ = 0xffff;
        else if (id == "GSFP_DeselectAllRolesButton") search_classes_ = 0;
        else if (int k = class_box(id, "GLFP_"); k >= 0) guild_.classes ^= 1u << k;
        else if (int m = class_box(id, "GSFP_"); m >= 0) search_classes_ ^= 1u << m;
        else if (id == "GSFP_SearchButton") {
            player_sel_ = -1;
            c.lfguild_search_players(search_from_, search_to_, search_aa_, static_cast<std::uint32_t>(std::max(0, search_tz_.selected)),
                                     search_classes_);
        } else if (id == "PSFG_SearchButton") {
            guild_sel_ = -1;
            const auto* me = c.world().player();
            c.lfguild_search_guilds(guild_search_level_ ? guild_search_level_ : (me ? me->level : 1), guild_search_aa_,
                                    static_cast<std::uint32_t>(std::max(0, guild_search_tz_.selected)),
                                    static_cast<std::uint32_t>(std::max(0, class_.selected) + 1));
        } else return false;
        return true;
    }

private:
    // The class bit a GLFP_ / GSFP_<abbreviation>Checkbox names (bit 0 warrior .. 15 berserker), else -1.
    static int class_box(std::string_view id, std::string_view prefix) {
        static constexpr const char* kAbbr[16] = {"WAR", "CLR", "PAL", "RNG", "SHD", "DRU", "MNK", "BRD",
                                                  "ROG", "SHM", "NEC", "WIZ", "MAG", "ENC", "BST", "BER"};
        if (id.rfind(prefix, 0) != 0) return -1;
        for (int i = 0; i < 16; ++i)
            if (id == std::string(prefix) + kAbbr[i] + "Checkbox") return i;
        return -1;
    }
    static std::string zone_text(std::uint32_t tz) { return tz == 0 || tz > 27 ? std::string("-") : std::format("UTC{:+}", static_cast<int>(tz) - 13); }
    static std::string posted(bool on, std::uint32_t when) {
        if (!on || !when) return {};
        std::time_t t = static_cast<std::time_t>(when);
        char buf[32];
        std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", std::localtime(&t));
        return std::string("Posted ") + buf;
    }

    std::string player_comment_;
    net::LFGuildGuild guild_;
    std::uint32_t search_from_ = 1, search_to_ = 100, search_aa_ = 0, search_classes_ = 0xffff;
    std::uint32_t guild_search_level_ = 0, guild_search_aa_ = 0;
    ComboData player_tz_, guild_tz_, search_tz_, guild_search_tz_, class_;
    ListData players_, guilds_;
    int player_sel_ = -1, guild_sel_ = -1;
};

// GuildBankWnd (CGuildBankWnd) over the connection's guild bank
// (net/game_connection_guild_bank.cpp). The two lists show the items you may see (permission 15, else your own),
// the main list through the filter; one selection across both. The buttons follow CGuildBankWnd_UpdateButtons and
// WndNotification: Withdraw and Split ask how many in the quantity dialog, an item's permission Single Member and
// Change Member ask for the member's name in the text entry window, and an Alt click on a row views its item.
// A right click selects and views (an Alt right click asks for the item's 3D preview, UiHost::preview_item); a column
// header sorts the list (CListWnd's sort with WndNotification 0x10: the icon, quantity and the main list's permission
// by number, the other columns by text).
class GuildBankWindow : public StockWindow {
public:
    GuildBankWindow() : StockWindow("GuildBankWnd", false) {}

    void frame(UiHost& host) override {
        const auto serial = shown(host) ? host.conn->guild_bank().serial : 0;
        const auto revision = host.conn ? host.conn->guild_bank().selection_revision : 0;
        if (serial != session_serial_ || revision != selection_revision_) {
            session_serial_ = serial;
            selection_revision_ = revision;
            asking_ = asking_quantity_ = false;
        }
    }

    bool shown(UiHost& host) override { return host.conn && host.conn->guild_bank().banker; }
    void set_shown(UiHost& host, bool show) override {
        if (!show && host.conn) host.conn->close_guild_bank();
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        const auto& c = *host.conn;
        const auto& b = c.guild_bank();
        // sub_0067dff0 / sub_0067e240 count every item for the labels (eqstr 6099).
        if (id == "BankCountLabel") {
            out.text = eqstr(host, 6099, {std::to_string(net::kGuildBankMainSlots - count(b.main))});
            return;
        }
        if (id == "DepositCountLabel") {
            out.text = eqstr(host, 6099, {std::to_string(net::kGuildBankDepositSlots - count(b.deposit))});
            return;
        }
        // CGuildBankWnd_UpdateButtons @0x67db70.
        bool pending = b.pending > 0;
        std::int32_t key = b.selected;
        const net::GuildBankItem* it = c.guild_bank_item(key);
        if (id == "Hailstone_SelectedItem") {
            if (it && c.guild_bank_can_view(key)) out.text = it->name;
            return;
        }
        bool deposit = it && (key & 0xffff0000) == 0, main = it && (key & 0xffff0000) == 0x10000;
        auto perm = [&](std::int32_t p) { return c.has_guild_permission(p); };
        if (id == "DepositButton")
            out.enabled = count(b.deposit) < net::kGuildBankDepositSlots && c.inventory().cursor() && perm(game::kGuildPermBankDeposit) && !pending;
        else if (id == "ViewItemButton") out.enabled = !pending && it && c.guild_bank_can_view(key);
        else if (id == "WithdrawButton") out.enabled = !pending && it && c.guild_bank_can_withdraw(key); // with SelectItem's
        else if (id == "PermissionCombo") out.enabled = main && !pending && perm(game::kGuildPermBankPermissions);
        else if (id == "ChangeTargetButton")
            out.enabled = main && !pending && it->permission == net::GuildBankPermission::SingleMember && perm(game::kGuildPermBankPermissions);
        else if (id == "MergeButton") out.enabled = main && !pending && it->allow_merge && perm(game::kGuildPermBankPermissions);
        else if (id == "SplitButton") out.enabled = main && !pending && it->quantity >= 2 && perm(game::kGuildPermBankPermissions);
        else if (id == "PromoteButton") out.enabled = deposit && !pending && perm(game::kGuildPermBankPromote);
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn) return nullptr;
        const auto& c = *host.conn;
        const auto& b = c.guild_bank();
        bool main = id == "ItemList";
        if (!main && id != "DepositList") return nullptr;
        ListData& l = main ? main_list_ : deposit_list_;
        auto& keys = main ? main_keys_ : deposit_keys_;
        // The XML's columns: the icon, Item Name, Qty, and Permissions or Depositor.
        l = main ? make_list({{"", 24}, {"Item Name", 200}, {"Qty", 30}, {"Permissions", 100}})
                 : make_list({{"", 24}, {"Item Name", 180}, {"Qty", 30}, {"Depositor", 100}});
        l.alt_right_click = true; // the 3D preview
        keys.clear();
        bool see_all = c.has_guild_permission(game::kGuildPermBankView);
        const auto& area = main ? b.main : b.deposit;
        for (std::size_t i = 0; i < area.size(); ++i) {
            const auto& it = area[i];
            if (!it) continue;
            std::int32_t key = net::guild_bank_key(main ? net::GuildBankArea::Main : net::GuildBankArea::Deposit, static_cast<int>(i));
            if (!see_all && !c.guild_bank_mine(key)) continue;
            if (main && !filter_accepts(c, *it, key)) continue;
            // CGuildBankWnd_SetItemRow @0x67d690: a quantity only for a stackable item; the main list's permission
            // (the member for a single member) and its colour (0xffc8a0a0 when you may not withdraw it).
            ListRow row{{"", it->name, it->allow_merge ? std::to_string(it->quantity) : std::string(" "),
                         main ? permission_text(host, *it) : it->donator}};
            if (host.textures) row.icon = host.textures->item_icon(it->icon);
            if (main && !c.guild_bank_can_withdraw(key)) row.cell_colors = {std::nullopt, kRefused, kRefused, kRefused};
            keys.push_back(key);
            l.rows.push_back(std::move(row));
        }
        // WndNotification 0x10: column 0 by the icon (+0xc), 2 by the quantity (+0x10), 3 in the main list by the
        // permission (+0x14); the name and the depositor by their text.
        auto by_key = [&](std::size_t ka, std::size_t kb) -> std::optional<int> {
            const net::GuildBankItem* x = c.guild_bank_item(keys[ka]);
            const net::GuildBankItem* y = c.guild_bank_item(keys[kb]);
            if (!x || !y) return 0;
            auto sign = [](std::int64_t d) { return d < 0 ? -1 : d > 0 ? 1 : 0; };
            ListSort& sort = main ? main_sort_ : deposit_sort_;
            if (sort.column == 0) return sign(static_cast<std::int64_t>(x->icon) - y->icon);
            if (sort.column == 2) return sign(static_cast<std::int64_t>(x->quantity) - y->quantity);
            if (sort.column == 3 && main) return sign(static_cast<std::int64_t>(x->permission) - static_cast<std::int64_t>(y->permission));
            return std::nullopt;
        };
        const ListSort& sort = main ? main_sort_ : deposit_sort_;
        ListSort::apply(l, keys, sort.order(l.rows, by_key));
        for (std::size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == b.selected) l.selected = static_cast<int>(i);
        return &l;
    }
    bool list_header_click(UiHost&, std::string_view id, int column) override {
        // CListWnd's own sort; then 0xf puts the selection back in view (CListWnd_FindLineByData, as rebuilt here).
        if (id == "ItemList") main_sort_.header_click(column);
        else if (id == "DepositList") deposit_sort_.header_click(column);
        else return false;
        return true;
    }
    bool list_click(UiHost& host, std::string_view id, int row, bool right, int) override {
        bool main = id == "ItemList";
        if (!main && id != "DepositList") return false;
        if (!host.conn) return true;
        const auto& keys = main ? main_keys_ : deposit_keys_;
        if (row < 0 || row >= static_cast<int>(keys.size())) return true;
        // WndNotification 1 (a click): CGuildBankWnd_SelectItem, and with Alt (keyboard flags & 0xc) the item's view;
        // 3 (a right click): the selection, then the view, or with Alt the 3D preview (sub_0067cb80).
        select(host, keys[static_cast<std::size_t>(row)]);
        bool alt = ui_keys().alt;
        if (!right) {
            if (alt) view(host);
        } else if (!alt) {
            view(host);
        } else if (const net::GuildBankItem* it = host.conn->guild_bank_item(keys[static_cast<std::size_t>(row)])) {
            if (host.preview_item) host.preview_item(it->item_id);
        }
        return true;
    }

    const ComboData* combo(UiHost& host, std::string_view id) override {
        if (id == "FilterCombo") {
            // The XML's choices; 0x67da70 reads the index.
            filter_.choices = {"Show All", "Public Only", "Useable Only", "Withdrawable", "Not Withdrawable"};
            if (filter_.selected < 0) filter_.selected = 0;
            return &filter_;
        }
        if (id == "PermissionCombo") {
            permission_.choices.clear();
            for (std::uint32_t s = 6103; s <= 6106; ++s) permission_.choices.push_back(eqstr(host, s)); // table 0xb276cc
            const net::GuildBankItem* it = host.conn ? host.conn->guild_bank_item(host.conn->guild_bank().selected) : nullptr;
            permission_.selected = asking_ ? 1 : it ? static_cast<int>(it->permission) : 0;
            return &permission_;
        }
        return nullptr;
    }
    bool combo_select(UiHost& host, std::string_view id, int index) override {
        if (id == "FilterCombo") {
            filter_.selected = index;
            return true;
        }
        if (id != "PermissionCombo" || !host.conn) return false;
        auto& c = *host.conn;
        std::int32_t key = c.guild_bank().selected;
        if (key == -1) return true;
        const net::GuildBankItem* it = c.guild_bank_item(key);
        if (index != 1 || !it) {
            c.guild_bank_set_permission(static_cast<net::GuildBankPermission>(index), std::string());
            return true;
        }
        // Single Member: the member's name, the item's (else your own) to start with.
        ask_member(host, it->who_for.empty() ? c.character_name() : it->who_for);
        return true;
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        auto& c = *host.conn;
        const net::GuildBankItem* it = c.guild_bank_item(c.guild_bank().selected);
        if (id == "DepositButton") c.guild_bank_deposit();
        else if (id == "ViewItemButton") view(host);
        else if (id == "PromoteButton") {
            if (it) c.guild_bank_send(net::GuildBankAction::Promote, 0);
        } else if (id == "MergeButton") {
            if (it) c.guild_bank_send(net::GuildBankAction::Merge, 0);
        } else if (id == "SplitButton") {
            // Up to half the stack; the split goes when the stack keeps at least one.
            if (it && it->quantity > 1) {
                std::uint32_t qty = it->quantity;
                ask_quantity(host, static_cast<std::int32_t>(qty / 2), [&host, qty](std::int32_t n) {
                    if (host.conn && static_cast<std::int64_t>(n) + 1 <= qty)
                        host.conn->guild_bank_send(net::GuildBankAction::Split, static_cast<std::uint32_t>(n));
                });
            }
        } else if (id == "WithdrawButton") {
            if (!it || it->quantity < 2) c.guild_bank_send(net::GuildBankAction::Withdraw, 1);
            else ask_quantity(host, static_cast<std::int32_t>(it->quantity), [&host](std::int32_t n) {
                if (host.conn && host.conn->guild_bank_item(host.conn->guild_bank().selected))
                    host.conn->guild_bank_send(net::GuildBankAction::Withdraw, static_cast<std::uint32_t>(n));
            });
        } else if (id == "ChangeTargetButton") {
            if (it) ask_member(host, it->who_for);
        } else return false;
        return true;
    }

private:
    static constexpr Rgb kRefused{0xc8 / 255.0f, 0xa0 / 255.0f, 0xa0 / 255.0f};

    static int count(const std::vector<std::optional<net::GuildBankItem>>& area) {
        return static_cast<int>(std::count_if(area.begin(), area.end(), [](const auto& it) { return it.has_value(); }));
    }
    static std::string permission_text(UiHost& host, const net::GuildBankItem& it) {
        if (it.permission == net::GuildBankPermission::SingleMember) return it.who_for;
        auto p = static_cast<std::uint32_t>(it.permission);
        return p <= 3 ? eqstr(host, 6103 + p) : std::string();
    }
    // 0x67da70: 1 public, 2 public if usable, 3 withdrawable, 4 not withdrawable, else all.
    bool filter_accepts(const net::GameConnection& c, const net::GuildBankItem& it, std::int32_t key) const {
        switch (filter_.selected) {
        case 1: return it.permission == net::GuildBankPermission::Public;
        case 2: return it.permission == net::GuildBankPermission::PublicIfUsable;
        case 3: return c.guild_bank_can_withdraw(key);
        case 4: return !c.guild_bank_can_withdraw(key);
        default: return true;
        }
    }
    void select(UiHost& host, std::int32_t key) {
        // CGuildBankWnd_SelectItem: its quantity and text entry questions close.
        host.conn->guild_bank_select(key);
        selection_revision_ = host.conn->guild_bank().selection_revision;
        if (asking_quantity_ && host.quantity && host.quantity->serial == quantity_serial_) host.quantity.reset();
        if (asking_ && host.text_entry) host.text_entry.reset();
        asking_ = asking_quantity_ = false;
    }
    void view(UiHost& host) {
        // Send_OP_GuildBank_0067cc00: 1 unless Shift is held.
        if (host.conn->guild_bank_item(host.conn->guild_bank().selected))
            host.conn->guild_bank_send(net::GuildBankAction::View, ui_keys().shift ? 0 : 1);
    }
    void ask_quantity(UiHost& host, std::int32_t max, std::function<void(std::int32_t)> done) {
        // CQuantityWnd::Open(window, max, start 1, the button's centre, keys, min 0).
        game::QuantityOpen q;
        q.max = max;
        q.start = 1;
        if (host.click_rect[0] >= 0) {
            q.x = static_cast<std::int32_t>((host.click_rect[0] + host.click_rect[2]) / 2);
            q.y = static_cast<std::int32_t>((host.click_rect[1] + host.click_rect[3]) / 2);
        }
        open_quantity(host, q, std::move(done), question_owner(host));
        asking_quantity_ = host.quantity.has_value();
        if (host.quantity) quantity_serial_ = host.quantity->serial;
    }
    void ask_member(UiHost& host, const std::string& name) {
        // CTextEntryWnd::Activate(window, 1, eqstr 6109, 0, 64, name); OK sends Single Member to that name when the
        // permission choice is still Single Member, permission 17 held and an item selected (notification 0x26).
        UiHost::TextEntry e;
        e.prompt = eqstr(host, 6109);
        e.max_chars = 64;
        e.text = name;
        e.owner_valid = question_owner(host);
        e.done = [this, &host, valid = e.owner_valid](const std::string& text) {
            asking_ = false;
            if (!valid() || !host.conn->has_guild_permission(game::kGuildPermBankPermissions)) return;
            host.conn->guild_bank_set_permission(net::GuildBankPermission::SingleMember, text);
        };
        host.text_entry = std::move(e);
        asking_ = true;
    }

    static std::function<bool()> question_owner(UiHost& host) {
        const auto* conn = host.conn;
        const auto serial = conn->guild_bank().serial;
        const auto selected = conn->guild_bank().selected;
        const auto revision = conn->guild_bank().selection_revision;
        const auto context = conn->interaction_context();
        const auto* item = conn->guild_bank_item(selected);
        if (!item) return [] { return false; };
        return [&host, conn, serial, selected, revision, context, id = item->item_id, quantity = item->quantity] {
            if (host.conn != conn || conn->interaction_context() != context) return false;
            const auto& bank = conn->guild_bank();
            const auto* current = conn->guild_bank_item(selected);
            return bank.banker && bank.serial == serial && bank.selected == selected && bank.selection_revision == revision &&
                   current && current->item_id == id && current->quantity == quantity;
        };
    }

    ListData main_list_, deposit_list_;
    std::vector<std::int32_t> main_keys_, deposit_keys_;
    ListSort main_sort_, deposit_sort_;
    ComboData filter_, permission_;
    bool asking_ = false, asking_quantity_ = false; // a member name or quantity question of ours is open
    int quantity_serial_ = 0;
    std::uint64_t session_serial_ = 0;
    std::uint64_t selection_revision_ = 0;
};

} // namespace

void add_social_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    out.push_back(std::make_unique<GuildBankWindow>());
    out.push_back(std::make_unique<LFGuildWindow>());
    out.push_back(std::make_unique<RaidOptionsWindow>());
    out.push_back(std::make_unique<FriendsWindow>());
    out.push_back(std::make_unique<GuildWindow>());
    out.push_back(std::make_unique<RaidWindow>());
}

namespace {

// count, players = hs.WhoResults()   -- the last /who reply (GameConnection::last_who): how many replies have come
// (0: none yet), and its players as { name, level, class, race (ids), raceName, guild, zone (short name, "" when the
// reply leaves it out), anonymous (format 5024), roleplay (5023), afk, linkdead, trader, buyer, offline (the flag
// bits), line (the player's line as the chat window printed it) }. The gamepad pack's Who window lists the reply.
// A visible stock class supplies displayClass, displayClassId and displayClassOffset (one-based byte offset in line).
int WhoResults(lua_State* L) {
    auto& h = *static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    const net::WhoResponse* r = h.conn ? h.conn->last_who() : nullptr;
    // Each entry's texts in a box the state owns across the pushes (plugin/lua_keep.h): a push that fails longjmps
    // past this frame's own strings. (Below the two results.)
    struct Entry {
        net::WhoResponse one;
        std::vector<std::string> lines;
        std::vector<std::optional<WhoClassSpan>> class_spans;
        std::string race, zone;
    };
    Entry& t = plugin::lua_keep<Entry>(L);
    lua_pushinteger(L, h.conn ? h.conn->who_count() : 0);
    lua_newtable(L);
    if (!r) return 2;
    auto set_str = [&](const char* k, std::string_view v) {
        lua_pushlstring(L, v.data(), v.size());
        lua_setfield(L, -2, k);
    };
    auto set_int = [&](const char* k, lua_Integer v) {
        lua_pushinteger(L, v);
        lua_setfield(L, -2, k);
    };
    auto set_bool = [&](const char* k, bool v) {
        lua_pushboolean(L, v);
        lua_setfield(L, -2, k);
    };
    int n = 0;
    for (const auto& e : r->entries) {
        if (e.format == 5026 || e.format == 5027) continue; // "ZONE: %1 is UP": not a player
        plugin::cxx_guard(L, [&] {
            // The player's own line: the reply cut down to this entry, without its title and footer.
            t.one.entries.assign(1, e);
            auto ext = h.conn->server_ext().who_lines(*h.conn, t.one);
            t.class_spans.clear();
            t.lines = ext ? std::move(*ext) : game::format_who_response(t.one, h.conn->strings(), false,
                h.conn->last_who_used_extension() ? nullptr : &t.class_spans);
            t.race = game::who_race_name(h.conn->strings(), e.race);
            t.zone.clear();
            if (e.zone_string != 0xffffffff)
                t.zone = (e.zone_id >> 15) & 1 ? e.zone_name : game::zone_short_name(e.zone_id);
        });
        lua_newtable(L);
        set_str("name", e.name);
        set_int("level", e.level);
        set_int("class", e.class_);
        set_int("race", e.race);
        set_str("raceName", t.race);
        set_str("guild", e.guild);
        set_str("zone", t.zone);
        set_bool("anonymous", e.format == 5024);
        set_bool("roleplay", e.format == 5023);
        set_bool("afk", (e.flags & 1) != 0);
        set_bool("linkdead", (e.flags & 8) != 0);
        set_bool("trader", (e.flags & 0x10) != 0);
        set_bool("buyer", (e.flags & 0x20) != 0);
        set_bool("offline", (e.flags & 0x400) != 0);
        set_str("line", t.lines.empty() ? e.name : t.lines.front());
        if (!t.class_spans.empty() && t.class_spans.front()) {
            const auto& span = *t.class_spans.front();
            set_str("displayClass", std::string_view(t.lines.front()).substr(span.offset, span.length));
            set_int("displayClassId", span.class_id);
            set_int("displayClassOffset", static_cast<lua_Integer>(span.offset + 1));
        }
        lua_rawseti(L, -2, ++n);
    }
    return 2;
}

} // namespace

void register_social_api(lua_State* L, UiHost& h) {
    static const luaL_Reg fns[] = {{"WhoResults", WhoResults}, {nullptr, nullptr}};
    lua_pushlightuserdata(L, &h);
    luaL_setfuncs(L, fns, 1);
}

} // namespace hailstone::app
