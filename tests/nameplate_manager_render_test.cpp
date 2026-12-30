#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <string_view>
#include <utility>

#include "app/nameplate_canvas_context.h"
#include "app/nameplate_layer.h"
#include "app/nameplate_manager_observation.h"
#include "app/nameplate_manager_render.h"
#include "app/nameplate_manager_settings.h"
#include "game/nameplate_overlap.h"
#include "game/server_ext.h"
#include "mq_test_world.h"

namespace {
using namespace hailstone;

struct Nameplates {
    app::nameplates::Settings settings;
    app::nameplates::Renderer renderer;
    game::NameplateCanvasRegistry registry;
    game::NameplateCanvasFrame frame;
    bool full_names = false;

    Nameplates() {
        frame.viewport = {0, 0, 1000, 700};
        frame.font_size = 14;
        frame.now_ms = 100;
        frame.dt_ms = 16;
        registry.set_measure([](std::string_view text, float size, int) {
            const auto width = static_cast<float>(text.size()) * size / 2;
            return game::CanvasTextMetrics{width, size, 0, 0, width, size};
        });
        registry.add("managed", [this](const auto& canvas) {
            return renderer.draw(registry, canvas, settings, true, {}, full_names);
        }, {}, true);
    }

    void add(std::uint32_t id, std::string_view name, bool target = false) {
        auto& actor = frame.candidates.emplace_back();
        actor.spawn.id = id;
        actor.spawn.incarnation = 3;
        actor.spawn.name = name;
        actor.spawn.npc = true;
        actor.context.name = name;
        actor.context.target = target;
        actor.context.distance = 25;
        actor.x = 170.0f * static_cast<float>(id);
        actor.y = 350;
        actor.depth = 30;
    }
};

bool text_in(const game::NameplateCanvasModel& model, std::string_view text) {
    return std::any_of(model.commands.begin(), model.commands.end(), [&](const auto& command) {
        return command.kind == game::CanvasCommandKind::Text && command.text == text;
    });
}

TEST_CASE("full names fit configured widths, name limits, and the space reserved for artwork and stats") {
    Nameplates fixture;
    constexpr auto name = "Aelwyn the Ember Warden of the Northern Mountains";
    constexpr auto guild = "<Wardens of the Northern Mountains>";
    fixture.add(1, "Aelwyn", true);
    auto& actor = fixture.frame.candidates[0];
    actor.context.name = name;
    actor.context.secondary_caption = guild;
    actor.context.hp_percent = 64;
    actor.spawn.owner = 30; // Warder is a pet layout.
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set("short_names", false));
    REQUIRE(fixture.settings.set_text("width", "40"));
    REQUIRE(fixture.settings.set_text("target_width", "50"));
    REQUIRE(fixture.settings.set_text("max_name", "8"));

    for (const auto* layout : {"classic", "clock", "lifeline", "warder", "trails", "vanguard", "beacon", "blackglass"}) {
        CAPTURE(layout);
        REQUIRE(fixture.settings.set_text("plate_layout", layout));
        for (const auto* position : {"above", "inside", "below"}) {
            CAPTURE(position);
            REQUIRE(fixture.settings.set_text("name_position", position));
            fixture.full_names = false;
            const auto clipped = fixture.registry.frame(fixture.frame);
            REQUIRE(clipped.size() == 1);
            CHECK_FALSE(text_in(clipped.front().model, name));

            fixture.full_names = true;
            const auto full = fixture.registry.frame(fixture.frame);
            REQUIRE(full.size() == 1);
            const auto& model = full.front().model;
            CHECK(game::valid_canvas_model(model));
            CHECK(text_in(model, name));
            CHECK(text_in(model, guild));
            CHECK(model.bounds.w >= static_cast<float>(std::string_view(name).size()) * fixture.frame.font_size / 2);
            CHECK(model.bounds.w > clipped.front().model.bounds.w);
        }
    }
}

