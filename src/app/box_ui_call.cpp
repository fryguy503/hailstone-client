#include "app/box_ui_call.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

#include "core/byte_io.h"
#include "ui/lua/lua_host.h"

namespace hailstone::app {

namespace {

constexpr std::size_t kMaxArgs = 16;
constexpr std::size_t kMaxArgText = 256;

bool one_of(std::string_view name, std::initializer_list<std::string_view> names) {
    return std::ranges::find(names, name) != names.end();
}

} // namespace

bool box_forwarded_call(std::string_view name, std::span<const UiCallArg> args) {
    if (one_of(name, {"ClickChild", "ListClick", "ComboSelect"})) {
        if (args.empty() || args[0].kind != UiCallArg::Kind::String) return false;
        return std::ranges::find(kCharacterScreens, std::string_view(args[0].text)) != kCharacterScreens.end();
    }
    if (name == "SetSetting") // (one of the character's: a HUD window's place set on the display)
        return args.size() == 2 && args[0].kind == UiCallArg::Kind::String &&
               args[1].kind == UiCallArg::Kind::String && ui::lua::LuaUi::character_setting(args[0].text);
    if (name == "WalkTo") return args.size() == 1 && args[0].kind == UiCallArg::Kind::Number;
    if (name == "WalkToPoint")
        return args.size() == 3 && std::ranges::all_of(args, [](const UiCallArg& a) {
                   return a.kind == UiCallArg::Kind::Number && std::isfinite(a.number);
               });
    if (name == "FaceChange" || name == "DyeArmor") {
        const UiCall call{std::string(name), std::vector<UiCallArg>(args.begin(), args.end())};
        return name == "FaceChange" ? face_change_of(call).has_value() : dye_armor_of(call).has_value();
    }
    return one_of(name, {"SpellGemClick", "MemorizeSpellSet", "SpellBookMemorize"});
}

namespace {
UiCallArg number_arg(double v) { return {UiCallArg::Kind::Number, v, {}}; }
// A whole number in [lo, hi] (the call came over the stream: checked, not trusted).
std::optional<std::int64_t> whole(const UiCallArg& a, std::int64_t lo, std::int64_t hi) {
    if (a.kind != UiCallArg::Kind::Number || !std::isfinite(a.number) || a.number != std::floor(a.number) ||
        a.number < static_cast<double>(lo) || a.number > static_cast<double>(hi))
        return std::nullopt;
    return static_cast<std::int64_t>(a.number);
}
} // namespace

UiCall face_change_call(const game::FacialFeatures& f) {
    UiCall c{"FaceChange", {}};
    for (const std::int64_t v : {std::int64_t{f.face}, std::int64_t{f.hair_color}, std::int64_t{f.beard_color},
                                 std::int64_t{f.eye1}, std::int64_t{f.eye2}, std::int64_t{f.hair_style},
                                 std::int64_t{f.beard}, std::int64_t{f.heritage}, std::int64_t{f.tattoo},
                                 std::int64_t{f.details}})
        c.args.push_back(number_arg(static_cast<double>(v)));
    return c;
}

std::optional<game::FacialFeatures> face_change_of(const UiCall& call) {
    if (call.name != "FaceChange" || call.args.size() != 10) return std::nullopt;
    std::array<std::int64_t, 10> v{};
    for (std::size_t i = 0; i < v.size(); ++i) {
        const auto n = i < 7 ? whole(call.args[i], 0, 255) : whole(call.args[i], INT32_MIN, INT32_MAX);
        if (!n) return std::nullopt;
        v[i] = *n;
    }
    game::FacialFeatures f;
    f.face = static_cast<std::uint8_t>(v[0]);
    f.hair_color = static_cast<std::uint8_t>(v[1]);
    f.beard_color = static_cast<std::uint8_t>(v[2]);
    f.eye1 = static_cast<std::uint8_t>(v[3]);
    f.eye2 = static_cast<std::uint8_t>(v[4]);
    f.hair_style = static_cast<std::uint8_t>(v[5]);
    f.beard = static_cast<std::uint8_t>(v[6]);
    f.heritage = static_cast<std::int32_t>(v[7]);
    f.tattoo = static_cast<std::int32_t>(v[8]);
    f.details = static_cast<std::int32_t>(v[9]);
    return f;
}

UiCall dye_armor_call(const DyeColors& colors) {
    UiCall c{"DyeArmor", {}};
    for (const auto& color : colors) c.args.push_back(color ? number_arg(static_cast<double>(*color)) : UiCallArg{});
    return c;
}

std::optional<DyeColors> dye_armor_of(const UiCall& call) {
    DyeColors colors;
    if (call.name != "DyeArmor" || call.args.size() != colors.size()) return std::nullopt;
    for (std::size_t i = 0; i < colors.size(); ++i) {
        if (call.args[i].kind == UiCallArg::Kind::Nil) continue;
        const auto n = whole(call.args[i], 0, 0xffffff);
        if (!n) return std::nullopt;
        colors[i] = static_cast<std::uint32_t>(*n);
    }
    return colors;
}

std::string encode_ui_call(const UiCall& call) {
    ByteWriter w;
    const auto text = [&w](std::string_view s) {
        const std::size_t n = std::min(s.size(), kMaxArgText);
        w.le(static_cast<std::uint16_t>(n));
        for (std::size_t i = 0; i < n; ++i) w.le(static_cast<std::uint8_t>(s[i]));
    };
    text(call.name);
    const std::size_t n = std::min(call.args.size(), kMaxArgs);
    w.le(static_cast<std::uint8_t>(n));
    for (std::size_t i = 0; i < n; ++i) {
        const UiCallArg& a = call.args[i];
        w.le(static_cast<std::uint8_t>(a.kind));
        if (a.kind == UiCallArg::Kind::String) text(a.text);
        else if (a.kind != UiCallArg::Kind::Nil) w.f64(a.number);
    }
    const auto bytes = w.take();
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::optional<UiCall> decode_ui_call(std::string_view data) {
    try {
        ByteReader r(std::span(reinterpret_cast<const std::byte*>(data.data()), data.size()));
        const auto text = [&r]() {
            const auto n = r.le<std::uint16_t>();
            if (n > kMaxArgText || n > r.remaining()) throw std::out_of_range("ui call text");
            const auto bytes = r.bytes(n);
            return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        };
        UiCall call;
        call.name = text();
        const auto n = r.le<std::uint8_t>();
        if (n > kMaxArgs) return std::nullopt;
        for (std::uint8_t i = 0; i < n; ++i) {
            UiCallArg a;
            const auto kind = r.le<std::uint8_t>();
            if (kind > static_cast<std::uint8_t>(UiCallArg::Kind::String)) return std::nullopt;
            a.kind = static_cast<UiCallArg::Kind>(kind);
            if (a.kind == UiCallArg::Kind::String) a.text = text();
            else if (a.kind != UiCallArg::Kind::Nil) a.number = r.f64();
            call.args.push_back(std::move(a));
        }
        if (r.remaining() != 0) return std::nullopt;
        return call;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace hailstone::app
