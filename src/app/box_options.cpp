#include "app/box_options.h"

#include "game/client_options.h"
#include "net/game_connection.h"

namespace hailstone::app {

bool character_option(const net::GameConnection* conn, std::string_view name) {
    if (game::find_client_option(name) || name == "pet_window_popup") return true;
    return conn && conn->character_setting(name).has_value();
}

BoxDisplayOptions::Entry& BoxDisplayOptions::entry(std::string_view name) {
    auto it = entries_.find(name);
    if (it == entries_.end()) it = entries_.emplace(std::string(name), Entry{}).first;
    return it->second;
}

std::optional<int> BoxDisplayOptions::value(std::string_view name) {
    Entry& e = entry(name);
    if (!e.known && !e.asked) e.wanted = true;
    return e.value;
}

const std::vector<std::string>& BoxDisplayOptions::choices(std::string_view name) {
    Entry& e = entry(name);
    if (!e.choices_known && !e.asked_choices) e.wanted_choices = true;
    return e.choices;
}

void BoxDisplayOptions::ask(const Send& send) {
    if (!send) return;
    // value 0: watch the names' values; 1: with their choices.
    for (const int with_choices : {0, 1}) {
        std::string text;
        std::vector<Entry*> in_text;
        const auto flush = [&] {
            if (text.empty()) return;
            if (send({net::box::DisplayRequestKind::WatchOption, with_choices, std::move(text)}))
                for (Entry* e : in_text) {
                    (with_choices ? e->asked_choices : e->asked) = true;
                    (with_choices ? e->wanted_choices : e->wanted) = false;
                }
            text.clear();
            in_text.clear();
        };
        for (auto& [name, e] : entries_) {
            if (!(with_choices ? e.wanted_choices : e.wanted)) continue;
            if (name.empty() || name.size() > net::box::kMaxRequestText / 4 || name.find('\n') != std::string::npos) {
                (with_choices ? e.wanted_choices : e.wanted) = false; // (no option's name: never asked)
                continue;
            }
            if (!text.empty() && text.size() + 1 + name.size() > net::box::kMaxRequestText) flush();
            if (!text.empty()) text += '\n';
            text += name;
            in_text.push_back(&e);
        }
        flush();
    }
}

void BoxDisplayOptions::set(std::string_view name, int value, const Send& send) {
    if (!send || !send({net::box::DisplayRequestKind::SetOption, value, std::string(name)})) return;
    Entry& e = entry(name);
    e.value = value; // (the display's own answer follows, which may differ: a choice it clamps)
}

void BoxDisplayOptions::take(std::span<const net::box::DisplayOption> options) {
    for (const auto& o : options) {
        Entry& e = entry(o.name);
        e.known = true;
        e.value = o.value;
        if (o.choices) {
            e.choices_known = true;
            e.choices = *o.choices;
        }
    }
}

bool DisplayOptionsFeed::watch(std::string_view name, bool choices) {
    auto it = watched_.find(name);
    if (it == watched_.end()) {
        if (watched_.size() >= kMaxWatched || name.empty()) return false;
        it = watched_.emplace(std::string(name), Watched{}).first;
    }
    // (watched again: the box forgot it, after an attach or another display: sent again)
    it->second.sent = false;
    if (choices) it->second.choices_sent = false;
    it->second.choices = it->second.choices || choices;
    return true;
}

std::vector<net::box::DisplayOption> DisplayOptionsFeed::changes(
    const std::function<std::optional<int>(std::string_view)>& value_of,
    const std::function<std::vector<std::string>(std::string_view)>& choices_of, bool with_choices) {
    std::vector<net::box::DisplayOption> out;
    for (auto& [name, w] : watched_) {
        const std::optional<int> v = value_of(name);
        std::optional<std::vector<std::string>> c;
        if (w.choices && (with_choices || !w.choices_sent)) {
            auto now = choices_of(name);
            if (!w.choices_sent || now != w.choice_list) c = std::move(now);
        }
        if (w.sent && v == w.value && !c) continue;
        w.sent = true;
        w.value = v;
        if (c) {
            w.choices_sent = true;
            w.choice_list = *c;
        }
        out.push_back({name, v, std::move(c)});
    }
    return out;
}

} // namespace hailstone::app
