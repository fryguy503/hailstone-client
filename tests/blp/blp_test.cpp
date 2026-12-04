// BLP textures (assets/blp/blp.h, docs/formats/blp.md): every kind of texel read back, the mip chain's rules, what is
// refused by name, damaged files, and the decoder in decode_texture. The files are built here; none of a game's.

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "assets/blp/blp.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/texture.h"
#include "core/byte_io.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

struct BlpSpec {
    std::string magic = "BLP2";
    std::uint32_t type = 1;
    std::uint8_t encoding = 2, alpha_depth = 0, alpha_type = 0, has_mips = 0;
    std::uint32_t width = 4, height = 4;
    std::vector<std::vector<std::byte>> levels; // as stored, level 0 first; an empty one is left out (offset 0)
    std::vector<std::byte> palette;             // 1024 bytes (BGRA); zeros when empty
};

std::vector<std::byte> make_blp(const BlpSpec& s) {
    ByteWriter w;
    w.fixed_string(s.magic, 4);
    w.le(s.type);
    w.le(s.encoding);
    w.le(s.alpha_depth);
    w.le(s.alpha_type);
    w.le(s.has_mips);
    w.le(s.width);
    w.le(s.height);
    std::uint32_t at = 148 + 1024;
    std::vector<std::uint32_t> offsets(16, 0), sizes(16, 0);
    for (std::size_t i = 0; i < s.levels.size() && i < 16; ++i) {
        offsets[i] = s.levels[i].empty() ? 0 : at;
        sizes[i] = static_cast<std::uint32_t>(s.levels[i].size());
        at += sizes[i];
    }
    for (std::uint32_t o : offsets) w.le(o);
    for (std::uint32_t z : sizes) w.le(z);
    if (s.palette.empty())
        w.zeros(1024);
    else
        w.bytes(s.palette);
    for (const auto& l : s.levels) w.bytes(l);
    return w.take();
}

std::vector<std::byte> filled(std::size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<std::byte> out(n);
    for (auto& b : out) b = static_cast<std::byte>(rng() & 0xff);
    return out;
}

// A palette whose entry i is stored B = i, G = 2i, R = 255 - i (and an unused fourth byte).
std::vector<std::byte> test_palette() {
    std::vector<std::byte> p(1024);
    for (std::size_t i = 0; i < 256; ++i) {
        p[i * 4 + 0] = static_cast<std::byte>(i);
        p[i * 4 + 1] = static_cast<std::byte>((2 * i) & 0xff);
        p[i * 4 + 2] = static_cast<std::byte>(255 - i);
        p[i * 4 + 3] = std::byte{0x5a};
    }
    return p;
}

std::uint8_t texel(const Image& img, std::size_t index, int channel) {
    return std::to_integer<std::uint8_t>(img.mips[0][index * 4 + static_cast<std::size_t>(channel)]);
}

} // namespace