TEST_CASE("Classic with health keeps the stock caption colors and draws known health inside the target frame") {
    Nameplates fixture;
    constexpr auto name = "Aelwyn the Ember Warden of the Northern Mountains";
    constexpr std::uint32_t tint = 0xfb2525;
    fixture.add(1, "Aelwyn", true);
    auto& actor = fixture.frame.candidates[0];
    actor.context.name = name;
    actor.context.secondary_caption = "<Ember Watch>";
    actor.context.hp_percent = 40;
    actor.standard_color = tint;
    actor.standard_highlight = true;
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set_text("plate_layout", "classic_health"));
    REQUIRE(fixture.settings.set_text("max_name", "8"));
    REQUIRE(fixture.settings.set_text("health_text", "none"));

    const auto models = fixture.registry.frame(fixture.frame);
    REQUIRE(models.size() == 1);
    const auto& commands = models.front().model.commands;
    const auto border = std::ranges::find_if(commands, [](const auto& c) {
        return c.kind == game::CanvasCommandKind::Rect && c.color == tint;
    });
    const auto track = std::ranges::find_if(commands, [](const auto& c) {
        return c.kind == game::CanvasCommandKind::RectFilled && c.color == tint && c.alpha < 1;
    });
    const auto health = std::ranges::find_if(commands, [](const auto& c) {
        return c.kind == game::CanvasCommandKind::RectFilled && c.color == tint && c.alpha == 1;
    });
    const auto text = std::ranges::find_if(commands, [](const auto& c) { return c.text == name && c.color == tint; });
    REQUIRE(border != commands.end());
    REQUIRE(track != commands.end());
    REQUIRE(health != commands.end());
    REQUIRE(text != commands.end());
    CHECK(health->x0 == track->x0);
    CHECK((health->x1 - health->x0) == doctest::Approx(0.4f * (track->x1 - track->x0)));
    CHECK(health->y0 > text->y + text->size);
    CHECK(health->y1 < border->y1);
    CHECK(std::ranges::any_of(commands, [](const auto& c) { return c.text == "<Ember Watch>" && c.color == tint; }));

    actor.context.hp_percent.reset();
    actor.standard_highlight = false;
    const auto unknown = fixture.registry.frame(fixture.frame);
    REQUIRE(unknown.size() == 1);
    CHECK(text_in(unknown.front().model, name));
    CHECK(std::ranges::all_of(unknown.front().model.commands, [](const auto& c) {
        return c.kind == game::CanvasCommandKind::Text;
    }));
}

TEST_CASE("managed nameplates fill unclaimed plates after an add-on registered later") {
    Nameplates fixture;
    fixture.add(1, "Guard");
    fixture.add(2, "Scout");
    REQUIRE(fixture.settings.set("enabled", true));
    const auto addon = fixture.registry.add("other", [](const auto& frame) {
        game::NameplateCanvasModel model;
        model.token = frame.candidates[0].token;
        model.hide = true;
        return std::vector{std::move(model)};
    });
    const auto submissions = fixture.registry.frame(fixture.frame);
    REQUIRE(submissions.size() == 2);
    CHECK(submissions[0].owner == addon);
    CHECK(submissions[0].model.hide);
    CHECK(submissions[1].owner != addon);
    CHECK(text_in(submissions[1].model, "Scout"));
}

TEST_CASE("standard nameplates fade without a custom layout and wake on visible changes") {
    Nameplates fixture;
    auto& settings = fixture.settings;
    REQUIRE_FALSE(settings.boolean("enabled"));
    REQUIRE(settings.set("idle_fade", true));
    REQUIRE(settings.set_text("fade_opacity", "0"));
    REQUIRE(settings.set_text("fade_duration", "0"));
    REQUIRE(settings.set_text("fade_delay", "150"));
    REQUIRE(settings.set("fade_target", true));
    app::nameplates::FadeInput input;
    input.settings = &settings;
    app::NameplateText plate;
    plate.name = "Sentry";
    plate.lines = {"(Guard)"};
    game::PlateBox box{100, 120, 170, 152};
    const auto draw = [&](double now, std::uint64_t incarnation = 1) {
        fixture.renderer.begin_fades(now, input, false);
        plate.alpha = 0.5f; // overlap has already been applied
        fixture.renderer.apply_fade(plate, box, 7, incarnation);
        return plate.alpha;
    };
    CHECK(draw(0) == 0.5f);
    CHECK_FALSE(fixture.renderer.faded_out(7, 1));
    CHECK(draw(150) == 0);
    CHECK(fixture.renderer.faded_out(7, 1)); // so it dims no name behind it
    CHECK_FALSE(fixture.renderer.faded_out(7, 2)); // another spawn with its id
    CHECK_FALSE(fixture.renderer.faded_out(8, 1));
    box.x0 += 10;
    plate.scale = 0.6f;
    fixture.renderer.begin_fades(200, input, false); // off screen
    CHECK(draw(400) == 0);
    input.mouse_x = 140;
    input.mouse_y = 150; // inside the guild/owner line, even at zero opacity
    CHECK(draw(410) == 0.5f);
    input.mouse_x = 200;
    CHECK(draw(600) == 0.5f);
    CHECK(draw(750) == 0);
    plate.name = "1 - Sentry";
    CHECK(draw(760) == 0.5f);
    CHECK(draw(910) == 0);
    plate.lines.clear();
    CHECK(draw(920) == 0.5f);
    CHECK(draw(1070) == 0);
    plate.target = true;
    CHECK(draw(1080) == 0.5f);
    CHECK(draw(1230) == 0);
    input.target = true;
    CHECK(draw(1250) == 0.5f);
    CHECK(draw(1800) == 0.5f);
    input.target = false;
    CHECK(draw(1810) == 0.5f);
    CHECK(draw(1960) == 0);
    plate.canvas.emplace(); // an add-on's replacement owns its opacity
    CHECK(draw(1970) == 0.5f);
    plate.canvas.reset();
    CHECK(draw(1980) == 0);
    CHECK(draw(1990, 2) == 0.5f);
    REQUIRE(settings.set_text("fade_opacity", "20"));
    CHECK(draw(2200, 2) == doctest::Approx(0.1));
    input.settings = nullptr;
    CHECK(draw(2300, 2) == 0.5f);
}

