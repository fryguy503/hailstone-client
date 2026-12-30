#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "render/zone_draw_plan.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

ZoneDraw draw(ZonePass pass, std::uint32_t mode = zone_mode::kClassic, ZoneLiquid liquid = ZoneLiquid::None) {
    ZoneDraw d;
    d.pass = pass;
    d.mode = mode;
    d.liquid = liquid;
    d.frame_slots = {1};
    return d;
}

ZoneChunk chunk(std::uint32_t d, std::uint32_t first, std::uint32_t count, float x, std::uint32_t instance = 0) {
    ZoneChunk c;
    c.draw = d;
    c.first_index = first;
    c.index_count = count;
    c.box_min = {x, -1, -1};
    c.box_max = {x + 1, 1, 1};
    c.instance = instance;
    return c;
}

} // namespace

TEST_CASE("Zone draw plan: each phase takes its draws, the modern water first in the translucent one") {
    std::vector<ZoneDraw> draws{draw(ZonePass::Opaque), draw(ZonePass::Blended, zone_mode::kWldDetail),
                                draw(ZonePass::Opaque, zone_mode::kWater, ZoneLiquid::Water),
                                draw(ZonePass::Blended), draw(ZonePass::Additive)};
    draws[0].flame = true;
    const std::vector<const ZoneDraw*> water{&draws[2]};
    std::vector<const ZoneDraw*> order;
    zone_phase_order(draws, water, ZonePhase::Opaque, true, false, order);
    CHECK((order == std::vector<const ZoneDraw*>{&draws[0], &draws[1]})); // the ground's detail pass with the opaque
    zone_phase_order(draws, water, ZonePhase::Translucent, true, false, order);
    CHECK((order == std::vector<const ZoneDraw*>{&draws[2], &draws[3], &draws[4]}));
    zone_phase_order(draws, water, ZonePhase::Opaque, false, true, order); // classic: the water is opaque
    CHECK((order == std::vector<const ZoneDraw*>{&draws[1], &draws[2]}));
    CHECK(zone_pipeline_pass(draws[2], true) == ZonePass::Blended);
    CHECK(zone_pipeline_pass(draws[2], false) == ZonePass::Opaque);
}

TEST_CASE("Zone draw plan: the classic phases split the draws at the Opaque pass, the background between them") {
    std::vector<ZoneDraw> draws{draw(ZonePass::Opaque),
                                draw(ZonePass::Blended, zone_mode::kWldDetail),
                                draw(ZonePass::Blended, zone_mode::kClassic),
                                draw(ZonePass::Blended, zone_mode::kWldDetail),
                                draw(ZonePass::Additive)};
    draws[0].flame = true;
    std::vector<const ZoneDraw*> all, solid, rest, joined;
    zone_phase_order(draws, {}, ZonePhase::All, false, false, all);
    zone_phase_order(draws, {}, ZonePhase::ClassicSolid, false, false, solid);
    zone_phase_order(draws, {}, ZonePhase::ClassicRest, false, false, rest);
    CHECK((all == std::vector<const ZoneDraw*>{&draws[0], &draws[1], &draws[2], &draws[3], &draws[4]}));
    CHECK((solid == std::vector<const ZoneDraw*>{&draws[0]}));
    for (const ZoneDraw* d : solid) CHECK(d->pass == ZonePass::Opaque);
    CHECK((rest == std::vector<const ZoneDraw*>{&draws[1], &draws[2], &draws[3], &draws[4]}));
    joined = solid;
    joined.insert(joined.end(), rest.begin(), rest.end());
    CHECK(joined == all);
    // A flame left to the fire renderer is in neither phase.
    zone_phase_order(draws, {}, ZonePhase::All, false, true, all);
    zone_phase_order(draws, {}, ZonePhase::ClassicSolid, false, true, solid);
    zone_phase_order(draws, {}, ZonePhase::ClassicRest, false, true, rest);
    CHECK((all == std::vector<const ZoneDraw*>{&draws[1], &draws[2], &draws[3], &draws[4]}));
    CHECK(solid.empty());
    for (const ZoneDraw* d : rest) CHECK(d != &draws[0]);
    CHECK((rest == all));
}