TEST_CASE("BLP: palettized texels with no, 1-, 4- and 8-bit alpha") {
    // 4 x 2 texels, indices 0, 10, 20 ... 70.
    std::vector<std::byte> indices;
    for (int i = 0; i < 8; ++i) indices.push_back(static_cast<std::byte>(i * 10));
    BlpSpec s;
    s.encoding = 1;
    s.width = 4;
    s.height = 2;
    s.palette = test_palette();

    auto with_alpha = [&](std::uint8_t depth, std::vector<std::byte> alpha) {
        BlpSpec t = s;
        t.alpha_depth = depth;
        std::vector<std::byte> level = indices;
        level.insert(level.end(), alpha.begin(), alpha.end());
        t.levels = {level};
        std::string why;
        auto img = decode_blp(make_blp(t), &why);
        REQUIRE_MESSAGE(img, why);
        CHECK(img->format == PixelFormat::RGBA8);
        CHECK(img->mips.size() == 1);
        return *img;
    };

    const Image none = with_alpha(0, {});
    // Entry 30 (texel 3): R = 225, G = 60, B = 30; opaque.
    CHECK(texel(none, 3, 0) == 225);
    CHECK(texel(none, 3, 1) == 60);
    CHECK(texel(none, 3, 2) == 30);
    CHECK(texel(none, 3, 3) == 255);

    // 1-bit: the lowest bit is the first texel. 0b10100101: texels 0, 2, 5 and 7 opaque.
    const Image one = with_alpha(1, {std::byte{0xa5}});
    for (std::size_t t = 0; t < 8; ++t) {
        CAPTURE(t);
        CHECK(texel(one, t, 3) == (((0xa5 >> t) & 1) ? 255 : 0));
    }

    // 4-bit: the low nibble is the first texel, scaled to 0..255 (x 17).
    const Image four = with_alpha(4, {std::byte{0x2f}, std::byte{0x80}, std::byte{0x00}, std::byte{0x51}});
    CHECK(texel(four, 0, 3) == 255);
    CHECK(texel(four, 1, 3) == 34);
    CHECK(texel(four, 2, 3) == 0);
    CHECK(texel(four, 3, 3) == 136);
    CHECK(texel(four, 6, 3) == 17);
    CHECK(texel(four, 7, 3) == 85);

    std::vector<std::byte> eight;
    for (int i = 0; i < 8; ++i) eight.push_back(static_cast<std::byte>(i * 30 + 1));
    const Image full = with_alpha(8, eight);
    CHECK(texel(full, 5, 3) == 151);
}

TEST_CASE("BLP: DXT1, DXT3 and DXT5 by alpha type, stored as they are with their mips") {
    struct Case {
        std::uint8_t alpha_type, alpha_depth;
        PixelFormat format;
        std::size_t block;
    };
    // The alpha type decides, not the depth: DXT5 at depth 0 and DXT3 at depth 4 occur in real folders.
    const Case cases[] = {{0, 0, PixelFormat::BC1, 8},  {0, 1, PixelFormat::BC1, 8},  {1, 8, PixelFormat::BC2, 16},
                          {1, 4, PixelFormat::BC2, 16}, {7, 8, PixelFormat::BC3, 16}, {7, 0, PixelFormat::BC3, 16}};
    for (const Case& c : cases) {
        CAPTURE(static_cast<int>(c.alpha_type));
        CAPTURE(static_cast<int>(c.alpha_depth));
        BlpSpec s;
        s.alpha_type = c.alpha_type;
        s.alpha_depth = c.alpha_depth;
        s.has_mips = 1;
        s.width = 16;
        s.height = 8;
        // 16x8, 8x4, 4x2, 2x1, 1x1: 8, 2, 1, 1, 1 blocks.
        for (std::size_t blocks : {8u, 2u, 1u, 1u, 1u})
            s.levels.push_back(filled(blocks * c.block, static_cast<unsigned>(blocks)));
        std::string why;
        const auto img = decode_blp(make_blp(s), &why);
        REQUIRE_MESSAGE(img, why);
        CHECK(img->format == c.format);
        CHECK(img->width == 16);
        CHECK(img->height == 8);
        REQUIRE(img->mips.size() == 5);
        for (std::size_t l = 0; l < 5; ++l) CHECK(img->mips[l] == s.levels[l]);
    }
}

TEST_CASE("BLP: BGRA texels, opaque at alpha depth 0") {
    BlpSpec s;
    s.encoding = 3;
    s.alpha_depth = 8;
    s.width = 2;
    s.height = 1;
    s.levels = {{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}, std::byte{6}, std::byte{7},
                 std::byte{8}}};
    auto img = decode_blp(make_blp(s));
    REQUIRE(img);
    CHECK(img->mips[0] == std::vector<std::byte>{std::byte{3}, std::byte{2}, std::byte{1}, std::byte{4}, std::byte{7},
                                                 std::byte{6}, std::byte{5}, std::byte{8}});
    s.alpha_depth = 0;
    img = decode_blp(make_blp(s));
    REQUIRE(img);
    CHECK(img->mips[0][3] == std::byte{255});
    CHECK(img->mips[0][7] == std::byte{255});
}