TEST_CASE("managed nameplates fade per spawn, ignoring movement and the cast clock") {
    Nameplates fixture;
    fixture.add(1, "Sentry");
    fixture.add(2, "Guard");
    fixture.frame.candidates[0].token = "sentry";
    fixture.frame.candidates[1].token = "guard";
    auto& settings = fixture.settings;
    REQUIRE_FALSE(settings.boolean("idle_fade"));
    REQUIRE(settings.set("enabled", true));
    REQUIRE(settings.set("idle_fade", true));
    REQUIRE(settings.set("fade_combat", true));
    REQUIRE(settings.set_text("fade_opacity", "0"));
    REQUIRE(settings.set_text("fade_duration", "100"));
    REQUIRE(settings.set_text("fade_delay", "300"));
    auto saved = app::nameplates::Settings::import(settings.export_text());
    REQUIRE(saved);
    REQUIRE(saved->boolean("fade_hover"));
    REQUIRE(saved->number("fade_delay") == 300);
    auto& actor = fixture.frame.candidates.front();
    actor.context.casting = game::CanvasCast{142, "Guard", 10, 5000};
    app::nameplates::FadeInput input;
    input.settings = &*saved;
    bool combat = false;
    auto draw = [&](double at) {
        fixture.frame.now_ms = at;
        auto models = fixture.renderer.draw_frame(fixture.registry, fixture.frame, *saved, combat, 1);
        REQUIRE(models);
        REQUIRE(models->size() == 2);
        fixture.renderer.begin_fades(at, input, combat);
        std::array<app::NameplateText, 2> plates;
        for (std::size_t i = 0; i < plates.size(); ++i) {
            auto& plate = plates[i];
            const auto& candidate = fixture.frame.candidates[i];
            plate.canvas = std::move((*models)[i]);
            if (plate.canvas->hide) continue;
            const auto b = app::nameplate_canvas_bounds(*plate.canvas, {candidate.x, candidate.y});
            fixture.renderer.apply_fade(plate, {b.x, b.y, b.z, b.w}, candidate.spawn.id, candidate.spawn.incarnation, &candidate);
        }
        return plates;
    };
    const auto alpha = [](const auto& plate) {
        float result = 0;
        for (const auto& command : plate.canvas->drawing_commands()) result = std::max(result, command.alpha);
        return result * plate.alpha;
    };
    const auto full = alpha(draw(100).front());
    REQUIRE(full > 0);
    draw(400);
    CHECK(alpha(draw(450).front()) == doctest::Approx(full / 2));
    actor.context.casting->elapsed_ms = 410;
    actor.x += 5;
    const auto idle = draw(500);
    CHECK(alpha(idle.front()) == 0);
    actor.context.hp_percent = 50;
    draw(600);
    const auto awake = draw(700);
    CHECK(alpha(awake.front()) > 0);
    CHECK(alpha(awake.back()) == 0);
    draw(1000);
    const auto bounds = draw(1100).front().canvas->bounds;
    input.mouse_x = actor.x + bounds.x + bounds.w / 2;
    input.mouse_y = actor.y + bounds.y + bounds.h / 2;
    draw(1200);
    CHECK(alpha(draw(1300).front()) > 0);
    combat = true;
    input.mouse_x = input.mouse_y = -1;
    draw(1400);
    CHECK(alpha(draw(2000).back()) > 0);
    combat = false;
    draw(2100);
    CHECK(alpha(draw(2399).front()) > 0);
    draw(2400);
    CHECK(alpha(draw(2500).front()) == 0);

    // Look away first from the guard, then from both. Neither should wake on return.
    auto& candidates = fixture.frame.candidates;
    auto guard = candidates.back();
    candidates.pop_back();
    fixture.frame.now_ms = 2510;
    REQUIRE(fixture.renderer.draw_frame(fixture.registry, fixture.frame, *saved, combat, 1));
    fixture.renderer.begin_fades(fixture.frame.now_ms, input, combat);
    candidates.push_back(guard);
    CHECK(alpha(draw(2520).back()) == 0);
    std::vector<game::NameplateCanvasCandidate> away;
    candidates.swap(away);
    fixture.frame.now_ms = 2530;
    CHECK_FALSE(fixture.renderer.draw_frame(fixture.registry, fixture.frame, *saved, combat, 1));
    fixture.renderer.begin_fades(fixture.frame.now_ms, input, combat);
    candidates.swap(away);
    CHECK(alpha(draw(2590).front()) == 0);
    ++actor.spawn.incarnation;
    CHECK(alpha(draw(2600).front()) > 0);
    CHECK(alpha(draw(2600).back()) == 0);
    CHECK(alpha(draw(63000).back()) > 0); // A long absence expires the retained state.
    draw(63300);
    CHECK(alpha(draw(63400).back()) == 0);

    input.auto_attack = true;
    draw(63500);
    CHECK(alpha(draw(63600).back()) > 0);
    REQUIRE(saved->set("combat_only", true));
    CHECK(draw(63700).back().canvas->hide); // Auto attack applies to fading alone.
}

