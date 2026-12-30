#include "core/config.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>

#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "platform/paths.h"

namespace hailstone {

namespace {
std::string_view trim(std::string_view s) {
    const char* ws = " \t\r\n";
    std::size_t b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) return {};
    std::size_t e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}
} // namespace

struct Config::DiskState {
    explicit DiskState(bool replace_file) : replace(replace_file) {}

    std::mutex mutex;
    std::size_t pending = 0;
    std::vector<std::pair<std::string, std::optional<std::string>>> retry;
    bool replace; // a new destination is a whole-file replacement until the first successful write
    bool saved = true;
    std::optional<std::string> merged; // a save merged another program's keys: the text, for adopt_merged()

    bool needs_retry() {
        std::lock_guard lock(mutex);
        return !pending && !saved;
    }
};

bool Config::adopt_merged() {
    if (!disk_state_) return false;
    std::optional<std::string> merged_text;
    {
        std::lock_guard lock(disk_state_->mutex);
        // An intermediate merge lacks the keys already handed to a later job and cleared from changed_.
        if (disk_state_->pending) return false;
        for (const auto& edit : disk_state_->retry)
            if (std::find(changed_.begin(), changed_.end(), edit.first) == changed_.end())
                changed_.push_back(edit.first);
        disk_state_->retry.clear();
        merged_text = std::exchange(disk_state_->merged, std::nullopt);
    }
    if (!merged_text) return false;
    // The file's keys, with the ones set or erased here since the save over them.
    Config merged;
    merged.parse(*merged_text);
    for (const std::string& key : changed_) {
        if (auto v = stored(key)) merged.set(key, *v);
        else merged.erase(key);
    }
    entries_ = std::move(merged.entries_);
    disk_text_ = std::move(merged_text);
    return true;
}

bool Config::load(const std::filesystem::path& path) {
    entries_.clear();
    changed_.clear();
    disk_path_ = path;
    core::file_writer().settle(path); // not the text from before a save still on its way
    disk_text_ = read_text_file(path);
    disk_state_.reset();
    if (!disk_text_) return false;
    parse(*disk_text_);
    changed_.clear();
    return true;
}

void Config::parse(std::string_view text) {
    entries_.clear();
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        std::string_view l = trim(text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos));
        pos = nl == std::string_view::npos ? text.size() : nl + 1;
        if (l.empty() || l.front() == '#' || l.front() == ';' || l.front() == '[') continue;
        std::size_t eq = l.find('=');
        if (eq == std::string_view::npos) continue;
        std::string_view key = trim(l.substr(0, eq));
        if (!key.empty()) store(key, trim(l.substr(eq + 1)));
    }
}

std::string Config::to_string() const {
    std::string out = "# Hailstone settings\n";
    for (const auto& [k, v] : entries_) out += k + '=' + v + '\n';
    return out;
}

bool Config::refresh() {
    if (disk_path_.empty()) return false;
    core::file_writer().settle(disk_path_);
    const bool adopted = adopt_merged(); // keep failed edits and retire any merge before reading newer keys
    if (disk_state_ && disk_state_->replace) return false; // the destination never held this config
    auto now = read_text_file(disk_path_);
    if (!now || now == disk_text_) return adopted;
    Config merged;
    merged.parse(*now);
    for (const std::string& key : changed_) {
        if (auto v = stored(key)) merged.set(key, *v);
        else merged.erase(key);
    }
    entries_ = std::move(merged.entries_);
    disk_text_ = std::move(now);
    return true;
}

bool Config::save(const std::filesystem::path& path) {
    return save_on(core::file_writer(), path);
}