TEST_CASE("BLP: the mip chain: the flag, missing and short levels") {
    BlpSpec s;
    s.width = 8;
    s.height = 8;
    for (std::size_t blocks : {4u, 1u, 1u, 1u}) s.levels.push_back(filled(blocks * 8, 3));
    // No mip flag: the first level only, though more are stored.
    s.has_mips = 0;
    CHECK(decode_blp(make_blp(s))->mips.size() == 1);
    // Any non-zero flag (1, 2 and 17 occur): every level.
    for (std::uint8_t flag : {std::uint8_t{1}, std::uint8_t{2}, std::uint8_t{17}}) {
        s.has_mips = flag;
        CHECK(decode_blp(make_blp(s))->mips.size() == 4);
    }
    // A missing level ends the chain; the levels before it stay.
    BlpSpec gap = s;
    gap.levels[2].clear();
    CHECK(decode_blp(make_blp(gap))->mips.size() == 2);
    // So does one shorter than its texels.
    BlpSpec short_level = s;
    short_level.levels[1].resize(4);
    CHECK(decode_blp(make_blp(short_level))->mips.size() == 1);
    // A cut file keeps the levels it still holds.
    auto cut = make_blp(s);
    cut.resize(cut.size() - 4);
    CHECK(decode_blp(cut)->mips.size() == 3);
    CHECK(describe_blp(make_blp(s)) == "BLP2 DXT1 8x8, 4 levels");
}

TEST_CASE("BLP: what is not read is refused, saying what it is") {
    auto refusal = [](const BlpSpec& s) {
        std::string why;
        CHECK_FALSE(decode_blp(make_blp(s), &why));
        return why;
    };
    BlpSpec good;
    good.levels = {filled(8, 1)};
    REQUIRE(decode_blp(make_blp(good)));

    BlpSpec v1 = good;
    v1.magic = "BLP1";
    CHECK(refusal(v1).find("versions 0 and 1") != std::string::npos);
    BlpSpec jpeg = good;
    jpeg.type = 0;
    CHECK(refusal(jpeg).find("JPEG") != std::string::npos);
    BlpSpec encoding = good;
    encoding.encoding = 9;
    CHECK(refusal(encoding).find("encoding 9") != std::string::npos);
    BlpSpec alpha_type = good;
    alpha_type.alpha_type = 3;
    CHECK(refusal(alpha_type).find("alpha type 3") != std::string::npos);
    BlpSpec depth = good;
    depth.encoding = 1;
    depth.alpha_depth = 2;
    CHECK(refusal(depth).find("alpha depth 2") != std::string::npos);
    BlpSpec empty = good;
    empty.width = 0;
    CHECK(refusal(empty).find("dimensions") != std::string::npos);
    BlpSpec missing = good;
    missing.levels.clear();
    CHECK(refusal(missing).find("level 0") != std::string::npos);
    CHECK_FALSE(decode_blp(std::vector<std::byte>(100, std::byte{0})));
    CHECK_FALSE(is_blp(std::vector<std::byte>(100, std::byte{0})));
    CHECK(describe_blp(make_blp(jpeg)).find("JPEG") != std::string::npos);
}

