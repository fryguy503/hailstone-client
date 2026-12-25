// The characters hidden behind the zone (render/depth_tiles.h, render/bone_boxes.h): the box tests against a depth
// drawn here, when the tiles are read back and dropped, and the box round a posed mesh.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <random>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "assets/character.h"
#include "render/bone_boxes.h"
#include "render/depth_tiles.h"

using namespace hailstone::render;

namespace {

constexpr float kNear = 0.5f;
constexpr float kFar = 2000.0f;

// Reverse Z, the camera at the origin looking along +x with z up, as the scene is drawn.
glm::mat4 test_view(float aspect) {
    const float f = 1.2f;
    glm::mat4 proj(0.0f);
    proj[0][0] = f / aspect;
    proj[1][1] = f;
    proj[2][2] = kNear / (kFar - kNear);
    proj[2][3] = -1.0f;
    proj[3][2] = kFar * kNear / (kFar - kNear);
    return proj * glm::lookAt(glm::vec3(0.0f), glm::vec3(1, 0, 0), glm::vec3(0, 0, 1));
}

float depth_at(const glm::mat4& vp, const glm::vec3& p) {
    const glm::vec4 h = vp * glm::vec4(p, 1.0f);
    return h.z / h.w;
}

// A picture's depth, a pixel at a time, by rays through the pixels' centres.
struct Picture {
    std::uint32_t width, height;
    glm::mat4 vp;
    std::vector<glm::vec3> rays; // from the origin
    std::vector<float> depth;

    Picture(std::uint32_t w, std::uint32_t h)
        : width(w), height(h), vp(test_view(static_cast<float>(w) / static_cast<float>(h))), depth(w * h, 0.0f) {
        const glm::mat4 back = glm::inverse(vp);
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                const glm::vec4 p = back * glm::vec4((static_cast<float>(x) + 0.5f) / static_cast<float>(w) * 2 - 1,
                                                     1 - (static_cast<float>(y) + 0.5f) / static_cast<float>(h) * 2,
                                                     0.5f, 1.0f);
                rays.push_back(glm::normalize(glm::vec3(p) / p.w));
            }
    }
    // Where the ray first meets the box, past the near plane.
    static std::optional<float> hit(const glm::vec3& ray, const Box& box) {
        float in = 0.0f, out = std::numeric_limits<float>::max();
        for (int k = 0; k < 3; ++k) {
            if (ray[k] == 0.0f) {
                if (box.min[k] > 0.0f || box.max[k] < 0.0f) return std::nullopt;
                continue;
            }
            const float a = box.min[k] / ray[k], b = box.max[k] / ray[k];
            in = std::max(in, std::min(a, b));
            out = std::min(out, std::max(a, b));
        }
        in = std::max(in, kNear / ray.x);
        if (in > out) return std::nullopt;
        return in;
    }
    void draw(const Box& box) {
        for (std::size_t i = 0; i < rays.size(); ++i)
            if (const auto t = hit(rays[i], box)) depth[i] = std::max(depth[i], depth_at(vp, rays[i] * *t));
    }
    bool shows(const Box& box) const {
        for (std::size_t i = 0; i < rays.size(); ++i)
            if (const auto t = hit(rays[i], box); t && depth_at(vp, rays[i] * *t) >= depth[i]) return true;
        return false;
    }
    DepthTiles tiles(std::vector<Box> moving = {}) const {
        const std::size_t across = DepthTiles::across(width);
        std::vector<float> least(DepthTiles::count(width, height), 1.0f);
        for (std::uint32_t y = 0; y < height; ++y)
            for (std::uint32_t x = 0; x < width; ++x) {
                float& t = least[y / DepthTiles::kTile * across + x / DepthTiles::kTile];
                t = std::min(t, depth[std::size_t{y} * width + x]);
            }
        DepthTiles out;
        out.fill(width, height, vp, least);
        for (const Box& box : moving) out.forget(box);
        out.finish();
        return out;
    }
};

Box around(glm::vec3 center, glm::vec3 half) { return {center - half, center + half}; }

} // namespace