TEST_CASE("managed nameplate renderer leaves stock names alone until enabled") {
    Nameplates fixture;
    fixture.add(1, "Living sentry", true);
    fixture.frame.candidates.back().context.hp_percent = 0;
    CHECK(fixture.registry.frame(fixture.frame).empty());
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set("clickable", false));
    const auto submissions = fixture.registry.frame(fixture.frame);
    REQUIRE(submissions.size() == 1);
    const auto& model = submissions.front().model;
    CHECK(game::valid_canvas_model(model));
    CHECK(text_in(model, "Living sentry"));
    CHECK(text_in(model, "0%"));
    CHECK_FALSE(model.hide);
    CHECK_FALSE(model.clickable);
    CHECK_FALSE(model.through_walls);
    CHECK(model.bounds.y < 0);
    CHECK(model.bounds.h > 0);

    fixture.frame.candidates.back().context.hp_percent.reset();
    const auto unknown = fixture.registry.frame(fixture.frame);
    REQUIRE(unknown.size() == 1);
    CHECK(text_in(unknown.front().model, "Living sentry"));
    CHECK_FALSE(text_in(unknown.front().model, "0%"));
    CHECK(unknown.front().model.bounds.h < model.bounds.h);
}

TEST_CASE("applied through-walls settings reach targeted and untargeted managed world plates") {
    Nameplates fixture;
    fixture.add(1, "Guard", true);
    fixture.add(2, "Scout");
    fixture.frame.candidates[0].token = "target";
    fixture.frame.candidates[1].token = "scout";
    app::nameplates::Store store;

    const auto check = [&](bool target_option, bool target_bypasses_depth, bool scout_bypasses_depth) {
        const auto models = fixture.renderer.draw_frame(fixture.registry, fixture.frame, store.settings(), true, 1,
            [target_option](const auto& actor) {
                app::nameplates::PlateObservations observation;
                observation.target_through_walls = target_option && actor.context.target;
                return observation;
            });
        REQUIRE(models);
        REQUIRE(models->size() == 2);
        REQUIRE(models->at(0).token == "target");
        REQUIRE(models->at(1).token == "scout");
        CHECK_FALSE(models->at(0).hide);
        CHECK_FALSE(models->at(1).hide);
        CHECK(models->at(0).through_walls == target_bypasses_depth);
        CHECK(models->at(1).through_walls == scout_bypasses_depth);
    };

    REQUIRE(store.apply("NAMEPLATES1\nenabled=true\n"));
    check(false, false, false);
    REQUIRE(store.apply("NAMEPLATES1\nenabled=true\nthrough_walls=true\n"));
    check(false, true, true);
    REQUIRE(store.apply("NAMEPLATES1\nenabled=true\nthrough_walls=false\n"));
    check(false, false, false);
    check(true, true, false);
}

