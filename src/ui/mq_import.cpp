#include "ui/mq_import.h"

#include <algorithm>
#include <format>
#include <optional>
#include <utility>

#include "core/ascii_case.h"
#include "core/box_sets.h"
#include "core/server_profile.h"
#include "core/wipe.h"
#include "ui/dev_screens.h"

namespace hailstone::ui {

namespace {

constexpr std::size_t kNameBytes = 64;

// What server.ini's sections and keys and boxsets.ini's entries can hold.
bool plain_name(std::string_view s, std::string_view banned) {
    if (s.empty() || s.size() > kNameBytes || s.front() == ' ' || s.back() == ' ') return false;
    return std::none_of(s.begin(), s.end(), [&](char c) {
        return static_cast<unsigned char>(c) < 32 || c == 127 || banned.find(c) != std::string_view::npos;
    });
}

// MacroQuest keeps names in lower case; the game's have one capital.
std::string character_name(std::string_view name) {
    std::string out(name);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

SavedAccount* account_of(LoginView& view, std::string_view username) {
    for (auto& a : view.accounts)
        if (iequals(a.username, username)) return &a;
    return nullptr;
}

struct Plan {
    BoxSet set; // entries as MacroQuest names them; the world as it is here
    std::vector<const MqLoginEntry*> from; // beside set.entries
    std::vector<std::string> left_out;
};

Plan plan_group(const MqImport& import, const MqLoginGroup& group) {
    Plan plan;
    for (const MqLoginEntry& e : group.entries) {
        const std::string name = character_name(e.character);
        const auto server = std::find_if(import.servers.begin(), import.servers.end(),
                                         [&](const MqImport::Server& s) { return iequals(s.short_name, e.server); });
        if (server == import.servers.end() || server->world.empty()) {
            plan.left_out.push_back(name + " (on " + e.server + ")");
            continue;
        }
        if (!plain_name(e.account, "[]|=") || !plain_name(e.character, "@|= ")) {
            plan.left_out.push_back(name + " (a name that cannot be kept)");
            continue;
        }
        BoxEntry entry;
        entry.username = e.account;
        entry.world = saved_character_key_part(server->world);
        entry.character = name;
        entry.on = e.on;
        // An account plays one character at a time and is in a set once: the first that is on, else the first.
        const auto twice = std::find_if(plan.set.entries.begin(), plan.set.entries.end(),
                                        [&](const BoxEntry& o) { return iequals(o.username, e.account); });
        if (twice != plan.set.entries.end()) {
            const auto at = static_cast<std::size_t>(twice - plan.set.entries.begin());
            const bool better = entry.on && !twice->on;
            const std::string& out = better ? twice->character : name;
            plan.left_out.push_back(out + " (same account as " + (better ? name : twice->character) + ")");
            if (better) {
                *twice = std::move(entry);
                plan.from[at] = &e;
            }
            continue;
        }
        if (plan.set.entries.size() >= kBoxMaxEntries) {
            plan.left_out.push_back(name + " (the set is full)");
            continue;
        }
        plan.set.entries.push_back(std::move(entry));
        plan.from.push_back(&e);
    }
    return plan;
}

// Where a group goes: its own name, "-imported" after it when that is taken, over the set there. `made`: the sets
// this import made already, which it never replaces.
std::string set_name(const BoxSets& sets, const std::vector<std::string>& made, std::string_view group, bool& replaces) {
    replaces = false;
    std::string name = clean_box_set_name(group);
    if (name.empty()) name = "Box set";
    if (!find_box_set(sets, name)) return name;
    name = imported_box_set_name(name);
    if (!find_box_set(sets, name)) return name;
    if (std::any_of(made.begin(), made.end(), [&](const std::string& m) { return iequals(m, name); }))
        return unique_box_set_name(sets, name);
    replaces = true;
    return name;
}

std::string name_list(const std::vector<std::string>& names) {
    std::string out;
    for (std::size_t i = 0; i < names.size(); ++i) out += (i ? ", " : "") + names[i];
    return out;
}


} // namespace

MqImport::~MqImport() { core::wipe(master); }

void begin_mq_import(LoginView& view, MqLoginRead read) {
    if (!view.box.mq_import) return;
    MqImport& m = *view.box.mq_import;
    if (!read.error.empty()) {
        m.state = MqImport::State::Failed;
        m.error = std::move(read.error);
        return;
    }
    m.error.clear();
    m.db = std::move(read.db);
    m.groups.assign(m.db.groups.size(), {});
    m.servers.clear();
    for (const auto& g : m.db.groups)
        for (const auto& e : g.entries) {
            if (std::any_of(m.servers.begin(), m.servers.end(),
                            [&](const MqImport::Server& s) { return iequals(s.short_name, e.server); }))
                continue;
            MqImport::Server s;
            s.short_name = e.server;
            // The world of that name in the login server's list; else the player picks.
            for (const auto& [short_name, long_name] : m.db.servers) {
                if (!iequals(short_name, e.server)) continue;
                if (s.long_name.empty()) s.long_name = long_name;
                for (const auto& w : view.worlds)
                    if (s.world.empty() && iequals(w, long_name)) {
                        s.world = w;
                        s.long_name = long_name;
                    }
            }
            for (const auto& w : view.worlds)
                if (s.world.empty() && iequals(w, e.server)) s.world = w;
            m.servers.push_back(std::move(s));
        }
    m.passwords = m.db.master_hash.empty();
    m.state = m.passwords ? MqImport::State::Choose : MqImport::State::Password;
    refresh_mq_import(view);
}

bool unlock_mq_import(LoginView& view, std::string_view master) {
    if (!view.box.mq_import || view.box.mq_import->state != MqImport::State::Password) return false;
    MqImport& m = *view.box.mq_import;
    if (!check_mq_master_password(m.db.master_hash, master)) {
        m.error = "That is not the master password.";
        return false;
    }
    m.error.clear();
    m.master = std::string(master);
    m.passwords = true;
    m.state = MqImport::State::Choose;
    return true;
}

void skip_mq_passwords(LoginView& view) {
    if (!view.box.mq_import || view.box.mq_import->state != MqImport::State::Password) return;
    view.box.mq_import->error.clear();
    view.box.mq_import->passwords = false;
    view.box.mq_import->state = MqImport::State::Choose;
}

bool set_mq_import_world(LoginView& view, std::size_t server, std::string_view world) {
    if (!view.box.mq_import || server >= view.box.mq_import->servers.size()) return false;
    while (world.starts_with(' ')) world.remove_prefix(1); // (typed letter by letter: a space at the end is on its way)
    while (world.ends_with(' ')) world.remove_suffix(1);
    if (!world.empty() && !plain_name(world, "|=")) return false;
    view.box.mq_import->servers[server].world = std::string(world);
    refresh_mq_import(view);
    return true;
}

bool set_mq_import_group(LoginView& view, std::size_t group, bool on) {
    if (!view.box.mq_import || group >= view.box.mq_import->groups.size()) return false;
    view.box.mq_import->groups[group].on = on;
    refresh_mq_import(view);
    return true;
}

void refresh_mq_import(LoginView& view) {
    if (!view.box.mq_import) return;
    MqImport& m = *view.box.mq_import;
    BoxSets sets;
    for (const auto& s : view.box.sets.sets) { // (the names alone)
        sets.sets.emplace_back();
        sets.sets.back().name = s.name;
    }
    std::vector<std::string> made;
    for (std::size_t i = 0; i < m.groups.size(); ++i) {
        MqImport::Group& g = m.groups[i];
        Plan plan = plan_group(m, m.db.groups[i]);
        g.count = plan.set.entries.size();
        g.left_out = std::move(plan.left_out);
        g.set.clear();
        g.replaces = false;
        if (g.count == 0) continue;
        g.set = set_name(sets, made, m.db.groups[i].name, g.replaces);
        if (!g.on) continue;
        made.push_back(g.set);
        if (!g.replaces) {
            sets.sets.emplace_back();
            sets.sets.back().name = g.set;
        }
    }
}

bool mq_import_ready(const LoginView& view) {
    const auto& m = view.box.mq_import;
    return m && m->state == MqImport::State::Choose && !view.box_launching && !selected_profile_id(view).empty() &&
           std::any_of(m->groups.begin(), m->groups.end(),
                       [](const MqImport::Group& g) { return g.on && g.count > 0; });
}

bool apply_mq_import(LoginView& view) {
    refresh_mq_import(view); // (a set may have been made or renamed since)
    if (!mq_import_ready(view)) return false;
    BoxSetsView& b = view.box;
    MqImport& m = *b.mq_import;
    const auto fresh = static_cast<std::size_t>(std::count_if(
        m.groups.begin(), m.groups.end(), [](const MqImport::Group& g) { return g.on && g.count > 0 && !g.replaces; }));
    if (b.sets.sets.size() + fresh > kBoxMaxSets) {
        m.error = std::format("A server keeps {} box sets at most: leave some groups out.", kBoxMaxSets);
        return false;
    }

    const bool keyring = can_save_passwords(view);
    const std::string server = keyring ? credential_server(view) : std::string();
    std::vector<std::string> done, kept, missing, refused;
    std::size_t sets = 0, characters = 0;
    int first = -1;
    for (std::size_t i = 0; i < m.groups.size(); ++i) {
        if (!m.groups[i].on || m.groups[i].count == 0) continue;
        Plan plan = plan_group(m, m.db.groups[i]);
        for (std::size_t j = 0; j < plan.set.entries.size(); ++j) {
            BoxEntry& e = plan.set.entries[j];
            SavedAccount* a = account_of(view, e.username);
            if (!a) {
                SavedAccount added;
                added.username = e.username;
                view.accounts.push_back(std::move(added));
                a = &view.accounts.back();
            }
            e.username = a->username;
            // the character among the account's, unchecked until a character select shows it, as New account's is
            const auto seen = std::find_if(a->characters.begin(), a->characters.end(), [&](const SavedCharacter& c) {
                return iequals(c.name, e.character) && c.world == e.world;
            });
            if (seen != a->characters.end()) e.character = seen->name;
            else a->characters.push_back({e.character, e.world, 0, {}});
            if (a->character.empty()) {
                a->character = e.character;
                a->world = e.world;
            }
            // its password, once however many groups the account is in
            if (std::any_of(done.begin(), done.end(), [&](const std::string& n) { return iequals(n, a->username); }))
                continue;
            done.push_back(a->username);
            const bool saved = keyring && a->save_password;
            std::string password =
                m.passwords && keyring ? mq_account_password(plan.from[j]->password, m.master) : std::string();
            // One saved through another server profile with this address is in the same keyring entry (credentials.h):
            // it stays, and this account uses it.
            bool elsewhere = false;
            if (!saved && !password.empty())
                if (auto before = view.credentials->load(server, a->username)) {
                    elsewhere = !before->empty();
                    core::wipe(*before);
                }
            if (elsewhere) {
                a->save_password = true;
                a->password_imported = false;
                kept.push_back(a->username);
            } else if (saved && !a->password_imported) {
                if (!password.empty()) kept.push_back(a->username);
            } else if (password.empty()) {
                if (!saved) missing.push_back(a->username);
            } else if (!view.credentials->save(server, a->username, password)) {
                refused.push_back(a->username);
            } else {
                a->save_password = true;
                a->password_imported = true;
                // The login fields' account keeps its password only while they say to (store_login_settings), and a
                // login from them must not put the old one back.
                if (iequals(view.username, a->username)) {
                    view.remember = view.save_password = true;
                    core::wipe(view.password);
                    view.password = password;
                }
            }
            core::wipe(password);
        }
        characters += plan.set.entries.size();
        ++sets;
        plan.set.name = m.groups[i].set;
        int at = 0;
        if (BoxSet* old = m.groups[i].replaces ? find_box_set(b.sets, plan.set.name) : nullptr) {
            at = static_cast<int>(old - b.sets.sets.data());
            *old = std::move(plan.set);
        } else {
            at = static_cast<int>(b.sets.sets.size());
            b.sets.sets.push_back(std::move(plan.set));
        }
        if (first < 0) first = at;
    }
    b.selected = first;
    b.copy_to.clear();

    std::string text = std::format("Imported {} box set{} with {} character{}.", sets, sets == 1 ? "" : "s", characters,
                                   characters == 1 ? "" : "s");
    if (!kept.empty()) text += " Your own saved password was kept for " + name_list(kept) + ".";
    if (!missing.empty()) text += " No password for " + name_list(missing) + ".";
    if (!refused.empty())
        text += " The keyring refused the password for " + name_list(refused) + ": " + view.credentials->error();
    b.status = {text, !refused.empty()};
    b.mq_import.reset();
    return true;
}

} // namespace hailstone::ui