TEST_CASE("depth tiles: a box with a pixel that shows is never hidden") {
    std::minstd_rand rng(1204);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    const auto between = [&](float a, float b) { return a + (b - a) * unit(rng); };
    int hidden = 0, wrong = 0;
    // Sizes that are no multiple of a tile too.
    for (const auto& [w, h] : {std::pair{96u, 64u}, std::pair{101u, 59u}, std::pair{200u, 77u}}) {
        Picture picture(w, h);
        for (int i = 0; i < 12; ++i) {
            const float x = between(20.0f, 80.0f);
            picture.draw(around({x, between(-0.6f, 0.6f) * x, between(-0.4f, 0.4f) * x},
                                {between(0.2f, 2.0f), between(2.0f, 25.0f), between(2.0f, 25.0f)}));
        }
        const DepthTiles tiles = picture.tiles();
        for (int i = 0; i < 3400; ++i) {
            const float x = between(-5.0f, 300.0f);
            const Box box = around({x, between(-1.2f, 1.2f) * x, between(-0.8f, 0.8f) * x},
                                   {between(0.1f, 6.0f), between(0.1f, 6.0f), between(0.1f, 6.0f)});
            if (!tiles.hides(box)) continue;
            ++hidden;
            wrong += picture.shows(box);
        }
    }
    CHECK(wrong == 0);
    CHECK(hidden > 1000); // the test does hide
}

TEST_CASE("depth tiles: slits, the near plane, the picture's edge and the space beside it") {
    Picture picture(160, 96);
    const Box behind = around({100, 0, 0}, glm::vec3(2.0f));
    CHECK_FALSE(picture.tiles().hides(behind)); // an empty picture
    picture.draw(around({40, 0, 0}, {0.5f, 60, 60}));
    CHECK(picture.tiles().hides(behind));
    CHECK_FALSE(picture.tiles().hides(around({30, 0, 0}, glm::vec3(2.0f))));  // before the wall
    CHECK_FALSE(picture.tiles().hides(around({40, 0, 0}, glm::vec3(2.0f))));  // through it
    CHECK(picture.tiles().hides(around({150, 0, 0}, {2, 120, 90})));          // wider than a coarse tile
    CHECK_FALSE(picture.tiles().hides(around({50, 0, 0}, {55, 2, 2})));       // round the eye
    CHECK(picture.tiles().hides(around({100, 138, 0}, glm::vec3(6.0f))));      // across the picture's edge
    CHECK_FALSE(picture.tiles().hides(around({100, 400, 0}, glm::vec3(2.0f)))); // beside it: not hidden, just unseen
    CHECK_FALSE(picture.tiles().hides(around({-100, 0, 0}, glm::vec3(2.0f))));
    CHECK_FALSE(DepthTiles{}.hides(behind));
    // One open pixel in the middle.
    picture.depth[std::size_t{48} * picture.width + 80] = 0.0f;
    CHECK_FALSE(picture.tiles().hides(behind));
    CHECK(picture.tiles().hides(around({100, 40, 0}, glm::vec3(2.0f))));
    // Tiles of another size than the picture's hide nothing.
    DepthTiles odd;
    odd.fill(160, 96, picture.vp, std::vector<float>(7, 1.0f));
    odd.finish();
    CHECK_FALSE(odd.hides(behind));
}

TEST_CASE("depth tiles: what moves before a wall makes its tiles hide nothing, what moves behind it does not") {
    Picture picture(160, 96);
    picture.draw(around({40, 0, 0}, {0.5f, 60, 60}));
    const Box behind = around({100, 0, 0}, glm::vec3(2.0f)), aside = around({100, 50, 0}, glm::vec3(2.0f));
    const auto front = picture.tiles({around({20, 0, 0}, glm::vec3(2.0f))});
    CHECK_FALSE(front.hides(behind));
    CHECK(front.hides(aside));
    const auto back = picture.tiles({around({60, 0, 0}, glm::vec3(5.0f))});
    CHECK(back.hides(behind));
    const auto within = picture.tiles({around({40, 0, 0}, glm::vec3(5.0f))});
    CHECK_FALSE(within.hides(behind));
    // One that reaches the eye may be anywhere.
    const auto everywhere = picture.tiles({around({0, 0, 0}, glm::vec3(5.0f))});
    CHECK_FALSE(everywhere.hides(aside));
    // One out of the view, or behind the eye, changes nothing.
    CHECK(picture.tiles({around({-50, 0, 0}, glm::vec3(5.0f))}).hides(behind));
    CHECK(picture.tiles({around({20, 400, 0}, glm::vec3(2.0f))}).hides(behind));
}