bool Config::save_on(core::FileWriter& writer, const std::filesystem::path& path) {
    adopt_merged(); // an earlier save's merge, done on the file thread since
    bool layer_ok = true;
    if (layer_) {
        layer_->adopt_merged();
        if (!layer_->changed_.empty() || (layer_->disk_state_ && layer_->disk_state_->needs_retry()))
            layer_ok = layer_->save_on(writer, layer_path_);
    }
    // With a character's layer, hailstone.ini is written only when one of its own keys changed.
    if (layer_ && changed_.empty() && path == disk_path_ && disk_text_ &&
        !(disk_state_ && disk_state_->needs_retry())) return layer_ok;
    // Compare against the text this snapshot started from. An earlier job may have merged someone else's keys
    // after we handed it over, so even a file written by our own writer may be newer than this snapshot.
    std::vector<std::pair<std::string, std::optional<std::string>>> changes;
    changes.reserve(changed_.size());
    for (const std::string& key : changed_) changes.emplace_back(key, stored(key));
    std::string text = to_string();
    if (!disk_state_ || path != disk_path_) disk_state_ = std::make_shared<DiskState>(path != disk_path_);
    {
        std::lock_guard lock(disk_state_->mutex);
        ++disk_state_->pending;
    }
    writer.post(path, [state = disk_state_, &writer, path, text, base = std::move(disk_text_),
                       changes = std::move(changes)]() mutable {
        std::string out;
        auto finish = [&](bool ok) {
            std::lock_guard lock(state->mutex);
            --state->pending;
            state->saved = ok;
            if (ok) state->replace = false;
            else state->retry = std::move(changes);
            if (ok && out != text) state->merged = std::move(out);
            else state->merged.reset();
        };
        bool saved;
        try {
            // Jobs run in order. While any are pending only the file thread touches retry. A newer edit of
            // the same key supersedes the failed one, including an erase.
            for (auto& edit : state->retry)
                if (std::none_of(changes.begin(), changes.end(), [&](const auto& e) { return e.first == edit.first; }))
                    changes.push_back(std::move(edit));
            state->retry.clear();
            out = text;
            if (!state->replace) {
                if (auto now = read_text_file(path); now && now != base) {
                    Config merged;
                    merged.parse(*now);
                    for (const auto& [key, value] : changes) {
                        if (value) merged.set(key, *value);
                        else merged.erase(key);
                    }
                    out = merged.to_string();
                }
            }
            saved = writer.replace_now(path, out);
        } catch (...) {
            finish(false); // FileWriter logs exceptions from jobs and continues with the next save
            throw;
        }
        finish(saved);
    });
    disk_path_ = path;
    disk_text_ = std::move(text);
    changed_.clear();
    adopt_merged(); // (at once when the job already ran: a stopped file thread)
    return layer_ok;
}

bool Config::save_now(const std::filesystem::path& path) {
    const bool handed = save(path);
    core::file_writer().flush();
    bool ok = handed;
    for (Config* c : {this, layer_.get()}) {
        if (!c || !c->disk_state_) continue;
        c->adopt_merged();
        std::lock_guard lock(c->disk_state_->mutex);
        ok = ok && c->disk_state_->saved;
    }
    return ok;
}

std::vector<std::pair<std::string, std::string>> Config::entries() const {
    if (!layer_) return entries_;
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& e : entries_)
        if (is_shared_key(e.first)) out.push_back(e);
    for (const auto& e : layer_->entries_)
        if (!is_shared_key(e.first) && e.first != kCleared) out.push_back(e); // the file's bookkeeping, not a setting
    return out;
}

