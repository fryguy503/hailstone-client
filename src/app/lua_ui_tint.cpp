// BodyTintWnd and ColorPickerWnd. CBodyTintWnd is not decoded; it follows its XML over EQEmu's OP_Dye
// (GameConnection::dye_armor). The tint window shows each armour slot's colour now and the new one; a slot button
// paints the brush on it, the brush button opens the colour picker, Save dyes the changed slots (a Vial of Prismatic
// Dye each) and Reset forgets the changes. The colour picker is CColorPickerWnd's, opened by any caller through
// UiHost::pick_color (the tint window's brush, the map toolbar's colour buttons).

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <memory>
#include <string>

#include "app/box_ui_call.h"
#include "app/lua_ui_windows.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

constexpr int kTintSlots = game::kSlotFeet + 1;
constexpr const char* kSlotNames[kTintSlots] = {"Head", "Chest", "Arms", "ForeArm", "Hands", "Legs", "Feet"};

std::array<float, 4> rgba(std::uint32_t rgb) {
    auto c = [&](int shift) { return static_cast<float>((rgb >> shift) & 0xff) / 255.0f; };
    return {c(16), c(8), c(0), 1.0f};
}

// The player's tint of a slot now (its wear changes), 0xRRGGBB; untinted reads as white.
std::uint32_t current_tint(const game::Spawn& me, std::size_t slot) {
    const auto tint = me.appearance.tint[slot];
    return tint ? (tint & 0xffffffu) : 0xffffffu;
}

const game::Spawn* dye_player(const UiHost& host) {
    return host.in_game && host.conn && host.conn->state() == net::ConnectionState::InZone
        ? host.conn->world().player() : nullptr;
}

void clear_brush_picker(UiHost& host) {
    if (host.color_pick && host.color_pick->mode == UiHost::ColorPickMode::DyeWheel) host.color_pick.reset();
}

void close_dye(UiHost& host) {
    host.armor_dye_draft.reset();
    clear_brush_picker(host);
}

const game::Spawn* active_dye_player(UiHost& host) {
    if (!host.armor_dye_draft) return nullptr;
    const auto& draft = *host.armor_dye_draft;
    const auto* me = dye_player(host);
    if (me && draft.connection == host.conn && draft.zone_entry == host.zone_entry &&
        draft.player_id == me->id && draft.player_incarnation == me->incarnation) return me;
    close_dye(host);
    return nullptr;
}

// Remove a draft if the worn item changed or the requested color already applies.
std::optional<std::uint32_t> draft_tint(UiHost& host, const game::Spawn& me, std::size_t slot) {
    if (!host.armor_dye_draft) return std::nullopt;
    auto& edit = host.armor_dye_draft->edits[slot];
    if (!edit) return std::nullopt;
    const auto worn = host.conn->armor_dye_slot(slot);
    if (!worn || edit->item_id != worn->item->id || edit->item_serial != worn->item->serial ||
        edit->rgb == current_tint(me, slot) || edit->rgb == worn->saved_rgb) {
        edit.reset();
        return std::nullopt;
    }
    return edit->rgb;
}

net::GameConnection::ArmorDye draft_colors(UiHost& host, const game::Spawn& me) {
    net::GameConnection::ArmorDye colors;
    for (std::size_t slot = 0; slot < colors.size(); ++slot) colors[slot] = draft_tint(host, me, slot);
    return colors;
}

// The slot a TINT_<Name>Btn (new) or TINT_O<Name>ColorBtn (now) names, else -1.
int slot_of(std::string_view id, bool original) {
    for (int i = 0; i < kTintSlots; ++i) {
        std::string want = original ? std::format("TINT_O{}ColorBtn", kSlotNames[i]) : std::format("TINT_{}Btn", kSlotNames[i]);
        if (id == want) return i;
    }
    return -1;
}

class BodyTintWindow : public StockWindow {
public:
    BodyTintWindow() : StockWindow("BodyTintWnd", false) {}