TEST_CASE("managed nameplates ignore maximum distance only for the current target") {
    Nameplates fixture;
    fixture.add(1, "Scout");
    fixture.add(2, "Sentry", true);
    auto& scout = fixture.frame.candidates[0].context;
    auto& sentry = fixture.frame.candidates[1].context;
    scout.distance = 60;
    sentry.distance = 600;
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set_text("max_distance", "20"));
    REQUIRE(fixture.settings.set("show_distance", true));

    const auto first = fixture.registry.frame(fixture.frame);
    REQUIRE(first.size() == 2);
    CHECK(text_in(first[0].model, "Sentry"));
    CHECK(text_in(first[0].model, "600u"));
    CHECK(first[1].model.hide);

    sentry.target = false;
    scout.target = true;
    const auto switched = fixture.registry.frame(fixture.frame);
    REQUIRE(switched.size() == 2);
    CHECK(text_in(switched[0].model, "Scout"));
    CHECK(switched[1].model.hide);

    scout.target = false;
    const auto cleared = fixture.registry.frame(fixture.frame);
    REQUIRE(cleared.size() == 2);
    CHECK(cleared[0].model.hide);
    CHECK(cleared[1].model.hide);
}

TEST_CASE("managed nameplate renderer respects target exception and independent plate-type visibility") {
    Nameplates fixture;
    fixture.add(1, "Warder");
    fixture.frame.candidates.back().spawn.owner = 30;
    fixture.frame.candidates.back().context.hp_percent = 100;
    fixture.add(2, "Full target", true);
    fixture.frame.candidates.back().context.hp_percent = 100;
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set("injured_only", true));
    const auto injured = fixture.registry.frame(fixture.frame);
    REQUIRE(injured.size() == 2);
    CHECK(injured[0].candidate_index == 1);
    CHECK(text_in(injured[0].model, "100%"));
    CHECK(injured[1].candidate_index == 0);
    CHECK(injured[1].model.hide);

    REQUIRE(fixture.settings.set("injured_only", false));
    REQUIRE(fixture.settings.set("show_npcs", false));
    const auto pets = fixture.registry.frame(fixture.frame);
    REQUIRE(pets.size() == 2);
    CHECK(pets[0].model.hide);
    CHECK_FALSE(pets[1].model.hide);
    CHECK(text_in(pets[1].model, "Warder"));
}

TEST_CASE("managed nameplate renderer lays out the measured cast clock and pet header separately") {
    Nameplates fixture;
    fixture.add(1, "Casting sentry", true);
    fixture.frame.candidates.back().context.hp_percent = 64;
    fixture.frame.candidates.back().context.casting = game::CanvasCast{10, "Rockfall", 600, 2400};
    fixture.add(2, "Warder");
    fixture.frame.candidates.back().spawn.owner = 30;
    fixture.frame.candidates.back().context.hp_percent = 76;
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set_text("plate_layout", "clock"));
    REQUIRE(fixture.settings.set("pet_override", true));
    REQUIRE(fixture.settings.set_text("pet_plate_layout", "warder"));
    const auto models = fixture.registry.frame(fixture.frame);
    REQUIRE(models.size() == 2);
    CHECK(text_in(models[0].model, "Rockfall"));
    CHECK(text_in(models[0].model, "1.8s"));
    CHECK_FALSE(text_in(models[0].model, "Rockfall 1.8s"));
    CHECK(text_in(models[1].model, "PET"));
    CHECK(text_in(models[1].model, "76%"));
    CHECK_FALSE(text_in(models[1].model, "Rockfall"));

    const auto& pet = models[1].model;
    const auto find = [&](auto matches) {
        return std::find_if(pet.commands.begin(), pet.commands.end(), matches);
    };
    const auto shell = find([](const auto& c) {
        return c.kind == game::CanvasCommandKind::RectFilled && c.color == 0x122927;
    });
    const auto badge = find([](const auto& c) {
        return c.kind == game::CanvasCommandKind::RectFilled && c.color == 0x9bdec9;
    });
    const auto rail = find([](const auto& c) {
        return c.kind == game::CanvasCommandKind::Rect && c.color == 0x548a7f;
    });
    const auto tag = find([](const auto& c) { return c.text == "PET"; });
    const auto stat = find([](const auto& c) { return c.text == "76%"; });
    const auto name = find([](const auto& c) { return c.text == "Warder" && c.color == 0xe5f8ee; });
    REQUIRE(shell != pet.commands.end());
    REQUIRE(badge != pet.commands.end());
    REQUIRE(rail != pet.commands.end());
    REQUIRE(tag != pet.commands.end());
    REQUIRE(stat != pet.commands.end());
    REQUIRE(name != pet.commands.end());
    CHECK(badge->x0 == shell->x0);
    CHECK(badge->y0 == shell->y0);
    CHECK(badge->y1 == shell->y1);
    CHECK(tag->x < badge->x1);
    CHECK(stat->x < badge->x1);
    CHECK(tag->y < stat->y);
    CHECK(name->x > badge->x1);
    CHECK(rail->x0 > badge->x1);
    CHECK(rail->y1 < shell->y1);
}