bool Config::attach_character(const std::filesystem::path& path) {
    detach_character();
    if (path.empty()) return true;
    auto layer = std::make_unique<Config>();
    bool ok = true;
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        // One that cannot be read is left as it is: the character plays with what hailstone.ini says, and keeps it
        // in memory only until the file can be written again.
        if (!layer->load(path)) {
            ok = false;
            for (const auto& [k, v] : entries_)
                if (!is_shared_key(k)) layer->set(k, v);
        } else {
            // A key shared since the file was written (display.upscaler, once saved per character) comes
            // into hailstone.ini when it has none of its own, so the choice made then is not lost.
            for (const auto& [k, v] : layer->entries_)
                if (is_shared_key(k) && !stored(k)) set(k, v);
            // A key hailstone.ini gained since the file was made (display.animation_packs, set there after the
            // character's first entry) is copied in, so the character starts with it as a new character would; a
            // key the file has keeps the character's value. Missing, the character played with the key's default.
            // A key the character cleared (back to its default) is not one it never had: kCleared lists them.
            bool added = false;
            const std::vector<std::string> cleared = layer->cleared_keys();
            for (const auto& [k, v] : entries_)
                if (!is_shared_key(k) && k != kCleared && !layer->stored(k) &&
                    std::find(cleared.begin(), cleared.end(), k) == cleared.end()) {
                    layer->set(k, v);
                    added = true;
                }
            if (added) ok = layer->save(path);
        }
    } else {
        // The character's first entry: it starts with the shared settings as they are now.
        for (const auto& [k, v] : entries_)
            if (!is_shared_key(k)) layer->set(k, v);
        ok = layer->save(path);
    }
    // A box window's own window settings from before the character: the character's from now on, unless it has its
    // own (set_display_per_character).
    for (const auto& [k, v] : held_display_)
        if (!layer->stored(k)) layer->set(k, v);
    held_display_.clear();
    layer_ = std::move(layer);
    layer_path_ = path;
    return ok;
}

bool Config::is_shared_key(std::string_view key) {
    // The client's own (asset folders, add-ons, updates, news, the browser, plugins and scripts it loads), the login
    // screen's (servers, worlds, the music there), the window's place and mode (one window, whoever plays in it), the
    // computer's graphics tier (render/graphics_tier.h), HUD refresh rate, the Font Size, and what is taken only at start (the sample
    // count, with display.smaa beside it as the one anti-aliasing choice, the upscaler, ray lighting, the UI pack and
    // scale, the sound device, the navigation threads), and the scene behind character select, where no character's file
    // is read. MacroQuest's map filters and /filter name texts are shared by every character, as MacroQuest.ini keeps
    // them. Accessibility (game/accessibility.h) and the separate stream output are the player's across characters.
    static constexpr std::string_view kPrefixes[] = {"assets.", "addons.", "update.", "news.", "login.", "browser.",
                                                      "window.", "plugins.", "scripts.", "mapfilter.", "chatfilter.",
                                                      "accessibility.", "streamer.", "initial."};
    static constexpr std::string_view kKeys[] = {
        "display.window_mode", "display.resolution", "display.renderer", "display.msaa", "display.smaa", "display.upscaler",
         "display.select_scene", "display.ray_light", "display.gpu_tier", "display.dismissed_overlays", "ui.name", "ui.scale",
         "ui.font_size", "ui.cpp_windows",
        "ui.refresh_fps", "ui.skip_unchanged_refreshes", "ui.dev_windows", "ui.perf_window", "ui.perf_log_hitches", "game.fixed_step", "audio.pregame_music",
        "audio.enabled", "audio.soundfont", "audio.mix_ahead", "nav.threads", "nav.prebuild"};
    for (std::string_view p : kPrefixes)
        if (key.starts_with(p)) return true;
    return std::find(std::begin(kKeys), std::end(kKeys), key) != std::end(kKeys);
}

bool Config::is_display_key(std::string_view key) {
    return key == "display.window_mode" || key == "display.resolution" || key.starts_with("window.");
}

Config* Config::layer_for(std::string_view key) const {
    return layer_ && !is_shared_key(key) ? layer_.get() : nullptr;
}

std::optional<std::string> Config::get(std::string_view key) const {
    for (const auto& [k, v] : run_overrides_)
        if (k == key) return v;
    return stored(key);
}

std::optional<std::string> Config::stored(std::string_view key) const {
    if (per_character_display(key)) {
        if (layer_)
            if (auto v = layer_->stored(key)) return v;
        for (const auto& [k, v] : held_display_)
            if (k == key) return v;
        // (then hailstone.ini's, below)
    } else if (Config* l = layer_for(key)) {
        return l->stored(key);
    }
    auto it = std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.first == key; });
    if (it == entries_.end()) return std::nullopt;
    return it->second;
}

