#include <doctest/doctest.h>

#include <cstdlib>
#include <vector>
#include <meshoptimizer.h>

#include "platform/paths.h"
#include "platform/window.h"
#include "render/visibility_probe.h"
#include "render/ray_lighting.h"
#include "render/vk_context.h"
#include "scratch_dir.h"

using namespace hailstone;

TEST_CASE("Vulkan renderer: ray query lighting, meshlet visibility and HDR encodings"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_RAY_QUERY") || !std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    test::ScratchDir data("visibility");
    struct Reset {
        ~Reset() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);

    // Material-homogeneous synthetic terrain, straddling a clip plane.
    std::vector<float> positions;
    std::vector<unsigned> indices;
    for (unsigned y = 0; y <= 64; ++y) {
        for (unsigned x = 0; x <= 64; ++x) {
            positions.insert(positions.end(), {static_cast<float>(x) - 32.0f, static_cast<float>(y), 0.0f});
            if (x == 64 || y == 64) continue;
            unsigned i = y * 65 + x;
            indices.insert(indices.end(), {i, i + 1, i + 65, i + 1, i + 66, i + 65});
        }
    }
    std::vector<meshopt_Meshlet> clusters(meshopt_buildMeshletsBound(indices.size(), 64, 96));
    std::vector<unsigned> vertices(clusters.size() * 64);
    std::vector<unsigned char> triangles(clusters.size() * 96 * 3);
    clusters.resize(meshopt_buildMeshlets(clusters.data(), vertices.data(), triangles.data(), indices.data(),
                                           indices.size(), positions.data(), positions.size() / 3, 12, 64, 96, 0.0f));
    std::vector<render::VisibilitySample> results(2);
    results[0].sphere.z = -1.0f;
    results[1].sphere.z = 1.0f;
    unsigned total = 0;
    for (auto& m : clusters) {
        auto bounds = meshopt_computeMeshletBounds(vertices.data() + m.vertex_offset, triangles.data() + m.triangle_offset,
                                                    m.triangle_count, positions.data(), positions.size() / 3, 12);
        results.emplace_back().sphere = {bounds.center[0], bounds.center[1], bounds.center[2], bounds.radius};
        total += m.triangle_count;
    }
    REQUIRE(total == 8192);
    render::probe_visibility(vk, std::getenv("HAILSTONE_TEST_SHADER_DIR"), results);
    unsigned kept = 0;
    for (std::size_t i = 2; i < results.size(); ++i) {
        const auto& sphere = results[i].sphere;
        CHECK((results[i].moments.x > 0.5f) == (sphere.x + sphere.w >= 0.0f));
        if (results[i].moments.x > 0.5f) ++kept;
    }
    CHECK(kept > 0);
    CHECK(kept < clusters.size());
    CHECK(results[0].irradiance.x == doctest::Approx(0.25));
    CHECK(results[0].moments.x < 3.0f);
    CHECK(results[0].moments.y >= results[0].moments.x * results[0].moments.x);
    CHECK(results[1].irradiance.x == doctest::Approx(1));
    CHECK(results[1].moments.x == doctest::Approx(20));
    CHECK(results[1].pq.x == doctest::Approx(0.58069).epsilon(0.0005));
    CHECK(results[1].scrgb.x == doctest::Approx(203.0 / 80.0));
    MESSAGE("Meshlets retained " << kept << " of " << clusters.size());
    // An opaque red floor reflects the sun only towards the upper probes.
    // Reuse both frame slots, switch off the sun and check history decays.
    const glm::vec4 floor[]{{-64,-64,0,255}, {64,-64,0,255}, {64,64,0,255},
                            {-64,-64,0,255}, {64,64,0,255}, {-64,64,0,255}};
    const auto shaders = std::filesystem::path(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    render::SceneOptions options;
    options.shadow_size = 0;
    vk.set_scene_options(options, shaders);
    render::RayLighting grid(vk, shaders, floor);
    float previous = 0.0f;
    for (unsigned i = 0; i < 8; ++i) {
        REQUIRE(window.poll_events());
        auto frame = vk.begin_frame_commands();
        REQUIRE(frame);
        render::SceneLighting lighting;
        lighting.params.x = 1;
        lighting.light = glm::vec4(i < 3 ? 1.0f : 0.0f);
        grid.update(*frame, lighting);
        vk.begin_scene(*frame, glm::vec4(0));
        REQUIRE(vk.end_frame(*frame).submitted);
        if (i < render::VkContext::kFramesInFlight) {
            CHECK(lighting.ray_origin.w == 0);
            continue;
        }
        CHECK(lighting.ray_origin.w == doctest::Approx(1.0f / 12.0f));
        const auto upper = lighting.ray_samples[3 * 62];
        CHECK(upper.x > 0.0f);
        CHECK(upper.y == 0.0f);
        CHECK(upper.z == 0.0f);
        CHECK(lighting.ray_samples[3 * 12].x == 0.0f);
        CHECK(lighting.ray_samples[3 * 62 + 2].z < lighting.ray_samples[3 * 62 + 1].z);
        if (i >= 3 + render::VkContext::kFramesInFlight) CHECK(upper.x < previous);
        previous = upper.x;
    }
    CHECK_FALSE(vk.device_lost());
}
