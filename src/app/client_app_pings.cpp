// Hailstone group and raid pings. Adapted from Beacon 0.2.3, Copyright (c) 2026 Fryguy, MIT.
// See THIRD_PARTY.md. The game owns the selection, camera and chat. A ping never changes the target.
#include "app/client_app_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <glm/gtc/type_ptr.hpp>

#include "app/lua_ui.h"
#include "app/ping_art.h"
#include "core/ui_revision.h"

namespace hailstone::app::client_internal {
namespace {
using game::pings::Kind;
using game::pings::Scope;
using game::pings::Ping;
using game::pings::Time;
using Option = game::ClientOption;

Time now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

std::optional<Scope> audience(const net::GameConnection& c) {
    return game::pings::audience(c.client_options().get(Option::PingAudience), c.group().active, c.raid().active);
}

const game::Spawn* actor(const game::WorldState& world, std::uint32_t id) {
    const auto it = world.spawns.find(id);
    return it != world.spawns.end() && game::pings::eligible(it->second) ? &it->second : nullptr;
}

void repaint() { core::ui_revision::request_refresh_by(Clock::now()); }

void banner(ImDrawList* draw, ImVec2 center, const std::string& text, ImU32 color) {
    const auto size = ImGui::CalcTextSize(text.c_str());
    const float x = center.x - size.x * .5f, y = center.y - size.y * .5f;
    draw->AddRectFilled({x - 10, y - 5}, {x + size.x + 10, y + size.y + 5}, IM_COL32(10, 18, 28, 226), 5);
    draw->AddText({x, y}, color, text.c_str());
}
} // namespace

void ClientApp::update_pings() {
    auto& p = pings_;
    const bool enabled = conn_ && conn_->client_option(Option::PingEnabled) &&
                         (!automation_ || !automation_->legacy_beacon_active());
    const auto* me = enabled && audience(*conn_) && screen_ == Screen::InGame && player_ready_ && !zone_settling() &&
                     !showing_box() && conn_->in_zone_before_exit()
                   ? conn_->world().player() : nullptr;
    if (p.player && (!me || p.epoch != world_epoch_ || p.player != me->id)) {
        if (conn_ && !me) conn_->set_ping_sharing(false);
        p.suspend();
        repaint();
    }
    if (!me) return;
    const auto& group = conn_->group();
    const auto& raid = conn_->raid();
    if (!p.player || p.grouped != group.active || p.raided != raid.active) {
        if (!p.player) conn_->set_ping_sharing(true);
        p.player = me->id;
        p.epoch = world_epoch_;
        p.set_roster(group.active, raid.active);
        repaint();
    }
    const auto now = now_ms();
    if (p.active() && (!ui_.visible() || !window_.focused() || conn_->interface_locked() ||
                       conn_->player_down() || (p.gesture && ui_.wants_keyboard()) ||
                       (ui_api_ && ui_api_->shown("OptionsWindow")))) {
        p.cancel();
        repaint();
    }
    // A new ignore applies to displayed camps and banners too, even if there is no traffic.
    p.state.retireIgnored(conn_->social());
    if (p.feed_until > now && conn_->is_ignored(p.sender)) p.feed_until = 0;
    const auto& world = conn_->world();
    while (auto message = conn_->poll_ping()) {
        auto ping = game::pings::decode(message->sender, message->payload, conn_->zone_id(), conn_->zone_instance(),
                                        world, group, raid, conn_->social());
        if (ping && p.state.allowRemote(ping->sender, now)) show_ping(*ping);
    }
    for (auto& mark : p.state.marks) {
        if (!mark.until) continue;
        if (!mark.present(now)) {
            mark = {};
            continue;
        }
        if (!mark.ping.actor) continue;
        const auto found = world.spawns.find(mark.ping.actor);
        // Allow a delayed NPC spawn to resolve once, never a replacement after despawn.
        if (found == world.spawns.end() && !mark.incarnation && mark.ping.npcTag) {
            mark.lastKnown = true;
            continue;
        }
        if (found == world.spawns.end() || !game::pings::matches(mark.ping, found->second) ||
            (mark.incarnation && mark.incarnation != found->second.incarnation)) {
            if (mark.ping.actor == p.feed_actor) p.feed_until = 0;
            mark = {};
            continue;
        }
        const auto& spawn = found->second;
        mark.incarnation = spawn.incarnation;
        mark.lastKnown = false;
        mark.ping.point = spawn.display_valid ? spawn.display_position : spawn.position;
    }
}

void ClientApp::show_ping(const Ping& ping) {
    auto& p = pings_;
    const auto now = now_ms();
    const auto* s = ping.actor ? actor(conn_->world(), ping.actor) : nullptr;
    if (!p.state.apply(ping, s ? s->incarnation : 0, now)) return;
    if (ping.kind == Kind::Camp) {
        // Beacon peers can send the actor's origin instead of the terrain under its feet.
        auto& point = p.state.camp(ping.scope).ping.point;
        float floor{};
        if (world_geometry_floor(point.x, point.y, point.z + 2.f, floor) == HAILSTONE_WORLD_RESOLVED &&
            std::abs(floor - point.z) <= 14.f) point.z = floor;
    }
    p.sender = ping.sender;
    p.color = ping.kind;
    p.feed_actor = ping.actor;
    p.feed_scope = ping.scope;
    p.feed = ping.sender + "  /  " + game::pings::label(ping.kind);
    if (s && s->id != p.player && s->name != ping.sender) p.feed += " on " + game::pings::displayName(*s);
    p.feed += "  ·  ";
    p.feed += game::pings::channel(ping.scope);
    p.feed_until = now + game::pings::lifetime;
    if (ping.kind != Kind::Clear && !conn_->client_option(Option::PingMute) && p.state.chime(now))
        beep_command("Achievement.wav");
    repaint();
}

PingTarget ClientApp::ping_actor(std::uint32_t id) const {
    if (const auto* s = actor(conn_->world(), id)) return {id, s->incarnation, {}};
    return {};
}

PingTarget ClientApp::ping_at_cursor(bool ground_only, bool fallback) {
    const auto& in = window_.input();
    if (plate_input_blocked() || !pick_camera_valid_ || pick_camera_epoch_ != world_epoch_ ||
        !view_area_.contains(in.mouse_x, in.mouse_y)) return {};
    if (!ground_only) {
        if (auto plate = nameplate_at({in.mouse_x, in.mouse_y}, true))
            if (auto hit = ping_actor(*plate)) return hit;
        const auto picked = pick_at(in.mouse_x, in.mouse_y, game::kClickRequired, game::kClickSkip, nullptr);
        if (picked.kind == PickTarget::Kind::Spawn)
            if (auto hit = ping_actor(picked.id)) return hit;
    }
    if (auto floor = world_placement_point_at(in.mouse_x, in.mouse_y))
        return {0, 0, glm::vec3((*floor)[0], (*floor)[1], (*floor)[2])};
    return fallback ? ping_actor(conn_->world().target_id) : PingTarget{};
}

void ClientApp::send_ping(Kind kind, PingTarget target) {
    auto& p = pings_;
    p.cancel();
    repaint();
    if (!p.player || !conn_ || p.epoch != world_epoch_ || !conn_->client_option(Option::PingEnabled)) return;
    const auto now = now_ms();
    const auto selected = audience(*conn_);
    if (!selected) return;
    const Scope scope = *selected;
    const auto* s = target.id ? actor(conn_->world(), target.id) : nullptr;
    if (target.id && (!s || s->incarnation != target.incarnation))
        return p.message("Player or NPC no longer available", now);
    if (!target && kind != Kind::Clear) return p.message("Point at a player, NPC or visible ground", now);
    if (kind == Kind::Clear) {
        const auto& camp = p.state.camp(scope);
        if (!camp.present(now) || camp.ping.sender != conn_->character_name())
            return p.message("No camp of yours in this channel", now);
    }
    const auto point = s ? s->position : target.ground.value_or(glm::vec3(0.0f));
    if (kind == Kind::Camp) s = nullptr; // A camp stays where the actor was at dispatch.
    const Ping ping{kind, scope, conn_->zone_id(), conn_->zone_instance(), s ? s->id : 0u, point,
                    conn_->character_name(), s ? game::pings::npcTag(*s) : 0u};
    const auto payload = game::pings::encode(ping, p.player);
    if (payload.empty()) return p.message("Cannot ping here", now);
    if (!p.state.local.take(now))
        return p.message(std::format("Ping limit  ·  Wait {} s", (p.state.local.refill.front() - now + 999) / 1000), now);
    const auto error = conn_->send_ping(payload);
    conn_->say((scope == Scope::Raid ? "/rsay " : "/gsay ") + game::pings::callout(ping, s, p.player));
    if (!error.empty())
        return p.message(std::format("{}  ·  Chat only (relay {})", game::pings::channel(scope), error), now);
    show_ping(ping);
}

void ClientApp::choose_ping(Kind kind, PingAim aim) {
    auto& p = pings_;
    const auto target = p.selection(ping_actor(conn_->world().target_id));
    aim = PingControl::resolve(aim, kind, static_cast<bool>(target));
    if (aim == PingAim::Self) return send_ping(kind, ping_actor(p.player));
    if (aim == PingAim::Target) {
        if (kind == Kind::Mana && target.id) {
            const auto* s = actor(conn_->world(), target.id);
            if (s && s->is_npc) return send_ping(kind, ping_actor(p.player));
        }
        return send_ping(kind, target);
    }
    p.cancel();
    p.aim = aim;
    p.placing = kind;
    repaint();
}

void ClientApp::ping_key(const game::KeyMap::Event& e) {
    auto& p = pings_;
    if (!p.player || !conn_ || !ui_.visible() || ui_.wants_keyboard() || !window_.focused() ||
        conn_->interface_locked() || (ui_api_ && ui_api_->shown("OptionsWindow"))) {
        p.cancel();
        return;
    }
    const auto& in = window_.input();
    const glm::vec2 cursor{in.mouse_x, in.mouse_y};
    if (!e.down) {
        if (e.command != game::kPingKeyFirst || !p.gesture) return;
        p.gesture->update(cursor);
        const auto kind = p.gesture->release(now_ms(), e.cancelled);
        if (!kind) return p.cancel();
        return send_ping(*kind, *kind == Kind::Mana ? ping_actor(p.player) : p.target);
    }
    if (e.command != game::kPingKeyFirst) {
        const auto kind = static_cast<Kind>(e.command - game::kPingKeyFirst - 1);
        if (p.wheel) return choose_ping(kind, p.aim);
        if (plate_input_blocked()) return;
        return send_ping(kind, kind == Kind::Mana ? ping_actor(p.player) :
                         p.gesture ? p.target : ping_at_cursor(false, true));
    }
    if (p.active()) return p.cancel();
    if (plate_input_blocked() || (automation_ && automation_->world_placement_aiming())) return;
    p.target = ping_at_cursor(false, true);
    p.gesture = PingGesture{cursor, now_ms()};
    p.left = cursor.x > view_area_.x + view_area_.w * .5f;
    repaint();
}

bool ClientApp::ping_mouse(bool left_pressed, bool right_pressed) {
    auto& p = pings_;
    const auto& in = window_.input();
    if ((in.was_pressed(platform::Key::Escape) && !camp_prompt_.open()) || right_pressed || (p.gesture && left_pressed)) {
        p.cancel();
        repaint();
        return true;
    }
    if (p.gesture) {
        p.gesture->update({in.mouse_x, in.mouse_y});
        return false;
    }
    if (!p.placing) {
        if (left_pressed && !ui_.wants_mouse()) {
            p.cancel();
            repaint();
            return true;
        }
        return false;
    }
    p.preview.reset();
    if (!ui_.wants_mouse()) {
        if (left_pressed) {
            auto target = ping_at_cursor(p.aim == PingAim::Ground, false);
            if (target) send_ping(*p.placing, target);
        } else if (auto hit = world_placement_point_at(in.mouse_x, in.mouse_y)) {
            p.preview = glm::vec3((*hit)[0], (*hit)[1], (*hit)[2]);
        }
    }
    return true;
}

void ClientApp::ping_command(std::string_view args) {
    if (!conn_ || screen_ != Screen::InGame) return;
    const auto next = [&]() -> std::string_view {
        const auto start = args.find_first_not_of(" \t");
        if (start == args.npos) return {};
        args.remove_prefix(start);
        const auto word = args.substr(0, args.find_first_of(" \t"));
        args.remove_prefix(word.size());
        return word;
    };
    const auto action = next();
    const auto where = next();
    auto& p = pings_;
    if (!next().empty() || (!where.empty() && (action == "clear" || action == "cancel" ||
        action == "settings" || action == "auto" || action == "group" || action == "raid"))) {
        conn_->show_chat("Usage: /ping <kind> [cursor|target|ground|self] or /ping auto | group | raid | settings | clear | cancel", 15);
        return;
    }
    if (action == "settings" && ui_api_) {
        p.cancel();
        ui_api_->show("OptionsWindow", true);
        ui_api_->set_tab_page("OptionsWindow", "OPTW_OptionsSubwindows", 100);
        return;
    }
    if (action == "cancel") {
        p.cancel();
        repaint();
        return;
    }
    if (!conn_->client_option(Option::PingEnabled)) {
        conn_->show_chat("Enable pings in Options > Pings.", 15);
        return;
    }
    if (automation_ && automation_->legacy_beacon_active()) {
        conn_->show_chat("This server supplies Beacon. Use its ping controls.", 15);
        return;
    }
    if (conn_->interface_locked()) return;
    if (action == "auto" || action == "group" || action == "raid") {
        set_option_value("ping_audience", action == "raid" ? 2 : action == "group" ? 1 : 0);
        return;
    }
    if (!audience(*conn_)) {
        conn_->show_chat("Join a group or raid to ping.", 15);
        return;
    }
    if (!p.player || p.epoch != world_epoch_) return;
    if (action == "clear") return send_ping(Kind::Clear, {});
    auto aim = PingAim::Auto;
    if (where == "cursor") aim = PingAim::Cursor;
    else if (where == "self") aim = PingAim::Self;
    else if (where == "ground") aim = PingAim::Ground;
    else if (where == "target") aim = PingAim::Target;
    else if (!where.empty()) {
        conn_->show_chat("Usage: /ping <kind> [cursor|target|ground|self]", 15);
        return;
    }
    if (action.empty() || action == "wheel") {
        p.cancel();
        p.target = ping_actor(conn_->world().target_id);
        p.aim = aim;
        p.wheel = true;
        p.left = window_.input().mouse_x > view_area_.x + view_area_.w * .5f;
        repaint();
        return;
    }
    constexpr std::array commands{"alert", "assist", "move", "mana", "regroup", "camp"};
    for (std::size_t i = 0; i < commands.size(); ++i) {
        if (action == commands[i] || (i == 0 && action == "danger")) return choose_ping(static_cast<Kind>(i), aim);
    }
    conn_->show_chat("/ping [wheel|alert|assist|move|mana|regroup|camp] [cursor|target|ground|self]", 15);
    conn_->show_chat("/ping auto | group | raid | settings | clear | cancel", 15);
}

void ClientApp::draw_ping_controls() {
    auto& p = pings_;
    const auto now = now_ms();
    const auto size = ImGui::GetIO().DisplaySize;
    if (!conn_ || size.x < 240 || size.y < 180 || !conn_->client_option(Option::PingEnabled)) return;
    const auto scope = audience(*conn_);
    if (!scope) return;
    constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (p.show_bar(conn_->client_option(Option::PingHideBar))) {
        ImGui::SetNextWindowPos({size.x - 194, size.y * .78f}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize({182, 36});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        if (ImGui::Begin("###native-ping-controls", nullptr, flags & ~(ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings))) {
            const auto grip = ImGui::GetCursorScreenPos();
            auto* bar = ImGui::GetWindowDrawList();
            bar->AddRectFilled(grip, {grip.x + 16, grip.y + 34}, IM_COL32(10,18,28,226), 4);
            for (float x : {6.f, 10.f})
                for (float y : {11.f, 17.f, 23.f})
                    bar->AddCircleFilled({grip.x + x, grip.y + y}, 1.f, IM_COL32(245,214,154,255));
            // Leave the grip as window background so ImGui moves and saves it just like other HUD windows.
            ImGui::Dummy({16, 34});
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drag to move ping controls");
            const bool can_switch = p.grouped && p.raided;
            const int charges = p.state.local.available(now);
            for (int i = 0; i < 3; ++i) {
                ImGui::SameLine(0, 3);
                const float w = i == 0 ? 57.f : i == 1 ? 64.f : 32.f;
                const auto pos = ImGui::GetCursorScreenPos();
                const char* label = i == 0 ? (p.active() ? "Cancel" : "Ping") :
                                    i == 1 ? game::pings::channel(*scope) : "...";
                ImGui::PushID(i);
                const bool click = ImGui::InvisibleButton("##ping", {w, 34});
                const bool hovered = ImGui::IsItemHovered();
                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 end{pos.x + w, pos.y + 34};
                draw->AddRectFilled(pos, end, hovered ? IM_COL32(58,62,65,245) : IM_COL32(10,18,28,226), 4);
                draw->AddRect(pos, end, IM_COL32(168,139,88,225), 4);
                const auto text = ImGui::CalcTextSize(label);
                draw->AddText({pos.x + (w - text.x) * .5f, pos.y + (i ? 17.f : 14.f) - text.y * .5f},
                              IM_COL32(251,242,218,255), label);
                if (!i) {
                    for (int n = 0; n < 3; ++n)
                        draw->AddCircleFilled({pos.x + 18.5f + static_cast<float>(n) * 10, pos.y + 27}, 2.8f,
                                              n < charges ? IM_COL32(245,214,154,255) : IM_COL32(85,91,99,255), 4);
                    if (hovered)
                        ImGui::SetTooltip("%d of 3 ready  ·  %s", charges,
                            conn_->ping_status() == "ready" ? "Zone relay" : "Chat only");
                } else if (hovered && i == 1) {
                    ImGui::SetTooltip("%s", can_switch ? "Switch between group and raid" : "Current ping audience");
                } else if (hovered) {
                    ImGui::SetTooltip("Ping settings");
                }
                if (click) {
                    if (i == 0) ping_command(p.active() ? "cancel" : "wheel cursor");
                    else if (i == 1 && can_switch) ping_command(*scope == Scope::Raid ? "group" : "raid");
                    else if (i == 2) ping_command("settings");
                }
                ImGui::PopID();
            }
            for (const auto ready : p.state.local.refill)
                if (ready > now) core::ui_revision::request_refresh_by(Clock::now() + std::chrono::milliseconds(ready - now));
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
    if (!p.wheel && !p.gesture) return;
    repaint();
    if (p.gesture && !p.gesture->visible(now)) return;
    const float radius = std::min({static_cast<float>(conn_->client_options().get(Option::PingRadius)),
                                   size.x * .11f, size.y * .19f});
    const ImVec2 center{size.x * (p.left ? .38f : .62f), size.y * .536f};
    if (p.gesture) {
        const auto direction = p.gesture->direction;
        ping_art::wheel(ImGui::GetForegroundDrawList(), center, radius, direction,
                        direction < 0 ? "Release to cancel" : game::pings::label(static_cast<Kind>(direction)));
        return;
    }
    ImGui::SetNextWindowPos({center.x - radius - 3, center.y - radius - 3});
    ImGui::SetNextWindowSize({radius * 2 + 6, radius * 2 + 6});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    if (ImGui::Begin("###native-ping-wheel", nullptr, flags)) {
        ImGui::InvisibleButton("##select", {radius * 2 + 6, radius * 2 + 6});
        const auto mouse = ImGui::GetIO().MousePos;
        const float dx = mouse.x - center.x, dy = mouse.y - center.y;
        const bool inside = std::hypot(dx, dy) <= radius;
        const auto direction = inside ? game::pings::sector(dx, dy, radius * .29f) : -1;
        const char* hint = p.aim == PingAim::Auto ? "Auto" : p.aim == PingAim::Ground ? "Ground" : p.aim == PingAim::Target ? "Target" :
                           p.aim == PingAim::Self ? "Self" : "Cursor";
        ping_art::wheel(ImGui::GetForegroundDrawList(), center, radius, direction,
                        direction < 0 ? hint : game::pings::label(static_cast<Kind>(direction)));
        if (inside && ImGui::IsItemClicked()) {
            if (direction >= 0) choose_ping(static_cast<Kind>(direction), p.aim);
            else if (p.aim == PingAim::Self) p.aim = PingAim::Cursor;
            else if (p.aim == PingAim::Cursor && p.target) p.aim = PingAim::Target;
            else if (p.aim == PingAim::Ground) p.aim = PingAim::Self;
            else p.aim = PingAim::Ground;
        }
        if (inside && direction < 0 && ImGui::IsItemHovered())
            ImGui::SetTooltip("Click to change how the ping is aimed");
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void ClientApp::draw_ping_markers(const glm::mat4& view_proj) {
    const auto& p = pings_;
    const auto now = now_ms();
    const float viewport[]{view_area_.x, view_area_.y, view_area_.w, view_area_.h};
    auto* draw = ui_.world_draw_list();
    for (const auto& mark : p.state.marks) {
        if (!mark.present(now)) continue;
        auto point = mark.ping.point;
        float margin = 0;
        if (mark.ping.actor && !mark.lastKnown) {
            const auto* s = actor(conn_->world(), mark.ping.actor);
            if (!s || s->incarnation != mark.incarnation) continue;
            point = actor_nameplate_head(*s, point);
            margin = ImGui::GetFontSize() * 2 + 8;
        } else {
            point.z += 1;
        }
        if (auto tip = game::pings::project(glm::value_ptr(view_proj), viewport, point)) {
            const float y = tip->y - margin;
            if (y > view_area_.y + 85 && tip->x > view_area_.x + 50 && tip->x < view_area_.x + view_area_.w - 50)
                ping_art::marker(draw, {tip->x, y}, mark.ping.kind, 1.f, mark.lastKnown);
        }
    }
    const float center = view_area_.x + view_area_.w * .5f;
    if (now < p.feed_until)
        banner(draw, {center, view_area_.y + view_area_.h * .16f}, p.feed, ping_art::tone(p.color));
    if (p.placing)
        banner(draw, {center, view_area_.y + view_area_.h * .70f},
               std::format("{}  ·  Click {}  /  Esc to cancel", game::pings::label(*p.placing),
                           p.aim == PingAim::Cursor ? "a player, NPC or ground" : "the ground"), IM_COL32_WHITE);
    if (now < p.notice_until)
        banner(draw, {center, view_area_.y + view_area_.h * .64f}, p.notice, IM_COL32_WHITE);
}

void ClientApp::add_ping_rings(render::TargetRingBatch& batch) const {
    // Use spare ring slots after the player's target, raid assists and movement indicators.
    const auto add = [&](glm::vec3 point, Kind kind) {
        render::TargetRing ring;
        ring.feet = point;
        ring.radius = kind == Kind::Camp ? 4.f : 2.6f;
        const auto color = ImGui::ColorConvertU32ToFloat4(ping_art::tone(kind));
        ring.color = {color.x, color.y, color.z, .85f};
        batch.add(ring);
    };
    if (pings_.preview && pings_.placing) add(*pings_.preview, *pings_.placing);
    const auto now = now_ms();
    for (const auto& mark : pings_.state.marks) {
        if (!mark.present(now) || mark.lastKnown) continue;
        auto point = mark.ping.point;
        if (mark.ping.actor) {
            const auto* s = actor(conn_->world(), mark.ping.actor);
            if (!s || s->incarnation != mark.incarnation) continue;
            point.z -= s->heights.avatar_height - s->debug_model_rise;
        }
        add(point, mark.ping.kind);
    }
}

} // namespace hailstone::app::client_internal