    bool shown(UiHost& host) override { return host.armor_dye_shown(); }
    void set_shown(UiHost& host, bool show) override {
        if (!show) {
            close_dye(host);
        } else if (!host.customization_shown && !host.armor_dye_shown()) {
            if (const auto* me = dye_player(host))
                host.armor_dye_draft = UiHost::ArmorDyeDraft{host.conn, host.zone_entry, me->id, me->incarnation};
        }
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        const auto* me = active_dye_player(host);
        if (!me) me = dye_player(host); // Scripts can still inspect the controls of the closed window.
        if (!me) return;
        if (int n = slot_of(id, true); n >= 0) {
            out.tint = rgba(current_tint(*me, static_cast<std::size_t>(n)));
        } else if (int m = slot_of(id, false); m >= 0) {
            const auto slot = static_cast<std::size_t>(m);
            out.enabled = host.conn->armor_dye_slot(slot).has_value();
            out.tint = rgba(draft_tint(host, *me, slot).value_or(current_tint(*me, slot)));
        } else if (id == "TINT_CurBrushBtn") {
            out.tint = rgba(*brush_);
        } else if (id == "TINT_ReagentsNeeded") {
            out.text = std::format("Reagents Needed: {}", needed(host, *me));
        } else if (id == "TINT_ReagentsLabel") {
            out.text = std::format("Reagents Available: {}", host.conn->prismatic_dye_count());
        } else if (id == "TINT_SaveTint") {
            int k = needed(host, *me);
            out.enabled = k > 0 && static_cast<std::uint32_t>(k) <= host.conn->prismatic_dye_count() &&
                          !host.conn->armor_dye_pending();
        }
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        const auto* me = active_dye_player(host);
        if (!me || button != "left") return false;
        if (int m = slot_of(id, false); m >= 0) {
            const auto slot = static_cast<std::size_t>(m);
            if (const auto worn = host.conn->armor_dye_slot(slot))
                host.armor_dye_draft->edits[slot] = UiHost::ArmorDyeDraft::Edit{
                    *brush_, worn->item->id, worn->item->serial};
        } else if (int n = slot_of(id, true); n >= 0) {
            *brush_ = current_tint(*me, static_cast<std::size_t>(n)); // the colour now becomes the brush
        } else if (id == "TINT_CurBrushBtn") {
            auto brush = brush_;
            host.pick_color(*brush, [brush](std::uint32_t argb) { *brush = argb & 0xffffff; }, this,
                            UiHost::ColorPickMode::DyeWheel);
        } else if (id == "TINT_ResetBodytTint") {
            reset(host);
        } else if (id == "TINT_SaveTint") {
            // A box shown: the box dyes (its connection, its vials), the draft tried on the copy here.
            if (host.box_call ? host.box_call(dye_armor_call(draft_colors(host, *me)))
                              : host.conn->dye_armor(draft_colors(host, *me)))
                reset(host);
        } else {
            return false;
        }
        return true;
    }

private:
    static int needed(UiHost& host, const game::Spawn& me) {
        return static_cast<int>(std::ranges::count_if(draft_colors(host, me),
                                                      [](const auto& color) { return color.has_value(); }));
    }

    static void reset(UiHost& host) {
        host.armor_dye_draft->edits = {};
        clear_brush_picker(host);
    }

    std::shared_ptr<std::uint32_t> brush_ = std::make_shared<std::uint32_t>(0xffffff);
};

// CColorPickerWnd. Open @0x659af0: the caller, the colour into the three
// values, sliders (0..255, SetNumTicks(0x100)) and edit boxes ("%d", numbers only, 3 characters), the swatches'
// decal tints back to their XML colours (CRNormal) and CPW_TC15Button's to the colour (sub_006595d0).
// WndNotification @0x6596b0: a slider moved writes its edit box; an edit box changed reads all three (atoi, above
// 255 written back as 255; sub_00658e90); a swatch 0..14 takes its tint; Accept sends the caller notification 0x25
// with 0xffRRGGBB and closes; the close box closes (AboutToHide forgets the caller).
class ColorPickerWindow : public StockWindow {
public:
    ColorPickerWindow() : StockWindow("ColorPickerWnd", false) {}