std::string Config::get_string(std::string_view key, std::string_view fallback) const {
    auto v = get(key);
    return v ? *v : std::string(fallback);
}

int Config::get_int(std::string_view key, int fallback) const {
    auto v = get(key);
    if (!v) return fallback;
    int out = 0;
    auto [p, ec] = std::from_chars(v->data(), v->data() + v->size(), out);
    return (ec == std::errc() && p == v->data() + v->size()) ? out : fallback;
}

float Config::get_float(std::string_view key, float fallback) const {
    auto v = get(key);
    if (!v || v->empty()) return fallback;
    char* end = nullptr;
    const float f = std::strtof(v->c_str(), &end);
    return end != v->c_str() && std::isfinite(f) ? f : fallback;
}

bool Config::get_bool(std::string_view key, bool fallback) const {
    auto v = get(key);
    if (!v) return fallback;
    if (*v == "1" || *v == "true" || *v == "yes" || *v == "on") return true;
    if (*v == "0" || *v == "false" || *v == "no" || *v == "off") return false;
    return fallback;
}

void Config::set_run_override(std::string_view key, std::string_view value) {
    drop_run_override(key);
    run_overrides_.emplace_back(std::string(key), std::string(value));
}

void Config::drop_run_override(std::string_view key) {
    std::erase_if(run_overrides_, [&](const auto& e) { return e.first == key; });
}

void Config::set(std::string_view key, std::string_view value) {
    drop_run_override(key);
    store(key, value);
}

void Config::store(std::string_view key, std::string_view value) {
    if (per_character_display(key)) {
        if (layer_) return layer_->store(key, value);
        for (auto& [k, v] : held_display_)
            if (k == key) {
                v = std::string(value);
                return;
            }
        held_display_.emplace_back(std::string(key), std::string(value));
        return;
    }
    if (Config* l = layer_for(key)) {
        l->note_cleared(key, false);
        return l->store(key, value);
    }
    // Newlines would break the file format.
    std::string v(value);
    std::replace(v.begin(), v.end(), '\n', ' ');
    std::replace(v.begin(), v.end(), '\r', ' ');
    auto changed = [&] {
        if (std::find(changed_.begin(), changed_.end(), key) == changed_.end()) changed_.emplace_back(key);
    };
    for (auto& e : entries_)
        if (e.first == key) {
            if (e.second != v) changed();
            e.second = std::move(v);
            return;
        }
    changed();
    entries_.emplace_back(std::string(key), std::move(v));
}

void Config::erase(std::string_view key) {
    drop_run_override(key);
    if (per_character_display(key)) {
        if (layer_) layer_->erase(key);
        std::erase_if(held_display_, [&](const auto& e) { return e.first == key; });
        return;
    }
    if (Config* l = layer_for(key)) {
        l->erase(key);
        l->note_cleared(key, true);
        return;
    }
    if (std::erase_if(entries_, [&](const auto& e) { return e.first == key; }) > 0 &&
        std::find(changed_.begin(), changed_.end(), key) == changed_.end())
        changed_.emplace_back(key);
}

std::vector<std::string> Config::cleared_keys() const {
    std::vector<std::string> out;
    const std::string list = get_string(kCleared);
    for (std::size_t at = 0; at < list.size();) {
        const std::size_t end = std::min(list.find(',', at), list.size());
        if (end > at) out.emplace_back(list.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

void Config::note_cleared(std::string_view key, bool cleared) {
    if (key == kCleared) return;
    std::vector<std::string> keys = cleared_keys();
    const auto it = std::find(keys.begin(), keys.end(), key);
    if (cleared == (it != keys.end())) return;
    if (cleared) keys.emplace_back(key);
    else keys.erase(it);
    std::string list;
    for (const auto& k : keys) list += (list.empty() ? "" : ",") + k;
    if (list.empty()) erase(kCleared);
    else store(kCleared, list);
}

std::filesystem::path default_config_path() { return platform::config_file(); }

} // namespace hailstone