TEST_CASE("rich nameplate layouts draw distinct artwork and only display observed values") {
    Nameplates fixture;
    fixture.add(1, "Sentry");
    auto& context = fixture.frame.candidates[0].context;
    context.hp_percent = 42;
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set("highlight_aggro", true));
    REQUIRE(fixture.settings.set_text("aggro_threshold", "85"));
    REQUIRE(fixture.settings.set_text("aggro_color", "16219011"));

    struct Artwork {
        std::string_view layout;
        std::uint32_t color;
        game::CanvasCommandKind kind;
    };
    constexpr Artwork artwork[]{
        {"vanguard", 0x834c3c, game::CanvasCommandKind::TriangleFilled},
        {"beacon", 0xab966b, game::CanvasCommandKind::Circle},
        {"blackglass", 0xab75d7, game::CanvasCommandKind::TriangleFilled}
    };
    for (const auto& [layout, color, kind] : artwork) {
        CAPTURE(layout);
        REQUIRE(fixture.settings.set_text("plate_layout", layout));
        const auto models = fixture.registry.frame(fixture.frame);
        REQUIRE(models.size() == 1);
        const auto& model = models.front().model;
        CHECK(game::valid_canvas_model(model));
        CHECK(text_in(model, "Sentry"));
        CHECK(text_in(model, "42%"));
        CHECK(std::ranges::any_of(model.commands, [&](const auto& c) {
            return c.kind == kind && c.color == color;
        }));
        CHECK_FALSE(std::ranges::any_of(model.commands, [](const auto& c) { return c.color == 0xf77b83; }));
    }

    context.hp_percent.reset();
    context.aggro_percent = 92;
    REQUIRE(fixture.settings.set("show_aggro", true));
    REQUIRE(fixture.settings.set_text("smoothing_ms", "0"));
    const auto missing_hp = fixture.registry.frame(fixture.frame);
    REQUIRE(missing_hp.size() == 1);
    const auto& model = missing_hp.front().model;
    CHECK(game::valid_canvas_model(model));
    CHECK_FALSE(text_in(model, "42%"));
    CHECK_FALSE(text_in(model, "0%"));
    CHECK(text_in(model, "92%"));
    CHECK(std::ranges::any_of(model.commands, [](const auto& c) {
        return c.kind == game::CanvasCommandKind::Line && c.color == 0xf77b83;
    }));
}

