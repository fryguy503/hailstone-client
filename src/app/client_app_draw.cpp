// ClientApp: Text overlay, nameplates and the Lua UI host glue.

#include "app/nameplate_module.h"
#include "app/client_app_internal.h"
#include "app/camera_obstruction.h"
#include "app/group_indicators.h"
#include "ui/scene_services.h"
#include "app/nameplate_layer.h"
#include "app/nameplate_canvas_context.h"
#include "app/nameplate_manager_observation.h"
#include "app/ui_input.h"
#include "core/ascii_case.h"
#include "core/ini_file.h"
#include "core/ui_revision.h"
#include "ui/lua/lua_host.h"
#include "ui/texture_ids.h"

#include "game/appearance.h"
#include "game/item_preview.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>

#include "mq/lua_mq.h"
#include "plugin/ui_bridge.h"

namespace hailstone::app::client_internal {

void ClientApp::draw_group_indicators(const glm::mat4& view_proj) {
    if (!group_indicator_options_.enabled || !conn_) return;
    const auto indicators = group_indicators(ui_host_, view_proj, feet_, hidden_spawn(), market_hidden_,
                                             group_indicator_options_, group_indicator_snapshot_);
    if (indicators.count)
        paint_group_indicators(*ui_.world_draw_list(), indicators, group_indicator_options_,
                               {view_area_.x, view_area_.y, view_area_.w, view_area_.h}, ui_.scale());
}

void ClientApp::draw_text_overlay() {
    // CTextOverlay::Draw @0x41f610 (game/text_overlay.h): the line wrapped in {x0 + W/4, y0 + 0.33 H, x0 + 3W/4, y1},
    // centred (DrawWrappedText flags 0x10), in font 6 (the static at 0xab3448 passed to the text object's draw,
    // vtable +0xc): EQGraphicsDX9's font table @0x100b2100 makes it Arial with a cell height of 24, the same as
    // the UI's font 6 (ui::ui_font).
    if (!conn_) return;
    auto frame = conn_->text_overlay().frame(static_cast<std::uint32_t>(net::GameConnection::now_ms()));
    if (!frame) return;
    ImDrawList* dl = ui_.foreground_draw_list();
    ImVec2 display = ImGui::GetIO().DisplaySize;
    float left = static_cast<float>(static_cast<int>(display.x * 0.25f));
    float top = static_cast<float>(static_cast<int>(display.y * 0.33f));
    float width = static_cast<float>(static_cast<int>(display.x * 0.5f));
    ImFont* font = ui::ui_font(6);
    if (!font) font = ImGui::GetFont();
    float size = font->LegacySize;
    std::uint32_t c = frame->argb;
    ImU32 colour = IM_COL32((c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff, (c >> 24) & 0xff);
    // Wrapped into lines, each centred in the rectangle.
    const std::string& text = frame->text;
    const char* p = text.c_str();
    const char* end = p + text.size();
    float y = top;
    while (p < end) {
        const char* line_end = font->CalcWordWrapPosition(size, p, end, width);
        if (line_end == p) ++line_end;
        ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, p, line_end);
        dl->AddText(font, size, ImVec2(left + (width - ts.x) * 0.5f, y), colour, p, line_end);
        y += size;
        p = line_end;
        while (p < end && *p == ' ') ++p;
    }
}

void ClientApp::draw_resume_banner() {
    // Hailstorm's client-resume.md 12 (change CR3; an extension past RoF2, never shown with a stock EQEmu server, which
    // arms no resume): a small banner over the HUD while the zone link resumes, not a loading screen. The zone stays
    // drawn and the player keeps moving.
    if (!conn_ || !conn_->resume_banner()) return;
    ImDrawList* dl = ui_.foreground_draw_list();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImFont* font = ui::ui_font(6);
    if (!font) font = ImGui::GetFont();
    const float size = font->LegacySize;
    const char* text = net::kResumeBannerText;
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const float pad = std::round(size * 0.4f);
    const float x = std::round((display.x - ts.x) * 0.5f);
    const float y = std::round(display.y * 0.12f);
    dl->AddRectFilled(ImVec2(x - pad, y - pad * 0.5f), ImVec2(x + ts.x + pad, y + ts.y + pad * 0.5f), IM_COL32(0, 0, 0, 170),
                      pad * 0.5f);
    dl->AddText(font, size, ImVec2(x, y), IM_COL32(255, 230, 140, 255), text);
}

std::int32_t ClientApp::viewer_see_invisible_rank() const {
    if (!conn_) return 0;
    for (const auto& kv : conn_->world().spawns)
        if (kv.second.invis_rank > 0) return conn_->see_invisible_rank();
    return 0;
}

void ClientApp::update_market_hidden(bool in_game) {
    market_hidden_.clear();
    if (!in_game || !conn_) return;
    const auto see_invisible = viewer_see_invisible_rank();
    for (const auto& [id, s] : conn_->world().spawns)
        if (conn_->spawn_invisible(s, see_invisible)) market_hidden_.insert(id);
}

render::CameraFadeView ClientApp::update_camera_fade(bool in_game, float dt) {
    const auto* actors = drawn_actors();
    if (!in_game || !conn_ || !actors || iso() || ui_host_.customization_zoom >= 0 ||
        !camera_fade_settings_.enabled) {
        camera_fade_state_.clear();
        return {};
    }
    const auto& duel = conn_->duel_state();
    CameraSight sight{camera_.position, camera_focus_eye_, camera_.forward(),
                      camera_type_ == game::kCameraFirstPerson, &conn_->group(), &conn_->raid(),
                      duel.active ? duel.challenged : 0u, conn_->pvp_rules() != 0};
    return camera_obstruction(camera_fade_state_, camera_fade_settings_, conn_->world(), *actors, sight, dt);
}

void ClientApp::update_head_look(bool in_game, float dt) {
    if (!in_game || !conn_ || !head_tracking_ || !npc_looks_) return head_look_near_.clear();
    const core::frame_sections::Timed timed("head look near NPCs");
    head_look_near_.update(conn_->world(), dt, [this](std::uint32_t id) { return head_look_invisible(id); });
}

bool ClientApp::head_look_invisible(std::uint32_t id) const {
    const auto& spawns = conn_->world().spawns;
    const auto it = spawns.find(id);
    return it != spawns.end() && conn_->name_invisibility(it->second).normal;
}

render::HeadLookTargets ClientApp::head_look_targets(bool in_game) const {
    render::HeadLookTargets t;
    if (!in_game || !conn_ || !head_tracking_) return t;
    t.enabled = true;
    // A new target's own target comes a round trip later; till then the last one's would turn its head the wrong way,
    // so it counts only once it came for this target (not known meanwhile: a target in combat looks ahead).
    t.target_of_target = conn_->target_of_target_known() ? conn_->target_of_target() : 0;
    t.pet = conn_->pets().focused;
    t.pet_target = conn_->pets().pet_target;
    if (npc_looks_) t.near_npcs = head_look_near_.npcs();
    // The zone, its objects and doors, as the name plates' sight line (ClientApp::visible_head).
    t.in_sight = [this](const glm::vec3& from, const glm::vec3& to) {
        const core::frame_sections::Timed timed("head look line of sight");
        return world_line_of_sight(from, to);
    };
    // Invisibility and Hide as the name plates mark them: the spawn's HideMode, the player's own effects.
    t.invisible = [this](std::uint32_t id) { return head_look_invisible(id); };
    return t;
}

glm::vec3 ClientApp::actor_nameplate_head(const game::Spawn& spawn, glm::vec3 base) const {
    // Rider poses must be read after the actor draw. The eye height also covers a meshless skeleton.
    std::optional<float> body_top;
    std::optional<glm::vec3> seat;
    if (const DrawnActors* actors = drawn_actors()) {
        if (auto model = actors->ready_model(spawn); model && model->bounds_max.z > model->bounds_min.z)
            body_top = model->standing_top() * spawn.heights.model_scale +
                       render::actor_model_z_offset(*model, spawn.heights.model_scale, conn_->world().height_tables.get());
        if (glm::vec3 seated; actors->rider_top(spawn.id, seated)) seat = seated;
    }
    // A /debug_model spawn's drawn model is raised (Spawn::debug_model_rise), and its name with it.
    base.z += spawn.debug_model_rise;
    return nameplate_head(base, body_top, spawn.heights.view_height - spawn.heights.avatar_height, seat);
}

void ClientApp::draw_nameplates(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& scene_view_proj,
                                render::Extent extent, float far_plane, float dt, double seconds) {
    plate_hits_.clear();
    sight_budget_.begin(); // the frame's rays for the plates and then the bubbles (app/overlay_sight.h)
    if (!conn_) return;
    ImDrawList* dl = ui_.world_draw_list();
    // The 3D view's pixels to its place in the window (/viewport).
    float sx = view_area_.w / static_cast<float>(extent.width), sy = view_area_.h / static_cast<float>(extent.height);
    dl->PushClipRect(ImVec2(view_area_.x, view_area_.y), ImVec2(view_area_.x + view_area_.w, view_area_.y + view_area_.h));
    if (pings_.player) draw_ping_markers(view_proj);
    const auto& world = conn_->world();
    const auto sight_time = static_cast<std::uint64_t>(net::GameConnection::now_ms());
    // The leadership marks (game::name_sprite_with_marks).
    game::NameSpriteMarks marks;
    {
        const auto& l = conn_->leadership();
        marks.leadership = conn_->has_gates_of_discord();
        marks.npc_health = conn_->leadership_ability_active(1, 1) || conn_->leadership_ability_active(0x11, 1);
        marks.target_id = world.target_id;
        marks.assist_targets = l.assist_targets;
        marks.group_marks = l.group_marks;
        marks.raid_marks = l.raid_marks;
    }
    const game::NameSpriteSwitches switches{pc_names_, npc_names_, own_name_};
    const std::uint32_t hidden = hidden_spawn();
    // Hailstone (docs/graphics.md "Name plates"), a deliberate difference: each plate's text is hidden wherever the
    // scene is nearer, pixel by pixel (app/nameplate_layer.h); without the pipeline (a missing shader) it is drawn
    // plain.
    if (!plate_layer_) {
        if (auto* module = display_.portable())
            plate_layer_ = module->depth_tests_plates() ? make_module_nameplates() : std::make_unique<NameplateLayer>();
        else {
            auto& ctx = render::SceneBindings::context(display_);
            plate_layer_ = ctx.services().ui().nameplates(ctx, shader_dir_);
        }
    }
    plate_layer_->begin(frame, dl, glm::vec4(view_area_.x, view_area_.y, view_area_.w, view_area_.h), camera_.near_plane,
                        far_plane, seconds);
    auto* canvas_registry = automation_ ? &automation_->nameplates() : nullptr;
    const auto enabled = [this] { return conn_ && ui_host_.nameplate_settings.enabled(); };
    if (canvas_registry && enabled() &&
        (native_nameplate_registry_.lock() != canvas_registry->lifetime().lock() ||
         !canvas_registry->owner_valid(native_nameplate_owner_))) {
        native_nameplate_registry_ = canvas_registry->lifetime();
        native_nameplate_owner_ = canvas_registry->add("client:nameplates", [this, canvas_registry](const auto& candidates) {
            const auto& settings = ui_host_.nameplate_settings.settings();
            return native_nameplates_.draw_frame(*canvas_registry, candidates, settings, conn_->in_combat(), ui::ui_font_revision(),
                [&](const auto& plate) { return nameplates::observe(*conn_, target_plate_through_walls_, settings, plate); },
                plate_style_.full_names);
        }, enabled, true);
    }
    const bool canvas_active = canvas_registry && !canvas_registry->empty() && plate_layer_->supports_canvas();
    NameplateCanvasPaintStyle canvas_style;
    if (canvas_active) {
        canvas_style.font = ui::plate_font();
        canvas_style.font_at = [](int index) { return ui::ui_font(index); };
        canvas_style.image_live = [](std::uintptr_t texture) {
            return ui::texture_id_live(reinterpret_cast<void*>(texture));
        };
    }
    // Hailstone (game/nameplate_style.h): the name plates' own font, size, edge and tag size.
    {
        NameplateDrawStyle style;
        style.font = ui::plate_font();
        style.size = ui::plate_font_size();
        style.faux_bold = ui::plate_font_faux_bold();
        style.edge = plate_style_.edge;
        style.tag_scale = static_cast<float>(plate_style_.tag_scale) / 100.0f;
        style.canvas = canvas_style;
        plate_layer_->set_style(style);
    }
    plate_count_ = 0;
    // "Offline ", "Trader ", "Buyer ": looked up once a frame, not once a player (the Bazaar's hundreds of traders).
    const game::NameSpriteMarketTexts market_texts = game::name_sprite_market_texts(conn_->strings());
    const bool pet_owner_names = conn_->client_option(game::ClientOption::PetOwnerNames);
    // The QoL tab's NPC tag, as the server's [qol] allows it (option_value: app/qol_policy.h).
    const bool npc_level = option_value("qol_npc_level").value_or(0) != 0;
    const bool npc_class = option_value("qol_npc_class").value_or(0) != 0;
    for (const auto& [id, s] : world.spawns) {
        if (market_hidden_.contains(id)) continue; // the same viewer awareness as actors and picking
        // ToggleNpcNameSprites / ToggleCharacterNameSprites; the player's own name too, as the original draws it (not
        // in first person, where its model is hidden).
        const bool me = id == world.player_id;
        if (!game::name_sprite_switched_on(s, me, me && hidden == id, switches)) continue;
        // PlayerClient::SetNameSpriteState draws nothing without bDisplayNameSprite (the spawn's showname bit); body
        // type 11 has no name either (EQEmu's BodyType::NoTarget, "no name, can't target": the server's teleport
        // triggers, #TPTrigger*, are sent with showname set).
        if (!s.show_name || s.has_property(11)) continue;
        glm::vec3 base = s.display_valid ? s.display_position : s.position;
        const bool target = id == world.target_id;
        // Reject distant names on the ground plane before looking up their models (most of a busy zone).
        if (!nameplate_in_range(glm::distance(glm::vec2(base), glm::vec2(camera_.position)), target)) continue;
        const glm::vec3 head = actor_nameplate_head(s, base);
        const float head_distance = glm::distance(head, camera_.position);
        if (!nameplate_in_range(head_distance, target)) continue;
        glm::vec4 clip = view_proj * glm::vec4(head, 1.0f);
        if (!std::isfinite(clip.w) || clip.w <= 0.1f) continue;
        glm::vec2 ndc(clip.x / clip.w, clip.y / clip.w);
        if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y) || std::abs(ndc.x) > 1.0f || std::abs(ndc.y) > 1.0f) continue;
        // Plates the layer cannot test against the scene's depth (a module without rhi::kDepthTestsPlates) are hidden
        // by their line of sight instead.
        if (!plate_layer_->tests_depth() &&
            game::plate_hidden_by_scene(target, target_plate_through_walls_) &&
            !visible_head(plate_sight_[id % plate_sight_.size()], s, head, sight_time)) continue;
        float px = view_area_.x + (ndc.x * 0.5f + 0.5f) * static_cast<float>(extent.width) * sx;
        float py = view_area_.y + (0.5f - ndc.y * 0.5f) * static_cast<float>(extent.height) * sy;
        if (plate_count_ == plates_.size()) plates_.emplace_back();
        PlateEntry& entry = plates_[plate_count_];
        NameplateText& plate = entry.plate;
        plate.canvas.reset();
        plate.overlay = nullptr;
        entry.canvas_owner = 0;
        entry.managed_candidate = game::kCanvasMaxCandidates;
        std::string& label = plate.name; // (built in place: the string keeps its capacity from frame to frame)
        label = game::display_name(s.name);
        // SetNameSpriteState's "(name)" for an invisible spawn the player sees (an unseen one has no plate): round
        // the name alone, before the title, last name and marks are added. Hailstone's "[name]" too, by the option.
        game::apply_name_invisibility(label, conn_->name_invisibility(s, show_invis_undead_));
        // An NPC's last name is its owner line under the name (below); a player's follows the name.
        const bool npc = s.is_npc && !s.is_corpse;
        // PlayerClient::SetNameSpriteState @0x58e2d0 by __ShowNames (/shownames): a player's title and suffix above
        // level 3, the last name at 2, 3, 4 and 6, the guild at 3 and 4 (below); an NPC's name whatever the level.
        const bool player = !s.is_npc && !s.is_corpse;
        const int level = show_names_;
        // (Appended and inserted in place, without temporaries: this runs for every plate, every frame.)
        if (!s.last_name.empty() && !npc && (!player || level == 2 || level == 3 || level == 4 || level == 6)) {
            label += ' ';
            label += s.last_name;
        }
        // A player's "Offline " and "Trader " / "Buyer " before the name, the last two in the title's place.
        const bool market_replaces_title = game::name_sprite_market_prefix(s, market_texts, plate_market_prefix_);
        if (!s.title.empty() && (!player || level > 3) && !market_replaces_title) {
            label.insert(0, 1, ' ');
            label.insert(0, s.title);
        }
        if (!s.suffix.empty() && (!player || level > 3)) {
            label += ' ';
            label += s.suffix;
        }
        if (!plate_market_prefix_.empty()) label.insert(0, plate_market_prefix_);
        if (!player) label = game::name_sprite_with_marks(s, label, marks);
        // Hailstone (the QoL tab's NPC level and NPC class, game/qol_options.h): " [12 WAR]" after an NPC's name.
        if (npc) game::append_npc_tag(label, s, npc_level, npc_class);
        conn_->server_ext().nameplate_text(*conn_, s, label);
        plate.pos = glm::vec2(px, py);
        plate.depth = clip.w;
        // The lines are written over last frame's strings, which keep their capacity; the rest are dropped below.
        std::size_t line_count = 0;
        const auto next_line = [&]() -> std::string& {
            if (plate.lines.size() == line_count) plate.lines.emplace_back();
            return plate.lines[line_count++];
        };
        plate.alpha = 1.0f;
        // Hailstone (option plate_far_scale): a farther name drawn smaller.
        plate.scale = game::plate_distance_factor(head_distance, kNameplateRange, plate_style_.far_scale);
        plate.target = target;
        plate.highlight = plate.target && target_plate_highlight_;
        plate.through_walls = !game::plate_hidden_by_scene(plate.target, target_plate_through_walls_);
        // An NPC's owner line ("(Banker)", a pet's "(Soandso`s pet)" with PetOwnerNames), the name sprite's second
        // line (PlayerClient::SetNameSpriteState's "\n(owner)").
        if (npc && !s.last_name.empty())
            if (std::string owner = game::npc_owner_line(s, pet_owner_names); !owner.empty()) next_line() = std::move(owner);
        // The guild tag under a player's name ("<Guild Name>", the name sprite's second line).
        if (game::name_sprite_shows_guild(s, show_names_)) {
            const auto& names = conn_->guild().names;
            if (auto g = names.find(s.guild_id); g != names.end() && !g->second.empty()) {
                std::string& line = next_line();
                line.assign(1, '<');
                line += g->second;
                line += '>';
            }
        }
        plate.lines.resize(line_count);
        const bool npc_colour = s.is_npc || s.npc_name;
        plate.color = s.is_corpse ? IM_COL32(170, 170, 170, 255)
                    : npc_colour ? IM_COL32(255, 220, 120, 255) : IM_COL32(140, 190, 255, 255);
        // Hailstone (option con_name_colour, a deliberate difference; docs/graphics.md "Name plates"): an NPC's name takes
        // its consider colour, as the target plate below does. Off: this client's yellow (neither is the original's tint).
        if (auto rgb = game::npc_name_colour(s, conn_->player_status().level, conn_->pvp_rules(), con_name_colour_))
            plate.color = IM_COL32((*rgb >> 16) & 0xff, (*rgb >> 8) & 0xff, *rgb & 0xff, 255);
        // PlayerClient::SetNameSpriteTint: an NPC with IsMercenary (+0x208) is amber (game::mercenary_name_colour).
        if (auto rgb = game::mercenary_name_colour(s))
            plate.color = IM_COL32((*rgb >> 16) & 0xff, (*rgb >> 8) & 0xff, *rgb & 0xff, 255);
        if (plate.target) {
            const int player_level = conn_->player_status().level;
            const auto con = s.npc_name && !s.is_corpse ? game::standard_con(s.level, player_level)
                                                              : game::con_level(s, player_level, conn_->pvp_rules());
            const std::uint32_t rgb = game::con_rgb(con);
            plate.color = IM_COL32((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff, 255);
        }
        // PlayerClient::SetNameSpriteTint @0x58bf00: a GM's name is green (game::gm_name_colour). The original fades
        // a target's tint toward white; keeping the green on a targeted GM, over the consider colour above, is this
        // client's choice.
        if (auto rgb = game::gm_name_colour(s))
            plate.color = IM_COL32((*rgb >> 16) & 0xff, (*rgb >> 8) & 0xff, *rgb & 0xff, 255);
        entry.id = id;
        entry.incarnation = s.incarnation;
        entry.head = head;
        entry.distance = head_distance;
        ++plate_count_;
    }
    if (canvas_active) {
        auto& canvas_frame = plate_canvas_frame_;
        const auto now_ms = net::GameConnection::now_ms();
        canvas_frame.now_ms = static_cast<double>(now_ms);
        canvas_frame.dt_ms = static_cast<double>(dt) * 1000.0;
        canvas_frame.font_size = ui::plate_font_size();
        if (canvas_frame.font_size <= 0.0f)
            canvas_frame.font_size = canvas_style.font ? canvas_style.font->LegacySize : ImGui::GetFontSize();
        canvas_frame.viewport = {view_area_.x, view_area_.y, view_area_.w, view_area_.h};
        auto& candidates = plate_canvas_order_;
        candidates.resize(plate_count_);
        for (std::size_t i = 0; i < plate_count_; ++i) candidates[i] = i;
        const auto priority = [&](std::size_t a, std::size_t b) {
            const auto& left = plates_[a]; const auto& right = plates_[b];
            if (left.plate.target != right.plate.target) return left.plate.target;
            if (left.plate.depth != right.plate.depth) return left.plate.depth < right.plate.depth;
            return left.id < right.id;
        };
        const auto count = std::min(candidates.size(), game::kCanvasMaxCandidates);
        if (count == candidates.size()) std::sort(candidates.begin(), candidates.end(), priority);
        else std::partial_sort(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(count), candidates.end(), priority);
        candidates.resize(count);
        canvas_frame.candidates.resize(count);
        auto& frame_entries = plate_canvas_entries_;
        frame_entries.clear();
        frame_entries.reserve(count);
        for (const auto index : candidates) {
            const auto& entry = plates_[index];
            const auto spawn = world.spawns.find(entry.id);
            if (spawn == world.spawns.end()) continue;
            auto& candidate = canvas_frame.candidates[frame_entries.size()];
            candidate.x = entry.plate.pos.x; candidate.y = entry.plate.pos.y;
            candidate.depth = entry.plate.depth; candidate.native_scale = entry.plate.scale;
            const auto tint = entry.plate.color;
            candidate.standard_color = (((tint >> IM_COL32_R_SHIFT) & 0xffu) << 16) |
                                       (((tint >> IM_COL32_G_SHIFT) & 0xffu) << 8) |
                                        ((tint >> IM_COL32_B_SHIFT) & 0xffu);
            candidate.standard_highlight = entry.plate.highlight;
            candidate.standard_tag_scale = static_cast<float>(plate_style_.tag_scale) / 100.0f;
            fill_nameplate_canvas_candidate(candidate, *conn_, spawn->second, entry.plate.name, entry.distance, now_ms);
            // The stock guild tag and NPC description/owner are mutually exclusive second lines.
            if (!entry.plate.lines.empty()) candidate.context.secondary_caption = entry.plate.lines.front();
            frame_entries.push_back(index);
        }
        canvas_frame.candidates.resize(frame_entries.size());
        canvas_registry->set_measure([&canvas_style](std::string_view text, float size, int font) {
            return measure_nameplate_canvas_text(text, size, font, canvas_style);
        });
        canvas_registry->set_icon([this](std::uint32_t icon) -> std::optional<game::CanvasImage> {
            if (!ui_textures_) return std::nullopt;
            const auto cell = ui_textures_->spell_icon(static_cast<std::int32_t>(icon));
            if (!cell || !ui::texture_id_live(cell->id)) return std::nullopt;
            return game::CanvasImage{reinterpret_cast<std::uintptr_t>(cell->id), cell->u0, cell->v0, cell->u1, cell->v1};
        });
        const auto connection = conn_.get();
        const auto serial = world.spawn_set_serial;
        const bool native_owner_here = native_nameplate_registry_.lock() == canvas_registry->lifetime().lock();
        auto& submissions = plate_canvas_submissions_;
        canvas_registry->frame(canvas_frame, submissions);
        canvas_registry->set_measure({});
        canvas_registry->set_icon({});
        // A callback can close its session. Never use candidates from a retired connection or entity set.
        if (conn_.get() != connection || !conn_ || conn_->world().spawn_set_serial != serial) {
            submissions.clear();
            plate_count_ = 0;
            dl->PopClipRect();
            return;
        }
        for (auto& submission : submissions) {
            if (submission.candidate_index >= frame_entries.size() || !canvas_registry->owner_valid(submission.owner)) continue;
            auto& entry = plates_[frame_entries[submission.candidate_index]];
            if (submission.model.overlay) {
                entry.plate.overlay = &submission.model;
                continue;
            }
            entry.canvas_owner = submission.owner;
            const bool managed = native_owner_here && submission.owner == native_nameplate_owner_;
            if (managed) entry.managed_candidate = submission.candidate_index;
            entry.plate.through_walls = submission.model.through_walls ||
                (managed && entry.plate.through_walls);
            entry.plate.canvas = std::move(submission.model);
        }
    }
    // Hailstone (game/nameplate_overlap.h): the nearer name is drawn over the farther, and a name a nearer one covers
    // fades toward a tenth of its alpha, smoothly (tau 0.3 s). The target is exempt from overlap fading.
    plate_boxes_.clear();
    plate_box_entries_.clear();
    for (std::size_t i = 0; i < plate_count_; ++i) {
        NameplateText& p = plates_[i].plate;
        if (p.canvas && p.canvas->hide) continue;
        // Leave names exposed to add-ons and matching rules intact. Measure the decorated caption for picking.
        if (!p.canvas && accessibility_.con_labels && plates_[i].id != world.player_id) {
            auto it = world.spawns.find(plates_[i].id);
            if (it != world.spawns.end()) {
                auto label = game::plate_con_label(it->second, conn_->player_status().level, conn_->pvp_rules());
                if (!label.empty()) p.name.append(" (").append(label).append(")");
            }
        }
        const glm::vec2 size = plate_layer_->size_of(p);
        // Hailstone: the plate's bottom edge at the head, so a larger name (or more lines) grows upward, off the head.
        if (!p.canvas) p.pos.y -= size.y;
        const auto bounds = plate_layer_->bounds_of(p, size); // measured once a plate (the hit bounds below reuse it)
        plate_boxes_.push_back({bounds.x, bounds.y, bounds.z, bounds.w, p.depth, p.target,
                                !native_nameplates_.faded_out(plates_[i].id, plates_[i].incarnation)});
        plate_box_entries_.push_back(i);
    }
    game::plate_draw_order(plate_boxes_, plate_order_);
    if (plate_overlap_fade_) game::plate_target_alpha(plate_boxes_, plate_alpha_, plate_order_);
    else plate_alpha_.assign(plate_boxes_.size(), 1.0f);
    // Even without a canvas provider, standard captions can use the same idle fade.
    // ImGui's mouse position stays frozen between cached HUD paints.
    auto idle = nameplates::observe_fade(ui_host_, *conn_);
    idle.mouse_x = window_.input().mouse_x;
    idle.mouse_y = window_.input().mouse_y;
    native_nameplates_.begin_fades(static_cast<double>(sight_time), idle, conn_->in_combat());
    for (std::size_t i = 0; i < plate_box_entries_.size(); ++i) {
        auto& entry = plates_[plate_box_entries_[i]];
        entry.plate.alpha = plate_fade_.step(entry.id, plate_alpha_[i], dt, entry.plate.target);
        if (idle.settings) {
            const auto* managed = entry.managed_candidate < plate_canvas_frame_.candidates.size()
                ? &plate_canvas_frame_.candidates[entry.managed_candidate] : nullptr;
            native_nameplates_.apply_fade(entry.plate, plate_boxes_[i], entry.id, entry.incarnation, managed);
        }
    }
    plate_fade_.end_frame();
    std::size_t ping_only_count = 0;
    for (std::size_t i : plate_order_) {
        const auto& entry = plates_[plate_box_entries_[i]];
        const auto& plate = entry.plate;
        if (!plate_layer_->draw(plate)) continue;
        // A ping can aim at a drawn stock caption or a non-clickable canvas. Keep the normal
        // mouse path and its full hit budget available to clickable canvases.
        const bool ping_only = !plate.canvas || !plate.canvas->clickable;
        if (ping_only ? !pings_.player || ping_only_count >= 1024 : plate_hits_.size() - ping_only_count >= 1024)
            continue;
        const bool visible = !plate.canvas ? plate.alpha > 0.05f : std::ranges::any_of(plate.canvas->drawing_commands(),
            [&](const game::CanvasCommand& command) {
                const float alpha = command.kind == game::CanvasCommandKind::Gradient ? std::max(command.alpha, command.alpha2) : command.alpha;
                return alpha * plate.alpha > 0.05f;
            });
        if (visible && (!plate.canvas || (canvas_registry && canvas_registry->owner_valid(entry.canvas_owner)))) {
            const game::PlateBox& box = plate_boxes_[i];
            glm::vec4 bounds(box.x0, box.y0, box.x1, box.y1);
            bounds.x = std::max(bounds.x, view_area_.x); bounds.y = std::max(bounds.y, view_area_.y);
            bounds.z = std::min(bounds.z, view_area_.x + view_area_.w); bounds.w = std::min(bounds.w, view_area_.y + view_area_.h);
            const auto spawn = world.spawns.find(entry.id);
            if (bounds.z > bounds.x && bounds.w > bounds.y && spawn != world.spawns.end()) {
                plate_hits_.push_back({entry.id, bounds, entry.head, plate.through_walls, plate.depth,
                                       entry.canvas_owner, spawn->second.incarnation, ping_only});
                if (ping_only) ++ping_only_count;
            }
        }
    }
    // The native renderer lends its commands and the submissions lend overlays for one draw.
    // Hits keep just the caption's bounds and spawn identity.
    if (canvas_active) {
        for (std::size_t i = 0; i < plate_count_; ++i) {
            plates_[i].plate.canvas.reset();
            plates_[i].plate.overlay = nullptr;
        }
        plate_canvas_submissions_.clear();
    }
    plate_hit_connection_ = conn_.get();
    plate_hit_serial_ = world.spawn_set_serial;
    plate_hit_zone_ = conn_->zone_id();
    plate_hit_time_ = Clock::now();
    if (!plate_hits_.empty()) {
        plate_inverse_view_ = glm::inverse(scene_view_proj);
        plate_camera_ = camera_.position; plate_forward_ = camera_.forward();
        plate_hit_view_ = {view_area_.x, view_area_.y, view_area_.w, view_area_.h};
    }
    dl->PopClipRect();
}