TEST_CASE("still depth: captured after four still frames, dropped in the frame anything changes") {
    using Step = StillDepth::Step;
    constexpr std::uint64_t kDelay = 2;
    constexpr double kFrame = 0.01;
    StillView view;
    view.view_proj = glm::mat4(2.0f);
    view.width = 640;
    view.height = 480;
    StillDepth still(kDelay);
    std::uint64_t frame = 0;
    const auto next = [&](std::size_t draws = StillDepth::kLeastDraws, bool movable = false) {
        ++frame;
        return still.next(view, movable, frame, static_cast<double>(frame) * kFrame, draws);
    };
    // Runs until the tiles hold; how many frames that took.
    const auto settle = [&] {
        for (int n = 1; n < 100; ++n) {
            const Step step = next();
            if (step == Step::Collect) {
                CHECK(frame >= still.pending() + kDelay);
                CHECK_FALSE(still.holds(frame));
                still.collected(true);
                CHECK(still.holds(frame));
                return n;
            }
        }
        return 0;
    };
    // The first frame starts the count, four later the capture, two later the tiles.
    CHECK(settle() == 7);
    CHECK(next() == Step::None);
    CHECK(still.holds(frame));
    CHECK_FALSE(still.holds(frame + 1)); // not before that frame has asked

    SUBCASE("each part of the view") {
        const auto changed = [&](auto&& change) {
            change();
            CHECK(next() == Step::None);
            CHECK_FALSE(still.holds(frame));
            CHECK(settle() > 0);
        };
        changed([&] { view.view_proj[3].x = std::nextafter(view.view_proj[3].x, 1.0f); });
        changed([&] { view.eye.y += 0.001f; });
        changed([&] { view.lod_scale = 0.5f; });
        changed([&] { view.width = 641; });
        changed([&] { view.height = 481; });
        changed([&] { view.distant = true; });
        changed([&] { view.hide_flames = true; });
        changed([&] { ++view.changes; });
        changed([&] { ++frame; }); // a frame left out
    }
    SUBCASE("a view that may change unseen never holds") {
        CHECK(next(StillDepth::kLeastDraws, true) == Step::None);
        CHECK_FALSE(still.holds(frame));
        for (int i = 0; i < 50; ++i) CHECK(next(StillDepth::kLeastDraws, true) == Step::None);
    }
    SUBCASE("a capture that failed is made again, no sooner than a quarter of a second after it") {
        ++view.changes;
        Step step = next();
        while (step != Step::Capture) step = next();
        const auto first = frame;
        while (step != Step::Collect) step = next();
        still.collected(false);
        CHECK_FALSE(still.holds(frame));
        while (step != Step::Capture) step = next();
        CHECK(frame - first >= static_cast<std::uint64_t>(StillDepth::kLeastSeconds / kFrame));
    }
    SUBCASE("a change drops a capture under way") {
        ++view.changes;
        while (next() != Step::Capture) {}
        ++view.changes;
        CHECK(next() == Step::None);
        CHECK(still.pending() == 0);
    }
    SUBCASE("few characters: no capture") {
        ++view.changes;
        for (int i = 0; i < 100; ++i) CHECK(next(StillDepth::kLeastDraws - 1) == Step::None);
        CHECK(next() == Step::Capture);
    }
}