TEST_CASE("Zone draw plan: neighbouring chunks in view join into one run, and placements into instances") {
    ZoneDraw d = draw(ZonePass::Opaque);
    d.first_chunk = 0;
    d.chunk_count = 4;
    d.box_min = {0, -1, -1};
    d.box_max = {4, 1, 1};
    std::vector<ZoneChunk> chunks{chunk(0, 0, 3, 0), chunk(0, 3, 6, 1), chunk(0, 9, 3, 2), chunk(0, 12, 3, 3)};
    std::vector<ZoneRun> runs;
    const auto keep = [](const ZoneChunk& c) { return c.box_min.x != 2.0f; }; // the third out of view
    zone_draw_runs(d, chunks, {}, {}, keep, [&](const ZoneRun& r) { runs.push_back(r); });
    REQUIRE(runs.size() == 2);
    CHECK(runs[0].first_index == 0);
    CHECK(runs[0].index_count == 9);
    CHECK(runs[1].first_index == 12);
    CHECK(runs[1].triangles() == 1);

    // An instanced model: one range of indices, neighbouring placements.
    chunks = {chunk(0, 0, 6, 0, 1), chunk(0, 0, 6, 1, 2), chunk(0, 0, 6, 2, 4), chunk(0, 0, 6, 3, 5)};
    runs.clear();
    zone_draw_runs(d, chunks, {}, {}, [](const ZoneChunk&) { return true; }, [&](const ZoneRun& r) { runs.push_back(r); });
    REQUIRE(runs.size() == 2);
    CHECK(runs[0].instance == 1);
    CHECK(runs[0].instance_count == 2);
    CHECK(runs[1].instance == 4);
    CHECK(runs[1].triangles() == 4);
}

TEST_CASE("Zone draw plan: the cut-outs' runs go into bands by distance, neighbours in a band joined") {
    std::vector<ZoneDraw> draws{draw(ZonePass::Opaque), draw(ZonePass::Opaque)};
    std::vector<ZoneChunk> chunks{chunk(0, 0, 3, 900), chunk(0, 3, 3, 10),  chunk(0, 6, 3, 20),
                                  chunk(0, 9, 3, 200), chunk(0, 12, 3, 30), chunk(1, 15, 3, 40),
                                  chunk(1, 18, 3, -500)};
    draws[0].chunk_count = 5;
    draws[1].first_chunk = 5;
    draws[1].chunk_count = 2;
    ZoneBandRuns bands;
    std::vector<std::uint32_t> kept;
    for (const auto& d : draws)
        zone_band_runs(d, chunks, {}, {}, glm::vec3(0.0f), [&](const ZoneChunk& c) {
            if (c.index_count != 0) kept.push_back(c.first_index); // each chunk is asked about once
            return c.first_index != 12;
        }, bands);
    CHECK(kept == std::vector<std::uint32_t>{0, 3, 6, 9, 12, 15, 18});
    REQUIRE(bands[0].size() == 2);
    CHECK(bands[0][0].draw == &draws[0]);
    CHECK(bands[0][0].run.first_index == 3);
    CHECK(bands[0][0].run.index_count == 6);
    CHECK(bands[0][1].draw == &draws[1]); // end to end in the buffer, but another material
    CHECK(bands[0][1].run.first_index == 15);
    REQUIRE(bands[1].size() == 1);
    CHECK(bands[1][0].run.first_index == 9);
    REQUIRE(bands[2].size() == 1);
    CHECK(bands[2][0].run.first_index == 18);
    REQUIRE(bands[3].size() == 1);
    CHECK(bands[3][0].run.first_index == 0);
    ZoneChunk around = chunk(0, 0, 3, -1);
    CHECK(zone_cutout_band(around, glm::vec3(0.0f)) == 0); // the eye inside its box
}

