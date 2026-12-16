#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <numbers>
#include <span>
#include <stdexcept>

#include "assets/tsnc_probe.h"
#include "core/game_dir.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/tsnc_probe.h"
#include "render/vk_context.h"
#include "scratch_dir.h"
#include "texpack/texpack.h"
#include "tsnc_fixture.h"

using namespace hailstone;

TEST_CASE("TSNC probe rejects truncated, oversized, overlapping and unsupported bundles") {
    auto bytes = test::tsnc_fixture();
    const auto parsed = assets::read_tsnc_probe(bytes);
    REQUIRE(parsed);
    CHECK(parsed->model[0] == 1.0f);
    CHECK(parsed->model[192] == -0.5f);
    CHECK(parsed->latents[3].mips[0].size() == 8);
    for (std::size_t i = 0; i < bytes.size(); ++i)
        CHECK_FALSE(assets::read_tsnc_probe(std::span(bytes).first(i)));
    for (int offset : {0, 4, 13, 21, 25, 33, 57, 61, 62, 63, 71, 75, 1380, 1385, 1397}) {
        CAPTURE(offset);
        auto changed = bytes;
        changed[static_cast<std::size_t>(offset)] = std::byte{255};
        CHECK_FALSE(assets::read_tsnc_probe(changed));
    }
    bytes[80] = std::byte{0x7c}; // positive infinity
    CHECK_FALSE(assets::read_tsnc_probe(bytes));
}

namespace {

// Independent scalar reference: accumulate one entire column at a time in double precision.
void check_samples(const assets::TsncProbe& bundle, const render::TsncSamples& samples, bool synthetic) {
    double max_error = 0.0;
    for (const auto& sample : samples) {
        std::array<double, 16> x{};
        std::copy_n(sample.begin(), 12, x.begin());
        auto value = bundle.model.begin();
        unsigned inputs = 12;
        for (unsigned outputs : {16u, 16u, 9u}) {
            std::array<double, 16> y{};
            for (unsigned i = 0; i < inputs; ++i)
                for (unsigned j = 0; j < outputs; ++j) y[j] += x[i] * *value++;
            for (unsigned j = 0; j < outputs; ++j) {
                y[j] += *value++;
                if (outputs != 9) y[j] = std::max(0.0, y[j]);
            }
            inputs = outputs;
            x = y;
        }
        for (unsigned i = 0; i < 9; ++i) {
            const float actual = sample[i + 12];
            REQUIRE(std::isfinite(actual));
            max_error = std::max(max_error, std::abs(x[i] - actual));
            if (synthetic) CHECK(actual == (i % 4 == 0 ? 0.75f : 0.25f));
        }
    }
    CHECK(max_error < 0.0001);
    if (!synthetic) {
        CHECK(samples.front() != samples.back());
        MESSAGE("TSNC fixture max absolute error ", max_error);
    }
}

struct Difference {
    std::uint64_t squared = 0, channels = 0;
    int peak = 0;

    void add(std::span<const std::byte> a, std::span<const std::byte> b) {
        REQUIRE(a.size() == b.size());
        REQUIRE(a.size() % 4 == 0);
        for (std::size_t i = 0; i < a.size(); i += 4) {
            for (unsigned j = 0; j < 3; ++j) {
                const int delta = std::to_integer<int>(a[i + j]) - std::to_integer<int>(b[i + j]);
                squared += static_cast<unsigned>(delta * delta);
                peak = std::max(peak, std::abs(delta));
            }
        }
        channels += a.size() / 4 * 3;
    }

