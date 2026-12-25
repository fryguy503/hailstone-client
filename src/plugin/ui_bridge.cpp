#include "plugin/ui_bridge.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <memory>

#include "core/path_utf8.h"
#include "core/ui_revision.h"
#include "hailstone_ui_contribution.h"

namespace hailstone::plugin {

namespace {
void contribution_changed(UiBridge::Kind kind) {
    // Upscaler providers populate temporary snapshots when the UI asks for their notices.
    if (kind != UiBridge::Kind::Upscaler) core::ui_revision::bump(core::ui_revision::Source::Ui);
}

bool iequal(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

bool identifier(std::string_view value, std::size_t limit) {
    return !value.empty() && value.size() <= limit && std::ranges::all_of(value, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '.' || c == ':' || c == '-';
    });
}

bool display_text(std::string_view value, std::size_t limit) {
    return value.size() <= limit && value.find_first_not_of(' ') != std::string_view::npos &&
           std::ranges::all_of(value, [](unsigned char c) { return c >= 32 && c != 127; });
}

std::optional<std::string_view> sdk_string(const char* data, std::size_t limit) {
    if (!data) return std::string_view{};
    std::size_t length = 0;
    while (length <= limit && data[length] != '\0') ++length;
    if (length > limit) return std::nullopt;
    return std::string_view{data, length};
}
} // namespace

UiValue UiValue::boolean(bool v) {
    UiValue x;
    x.kind = Kind::Bool;
    x.b = v;
    return x;
}

UiValue UiValue::integer(std::int64_t v) {
    UiValue x;
    x.kind = Kind::Int;
    x.i = v;
    return x;
}

UiValue UiValue::number(double v) {
    UiValue x;
    x.kind = Kind::Number;
    x.n = v;
    return x;
}

UiValue UiValue::string(std::string v) {
    UiValue x;
    x.kind = Kind::String;
    x.s = std::move(v);
    return x;
}

const UiValue* UiValue::field(std::string_view key) const {
    if (kind != Kind::Table) return nullptr;
    for (const auto& [k, v] : fields)
        if (k == key) return &v;
    return nullptr;
}

std::string UiBridge::owner_tag(Kind kind, std::string_view name) {
    std::string_view prefix = "plugin:";
    if (kind == Kind::Script) prefix = "script:";
    if (kind == Kind::Upscaler) prefix = "upscaler:";
    return std::string(prefix) + std::string(name);
}

std::optional<std::pair<UiBridge::Kind, std::string>> UiBridge::parse_tag(std::string_view tag) {
    if (tag.starts_with("plugin:")) return std::pair{Kind::Plugin, std::string(tag.substr(7))};
    if (tag.starts_with("script:")) return std::pair{Kind::Script, std::string(tag.substr(7))};
    if (tag.starts_with("upscaler:")) return std::pair{Kind::Upscaler, std::string(tag.substr(9))};
    return std::nullopt;
}

namespace {
// Whether an entry of `kind` named `name` is the owner `tag` names (a tag: owner_tag's form).
bool owned_by(UiBridge::Kind kind, std::string_view name, std::string_view tag) {
    auto t = UiBridge::parse_tag(tag);
    return t && t->first == kind && iequal(t->second, name);
}
} // namespace

std::string UiBridge::resolve(std::string_view plugin) const {
    auto known = [&](Kind kind, std::string_view name) {
        auto mine = [&](const auto& x) { return x.kind == kind && iequal(x.plugin, name); };
        const std::string tag = owner_tag(kind, name);
        return std::any_of(functions_.begin(), functions_.end(), mine) ||
               std::any_of(options_.begin(), options_.end(), mine) || std::any_of(menu_.begin(), menu_.end(), mine) ||
               std::any_of(folders_.begin(), folders_.end(), [&](const auto& f) { return iequal(f.first, tag); });
    };
    if (auto t = parse_tag(plugin)) return known(t->first, t->second) ? owner_tag(t->first, t->second) : std::string();
    if (known(Kind::Plugin, plugin)) return owner_tag(Kind::Plugin, plugin);
    if (known(Kind::Script, plugin)) return owner_tag(Kind::Script, plugin);
    return {};
}

namespace {
// How many entries of `list` the owner (kind, name) has.
template <class List>
std::size_t owned(const List& list, UiBridge::Kind kind, std::string_view plugin) {
    return static_cast<std::size_t>(std::count_if(list.begin(), list.end(), [&](const auto& x) {
        return x.kind == kind && iequal(x.plugin, plugin);
    }));
}
} // namespace

bool UiBridge::add_function(const std::string& plugin, const std::string& name, Fn fn, Kind kind, double keep) {
    remove_function(plugin, name, kind);
    if (owned(functions_, kind, plugin) >= kMaxFunctions) return false;
    functions_.push_back({plugin, name, std::move(fn), kind, keep});
    return true;
}

void UiBridge::remove_function(std::string_view plugin, std::string_view name, Kind kind) {
    std::erase_if(functions_,
                  [&](const Function& f) { return f.kind == kind && iequal(f.plugin, plugin) && f.name == name; });
}

std::optional<UiValue> UiBridge::call(std::string_view plugin, std::string_view name,
                                      const std::vector<UiValue>& args, double* keep) const {
    if (keep) *keep = 0.0;
    if (args.size() > kMaxCallArgs) return std::nullopt;
    const std::string owner = resolve(plugin);
    if (owner.empty()) return std::nullopt;
    for (const Function& f : functions_)
        if (owned_by(f.kind, f.plugin, owner) && f.name == name) {
            if (keep) *keep = f.keep;
            Fn fn = f.fn; // the call may change the list (a plugin removing its functions)
            return fn(args);
        }
    return std::nullopt;
}

bool UiBridge::has_plugin(std::string_view plugin) const { return !resolve(plugin).empty(); }

bool UiBridge::has_function(std::string_view plugin, std::string_view name) const {
    const std::string owner = resolve(plugin);
    return !owner.empty() && std::any_of(functions_.begin(), functions_.end(), [&](const Function& f) {
        return owned_by(f.kind, f.plugin, owner) && f.name == name;
    });
}

bool UiBridge::valid_option_section(std::string_view section) {
    if (section.empty()) return true;
    if (!display_text(section, kMaxOptionSectionBytes)) return false;
    while (!section.empty()) {
        const auto lead = static_cast<unsigned char>(section.front());
        section.remove_prefix(1);
        if (lead < 0x80) continue;
        if (lead < 0xC2 || lead > 0xF4) return false;
        const std::size_t continuation = lead < 0xE0 ? 1 : lead < 0xF0 ? 2 : 3;
        if (section.size() < continuation) return false;
        std::uint32_t codepoint = lead & (0x7Fu >> (continuation + 1));
        for (const char raw_byte : section.substr(0, continuation)) {
            const auto byte = static_cast<unsigned char>(raw_byte);
            if ((byte & 0xC0) != 0x80) return false;
            codepoint = (codepoint << 6) | (byte & 0x3F);
        }
        // Reject C1 controls, non-shortest encodings, surrogates and values outside Unicode.
        if (codepoint < 0xA0 || (continuation == 2 && codepoint < 0x800) ||
            (continuation == 3 && codepoint < 0x10000) || (codepoint >= 0xD800 && codepoint <= 0xDFFF) ||
            codepoint > 0x10FFFF) return false;
        section.remove_prefix(continuation);
    }
    return true;
}

std::optional<std::string_view> UiBridge::option_section_from_sdk(const char* section) {
    return sdk_string(section, kMaxOptionSectionBytes);
}

void UiBridge::load_settings(const std::filesystem::path& path) {
    settings_path_ = path;
    settings_.load(path);
}

std::string UiBridge::setting_profile(const std::filesystem::path& file, const std::filesystem::path& server_dir) {
    if (server_dir.empty()) return {};
    const auto rel = file.lexically_relative(server_dir);
    if (rel.empty() || *rel.begin() == "..") return {};
    return path_utf8(server_dir.parent_path().filename());
}

bool UiBridge::declare_setting(Kind kind, const std::string& plugin, std::string_view name, std::string_view label,
                               std::string_view section, int min, int max, int initial,
                               std::string_view profile) {
    // INI keys ignore case. Accept a single spelling, so two controls never share one saved key.
    // Stay inside the half-range required by ImGui's signed integer slider.
    constexpr std::string_view allowed = "abcdefghijklmnopqrstuvwxyz0123456789_.-";
    if (name.empty() || name.size() > 64 || name.find_first_not_of(allowed) != std::string_view::npos ||
        !valid_option_section(label) || !valid_option_section(section) ||
        min >= max || min < -1000000000 || max > 1000000000 || initial < min || initial > max) return false;
    Option o;
    o.kind = kind;
    o.plugin = plugin;
    o.name = name;
    o.label = label.empty() ? name : label;
    o.section = section;
    o.min = min;
    o.max = max;
    o.initial = initial;
    // Preserve the type prefix. Escape INI delimiters and whitespace even for unusual script filenames.
    std::string owner;
    const auto scope = profile.empty() ? o.owner() : "server:" + std::string(profile) + "/" + o.owner();
    for (unsigned char c : scope) {
        if (c <= 32 || c == '[' || c == ']' || c == '%') {
            constexpr char hex[] = "0123456789ABCDEF";
            owner += '%';
            owner += hex[c >> 4];
            owner += hex[c & 15];
        } else {
            owner += static_cast<char>(c);
        }
    }
    // Option getters are copied before a pack reads them. Share the live value across those copies.
    const auto value = std::make_shared<int>(std::clamp(settings_.get_int(owner, name, initial), min, max));
    o.get = [value] { return *value; };
    o.set = [this, value, owner = std::move(owner), key = o.name, min, max, initial](int v) {
        v = std::clamp(v, min, max);
        if (*value == v && v != initial) return;
        if (v == initial) {
            if (!settings_.get(owner, key)) return;
            settings_.erase(owner, key);
        } else {
            settings_.set_int(owner, key, v);
        }
        *value = v;
        if (!settings_path_.empty()) settings_.save_later(settings_path_);
        core::ui_revision::bump(core::ui_revision::Source::Ui);
    };
    return add_option(std::move(o));
}

std::optional<int> UiBridge::get_setting(Kind kind, std::string_view plugin, std::string_view name) const {
    for (const auto& o : options_)
        if (o.initial && o.kind == kind && o.name == name && iequal(o.plugin, plugin)) return o.get();
    return std::nullopt;
}

bool UiBridge::set_setting(Kind kind, std::string_view plugin, std::string_view name, std::optional<int> value) {
    for (const auto& o : options_) {
        if (!o.initial || o.kind != kind || o.name != name || !iequal(o.plugin, plugin)) continue;
        if (value && (*value < o.min || *value > o.max)) return false;
        o.set(value.value_or(*o.initial));
        return true;
    }
    return false;
}

void UiBridge::remove_settings(Kind kind, std::string_view plugin) {
    std::erase_if(options_, [&](const Option& o) { return o.initial && o.kind == kind && iequal(o.plugin, plugin); });
}

bool UiBridge::add_option(Option o) {
    if (!valid_option_section(o.section)) return false;
    for (Option& old : options_)
        if (old.kind == o.kind && iequal(old.plugin, o.plugin) && old.name == o.name) {
            old = std::move(o);
            return true;
        }
    if (owned(options_, o.kind, o.plugin) >= kMaxOptions) return false;
    options_.push_back(std::move(o));
    return true;
}

UiBridge::Option* UiBridge::find_option(std::string_view plugin, std::string_view name) {
    const std::string owner = resolve(plugin);
    if (owner.empty()) return nullptr;
    for (Option& o : options_)
        if (owned_by(o.kind, o.plugin, owner) && o.name == name) return &o;
    return nullptr;
}

bool UiBridge::add_menu(MenuEntry e) {
    static std::atomic<std::int64_t> serial{0};
    for (MenuEntry& old : menu_)
        if (old.kind == e.kind && iequal(old.plugin, e.plugin) && old.label == e.label) {
            if (old.command == e.command) return true;
            old.command = std::move(e.command);
            old.token = ++serial;
            return true;
        }
    if (owned(menu_, e.kind, e.plugin) >= kMaxMenuEntries) return false;
    e.token = ++serial;
    menu_.push_back(std::move(e));
    return true;
}

bool UiBridge::escape_target(std::string_view target) {
    return target == "setting:upscaler" || target == "setting:ui_name" || target == "setting:texture_pack";
}

bool UiBridge::set_contribution(Contribution entry) {
    if (entry.plugin.empty() || !identifier(entry.id, kMaxContributionIdBytes) ||
        !identifier(entry.window, kMaxContributionWindowBytes) ||
        (!entry.target.empty() && !identifier(entry.target, kMaxContributionTargetBytes))) return false;
    if (!entry.text.empty() && !display_text(entry.text, kMaxContributionTextBytes)) return false;
    if (entry.disabled) {
        if (entry.target.empty() || escape_target(entry.target)) return false;
        if (entry.text.empty()) entry.text = "This control is disabled.";
    }
    if (!entry.action_label.empty() || !entry.command.empty()) {
        if (entry.kind == Kind::Upscaler || !display_text(entry.action_label, kMaxContributionActionLabelBytes) ||
            !display_text(entry.command, kMaxContributionCommandBytes) ||
            !entry.command.starts_with('/') || entry.command.size() < 2 || entry.command[1] == ' ') return false;
    } else if (entry.text.empty()) {
        return false;
    }

    for (auto& old : contributions_)
        if (old.kind == entry.kind && iequal(old.plugin, entry.plugin) && old.id == entry.id) {
            if (old != entry) {
                old = std::move(entry);
                contribution_changed(old.kind);
            }
            return true;
        }
    if (contributions_.size() >= kMaxTotalContributions ||
        owned(contributions_, entry.kind, entry.plugin) >= kMaxContributions) return false;
    contributions_.push_back(std::move(entry));
    contribution_changed(contributions_.back().kind);
    return true;
}

bool UiBridge::set_contribution_from_sdk(std::string_view plugin, const HailstoneUiContribution* entry, Kind kind) {
    constexpr auto prefix_size = offsetof(HailstoneUiContribution, command) + sizeof(HailstoneUiContribution::command);
    if (!entry || entry->size < prefix_size ||
        (entry->flags & ~HAILSTONE_UI_CONTRIBUTION_DISABLED)) return false;
    Contribution contribution;
    contribution.plugin = plugin;
    contribution.kind = kind;
    contribution.disabled = (entry->flags & HAILSTONE_UI_CONTRIBUTION_DISABLED) != 0;
    struct Field { const char* source; std::size_t limit; std::string& destination; };
    const Field fields[] = {
        {entry->id, kMaxContributionIdBytes, contribution.id},
        {entry->window, kMaxContributionWindowBytes, contribution.window},
        {entry->target, kMaxContributionTargetBytes, contribution.target},
        {entry->text, kMaxContributionTextBytes, contribution.text},
        {entry->action_label, kMaxContributionActionLabelBytes, contribution.action_label},
        {entry->command, kMaxContributionCommandBytes, contribution.command},
    };
    for (const auto& field : fields) {
        auto value = sdk_string(field.source, field.limit);
        if (!value) return false;
        field.destination = *value;
    }
    return set_contribution(std::move(contribution));
}

bool UiBridge::remove_contribution(std::string_view plugin, std::string_view id, Kind kind) {
    const bool removed = std::erase_if(contributions_, [&](const Contribution& entry) {
        return entry.kind == kind && iequal(entry.plugin, plugin) && entry.id == id;
    }) != 0;
    if (removed) contribution_changed(kind);
    return removed;
}

bool UiBridge::remove_contribution_from_sdk(std::string_view plugin, const char* id, Kind kind) {
    const auto key = sdk_string(id, kMaxContributionIdBytes);
    return key && !key->empty() && remove_contribution(plugin, *key, kind);
}

void UiBridge::remove_contributions(std::string_view plugin, Kind kind) {
    if (std::erase_if(contributions_, [&](const Contribution& entry) {
            return entry.kind == kind && iequal(entry.plugin, plugin);
        }) != 0)
        contribution_changed(kind);
}

const UiBridge::Contribution* UiBridge::find_contribution(std::string_view window, std::string_view owner,
                                                         std::string_view id) const {
    auto tag = parse_tag(owner);
    if (!tag) return nullptr;
    const auto match = std::ranges::find_if(contributions_, [&](const Contribution& entry) {
        return entry.window == window && entry.id == id && entry.kind == tag->first && iequal(entry.plugin, tag->second);
    });
    return match == contributions_.end() ? nullptr : &*match;
}

void UiBridge::set_folder(const std::string& plugin, std::filesystem::path folder, Kind kind) {
    const std::string tag = owner_tag(kind, plugin);
    for (auto& [p, f] : folders_)
        if (iequal(p, tag)) {
            f = std::move(folder);
            return;
        }
    folders_.emplace_back(tag, std::move(folder));
}

void UiBridge::remove(std::string_view plugin, Kind kind) {
    auto mine = [&](const auto& x) { return x.kind == kind && iequal(x.plugin, plugin); };
    const std::string tag = owner_tag(kind, plugin);
    std::erase_if(functions_, mine);
    std::erase_if(options_, mine);
    std::erase_if(menu_, mine);
    remove_contributions(plugin, kind);
    std::erase_if(folders_, [&](const auto& f) { return iequal(f.first, tag); });
}

} // namespace hailstone::plugin