TEST_CASE("nameplate native frames reuse measurements without changing owned previews") {
    Nameplates fixture;
    fixture.add(1, "Crypt Channeler");
    auto& actor = fixture.frame.candidates.front();
    actor.token = "frame:1:0";
    actor.context.hp_percent = 67;
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set_text("plate_layout", "blackglass"));
    REQUIRE(fixture.settings.set_text("width", "200"));

    int measurements = 0;
    float glyph_width = 0.4f;
    fixture.registry.set_measure([&](std::string_view text, float size, int) {
        ++measurements;
        const auto width = static_cast<float>(text.size()) * size * glyph_width;
        return game::CanvasTextMetrics{width, size, 0, 0, width, size};
    });
    const auto preview = fixture.renderer.draw(fixture.registry, fixture.frame, fixture.settings, true);
    REQUIRE(preview);
    REQUIRE(preview->size() == 1);
    REQUIRE(text_in(preview->front(), "Crypt Channeler"));
    REQUIRE(preview->front().frame_commands.empty());

    measurements = 0;
    const auto frame = fixture.renderer.draw_frame(fixture.registry, fixture.frame, fixture.settings, true, 1);
    REQUIRE(frame);
    REQUIRE(frame->size() == 1);
    const auto cold_measurements = measurements;
    CHECK(cold_measurements > 0);
    CHECK(frame->front().commands.empty());
    REQUIRE(game::valid_canvas_model(frame->front()));
    CHECK(frame->front().drawing_commands().size() == preview->front().commands.size());

    measurements = 0;
    const auto warm = fixture.renderer.draw_frame(fixture.registry, fixture.frame, fixture.settings, true, 1);
    REQUIRE(warm);
    CHECK(measurements < cold_measurements);

    measurements = 0;
    glyph_width = 0.46f;
    actor.context.name = actor.spawn.name = "Lookout";
    const auto refreshed = fixture.renderer.draw_frame(fixture.registry, fixture.frame, fixture.settings, true, 2);
    REQUIRE(refreshed);
    REQUIRE(refreshed->size() == 1);
    CHECK(measurements >= cold_measurements);
    CHECK(std::ranges::any_of(refreshed->front().drawing_commands(), [](const auto& command) {
        return command.kind == game::CanvasCommandKind::Text && command.text == "Lookout";
    }));
    CHECK(text_in(preview->front(), "Crypt Channeler"));
    CHECK_FALSE(text_in(preview->front(), "Lookout"));
}

TEST_CASE("managed nameplates query server status only for current NPCs and pets") {
    struct Status final : game::ServerExtension {
        mutable int queries = 0;
        mutable std::uint32_t id = 0;
        mutable std::uint64_t incarnation = 0;
        std::uint32_t nameplate_status(const net::GameConnection&, std::uint32_t spawn_id,
                                       std::uint64_t identity) const override {
            if (spawn_id) {
                ++queries;
                id = spawn_id;
                incarnation = identity;
            }
            return game::kNameplateMezzed;
        }
    };
    auto status = std::make_shared<Status>();
    net::ConnectionOptions options;
    options.plugins = status;
    mq_test::World fixture("managed_nameplate_status", options);
    auto& conn = *fixture.conn;
    auto& world = net::GameConnectionTestAccess::world(conn);
    app::nameplates::Settings settings;
    const auto candidate = [&](std::uint32_t id) {
        game::NameplateCanvasCandidate actor;
        app::fill_nameplate_canvas_candidate(actor, conn, world.spawns.at(id), "caption", 20);
        return actor;
    };
    const auto observed = [&](const auto& actor) {
        return app::nameplates::observe(conn, false, settings, actor).server_status;
    };
    const auto npc = candidate(10);
    CHECK(observed(npc) == game::kNameplateMezzed);
    CHECK(status->id == 10);
    CHECK(status->incarnation == npc.spawn.incarnation);
    world.spawns.at(11).pet_owner_id = world.player_id;
    CHECK(observed(candidate(11)) == game::kNameplateMezzed);
    CHECK(status->id == 11);
    CHECK(status->queries == 2);

    CHECK(observed(candidate(world.player_id)) == 0);
    CHECK(observed(candidate(12)) == 0); // group mate
    CHECK(observed(candidate(13)) == 0); // corpse
    world.spawns.at(11).mercenary = true;
    CHECK(observed(candidate(11)) == 0);
    ++world.spawns.at(10).incarnation;
    CHECK(observed(npc) == 0);
    REQUIRE(settings.set("server_indicators_awareness", false));
    REQUIRE(settings.set("server_indicators_status", false));
    CHECK(observed(candidate(10)) == 0);
    CHECK(status->queries == 2);
}