    double psnr() const {
        if (!squared) return std::numeric_limits<double>::infinity();
        return 10.0 * std::log10(255.0 * 255.0 * static_cast<double>(channels) / static_cast<double>(squared));
    }
};

assets::Image load_map(const std::filesystem::path& path) {
    const auto bytes = read_file(path, 96u << 20);
    REQUIRE(bytes);
    auto image = assets::decode_texture(*bytes);
    REQUIRE(image);
    REQUIRE(image->format == assets::PixelFormat::RGBA8);
    return std::move(*image);
}

assets::Image as_bc7(const assets::Image& rgba) {
    // Use all nine colour channels for the comparison, without the usual two-channel normal encoding.
    const auto dds = texpack::encode_pack_file(rgba, texpack::FileKind::Color, false);
    auto bc = assets::decode_texture(dds);
    REQUIRE(bc);
    REQUIRE(bc->format == assets::PixelFormat::BC7);
    return std::move(*bc);
}

void check_levels(render::VkContext& vk, const std::filesystem::path& shaders, assets::TsncProbe bundle) {
    // Non-square, partial workgroup. The final column comes from a second BC1 block.
    auto& base = bundle.latents[0];
    base.width = 5;
    base.height = 3;
    const auto& green = bundle.latents[1].mips[0];
    base.mips[0].insert(base.mips[0].end(), green.begin(), green.end());
    base.mips.push_back(bundle.latents[3].mips[0]); // white
    base.mips.emplace_back(8, std::byte{}); // black
    const auto decoded = render::decode_tsnc(vk, shaders, bundle);
    const auto& maps = decoded.rgba;
    for (const auto& map : maps) {
        REQUIRE(map.width == 5);
        REQUIRE(map.height == 3);
        REQUIRE(map.mips.size() == 3);
        REQUIRE(map.mips[0].size() == 60);
        REQUIRE(map.mips[1].size() == 8);
        REQUIRE(map.mips[2].size() == 4);
    }
    for (unsigned i = 0; i < 15; ++i) {
        CHECK(maps[0].mips[0][4 * i] == std::byte(i % 5 == 4 ? 64 : 191));
        CHECK(maps[0].mips[0][4 * i + 1] == std::byte(i % 5 == 4 ? 191 : 64));
        CHECK(maps[1].mips[0][4 * i + 1] == std::byte{191});
        CHECK(maps[2].mips[0][4 * i + 2] == std::byte{191});
        CHECK(maps[2].mips[0][4 * i + 3] == std::byte{255});
    }
    // The first latent blends red toward white by 2/3, then white toward black by 1/3.
    CHECK(maps[0].mips[1][0] == std::byte{191});
    CHECK(maps[0].mips[1][1] == std::byte{106});
    CHECK(maps[0].mips[2][0] == std::byte{106});
    CHECK(maps[1].mips[2][1] == std::byte{191});

    if (!vk.caps().bc_textures) return;
    render::MaterialMaps compressed;
    for (unsigned i = 0; i < 3; ++i) compressed[i] = as_bc7(maps[i]);
    const auto bc = render::sample_bc7(vk, shaders, compressed);
    for (unsigned i = 0; i < 3; ++i) {
        const auto expected = assets::to_rgba8(compressed[i]);
        REQUIRE(bc.rgba[i].mips.size() == expected.mips.size());
        for (unsigned m = 0; m < 3; ++m) {
            Difference delta;
            delta.add(bc.rgba[i].mips[m], expected.mips[m]);
            CHECK(delta.peak <= 1);
        }
    }
    compressed[0].mips.pop_back();
    CHECK_THROWS_AS(render::sample_bc7(vk, shaders, compressed), std::invalid_argument);
}

void report(const char* name, const render::ProbeDecode& result) {
    MESSAGE(std::format("{} source_bytes={} output_bytes={} median_gpu_ms={}", name, result.source_bytes,
                        result.output_bytes, result.median_ms ? std::format("{:.4f}", *result.median_ms) : "unavailable"));
}

void compare_reference(const std::filesystem::path& folder, const render::MaterialMaps& maps) {
    for (unsigned i = 0; i < maps.size(); ++i) {
        const auto& map = maps[i];
        Difference all;
        for (unsigned m = 0; m < map.mips.size(); ++m) {
            CAPTURE(i);
            CAPTURE(m);
            const auto ref = load_map(folder / std::format("tsnc_output_{}_mip_{}.png", i, m));
            REQUIRE(ref.width == std::max(map.width >> m, 1u));
            REQUIRE(ref.height == std::max(map.height >> m, 1u));
            all.add(map.mips[m], ref.mips[0]);
            // A bad small mip can disappear into a good full-chain average.
            REQUIRE(all.peak <= 8);
        }
        MESSAGE(std::format("TSNC vs reference map={} mips={} RGB PSNR={:.3f} dB peak={}", i, map.mips.size(),
                            all.psnr(), all.peak));
        CHECK(all.psnr() > 40.0);
    }
}

// Compare normal directions as well as channel values. Odd signed components
// after remapping byte values guarantee nonzero lengths.
double normal_error(std::span<const std::byte> a, std::span<const std::byte> b) {
    REQUIRE(a.size() == b.size());
    double radians = 0;
    for (std::size_t i = 0; i < a.size(); i += 4) {
        double dot = 0, aa = 0, bb = 0;
        for (unsigned j = 0; j < 3; ++j) {
            const double x = 2 * std::to_integer<int>(a[i + j]) - 255;
            const double y = 2 * std::to_integer<int>(b[i + j]) - 255;
            dot += x * y;
            aa += x * x;
            bb += y * y;
        }
        radians += std::acos(std::clamp(dot / std::sqrt(aa * bb), -1.0, 1.0));
    }
    return radians * (180.0 / std::numbers::pi) / static_cast<double>(a.size() / 4);
}

void compare_sources(render::VkContext& vk, const std::filesystem::path& shaders, const std::filesystem::path& folder,
                     const render::MaterialMaps& decoded) {
    constexpr std::array names{"diff", "norm", "arm"};
    render::MaterialMaps originals, compressed;
    for (unsigned i = 0; i < names.size(); ++i) {
        auto& img = originals[i];
        img = load_map(folder / std::format("default_mat_0_ref_{}.bmp", names[i]));
        REQUIRE(img.width == decoded[i].width);
        REQUIRE(img.height == decoded[i].height);
        assets::make_opaque(img);
        compressed[i] = as_bc7(img);
    }
    const auto bc = render::sample_bc7(vk, shaders, compressed, true);
    report("BC7", bc);
    const auto& normals = originals[1].mips.front();
    MESSAGE(std::format("Mean normal error in degrees TSNC={:.3f} BC7={:.3f}",
                        normal_error(normals, decoded[1].mips.front()), normal_error(normals, bc.rgba[1].mips.front())));
    for (unsigned i = 0; i < names.size(); ++i) {
        Difference neural, conventional;
        neural.add(originals[i].mips[0], decoded[i].mips[0]);
        conventional.add(originals[i].mips[0], bc.rgba[i].mips[0]);
        MESSAGE(std::format("Source {} RGB PSNR TSNC={:.3f} dB BC7={:.3f} dB", names[i], neural.psnr(),
                            conventional.psnr()));
    }
}

} // namespace

