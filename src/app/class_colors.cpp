#include "app/class_colors.h"

#include <charconv>
#include <format>
#include <string>

#include "app/lua_ui.h"
#include "core/ui_revision.h"
#include "game/eq_names.h"
#include "ui/ui_ini.h"

namespace hailstone::app {
namespace {
constexpr std::string_view kSection = "ClassColors";
constexpr std::string_view kLegacySection = "RaidWindow";
constexpr std::uint32_t kRgbMask = 0xffffffu;

std::string color_key(std::uint32_t class_id) { return std::format("Color{}", class_id); }
std::string legacy_key(std::size_t button) { return std::format("ClassColor{}", button); }

std::optional<std::int64_t> parse_color(const std::optional<std::string>& text) {
    if (!text) return std::nullopt;
    std::int64_t value = 0;
    const auto end = text->data() + text->size();
    const auto [ptr, err] = std::from_chars(text->data(), end, value);
    if (ptr == end && err == std::errc{}) return value;
    return std::nullopt;
}
} // namespace

void ClassColors::load(ui::UiIni* ini) {
    ini_ = ini;
    Palette colors;
    if (ini_) {
        for (std::size_t button = 0; button < kRaidButtonClasses.size(); ++button) {
            const auto class_id = kRaidButtonClasses[button];
            const auto key = color_key(class_id);
            auto& color = colors[class_id - 1];
            if (const auto saved = parse_color(ini_->get_own(kSection, key)); saved && *saved >= 0 && *saved <= kRgbMask) {
                color = static_cast<std::uint32_t>(*saved);
            } else if (const auto legacy = parse_color(ini_->get_own(kLegacySection, legacy_key(button)));
                       legacy && ((*legacy >= -0x1000000 && *legacy < -1) ||
                                  (*legacy >= 0xff000000ll && *legacy < 0xffffffffll))) {
                // Older clients wrote opaque white (-1) for every unconfigured class.
                color = static_cast<std::uint32_t>(*legacy) & kRgbMask;
                ini_->put(kSection, key, std::to_string(*color));
            }
        }
    }
    update(colors);
}

std::optional<std::uint32_t> ClassColors::color(std::uint32_t class_id) const {
    class_id = game::rules_class(class_id); // a new class (game/eq_names.h) takes its stock class's colour
    if (class_id == 0 || class_id > colors_.size()) return std::nullopt;
    return colors_[class_id - 1].value_or(game::chat_class_color(class_id));
}

bool ClassColors::set(std::uint32_t class_id, std::uint32_t rgb) {
    if (!ini_ || class_id == 0 || class_id > colors_.size()) return false;
    rgb &= kRgbMask;
    auto colors = colors_;
    colors[class_id - 1] = rgb;
    ini_->put(kSection, color_key(class_id), std::to_string(rgb));
    update(colors);
    return true;
}

bool ClassColors::reset(std::optional<std::uint32_t> class_id) {
    if (!ini_ || (class_id && (*class_id == 0 || *class_id > colors_.size()))) return false;
    auto colors = colors_;
    for (std::size_t button = 0; button < kRaidButtonClasses.size(); ++button) {
        const auto id = kRaidButtonClasses[button];
        if (class_id && *class_id != id) continue;
        colors[id - 1].reset();
        ini_->erase(kSection, color_key(id));
        ini_->erase(kLegacySection, legacy_key(button));
    }
    update(colors);
    return true;
}

void ClassColors::update(const Palette& colors) {
    if (colors_ == colors) return;
    colors_ = colors;
    ++revision_;
    core::ui_revision::bump(core::ui_revision::Source::Ui);
}

bool UiHost::pick_class_color(std::uint32_t class_id) {
    const auto color = class_colors.color(class_id);
    if (!color || !class_colors.attached()) return false;
    pick_color(*color, [this, class_id](std::uint32_t argb) { class_colors.set(class_id, argb); }, &class_colors);
    return true;
}

} // namespace hailstone::app