TEST_CASE("BLP: damaged files are refused or decoded, never read past their end (run it under HAILSTONE_SANITIZE)") {
    BlpSpec pal;
    pal.encoding = 1;
    pal.alpha_depth = 8;
    pal.has_mips = 1;
    pal.width = 8;
    pal.height = 4;
    pal.palette = test_palette();
    for (std::size_t texels : {32u, 8u, 2u, 1u}) pal.levels.push_back(filled(texels * 2, 5));
    BlpSpec dxt;
    dxt.alpha_type = 7;
    dxt.has_mips = 1;
    dxt.width = 8;
    dxt.height = 8;
    for (std::size_t blocks : {4u, 1u, 1u, 1u}) dxt.levels.push_back(filled(blocks * 16, 6));
    std::mt19937 rng(20261201);
    for (const BlpSpec* s : {&pal, &dxt}) {
        const auto good = make_blp(*s);
        for (int i = 0; i < 500; ++i) {
            auto bytes = good;
            // Mostly the header (the sizes and offsets a reader trusts), sometimes anywhere.
            const std::size_t span = (rng() % 4 == 0) ? bytes.size() : 148;
            for (int k = 0, n = 1 + static_cast<int>(rng() % 3); k < n; ++k)
                bytes[rng() % span] = static_cast<std::byte>(rng() & 0xff);
            if (auto img = decode_blp(bytes))
                for (std::size_t l = 0; l < img->mips.size(); ++l)
                    CHECK(img->mips[l].size() >= mip_size(img->format, std::max(1u, img->width >> l),
                                                          std::max(1u, img->height >> l)));
        }
        for (std::size_t cut = 0; cut < good.size(); cut += 13)
            (void)decode_blp(std::vector<std::byte>(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(cut)));
    }
}

TEST_CASE("BLP: once registered, decode_texture and describe_texture take BLP files") {
    REQUIRE(register_blp_decoder());
    const std::size_t count = texture_decoder_count();
    CHECK(register_blp_decoder()); // again: nothing more is added
    CHECK(texture_decoder_count() == count);
    BlpSpec s;
    s.alpha_type = 1;
    s.levels = {filled(16, 9)};
    const auto bytes = make_blp(s);
    const auto img = decode_texture(bytes);
    REQUIRE(img);
    CHECK(img->format == PixelFormat::BC2);
    CHECK(describe_texture(bytes) == "BLP2 DXT3 4x4, 1 level");
    std::string why;
    s.type = 0;
    CHECK_FALSE(decode_texture(make_blp(s), {}, &why));
    CHECK(why.find("JPEG") != std::string::npos);
}

// HAILSTONE_MPQ_DIR: a real archive folder. Every BLP its listfiles name (and no delete marker hides) decodes, each
// level at least its texels' size; the kinds found are counted. Without the variable this passes and checks nothing.
TEST_CASE("BLP: every BLP of a real archive folder decodes") {
    const char* env = std::getenv("HAILSTONE_MPQ_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_MPQ_DIR is not set: skipped");
        return;
    }
    const auto set = MpqArchiveSet::open(env);
    REQUIRE(set);
    std::map<std::string, std::pair<std::size_t, std::string>> kinds; // count, first file
    std::size_t decoded = 0, refused = 0;
    for (const std::string& name : set->listed_names()) {
        if (name.size() < 4) continue;
        std::string ext = name.substr(name.size() - 4);
        for (char& c : ext) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        if (ext != ".blp") continue;
        const auto data = set->read(name);
        if (!data) continue;
        std::string why;
        const auto img = decode_blp(*data, &why);
        if (!img) {
            ++refused;
            CAPTURE(name);
            FAIL_CHECK(why);
            continue;
        }
        ++decoded;
        for (std::size_t l = 0; l < img->mips.size(); ++l)
            if (img->mips[l].size() < mip_size(img->format, std::max(1u, img->width >> l), std::max(1u, img->height >> l)))
                FAIL_CHECK(name << ": level " << l << " short");
        // The description up to its size ("BLP2 palettized 4-bit alpha"), with the first file of each kind.
        const std::string text = describe_blp(*data);
        std::string kind;
        for (std::size_t from = 0, to = 0; from < text.size(); from = to + 1) {
            to = std::min(text.find(' ', from), text.size());
            const std::string word = text.substr(from, to - from);
            if (!word.empty() && word[0] >= '0' && word[0] <= '9' && word.find('x') != std::string::npos) break;
            kind += (kind.empty() ? "" : " ") + word;
        }
        auto& [count, example] = kinds[kind];
        if (count++ == 0) example = name;
    }
    MESSAGE(decoded << " decoded, " << refused << " refused");
    for (const auto& [kind, seen] : kinds) MESSAGE(kind << ": " << seen.first << " (" << seen.second << ")");
    CHECK(decoded > 0);
}