TEST_CASE("TSNC probe measures RGB error independently of alpha and compares normal directions") {
    constexpr std::array<std::byte, 4> a{std::byte{255}, std::byte{0}, std::byte{0}, std::byte{0}};
    constexpr std::array<std::byte, 4> b{std::byte{0}, std::byte{255}, std::byte{255}, std::byte{255}};
    Difference difference;
    difference.add(a, b);
    CHECK(difference.psnr() == doctest::Approx(0.0));
    CHECK(difference.peak == 255);
    CHECK(difference.channels == 3);
    difference.add(a, a);
    CHECK(difference.psnr() == doctest::Approx(3.0103));
    CHECK(normal_error(a, b) == doctest::Approx(180.0));
    CHECK(normal_error(a, a) == doctest::Approx(0.0));
}

TEST_CASE("Vulkan renderer: TSNC inference, mip reconstruction and BC7 comparison"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    test::ScratchDir data("tsnc_probe");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    const auto synthetic = assets::read_tsnc_probe(test::tsnc_fixture());
    REQUIRE(synthetic);
    check_samples(*synthetic, render::sample_tsnc(vk, shaders, *synthetic), true);
    check_levels(vk, shaders, *synthetic);
    const std::array<render::VirtualPage, 1> invalid{{{1, 0, 0}}};
    CHECK_THROWS_AS(render::decode_pages(vk, shaders, *synthetic, invalid), std::invalid_argument);
    const std::array<render::VirtualPage, 1> page_zero{{{0, 0, 0}}};
    const auto one = render::decode_pages(vk, shaders, *synthetic, page_zero);
    REQUIRE(one.rgba[0].mips.size() == 1);
    CHECK(one.rgba[0].mips[0].size() == 130 * 130 * 4);
    CHECK(one.rgba[0].mips[0][0] == std::byte{191});
    const auto* reference = std::getenv("HAILSTONE_TEST_TSNC_REFERENCE");
    const auto* sources = std::getenv("HAILSTONE_TEST_TSNC_SOURCES");
    if (reference || sources) REQUIRE(std::getenv("HAILSTONE_TEST_TSNC"));
    if (const auto* fixture = std::getenv("HAILSTONE_TEST_TSNC")) {
        REQUIRE(vk.caps().bc_textures);
        const auto bytes = read_file(fixture, 64u << 20);
        REQUIRE(bytes);
        const auto parsed = assets::read_tsnc_probe(*bytes);
        REQUIRE(parsed);
        check_samples(*parsed, render::sample_tsnc(vk, shaders, *parsed), false);
        const auto decoded = render::decode_tsnc(vk, shaders, *parsed, sources != nullptr);
        report("TSNC", decoded);
        const unsigned width = decoded.rgba.front().width, height = decoded.rgba.front().height;
        if (width >= 256 && height >= 128) {
            // Pan eight tiles across the top row, then back. Reuse the decoded pages on hits.
            std::vector<render::VirtualPage> pages;
            unsigned hits = 0;
            for (unsigned i = 0; i < 16; ++i) {
                render::VirtualPage page{std::min(i < 8 ? i : 15 - i, (width - 1) / 128), 0, 0};
                if (std::find(pages.begin(), pages.end(), page) == pages.end()) pages.push_back(page);
                else ++hits;
            }
            CHECK(hits >= 8);
            if (decoded.rgba.front().mips.size() > 1) pages.push_back({0, 0, 1});
            auto tiles = render::decode_pages(vk, shaders, *parsed, pages, true);
            report("TSNC pages", tiles);
            for (unsigned map = 0; map < 3; ++map) {
                REQUIRE(tiles.rgba[map].mips.size() == pages.size());
                for (unsigned i = 0; i < pages.size(); ++i) {
                    const auto& page = pages[i];
                    const auto& tile = tiles.rgba[map].mips[i];
                    const auto& full = decoded.rgba[map].mips[page.mip];
                    auto w = width >> page.mip, h = height >> page.mip;
                    REQUIRE(tile.size() == 130 * 130 * 4);
                    bool same = true;
                    for (unsigned y = 0; y < 130; ++y)
                        for (unsigned x = 0; x < 130; ++x) {
                            auto u = std::clamp(page.x * 128 + x, 1u, w) - 1;
                            auto v = std::clamp(page.y * 128 + y, 1u, h) - 1;
                            for (unsigned k = 0; k < 4; ++k)
                                same &= tile[4 * (y * 130 + x) + k] == full[4 * (v * w + u) + k];
                        }
                    CAPTURE(map);
                    CAPTURE(i);
                    CHECK(same);
                }
            }
        }
        if (reference) compare_reference(reference, decoded.rgba);
        if (sources) compare_sources(vk, shaders, sources, decoded.rgba);
    }
    CHECK_FALSE(vk.device_lost());
}