TEST_CASE("bone boxes: every skinned vertex lies in the posed box, in random poses") {
    std::minstd_rand rng(77);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    const auto between = [&](float a, float b) { return a + (b - a) * unit(rng); };
    const auto point = [&](float r) { return glm::vec3(between(-r, r), between(-r, r), between(-r, r)); };
    constexpr std::size_t kBones = 9;
    std::vector<hailstone::assets::SkinnedVertex> vertices(400);
    for (auto& v : vertices) {
        v.position = point(4.0f);
        // Sums other than 1 as well: the position's w takes them out again.
        for (std::size_t k = 0; k < v.bones.size(); ++k) {
            v.bones[k] = static_cast<std::uint16_t>(rng() % kBones);
            v.weights[static_cast<glm::length_t>(k)] = k && unit(rng) < 0.4f ? 0.0f : between(0.01f, 0.6f);
        }
    }
    const auto boxes = bone_boxes(vertices);
    REQUIRE(boxes.size() == kBones);
    constexpr float kMargin = 0.01f;
    int outside = 0;
    for (int pose = 0; pose < 200; ++pose) {
        std::vector<glm::mat4> bones;
        for (std::size_t b = 0; b < kBones; ++b) {
            const glm::mat4 turned = glm::rotate(glm::translate(glm::mat4(1.0f), point(200.0f)), between(0.0f, 6.0f),
                                                 glm::normalize(point(1.0f) + glm::vec3(0, 0, 1.5f)));
            bones.push_back(glm::scale(turned, glm::vec3(between(0.3f, 3.0f), between(0.3f, 3.0f), 1.0f)));
        }
        const auto box = posed_box(boxes, bones, kMargin);
        REQUIRE(box);
        for (const auto& v : vertices) {
            glm::vec4 p(0.0f);
            for (std::size_t k = 0; k < v.bones.size(); ++k)
                p += bones[v.bones[k]] * glm::vec4(v.position, 1.0f) * v.weights[static_cast<glm::length_t>(k)];
            const glm::vec3 at = glm::vec3(p) / p.w;
            outside += glm::any(glm::lessThan(at, box->min)) || glm::any(glm::greaterThan(at, box->max));
        }
    }
    CHECK(outside == 0);
}

TEST_CASE("bone boxes: none for weights that give no bound, no box for a short or broken palette") {
    std::vector<hailstone::assets::SkinnedVertex> vertices(2);
    const std::array<glm::mat4, 2> bones{glm::mat4(1.0f), glm::mat4(1.0f)};
    REQUIRE(bone_boxes(vertices).size() == 1);
    CHECK(posed_box(bone_boxes(vertices), bones, 0.0f));
    CHECK_FALSE(posed_box({}, bones, 0.0f));
    CHECK_FALSE(posed_box(bone_boxes(vertices), {}, 0.0f));
    auto broken = bones;
    broken[0][3].x = std::numeric_limits<float>::quiet_NaN();
    CHECK_FALSE(posed_box(bone_boxes(vertices), broken, 0.0f));
    vertices[1].weights = {0.0f, 0.0f, 0.0f, 0.0f};
    CHECK(bone_boxes(vertices).empty());
    vertices[1].weights = {-0.1f, 1.1f, 0.0f, 0.0f};
    CHECK(bone_boxes(vertices).empty());
    vertices[1].weights = {std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.0f, 0.0f};
    CHECK(bone_boxes(vertices).empty());
    // A later weight below zero is not read by actor.vert.
    vertices[1].weights = {1.0f, -0.5f, 0.0f, 0.0f};
    CHECK(bone_boxes(vertices).size() == 1);
}

TEST_CASE("HAILSTONE_HIDDEN_ACTORS: its names") {
    CHECK(hidden_actors_named(nullptr) == HiddenActors::On);
    CHECK(hidden_actors_named("0") == HiddenActors::Off);
    CHECK(hidden_actors_named("count") == HiddenActors::Count);
    CHECK(hidden_actors_named("check") == HiddenActors::Check);
    CHECK(hidden_actors_named("1") == HiddenActors::On);
}

TEST_CASE("Hidden characters: a renderer without occlusion queries still draws the actors under check") {
    CHECK(hidden_actor_mode(HiddenActors::Check, false) == HiddenActors::Count);
    CHECK(hidden_actor_mode(HiddenActors::Check, true) == HiddenActors::Check);
    for (auto mode : {HiddenActors::Off, HiddenActors::On, HiddenActors::Count})
        CHECK(hidden_actor_mode(mode, false) == mode);
}
