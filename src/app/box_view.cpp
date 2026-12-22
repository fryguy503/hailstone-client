#include "app/box_view.h"

#include <algorithm>

#include "core/ascii_case.h"

namespace hailstone::app {

namespace {

bool listed(const std::vector<std::string>& names, std::string_view name) {
    return std::ranges::any_of(names, [&](const std::string& n) { return iequals(n, name); });
}

} // namespace

std::vector<BoxViewRow> box_view_rows(const BoxLauncher& launcher, const BoxSet* set, std::string_view own_account,
                                      const std::function<std::optional<BoxStatus>(std::string_view)>& status_of) {
    std::vector<BoxViewRow> rows;
    std::vector<std::string> seen;
    const auto& ws = launcher.windows();
    for (std::size_t i = 0; i < ws.size(); ++i) {
        const auto& w = ws[i];
        BoxViewRow r;
        r.entry = w.entry;
        r.launch = i;
        r.state = w.state;
        r.character = !w.character.empty() ? w.character : w.entry.character;
        r.note = w.note;
        r.self = w.self;
        r.running = w.self || w.running();
        r.box = w.entry.headless && w.running();
        r.skipped = w.skipped;
        r.launches = w.launches;
        seen.push_back(w.entry.username);
        rows.push_back(std::move(r));
    }
    if (!set) return rows;
    for (const BoxEntry& e : set->entries) {
        if (listed(seen, e.username) || (!own_account.empty() && iequals(e.username, own_account))) continue;
        const auto st = status_of(e.username);
        if (!st) continue; // (not running: a window this one did not start is listed only while it runs)
        BoxViewRow r;
        r.entry = e;
        r.state = st->state;
        r.character = !st->character.empty() ? st->character : e.character;
        r.note = st->note;
        r.running = true;
        r.box = !st->epoch.empty(); // (a headless box: it has a stream link)
        r.entry.headless = r.box;
        seen.push_back(e.username);
        rows.push_back(std::move(r));
    }
    return rows;
}

std::vector<std::string> box_view_accounts(const BoxLauncher& launcher, const BoxSet* set, std::string_view own_account) {
    std::vector<std::string> out;
    for (const auto& w : launcher.windows())
        if (!w.self && !listed(out, w.entry.username)) out.push_back(w.entry.username);
    if (set)
        for (const auto& e : set->entries)
            if (!listed(out, e.username) && !(own_account.size() && iequals(e.username, own_account)))
                out.push_back(e.username);
    return out;
}

} // namespace hailstone::app