    bool shown(UiHost& host) override {
        if (host.color_pick && host.color_pick->serial != serial_) {
            serial_ = host.color_pick->serial;
            set_rgb(host.color_pick->rgb);
        }
        return host.color_pick.has_value();
    }
    void set_shown(UiHost& host, bool show) override {
        if (!show) host.color_pick.reset();
    }
    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.color_pick) return;
        if (id == "CPW_DyeWheel") {
            out.shown = host.color_pick->mode == UiHost::ColorPickMode::DyeWheel;
            return;
        }
        if (int n = swatch(id); n >= 0) {
            std::uint32_t c = n == 15 ? rgb() : kSwatches[static_cast<std::size_t>(n)];
            out.tint = std::array<float, 4>{static_cast<float>((c >> 16) & 0xff) / 255.0f,
                                            static_cast<float>((c >> 8) & 0xff) / 255.0f,
                                            static_cast<float>(c & 0xff) / 255.0f, 1.0f};
            return;
        }
        if (int* v = value_of(id, "Slider")) out.slider_value = *v, out.slider_count = 0x100;
        else if (int k = edit_of(id); k >= 0) out.text = edits_[static_cast<std::size_t>(k)];
    }
    bool set_slider(UiHost& host, std::string_view id, int value) override {
        int* v = host.color_pick ? value_of(id, "Slider") : nullptr;
        if (!v) return false;
        *v = std::clamp(value, 0, 255);
        sync_edits(); // UpdateEditWndFromSlider
        return true;
    }
    bool set_text(UiHost& host, std::string_view id, const std::string& text) override {
        int k = host.color_pick ? edit_of(id) : -1;
        if (k < 0) return false;
        // EditMode 3 (digits), MaxChars 3; then sub_00658e90: atoi, clamped to MaxSliderValue (255) and written back.
        std::string digits;
        for (char c : text)
            if (c >= '0' && c <= '9' && digits.size() < 3) digits += c;
        int v = std::atoi(digits.c_str());
        if (v > 255) {
            v = 255;
            digits = "255";
        }
        edits_[static_cast<std::size_t>(k)] = digits;
        values_[static_cast<std::size_t>(k)] = v;
        return true;
    }
    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.color_pick || button != "left") return false;
        if (id == "CPW_Accept_Button") {
            auto done = std::move(host.color_pick->done);
            std::uint32_t argb = 0xff000000u | rgb();
            host.color_pick.reset();
            if (done) done(argb);
            return true;
        }
        int n = swatch(id);
        if (n < 0) return false;
        if (n < 15) set_rgb(kSwatches[static_cast<std::size_t>(n)]);
        return true;
    }

private:
    // The swatches' XML colours (EQUI_ColorPickerWnd.xml, CPW_TC0Button .. CPW_TC14Button).
    static constexpr std::array<std::uint32_t, 15> kSwatches{0xf00000, 0x00f000, 0x0000f0, 0xf0f000, 0xf0f0f0,
                                                             0x7f0000, 0x007f00, 0x00007f, 0x7f7f00, 0x7f7f7f,
                                                             0x00f0f0, 0x007f7f, 0xf07f00, 0x7f4000, 0x000000};
    static int swatch(std::string_view id) {
        if (id.size() < 13 || id.substr(0, 6) != "CPW_TC" || id.substr(id.size() - 6) != "Button") return -1;
        auto num = id.substr(6, id.size() - 12);
        int n = 0;
        for (char c : num) {
            if (c < '0' || c > '9') return -1;
            n = n * 10 + (c - '0');
        }
        return num.empty() || n > 15 ? -1 : n;
    }
    int* value_of(std::string_view id, std::string_view suffix) {
        static constexpr std::array<std::string_view, 3> kNames{"CPW_Red", "CPW_Green", "CPW_Blue"};
        for (std::size_t i = 0; i < 3; ++i)
            if (id.size() == kNames[i].size() + suffix.size() && id.substr(0, kNames[i].size()) == kNames[i] &&
                id.substr(kNames[i].size()) == suffix)
                return &values_[i];
        return nullptr;
    }
    int edit_of(std::string_view id) {
        int* v = value_of(id, "SliderInput");
        return v ? static_cast<int>(v - values_.data()) : -1;
    }
    std::uint32_t rgb() const {
        return static_cast<std::uint32_t>(values_[0] & 0xff) << 16 | static_cast<std::uint32_t>(values_[1] & 0xff) << 8 |
               static_cast<std::uint32_t>(values_[2] & 0xff);
    }
    void set_rgb(std::uint32_t c) {
        values_ = {static_cast<int>((c >> 16) & 0xff), static_cast<int>((c >> 8) & 0xff), static_cast<int>(c & 0xff)};
        sync_edits();
    }
    void sync_edits() {
        for (std::size_t i = 0; i < 3; ++i) edits_[i] = std::to_string(values_[i]);
    }

    int serial_ = 0;
    std::array<int, 3> values_{};
    std::array<std::string, 3> edits_;
};

} // namespace

bool UiHost::armor_dye_shown() { return active_dye_player(*this) != nullptr; }

std::optional<game::Appearance> UiHost::armor_dye_preview() {
    const auto* me = active_dye_player(*this);
    if (!me) return std::nullopt;
    game::Appearance appearance = me->appearance;
    const auto colors = draft_colors(*this, *me);
    for (std::size_t slot = 0; slot < colors.size(); ++slot)
        if (colors[slot]) appearance.tint[slot] = 0xff000000u | *colors[slot];
    return appearance;
}

void add_tint_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    out.push_back(std::make_unique<BodyTintWindow>());
    out.push_back(std::make_unique<ColorPickerWindow>());
}

} // namespace hailstone::app