TEST_CASE("Zone draw plan: a ground block at a coarser level draws that level's indices") {
    ZoneDraw d = draw(ZonePass::Opaque);
    d.first_chunk = 0;
    d.chunk_count = 3;
    d.box_min = {0, -1, -1};
    d.box_max = {3, 1, 1};
    std::vector<ZoneChunk> chunks{chunk(0, 0, 60, 0), chunk(0, 60, 60, 1), chunk(0, 120, 60, 2)};
    // The first two are ground blocks 0 and 1, their level 1 and 2 indices after the draw's; the third is no ground.
    chunks[0].cell = 0;
    chunks[0].coarse = {IndexRange{180, 30}, IndexRange{240, 6}};
    chunks[1].cell = 1;
    chunks[1].coarse = {IndexRange{210, 30}, IndexRange{246, 6}};
    std::vector<ZoneRun> runs;
    std::vector<const ZoneChunk*> asked;
    const auto keep = [&](const ZoneChunk& c) {
        asked.push_back(&c);
        return true;
    };
    const auto plan = [&](std::span<const std::uint8_t> levels) {
        runs.clear();
        asked.clear();
        ZoneLod lod;
        lod.ground_levels = levels;
        zone_draw_runs(d, chunks, lod, {}, keep, [&](const ZoneRun& r) { runs.push_back(r); });
    };
    // No levels given (the draw-list modules): level 0 in one run.
    plan({});
    REQUIRE(runs.size() == 1);
    CHECK(runs[0].index_count == 180);
    // Neighbouring blocks at one level join.
    const std::vector<std::uint8_t> same{1, 1}, mixed{2, 0};
    plan(same);
    REQUIRE(runs.size() == 2);
    CHECK(runs[0].first_index == 180);
    CHECK(runs[0].index_count == 60);
    CHECK(runs[1].first_index == 120);
    // The predicate is given the chunks themselves after the draw's box: the pre-pass takes their numbers from them.
    REQUIRE(asked.size() == 4);
    for (std::size_t i = 0; i < chunks.size(); ++i) CHECK(asked[i + 1] == &chunks[i]);
    plan(mixed);
    REQUIRE(runs.size() == 2);
    CHECK(runs[0].first_index == 240);
    CHECK(runs[0].index_count == 6);
    CHECK(runs[1].first_index == 60);
    CHECK(runs[1].index_count == 120);
}