void ClientApp::register_ui_api(lua_State* L) { ui_api_->register_functions(L); }

// What the Lua windows' hs.* functions read this frame.
void ClientApp::sync_item_preview() {
    sync_item_preview(previews_[0], conn_ ? &conn_->item_preview() : nullptr);
    sync_item_preview(previews_[1], conn_ ? &conn_->marketplace().preview : nullptr);
    auto& dye = previews_[UiHost::kArmorDyePreviewView];
    if (dye.view && dye.view->has_subject() && !ui_host_.armor_dye_draft) dye.view->clear_subject();
}

bool ClientApp::ensure_preview_view(PreviewSlot& slot) {
    if (slot.view) return true;
    if (display_.portable() || !actor_library_ || display_.frames_begun() < slot.retry_frame) return false;
    try {
        slot.view = display_.make_scene<ItemPreviewView>(game_, actor_library_, shader_dir_);
        slot.retry_frame = 0;
        return true;
    } catch (const render::DeviceLost& e) {
        display_.note_device_lost(e.what());
        return false;
    } catch (const std::exception& e) {
        slot.retry_frame = display_.frames_begun() + 60;
        log::warn("3D preview unavailable: {}", e.what());
        return false;
    }
}

void ClientApp::sync_item_preview(PreviewSlot& slot, const net::GameConnection::ItemPreview* ip) {
    if (!ip || !ip->open || !ip->show || (!ip->item && !ip->actor)) {
        if (slot.view) slot.view->clear_subject();
        slot.serial = 0xffffffffu;
        return;
    }
    if (!ensure_preview_view(slot)) return;
    if (ip->actor) {
        if (ip->serial == slot.serial) return;
        slot.serial = ip->serial;
        if (!actor_renderer_) {
            slot.view->clear_subject();
            return;
        }
        const auto& actor = *ip->actor;
        auto choice = actor_renderer_->choose_model(actor);
        if (!choice.model) {
            slot.view->clear_subject();
            return;
        }
        auto look = game::drawn_appearance(actor.appearance, actor.race);
        game::resolve_new_armor_filter(look, hero_forge_filter());
        auto mesh = slot.view->library().dress(*choice.model, look);
        slot.view->set_subject(choice.model, std::move(mesh), actor.heights.model_scale, 0.0f);
        slot.view->play_spell_effect(ip->effect, actor.heights.avatar_height);
        return;
    }
    const game::Spawn* me = conn_->world().player();
    // 0x577700: on a copy of the player (0x5769a0) or the item's own model (0x577440).
    if (ip->on_player && me && actor_renderer_) {
        auto choice = actor_renderer_->choose_model(*me);
        if (!choice.model) {
            if (slot.view->has_subject()) slot.view->clear_subject();
            return;
        }
        const net::Item* primary = conn_->inventory().at(net::ItemSlot::possessions(net::kSlotPrimary));
        const net::Item* secondary = conn_->inventory().at(net::ItemSlot::possessions(net::kSlotSecondary));
        auto look = game::drawn_item_preview(me->appearance, me->race, hero_forge_filter(), *ip->item,
                                             primary, secondary);
        // An illusion, a size change or an ornament on the other hand can leave the raw spawn appearance intact.
        const float scale = me->heights.model_scale;
        if (slot.serial == ip->serial && slot.view->has_subject(*choice.model) && slot.scale == scale && slot.look == look)
            return;
        slot.serial = ip->serial;
        slot.look = std::move(look);
        slot.scale = scale;
        auto mesh = slot.view->library().dress(*choice.model, slot.look);
        slot.view->set_subject(choice.model, std::move(mesh), scale, 0.0f);
    } else {
        if (ip->serial == slot.serial) return;
        slot.serial = ip->serial;
        slot.view->set_item_subject(game::item_model_number(ip->item->id_file));
    }
}