TEST_CASE("managed nameplates show independent detection and crowd control badges on the current frame") {
    Nameplates fixture;
    fixture.add(1, "Lookout", true);
    auto& actor = fixture.frame.candidates.front();
    actor.token = "status";
    actor.context.hp_percent = 70;
    REQUIRE(fixture.settings.set("enabled", true));
    REQUIRE(fixture.settings.set_text("badge_position", "right"));
    REQUIRE(fixture.settings.set_text("badge_scale", "1.25"));
    REQUIRE(fixture.settings.set_text("concealment_display", "Off"));
    app::nameplates::PlateObservations sample;
    const auto check = [&](bool eye, bool dove, bool zzz) {
        const auto models = fixture.renderer.draw_frame(fixture.registry, fixture.frame, fixture.settings, true, 1,
            [&](const auto&) { return sample; });
        REQUIRE(models);
        REQUIRE(models->size() == 1);
        const auto& model = models->front();
        REQUIRE(game::valid_canvas_model(model));
        const auto commands = model.drawing_commands();
        const auto badge = [&](std::string_view label, game::CanvasCommandKind shape, std::uint32_t color, bool shown) {
            CAPTURE(label);
            CHECK(std::ranges::any_of(commands, [&](const auto& c) {
                return c.kind == game::CanvasCommandKind::Text && c.text == label;
            }) == shown);
            CHECK(std::ranges::any_of(commands, [&](const auto& c) {
                const auto x = shape == game::CanvasCommandKind::CircleFilled ? c.x : c.x0;
                return c.kind == shape && c.color == color && x > 0;
            }) == shown);
        };
        badge("Sees your invis", game::CanvasCommandKind::CircleFilled, 0xffc857, eye);
        badge("Pacified", game::CanvasCommandKind::TriangleFilled, 0x74deff, dove);
        badge("Mezzed", game::CanvasCommandKind::Line, 0xd89bff, zzz);
    };
    check(false, false, false);
    sample.server_status = game::kNameplateDetectsInvis | game::kNameplatePacified | game::kNameplateMezzed;
    check(true, true, true);
    REQUIRE(fixture.settings.set_text("plate_layout", "classic_health"));
    check(true, true, true);
    REQUIRE(fixture.settings.set("server_indicators_awareness", false));
    check(false, true, true);
    REQUIRE(fixture.settings.set("server_indicators_status", false));
    check(false, false, false);
    REQUIRE(fixture.settings.set("server_indicators_awareness", true));
    check(true, false, false);
    REQUIRE(fixture.settings.set("server_indicators_status", true));
    sample.server_status = game::kNameplateMezzed;
    check(false, false, true);
    sample.server_status = game::kNameplatePacified;
    check(false, true, false);
    sample.server_status = 0;
    check(false, false, false);
}

TEST_CASE("managed nameplate observations use current self and target buffs from the stock client") {
    mq_test::World fixture("managed_nameplate_observations");
    auto& conn = *fixture.conn;
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "1000"}, {1, "Slow example"}, {83, "0"}}) + "\n" +
                         mq_test::spell_line({{0, "1001"}, {1, "Healing example"}, {83, "1"}})) == 2);
    conn.set_spell_table_for_test(table);
    conn.set_own_hp_items(250, 250);
    auto& world = net::GameConnectionTestAccess::world(conn);
    auto& spells = net::GameConnectionTestAccess::spells(conn);
    world.target_id = 10;
    spells.target_buffs_entity = 10;
    game::BuffSlot current;
    current.spell = 1000;
    current.tics = 10;
    current.received_ms = net::GameConnection::now_ms();
    auto expired = current;
    expired.received_ms -= 120000;
    auto beneficial = current;
    beneficial.spell = 1001;
    spells.target_buffs = {{0, expired}, {1, beneficial}, {2, current}};
    spells.buffs[0] = current;

    app::nameplates::Settings settings;
    REQUIRE(settings.set("show_auras", true));
    const auto reading = [&](std::uint32_t id) {
        game::NameplateCanvasCandidate candidate;
        app::fill_nameplate_canvas_candidate(candidate, conn, world.spawns.at(id), "caption", 20);
        return app::nameplates::observe(conn, false, settings, candidate);
    };
    REQUIRE(reading(10).aura_count == 1);
    CHECK(reading(10).auras[0].label == "Slow example");
    CHECK_FALSE(reading(10).max_hp.has_value());
    const auto self = reading(world.player_id);
    CHECK(self.aura_count == 1);
    REQUIRE(self.max_hp);
    CHECK(*self.max_hp == static_cast<double>(conn.own_hp().max));
    CHECK(reading(12).aura_count == 0);
    spells.target_buffs_entity = 12;
    CHECK(reading(10).aura_count == 0);

    REQUIRE(settings.set_text("aura_mode", "whitelist"));
    REQUIRE(settings.set_text("aura_names", " unknown, SLOW "));
    CHECK(reading(world.player_id).aura_count == 1);
    REQUIRE(settings.set_text("aura_names", "not present"));
    CHECK(reading(world.player_id).aura_count == 0);
}
} // namespace
