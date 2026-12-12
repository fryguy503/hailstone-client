// core/jpeg_write.h: baseline JPEGs, read back by the client's own reader (assets/jpeg_read.h, stb_image).

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <iterator>
#include <vector>

#include "assets/jpeg_read.h"
#include "core/jpeg_write.h"
#include "scratch_dir.h"

namespace {

// width x height RGBA: a gradient of red across, green down, a blue square in the middle, alpha half.
std::vector<std::byte> test_picture(std::uint32_t width, std::uint32_t height) {
    std::vector<std::byte> rgba(std::size_t{width} * height * 4);
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t at = (std::size_t{y} * width + x) * 4;
            const bool square = x > width / 4 && x < width * 3 / 4 && y > height / 4 && y < height * 3 / 4;
            rgba[at] = static_cast<std::byte>(x * 255 / std::max(width - 1, 1u));
            rgba[at + 1] = static_cast<std::byte>(y * 255 / std::max(height - 1, 1u));
            rgba[at + 2] = static_cast<std::byte>(square ? 220 : 30);
            rgba[at + 3] = std::byte{128};
        }
    return rgba;
}

// The mean absolute difference of the colour channels, over every pixel.
double mean_error(const std::vector<std::byte>& a, const std::vector<std::byte>& b) {
    double sum = 0.0;
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size(); i += 4)
        for (std::size_t c = 0; c < 3; ++c, ++n)
            sum += std::abs(std::to_integer<int>(a[i + c]) - std::to_integer<int>(b[i + c]));
    return sum / static_cast<double>(n);
}

} // namespace

TEST_CASE("jpeg_write: a picture written reads back close to itself, at sizes that do not fill a block") {
    for (const auto& size : {std::pair<std::uint32_t, std::uint32_t>{64, 64}, {37, 21}, {1, 1}, {300, 17}}) {
        const std::uint32_t width = size.first, height = size.second; // not a structured binding: CAPTURE's lambda
        CAPTURE(width);
        CAPTURE(height);
        const auto rgba = test_picture(width, height);
        const auto jpeg = hailstone::encode_jpeg_rgba(rgba, width, height, 90);
        REQUIRE_FALSE(jpeg.empty());
        const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(jpeg.data()), jpeg.size());
        CHECK(hailstone::assets::is_jpeg(bytes));
        std::string error;
        const auto image = hailstone::assets::decode_jpeg(bytes, &error);
        INFO(error);
        REQUIRE(image);
        CHECK(image->width == width);
        CHECK(image->height == height);
        REQUIRE(image->mips.size() >= 1);
        REQUIRE(image->mips[0].size() == rgba.size());
        // Lossy, and the colour halved both ways: close, not equal.
        CHECK(mean_error(image->mips[0], rgba) < (width * height < 64 ? 24.0 : 6.0));
    }
}

TEST_CASE("jpeg_write: a lower quality makes a smaller file; nonsense is refused") {
    const auto rgba = test_picture(128, 128);
    const auto high = hailstone::encode_jpeg_rgba(rgba, 128, 128, 95);
    const auto low = hailstone::encode_jpeg_rgba(rgba, 128, 128, 30);
    REQUIRE_FALSE(high.empty());
    REQUIRE_FALSE(low.empty());
    CHECK(low.size() < high.size());
    // Out of range qualities are clamped, not refused.
    CHECK_FALSE(hailstone::encode_jpeg_rgba(rgba, 128, 128, 0).empty());
    CHECK_FALSE(hailstone::encode_jpeg_rgba(rgba, 128, 128, 500).empty());
    CHECK(hailstone::encode_jpeg_rgba(rgba, 0, 128).empty());
    CHECK(hailstone::encode_jpeg_rgba(rgba, 129, 128).empty()); // more pixels than bytes
}

TEST_CASE("jpeg_write: write_jpeg_rgba makes its folder and writes the file") {
    hailstone::test::ScratchDir dir("jpeg_write");
    const auto path = dir.path() / "images" / "41304.jpg";
    const auto rgba = test_picture(32, 32);
    REQUIRE(hailstone::write_jpeg_rgba(path, rgba, 32, 32));
    std::ifstream in(path, std::ios::binary);
    const std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    REQUIRE(data.size() > 4);
    CHECK(static_cast<unsigned char>(data[0]) == 0xff);
    CHECK(static_cast<unsigned char>(data[1]) == 0xd8);
    CHECK(static_cast<unsigned char>(data[data.size() - 1]) == 0xd9);
}

TEST_CASE("jpeg_write: a comment goes in a COM segment after the header, and the picture still reads") {
    const auto rgba = test_picture(16, 16);
    const std::string comment = "creaturedisplay: 41304, 70208\nscale: 1.00, 4.00\n";
    const auto jpeg = hailstone::encode_jpeg_rgba(rgba, 16, 16, 85, comment);
    REQUIRE(jpeg.size() > 24);
    // SOI, APP0 (18 bytes), then COM: its length counts itself.
    REQUIRE(jpeg[20] == 0xff);
    REQUIRE(jpeg[21] == 0xfe);
    const std::size_t length = std::size_t{jpeg[22]} << 8 | jpeg[23];
    CHECK(length == comment.size() + 2);
    CHECK(std::string(reinterpret_cast<const char*>(jpeg.data()) + 24, comment.size()) == comment);
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(jpeg.data()), jpeg.size());
    CHECK(hailstone::assets::decode_jpeg(bytes));
    // None given: no COM segment.
    const auto plain = hailstone::encode_jpeg_rgba(rgba, 16, 16, 85);
    const bool plain_com = plain[20] == 0xff && plain[21] == 0xfe;
    CHECK_FALSE(plain_com);
    // A comment longer than a segment holds is cut to fit.
    const auto cut = hailstone::encode_jpeg_rgba(rgba, 16, 16, 85, std::string(70000, 'x'));
    const std::size_t cut_length = std::size_t{cut[22]} << 8 | cut[23];
    CHECK(cut_length == 65535u);
    CHECK(hailstone::assets::decode_jpeg(
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(cut.data()), cut.size())));
}
