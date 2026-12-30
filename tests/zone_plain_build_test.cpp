#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

#include "render/zone_draw_plan.h"
#include "render/zone_plain_build.h"

using namespace hailstone::render;

namespace {

int g_handle_storage[2];

template <typename Handle>
Handle fake_handle(int index) {
    return reinterpret_cast<Handle>(&g_handle_storage[index]);
}

} // namespace

TEST_CASE("Zone plain build: module names follow the kind and steady") {
    using namespace zone_plain;
    CHECK(module_name(Kind::Opaque, true) == "steady_plain_zone.frag.spv");
    CHECK(module_name(Kind::Equal, false) == "plain_zone.frag.spv");
    CHECK(module_name(Kind::Solid, false) == "plain_zone_light.frag.spv");
    CHECK(module_name(Kind::SolidEqual, true) == "plain_zone_light.frag.spv");
    CHECK(module_name(Kind::LightRead, false) == "plain_zone.frag.spv");
    CHECK(module_name(Kind::LightOnly, true) == "plain_zone_light.frag.spv");
    CHECK(module_name(Kind::ClassicOpaque, false) == "classic_zone.frag.spv");
    CHECK(module_name(Kind::ClassicOpaque, true) == "classic_zone.frag.spv");
}

TEST_CASE("Zone plain build: pick falls back to the base, take empties the table") {
    using namespace zone_plain;
    const VkPipeline base = fake_handle<VkPipeline>(0);
    const VkPipeline variant = fake_handle<VkPipeline>(1);
    Table table;
    CHECK(table.pick(Kind::Equal, true, base) == base);
    CHECK(table.pick(Kind::Equal, false, base) == base);
    table.at[static_cast<unsigned>(Kind::Equal)] = variant;
    CHECK(table.pick(Kind::Equal, true, base) == variant);
    CHECK(table.pick(Kind::Equal, false, base) == base);
    CHECK(table.pick(Kind::Solid, true, base) == base);
    CHECK(table.pick(Kind::ClassicOpaque, true, base) == base);
    std::vector<VkPipeline> into;
    table.take(into);
    REQUIRE(into.size() == 1u);
    CHECK(into[0] == variant);
    CHECK(table.at[static_cast<unsigned>(Kind::Equal)] == VK_NULL_HANDLE);
    CHECK(table.pick(Kind::Equal, true, base) == base);
}

TEST_CASE("Zone plain build: the plain build's question") {
    using namespace zone_plain;
    const glm::vec4 clear_weather{0.0f, 0.0f, 0.0f, 0.0f};
    const auto push = [] {
        ZonePush pc{};
        pc.tex2 = glm::uvec4{0};
        pc.params = glm::vec4{0};
        return pc;
    };
    CHECK(zone_plain_wanted(false, false, clear_weather, push()));
    CHECK_FALSE(zone_plain_wanted(true, false, clear_weather, push()));
    CHECK_FALSE(zone_plain_wanted(false, true, clear_weather, push()));
    {
        ZonePush pc = push();
        pc.tex2.y = 1u;
        CHECK_FALSE(zone_plain_wanted(false, false, clear_weather, pc));
    }
    for (unsigned bit = 0; bit < 32u; ++bit) {
        if ((kRareSurface & (1u << bit)) == 0u) continue;
        ZonePush pc = push();
        pc.tex2.z = 1u << bit;
        CHECK_FALSE(zone_plain_wanted(false, false, clear_weather, pc));
    }
    {
        ZonePush pc = push();
        pc.tex2.w = 1u;
        CHECK_FALSE(zone_plain_wanted(false, false, clear_weather, pc));
    }
    {
        ZonePush pc = push();
        pc.params.w = 0.49f;
        CHECK(zone_plain_wanted(false, false, clear_weather, pc));
        pc.params.w = 0.5f;
        CHECK_FALSE(zone_plain_wanted(false, false, clear_weather, pc));
    }
    CHECK_FALSE(zone_plain_wanted(false, false, glm::vec4{1.0f, 0.0f, 0.0f, 0.0f}, push()));
    CHECK_FALSE(zone_plain_wanted(false, false, glm::vec4{0.0f, 1.0f, 0.0f, 0.0f}, push()));
    CHECK_FALSE(zone_plain_wanted(false, false, glm::vec4{0.0f, 0.0f, 0.0f, 1.0f}, push()));
    CHECK(zone_classic_wanted(false, false, push()));
    CHECK_FALSE(zone_classic_wanted(true, false, push()));
    CHECK_FALSE(zone_classic_wanted(false, true, push()));
    {
        ZonePush pc = push();
        pc.tex2.y = 1u;
        CHECK_FALSE(zone_classic_wanted(false, false, pc));
    }
    {
        ZonePush pc = push();
        pc.tex2.z = zone_flags::kUnlit;
        CHECK_FALSE(zone_classic_wanted(false, false, pc));
    }
}