TEST_CASE("Zone draw plan: blended chunks go back to front with either depth convention") {
    ZoneDraw d = draw(ZonePass::Blended);
    d.first_chunk = 0;
    d.chunk_count = 3;
    d.box_min = {-1, -1, -30};
    d.box_max = {1, 1, -1};
    std::vector<ZoneChunk> chunks;
    for (float z : {-5.0f, -25.0f, -15.0f}) {
        ZoneChunk c = chunk(0, static_cast<std::uint32_t>(chunks.size()) * 3, 3, -0.5f);
        c.box_min.z = z - 1;
        c.box_max.z = z + 1;
        chunks.push_back(c);
    }
    // Looking down -z from the origin.
    const glm::mat4 view = glm::lookAt(glm::vec3(0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
    const glm::mat4 conventional = glm::perspective(1.0f, 1.0f, 0.5f, 100.0f) * view;
    glm::mat4 reversed = conventional;
    // Reversed: z' = w - z, so near is 1 and far 0.
    reversed = glm::mat4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 1, 1) * conventional;
    for (const bool flip : {false, true}) {
        const glm::mat4& vp = flip ? reversed : conventional;
        std::vector<ZoneAlphaChunk> alpha;
        zone_alpha_chunks(d, chunks, frustum_from(conventional), vp, flip, {}, alpha);
        zone_sort_alpha_chunks(alpha);
        REQUIRE(alpha.size() == 3);
        CHECK(alpha[0].index == 1); // -25, the farthest
        CHECK(alpha[1].index == 2);
        CHECK(alpha[2].index == 0);
    }
}

TEST_CASE("Zone draw plan: flags and push blocks, the shadow layers' draws") {
    ZoneDraw water = draw(ZonePass::Opaque, zone_mode::kWater, ZoneLiquid::Water);
    water.fog = false;
    water.multipass = true;
    using namespace zone_flags;
    CHECK(zone_draw_flags(water, false, kWaterCopies) == (kNoFog | kMultiPass | kWaterSurface | kWaterCopies));
    CHECK((zone_draw_flags(water, true, 0) & (kUnlit | kMultiPass)) == kUnlit); // the full-bright view

    ZoneDraw tree = draw(ZonePass::Opaque);
    tree.frame_slots = {3, 4};
    tree.frame_delay_ms = 100;
    tree.lod = {10.0f, 50.0f, 0, 2};
    tree.height_slot = 7;
    const ZonePush pc = zone_push(tree, 0, 150, 2.0f, false);
    CHECK(pc.tex.x == 4); // the second frame at 150 ms
    CHECK((pc.tex2.z & kLodFading) != 0);
    CHECK(pc.extra3.x == doctest::Approx(20.0f));
    CHECK(pc.params.w == 0.0f); // no relief
    CHECK(zone_push(tree, 0, 0, 1.0f, true).params.w == 7.0f);

    CHECK_FALSE(zone_shadow_solid(kWaterLayer));
    CHECK(zone_shadow_draw(water, kWaterLayer));
    CHECK_FALSE(zone_shadow_draw(water, 0));
    ZoneDraw cut = draw(ZonePass::Opaque);
    cut.alpha_ref = 0.5f;
    CHECK(zone_shadow_draw(cut, 0));            // textured: its alpha test
    CHECK_FALSE(zone_shadow_draw(cut, kCoverLayer)); // the cover map keeps to solid things
    CHECK_FALSE(zone_shadow_draw(draw(ZonePass::Opaque), 0)); // untextured: ZoneBuild::solid
    CHECK(zone_shadow_push(&cut, 2, 0).params.x == 0.5f);
    CHECK(zone_shadow_push(nullptr, 2, 0).tex2.w == 2);
}

TEST_CASE("Zone draw plan: the sun casters that move, and those that sway only with wind") {
    std::vector<ZoneChunk> chunks{chunk(0, 0, 3, 0.0f), chunk(1, 3, 3, 10.0f), chunk(1, 6, 3, 20.0f),
                                  chunk(2, 9, 3, 30.0f), chunk(3, 12, 3, 40.0f)};
    chunks[2].sways = true;
    chunks[3].sways = true;
    ZoneDraw solid = draw(ZonePass::Opaque);
    solid.first_chunk = 0;
    solid.chunk_count = 1;
    std::vector<ZoneDraw> draws{draw(ZonePass::Opaque), draw(ZonePass::Opaque), draw(ZonePass::Opaque)};
    draws[0].first_chunk = 1; // an animated object's parts, textured: chunks 1 and 2
    draws[0].chunk_count = 2;
    draws[0].moving = true;
    draws[0].alpha_ref = 0.5f;
    draws[1].first_chunk = 3; // untextured (its chunks are solid's): left out here
    draws[1].chunk_count = 1;
    draws[2].first_chunk = 4; // casts nothing
    draws[2].chunk_count = 1;
    draws[2].pass = ZonePass::Blended;
    const auto casters = zone_moving_casters(solid, draws, chunks);
    REQUIRE(casters.moving.size() == 2); // a moving draw's chunks move, swaying or not
    CHECK(casters.swaying.empty());
    // A box round x from `from` to `to` (an orthographic view of it).
    const auto view = [](float from, float to) {
        return frustum_from(glm::ortho(from, to, -5.0f, 5.0f, -5.0f, 5.0f));
    };
    const glm::vec4 calm(0.0f), windy(0.0f, 0.0f, 1.0f, 0.0f);
    CHECK(casters.in(view(9.0f, 12.0f), calm));
    CHECK_FALSE(casters.in(view(-3.0f, 2.0f), windy)); // the still solid block
    CHECK(casters.motion(view(9.0f, 12.0f), calm) == ShadowMotion::Busy);
    CHECK(casters.motion(view(-3.0f, 2.0f), windy) == ShadowMotion::None);

    chunks[0].sways = true; // a swaying plant among the solid casters
    const auto plants = zone_moving_casters(solid, draws, chunks);
    REQUIRE(plants.swaying.size() == 1);
    CHECK_FALSE(plants.in(view(-3.0f, 2.0f), calm));
    CHECK(plants.in(view(-3.0f, 2.0f), windy));
    // For the kept cascades (both renderers): plants alone sway, a moving part with them is busy.
    CHECK(plants.motion(view(-3.0f, 2.0f), calm) == ShadowMotion::None);
    CHECK(plants.motion(view(-3.0f, 2.0f), windy) == ShadowMotion::Sway);
    CHECK(plants.motion(view(-3.0f, 12.0f), windy) == ShadowMotion::Busy);
}

TEST_CASE("Zone draw plan: the depth pre-pass takes the opaque draws, the solid ones in a round of their own") {
    ZoneDraw ground = draw(ZonePass::Opaque);
    ZoneDraw leaves = draw(ZonePass::Opaque);
    leaves.alpha_ref = 0.5f;
    ZoneDraw tree = draw(ZonePass::Opaque);
    tree.lod.far = 300.0f; // a fading level of detail decides discards
    const ZoneDraw glass = draw(ZonePass::Blended);
    const ZoneDraw water = draw(ZonePass::Opaque, zone_mode::kWater, ZoneLiquid::Water);
    ZoneDraw flame = draw(ZonePass::Opaque);
    flame.flame = true;
    ZoneDraw distant = draw(ZonePass::Opaque);
    distant.distant = true;
    CHECK(zone_in_prepass_round(ground, true, false, false, false));
    CHECK_FALSE(zone_in_prepass_round(ground, false, false, false, false));
    CHECK(zone_in_prepass_round(leaves, false, false, false, false));
    CHECK(zone_in_prepass_round(tree, false, false, false, false));
    // The isometric camera's cut decides discards everywhere: nothing is solid.
    CHECK(zone_in_prepass_round(ground, false, true, false, false));
    CHECK_FALSE(zone_in_prepass_round(ground, true, true, false, false));
    for (const bool solid : {true, false}) {
        CHECK_FALSE(zone_in_prepass_round(glass, solid, false, false, false));
        CHECK_FALSE(zone_in_prepass_round(water, solid, false, false, false));
    }
    // A flame the fire renderer draws, and the land round the zone where its colour is not drawn: neither.
    CHECK(zone_in_prepass_round(flame, true, false, false, false));
    CHECK_FALSE(zone_in_prepass_round(flame, true, false, true, false));
    CHECK_FALSE(zone_in_prepass_round(distant, true, false, false, false));
    CHECK(zone_in_prepass_round(distant, true, false, false, true));
    CHECK(zone_depth_is_solid(std::numeric_limits<float>::quiet_NaN(), false, false));
    // The colour after the characters only over the pre-pass, and not where details blend over the background.
    CHECK(zone_colour_after_opaque(true, false));
    CHECK_FALSE(zone_colour_after_opaque(true, true));
    CHECK_FALSE(zone_colour_after_opaque(false, false));
}

TEST_CASE("Tree groups skip hidden stands without losing individual fades or exact shadows") {
    ZoneDraw trees = draw(ZonePass::Opaque);
    trees.first_chunk = 1;
    trees.chunk_count = 4;
    trees.box_min = {0, -1, -1};
    trees.box_max = {4000, 1, 1};
    trees.lod = {0, 1500, 1, 3};
    trees.groves = {{{0, -1, -1}, {501, 1, 1}, 2}, {{1510, -1, -1}, {2001, 1, 1}, 4}};
    const std::array chunks{ZoneChunk{}, chunk(0, 0, 3, 10, 1), chunk(0, 0, 3, 500, 2),
                            chunk(0, 0, 3, 1510, 3), chunk(0, 0, 3, 2000, 4)};
    std::vector<std::uint32_t> seen;
    int tested = 0;
    auto walk = [&](LodPick pick, float min_x) {
        seen.clear();
        tested = 0;
        zone_shown_chunks(trees, chunks, {}, pick, [&](const ZoneChunk& c) {
            if (c.index_count) ++tested;
            return c.box_max.x >= min_x;
        }, [&](const ZoneChunk&, const ZoneRun& run) { seen.push_back(run.instance); });
    };
    walk(kSceneLod, 1000);
    CHECK(tested == 1);
    CHECK(seen == std::vector<std::uint32_t>{3});
    walk(kPointShadowLod, 0);
    CHECK((seen == std::vector<std::uint32_t>{1, 2, 3, 4}));
}