bool ClientApp::sync_armor_dye_preview(PreviewSlot& slot) {
    const auto draft = ui_host_.armor_dye_preview();
    const auto* me = conn_ ? conn_->world().player() : nullptr;
    if (!draft || !me || !actor_renderer_) {
        if (slot.view && slot.view->has_subject()) slot.view->clear_subject();
        return false;
    }

    auto look = game::drawn_appearance(*draft, me->race);
    game::resolve_new_armor_filter(look, hero_forge_filter());
    const float scale = me->heights.model_scale;
    auto choice = actor_renderer_->choose_model(*me);
    if (!choice.model || !ensure_preview_view(slot)) {
        if (slot.view && slot.view->has_subject()) slot.view->clear_subject();
        return false;
    }
    if (slot.view->has_subject(*choice.model) && look == slot.look && scale == slot.scale) return true;

    slot.look = look;
    slot.scale = scale;
    auto mesh = slot.view->library().dress(*choice.model, look);
    slot.view->set_subject(choice.model, std::move(mesh), scale, 0.0f, false, ItemPreviewView::SubjectUpdate::ArmorDye);
    return true;
}

void ClientApp::update_ui_host() {
    UiHost& h = ui_host_;
    update_play_launching();
    h.conn = conn_.get();
    h.real_fps = perf_ui_.real_fps();
    h.real_frame_ms = perf_ui_.real_frame_ms();
    const bool active_upscaler = display_.active_upscaler_provider() != nullptr;
    if (active_upscaler != static_cast<bool>(h.collect_upscaler_ui_contributions)) {
        if (active_upscaler) {
            h.collect_upscaler_ui_contributions = [this](plugin::UiBridge& snapshot) {
                if (const auto* provider = display_.active_upscaler_provider())
                    for (const auto* entry : provider->ui_contributions())
                        snapshot.set_contribution_from_sdk(provider->name(), entry, plugin::UiBridge::Kind::Upscaler);
            };
        } else {
            h.collect_upscaler_ui_contributions = {};
        }
        core::ui_revision::bump(core::ui_revision::Source::Ui);
    }
    if (!h.item_preview_image) {
        h.item_preview_image = [this](int w, int ht, int view) -> void* {
            auto& slot = previews_[static_cast<std::size_t>(view)];
            if (view == UiHost::kArmorDyePreviewView && !sync_armor_dye_preview(slot)) return nullptr;
            return slot.view ? slot.view->image(w, ht) : nullptr;
        };
        h.item_preview_control = [this](std::string_view what, float x, float y, int view) {
            auto& slot = previews_[static_cast<std::size_t>(view)];
            if (slot.view) slot.view->control(what, x, y);
        };
        // Send_OP_ItemPreviewRequest @0x6ffc20 by item id (the guild bank's Alt right click, sub_0067cb80).
        h.preview_item = [this](std::uint32_t item_id) {
            if (conn_) conn_->preview_item_id(item_id);
        };
        h.plugin_caps = [this](std::string_view name) { return automation_ ? automation_->plugin_caps(name) : 0u; };

        h.plugin_consent = [this]() -> std::optional<plugin::ConsentPrompt> {
            return automation_ ? automation_->plugin_consent() : std::nullopt;
        };
        h.answer_plugin_consent = [this](std::optional<bool> allow) {
            if (automation_) automation_->answer_plugin_consent(allow);
        };
        h.addon_policy = &addon_policy_view_;
        h.retry_required_addons = [this] { retry_required_addons(); };
        h.server_management_available = [this] {
            return server_management_ui() && conn_ && conn_->server_management_available();
        };
        h.open_server_management = [this] {
            return server_management_ui() && conn_ && conn_->open_server_management();
        };
        h.close_server_management = [this] {
            if (conn_) conn_->close_server_management();
        };
        h.save_server_management = [this](std::string_view revision, const std::vector<ServerManagementEdit>& changes) {
            if (!server_management_ui() || !conn_ || revision.empty() || changes.size() > net::kServerManagementMaxEdits)
                return false;
            std::uint32_t token = 0;
            auto [end, ec] = std::from_chars(revision.data(), revision.data() + revision.size(), token);
            if (ec != std::errc() || end != revision.data() + revision.size()) return false;
            std::vector<net::ServerManagementEdit> edits;
            edits.reserve(changes.size());
            for (const auto& change : changes) edits.push_back({change.section, change.key, change.value});
            return conn_->save_server_management(token, edits);
        };
        h.server_management_addon_tlos = [this](std::string_view source, bool request)
            -> std::optional<ServerManagementAddonTlos> {
            if (!server_management_ui() || !conn_ || !conn_->server_management_available() ||
                !conn_->server_management_snapshot() || !addons_) return std::nullopt;
            return addons_->addon_tlos(source, request);
        };
        h.server_management = [this](std::uint32_t known_serial,
                                     std::uint32_t known_catalog_serial) -> std::optional<ServerManagementView> {
            if (!server_management_ui() || !conn_ || !conn_->server_management_snapshot()) return std::nullopt;
            ServerManagementView view;
            if (conn_->server_management_paused()) {
                view.paused = true;
                return view;
            }
            if (!conn_->server_management_available()) return std::nullopt;
            const auto& snapshot = *conn_->server_management_snapshot();
            const auto* hooks = automation_ ? &automation_->hooks() : nullptr;
            const auto* registry = automation_ ? &automation_->registry() : nullptr;
            view.serial = conn_->server_management_serial();
            view.catalog_serial = (hooks ? hooks->command_catalog_serial() : 0u) +
                                  (registry ? registry->tlo_catalog_serial() : 0u);
            view.revision = std::to_string(snapshot.revision);
            constexpr std::string_view marker = "; hailstone-policy-revision = ";
            if (snapshot.text.starts_with(marker)) {
                auto revision = std::string_view(snapshot.text).substr(marker.size());
                revision = revision.substr(0, revision.find_first_of("\r\n"));
                if (revision.size() <= 120 && revision.find_first_not_of(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string_view::npos)
                    view.file_revision = revision;
            }
            view.drafts = snapshot.text.ends_with(net::kDraftMarker);
            view.saving = conn_->server_management_saving();
            view.reload_required = conn_->server_management_reload_required();
            view.reloading = conn_->server_management_reloading();
            view.reloaded = conn_->server_management_reloaded();
            view.message = conn_->server_management_message();
            const bool cfg_changed = view.serial != known_serial;
            if (!cfg_changed && view.catalog_serial == known_catalog_serial) return view;

            const plugin::Rules parsed = plugin::parse_server_cfg(snapshot.text);
            view.minimum_status = parsed.management_min_status;
            if (cfg_changed) {
                IniFile cfg;
                cfg.parse(snapshot.text);
                for (const auto& section : cfg.sections()) {
                    for (const auto& key : cfg.keys(section)) {
                        auto lower_section = section;
                        auto lower_key = key;
                        for (auto& c : lower_section) c = ascii_lower(c);
                        for (auto& c : lower_key) c = ascii_lower(c);
                        auto raw = cfg.get_string(section, key);
                        raw.resize(std::min(raw.size(), raw.find_first_of(";#")));
                        const auto start = raw.find_first_not_of(" \t");
                        raw = start == std::string::npos ? std::string{} : raw.substr(start, raw.find_last_not_of(" \t") - start + 1);
                        if (lower_section == "commands" && lower_key == "blocked_message")
                            raw = parsed.commands.blocked_message;
                        view.fields.push_back({std::move(lower_section), std::move(lower_key), std::move(raw)});
                    }
                }
            }
            auto registered = hooks ? hooks->commands() : std::vector<std::string>{};
            registered.insert(registered.end(), parsed.commands.allow.begin(), parsed.commands.allow.end());
            registered.insert(registered.end(), parsed.commands.block.begin(), parsed.commands.block.end());
            for (const auto& [name, minimum] : parsed.commands.gm) registered.push_back(name);
            for (auto& command : plugin::command_catalog(registered)) {
                view.commands.push_back({std::move(command.name), std::move(command.description),
                    std::string(plugin::command_origin_text(command.origin)), std::move(command.aliases), std::move(command.groups)});
            }
            if (registry) {
                for (auto& tlo : registry->tlo_catalog()) {
                    const bool builtin = tlo.origin == mq::TloOrigin::BuiltIn;
                    std::string description = !tlo.description.empty() ? std::move(tlo.description)
                                              : builtin                ? std::string()
                                                                       : std::string("Provided by an add-on.");
                    view.tlos.push_back({std::move(tlo.name), std::move(description), builtin ? "builtin" : "addon"});
                }
            }
            return view;
        };
    }
    h.web = web_service_.get();
    h.scripts = automation_ ? &automation_->scripts() : nullptr;
    h.registry = automation_ ? &automation_->registry() : nullptr;
    if (!h.tlo_context && automation_) h.tlo_context = [this]() -> const mq::Context& { return automation_->context(); };
    h.in_game = screen_ == Screen::InGame && player_ready_ && conn_;
    if (h.in_game && !h.group_indicator_pins.empty()) h.group_indicator_pins.retain(h.conn->group());
    h.ui_ready = h.in_game || screen_ == Screen::Characters;
    h.game_state = h.in_game ? 5 : screen_ == Screen::Characters ? 1 : screen_ == Screen::Create ? 2 : 0;
    h.server_select = screen_ == Screen::Servers && !play_launching_ ? &server_view_ : nullptr;
    h.login = screen_ == Screen::Login && !play_launching_ ? &login_view_ : nullptr;
    h.char_select = screen_ == Screen::Characters ? &char_view_ : nullptr;
    h.char_create_view = screen_ == Screen::Create ? &create_view_ : nullptr;
    h.login_server = screen_ == Screen::Servers || screen_ == Screen::Characters ? server_profile_.name : std::string();
    // An action left from a screen the client has since left is not taken on its next showing.
    if (!h.login) h.login_action.reset();
    if (!h.char_select) h.char_select_action.reset();
    if (!h.char_create_view) h.char_create_action.reset();
    h.char_create_open = screen_ == Screen::Create;
    if (!h.char_create_submit) {
        h.char_create_submit = [this](const std::string& name, const net::CharCreate& cc) {
            if (!conn_) return;
            conn_->create_character(name, cc);
            creating_ = true;
            create_view_.busy = true;
            create_view_.name = name;
        };
        h.char_create_cancel = [this] { screen_ = Screen::Characters; };
    }
    h.last_server = screen_ == Screen::Servers
                        ? config_.get_string("login.last_world." + (server_profile_.id.empty() ? std::string("_test") : server_profile_.id), "")
                        : std::string();
    h.character = stats_ui_ ? stats_ui_->character() : nullptr;
    // The player customization window's model (app/lua_ui_customization.cpp).
    h.char_library = actor_renderer_ ? &actor_renderer_->library() : actor_library_.get();
    h.player_model.reset();
    if (h.in_game) {
        if (const auto* me = conn_->world().player()) {
            if (actor_renderer_) h.player_model = actor_renderer_->ready_model(*me);
            else if (portable_actors_) {
                if (auto choice = portable_actors_->request_model(*me)) h.player_model = choice->model;
            }
        }
    }
    h.hot_buttons = actions_ui_ ? &actions_ui_->hot_buttons() : nullptr;
    h.actions = actions_ui_.get();
    h.layout_setting = [this](std::string_view key) { return lua_ui_ ? lua_ui_->setting(key) : std::string(); };
    h.set_layout_setting = [this](std::string_view key, std::string_view value) {
        if (lua_ui_) lua_ui_->set_setting(key, value);
    };
    h.heading = game::yaw_to_heading(yaw_);
    // CCompassWnd::OnProcessFrame's heading error (game/compass.h), over the base Sense Heading skill.
    if (actions_ui_) {
        const auto* ch = h.in_game ? h.character : nullptr;
        actions_ui_->compass().process(static_cast<std::uint32_t>(net::GameConnection::now_ms()),
                                       h.in_game && ui_api_ && ui_api_->shown("CompassWindow"),
                                       ch ? ch->sheet().skills[game::mechanics::skill::kSenseHeading] : -1,
                                       [] { return static_cast<std::int32_t>(std::rand() & 0x7fff); });
    }
    h.air = movement_.air_supply();
    h.max_air = movement_.max_air_supply();
    h.zone_short_name = conn_ ? conn_->world().zone_short_name : std::string();
    h.zone_long_name = conn_ ? conn_->zone_display_name() : std::string();
    h.game_hour = sky_hour_;
    h.feet_valid = h.in_game;
    h.guide_line = guide_.active() && h.in_game ? &guide_.line() : nullptr;
    if (!h.guide_to) {
        h.guide_to = [this](std::uint32_t id) {
            if (!conn_ || !conn_->npc_find_allowed(id)) return false;
            const auto& spawns = conn_->world().spawns;
            auto it = spawns.find(id);
            if (it == spawns.end()) return false;
            guide_.start(id, game::display_name(it->second.name),
                find_walk_eligibility([this] { return conn_.get(); }, *conn_, id));
            guide_zone_ = conn_->world().zone_short_name;
            return true;
        };
        h.guide_to_actor = [this](std::uint32_t id, std::function<bool()> eligible) {
            return start_actor_guide(id, std::move(eligible));
        };
        h.end_guide = [this] { guide_.stop(); };
        h.walk_to = [this](std::uint32_t id) -> std::string {
            // A box shown: its navigator walks its body (the walk worked out here, from this window's map or find).
            if (showing_box() && send_box_call({"WalkTo", {{UiCallArg::Kind::Number, static_cast<double>(id), {}}}}))
                return {};
            if (!nav_ || !ui_host_.guide_to || !ui_host_.guide_to(id)) return "no such NPC";
            // Close enough to talk to (within the guide path's arrival, so it says "You have reached").
            return nav_->go_to_spawn_guarded(id, 10.0f,
                find_walk_eligibility([this] { return conn_.get(); }, *conn_, id));
        };
        h.walk_to_point = [this](const glm::vec3& world) -> std::string {
            if (showing_box() &&
                send_box_call({"WalkToPoint",
                               {{UiCallArg::Kind::Number, world.x, {}}, {UiCallArg::Kind::Number, world.y, {}},
                                {UiCallArg::Kind::Number, world.z, {}}}}))
                return {};
            if (!nav_) return "walking is not available";
            // A map click knows no height (the player's is given): arrival ignores it (`flat`).
            return nav_->go_to_point(world, 4.0f, "the spot on the map", false, true);
        };
    }
    for (int i = 0; i < 3; ++i) h.feet[i] = feet_[i];
    h.zone_box_valid = collision_ && collision_->bounds();
    if (h.zone_box_valid)
        for (int i = 0; i < 3; ++i) {
            h.zone_box_lo[i] = collision_->bounds()->first[i];
            h.zone_box_hi[i] = collision_->bounds()->second[i];
        }
    // Every frame: reload_server_files makes a new ItemUi, and the item display windows read these the next frame.
    h.item_displays = item_ui_ ? &item_ui_->item_displays() : nullptr;
    h.item_display_ids = item_ui_ ? &item_ui_->item_display_ids() : nullptr;
    if (!h.press_hot_button) {
        h.press_hot_button = [this](int bar, int button, bool mouse) {
            // A box shown: its button pressed there (step 4c); the copy's would act on nothing.
            if (showing_box()) {
                if (!send_box_hot_button(bar, button)) refuse_box_input();
                return;
            }
            if (conn_ && actions_ui_) actions_ui_->hot_button(*conn_, stats_ui_ ? stats_ui_->character() : nullptr,
                                                              ability_view(), bar, button, mouse);
        };
        h.hot_button_menu = [this](int bar, int button) {
            if (showing_box()) return refuse_box_input(); // (a right click: not sent yet)
            if (conn_ && actions_ui_) actions_ui_->hot_button_right_click(*conn_, bar, button);
        };
        h.box_key = [this](int command) {
            if (!showing_box()) return false;
            if (command < 0 || !send_box_key({net::box::CommandKind::Key, {}, {command, 0, 0}})) refuse_box_input();
            return true;
        };
        {
            // DoHotButton's reach outside the actions code (game/hot_button_press.h).
            HotButtonHooks hooks;
            auto screen = [](game::HotButtonWindow w) {
                return w == game::HotButtonWindow::Options ? "OptionsWindow"
                       : w == game::HotButtonWindow::Inventory ? "InventoryWindow" : "SpellBookWnd";
            };
            hooks.window_active = [this, screen](game::HotButtonWindow w) {
                if (w == game::HotButtonWindow::SpellBook && spell_ui_) return spell_ui_->book_open();
                return ui_api_ && ui_api_->shown(screen(w));
            };
            hooks.window_show = [this, screen](game::HotButtonWindow w, bool show) {
                if (w == game::HotButtonWindow::SpellBook) {
                    if (spell_ui_ && spell_ui_->book_open() != show) spell_ui_->toggle_book();
                } else if (ui_api_) {
                    ui_api_->show(screen(w), show);
                }
            };
            hooks.execute_cmd = [this](std::uint32_t command) { key_command({static_cast<int>(command), true}); };
            hooks.toggle_view = [this] { toggle_view(); };
            hooks.pet_button = [this](int button) { return ui_api_ && ui_api_->click_child("PetInfoWindow", "Pet" + std::to_string(button) + "_Button"); };
            hooks.use_item = [this](std::int32_t slot, std::int32_t bag) {
                if (ui_api_) ui_api_->right_click_item(net::ItemSlot::possessions(static_cast<std::int16_t>(slot), static_cast<std::int16_t>(bag)));
            };
            hooks.open_social_editor = [&h](std::int32_t social) {
                if (h.open_social_editor) h.open_social_editor(social);
            };
            hooks.show_aa_ability = [this](std::int32_t group) {
                if (ui_api_) ui_api_->activate_window("AAWindow", group);
            };
            hooks.spell_gem_right_click = [this](std::int32_t gem) {
                if (ui_api_) ui_api_->click_gem(gem, true);
            };
            // Lua socials (game/lua_social.h): their Lua runs in the script host with the modifiers held now.
            hooks.press_lua_social = [this](std::int32_t social, int bar, int button) {
                if (!automation_ || !actions_ui_) return;
                const game::Social& s = actions_ui_->hot_buttons().social(social);
                mq::ButtonPress p;
                p.social = social;
                p.name = s.name;
                p.lua = s.lua;
                p.bar = bar;
                p.button = button;
                const UiKeys keys = ui_keys(); // (none without ImGui: a button a script pressed)
                p.shift = keys.shift;
                p.ctrl = keys.ctrl;
                p.alt = keys.alt;
                automation_->scripts().press_button(p);
            };
            hooks.stop_lua_social = [this](std::int32_t social) {
                return automation_ && automation_->scripts().stop_button(social);
            };
            hooks.edit_lua_social = [&h](std::int32_t social) { h.lua_social_edit = social; };
            hooks.forget_lua_social = [this](std::int32_t social) {
                if (automation_) automation_->scripts().forget_button(social);
            };
            actions_ui_->set_hooks(std::move(hooks));
        }
        h.hot_button_label = [this](int bar, int button) {
            if (!conn_ || !actions_ui_) return std::string();
            return actions_ui_->button_label(*conn_, actions_ui_->hot_buttons().current(bar, button));
        };
        h.set_hot_button = [this](int bar, int button, const game::HotButton& b) {
            if (actions_ui_) actions_ui_->set_hot_button(bar, button, b);
        };
        h.button_label = [this](const game::HotButton& b) {
            return conn_ && actions_ui_ ? actions_ui_->button_label(*conn_, b) : b.label;
        };
        h.toggle_spell_book = [this] {
            if (spell_ui_) spell_ui_->toggle_book();
        };
        h.run_button = [this](const game::HotButton& b) {
            if (conn_ && actions_ui_) actions_ui_->run_button(*conn_, stats_ui_ ? stats_ui_->character() : nullptr, ability_view(), b);
        };
        h.autoskill_held = [this] { return automation_ && automation_->autoskill_held(); };
        h.target_in_melee_range = [this] {
            const auto* ch = stats_ui_ ? stats_ui_->character() : nullptr;
            return conn_ && actions_ui_ && ch && actions_ui_->target_in_melee_range(*conn_, *ch, ability_view());
        };
        h.skill_name = [this](std::uint32_t skill) {
            if (!conn_ || !actions_ui_) return std::string();
            game::HotButton b;
            b.type = game::HotButtonType::Skill;
            b.slot = static_cast<std::int32_t>(skill);
            return actions_ui_->button_label(*conn_, b);
        };
        h.spell_book_open = [this] { return spell_ui_ && spell_ui_->book_open(); };
        h.drop_confirm = &drop_confirm_;
        h.game = &game_;
        h.chat = &game_view_.chat;
        h.submit_chat = [this](const std::string& line) {
            // A box shown: to the box, or the display's own commands here (step 4a, submit_box_line).
            if (showing_box()) submit_box_line(line);
            else if (conn_) conn_->send_command(line, net::CommandSource::Player);
        };
        h.click_link = [this](const game::ItemLink& link) {
            if (conn_ && item_ui_) item_ui_->link_clicked(*conn_, link);
        };
        h.inspect_item = [this](const net::Item& item) {
            if (item_ui_) item_ui_->inspect(item);
        };
        h.get_option = [this](std::string_view o) { return option_value(o).value_or(0); };
        h.slot_colors = &qol_.slot_colors;
        h.find_option = [this](std::string_view o) { return option_value(o); };
        h.speech_text = [this](std::string_view key) { return chat_speech_.text(key); };
        h.set_speech_text = [this](std::string_view key, std::string_view value) {
            if (chat_speech_.set_text(key, value)) save_chat_speech();
        };
        h.set_option = [this](std::string_view o, int v) { set_option_value(o, v); };
        h.option_choices = [this](std::string_view o) { return option_choices(o); };
        h.chat_font_faces = [this](const std::vector<std::string>& families) {
            std::vector<ui::ChatFaceFiles> faces;
            for (const std::string& family : families) {
                ui::FontFiles files = ui::find_font_family(font_faces(), family);
                if (files.regular.empty()) files.regular = files.bold; // a face with only a bold file
                if (files.regular.empty()) continue;                    // not on this system (a copied ini)
                faces.push_back({family, files.regular, files.bold});
            }
            ui_.set_chat_faces(std::move(faces));
        };
        h.play_sound_test = [this](std::string_view o) { return play_sound_test(o); };
        h.run_command = [this](int command) {
            if (!conn_) return;
            // A box shown: as its key would (the EQ menu's Inventory opens the box's, a character's command runs
            // there, the display's own windows open here: route_box_key).
            if (showing_box() && box_shown_taken_) {
                bool refused = false, acted = false;
                route_box_key({command, true}, false, refused, acted);
                if (acted) core::ui_revision::bump(core::ui_revision::Source::Ui);
                if (refused) refuse_box_input();
                return;
            }
            key_command({command, true});
        };
        h.close_item_display = [this](int index) {
            if (item_ui_) item_ui_->close_item_display(index);
        };
    }
    wire_bug_reports(h);
}

} // namespace hailstone::app::client_internal
