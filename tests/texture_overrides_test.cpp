// assets/png_read.h and assets/texture_overrides.h: replacement textures.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string_view>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include <zlib.h>

#include "assets/dds_mips.h"
#include "assets/pack_kept.h"
#include "assets/png_read.h"
#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "core/byte_io.h"
#include "core/png_write.h"
#include "fuzz_support.h"
#include "render/zone_renderer.h"
#include "render/zone_texture_stream.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

using Px = std::array<int, 4>;

Px pixel(const Image& img, std::uint32_t x, std::uint32_t y) {
    std::size_t i = (std::size_t(y) * img.width + x) * 4;
    const auto& m = img.mips.at(0);
    return {std::to_integer<int>(m.at(i)), std::to_integer<int>(m.at(i + 1)), std::to_integer<int>(m.at(i + 2)),
            std::to_integer<int>(m.at(i + 3))};
}

void put32(std::vector<unsigned char>& out, std::uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<unsigned char>(v >> s));
}

void chunk(std::vector<unsigned char>& out, const char* type, const std::vector<unsigned char>& body) {
    put32(out, static_cast<std::uint32_t>(body.size()));
    std::size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), body.begin(), body.end());
    put32(out, static_cast<std::uint32_t>(crc32(0, out.data() + start, static_cast<uInt>(out.size() - start))));
}

// A PNG of the given header and filtered scanlines (each starting with its filter type), plus extra chunks before
// the data.
std::vector<std::byte> png(std::uint32_t w, std::uint32_t h, int depth, int color, int interlace,
                           const std::vector<unsigned char>& scanlines,
                           const std::vector<std::pair<const char*, std::vector<unsigned char>>>& extra = {}) {
    std::vector<unsigned char> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    std::vector<unsigned char> ihdr;
    put32(ihdr, w);
    put32(ihdr, h);
    ihdr.insert(ihdr.end(), {static_cast<unsigned char>(depth), static_cast<unsigned char>(color), 0, 0,
                             static_cast<unsigned char>(interlace)});
    chunk(out, "IHDR", ihdr);
    for (const auto& [type, body] : extra) chunk(out, type, body);
    uLongf size = compressBound(static_cast<uLong>(scanlines.size()));
    std::vector<unsigned char> packed(size);
    compress(packed.data(), &size, scanlines.data(), static_cast<uLong>(scanlines.size()));
    packed.resize(size);
    chunk(out, "IDAT", packed);
    chunk(out, "IEND", {});
    std::vector<std::byte> bytes(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) bytes[i] = static_cast<std::byte>(out[i]);
    return bytes;
}

// A 24-bit BMP, `rows` given top first (stored bottom first, as BMPs are).
std::vector<std::byte> bmp(std::uint32_t w, const std::vector<std::vector<Px>>& rows) {
    std::uint32_t h = static_cast<std::uint32_t>(rows.size());
    std::uint32_t stride = (w * 3 + 3) & ~3u;
    std::vector<unsigned char> out;
    auto le32 = [&](std::uint32_t v) { for (int s = 0; s < 32; s += 8) out.push_back(static_cast<unsigned char>(v >> s)); };
    auto le16 = [&](std::uint16_t v) { out.push_back(static_cast<unsigned char>(v & 0xff)); out.push_back(static_cast<unsigned char>(v >> 8)); };
    out.push_back('B');
    out.push_back('M');
    le32(54 + stride * h);
    le32(0);
    le32(54);
    le32(40);
    le32(w);
    le32(h);
    le16(1);
    le16(24);
    le32(0);
    le32(stride * h);
    le32(2835);
    le32(2835);
    le32(0);
    le32(0);
    for (std::uint32_t y = h; y-- > 0;) {
        for (const Px& p : rows[y]) out.insert(out.end(), {static_cast<unsigned char>(p[2]), static_cast<unsigned char>(p[1]),
                                                           static_cast<unsigned char>(p[0])});
        out.resize(out.size() + (stride - w * 3), 0);
    }
    std::vector<std::byte> bytes(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) bytes[i] = static_cast<std::byte>(out[i]);
    return bytes;
}

std::vector<std::byte> rgba_png(std::uint32_t w, const std::vector<std::vector<Px>>& rows) {
    std::vector<std::byte> px;
    for (const auto& row : rows)
        for (const Px& p : row)
            for (int c : p) px.push_back(static_cast<std::byte>(c));
    auto out = encode_png_rgba(px, w, static_cast<std::uint32_t>(rows.size()));
    std::vector<std::byte> bytes(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) bytes[i] = static_cast<std::byte>(out[i]);
    return bytes;
}

void write(const std::filesystem::path& p, const std::vector<std::byte>& data) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

const Px kRed{255, 0, 0, 255}, kBlue{0, 0, 255, 255}, kGreen{0, 255, 0, 255};

// A square BC4 DDS (ATI1) with its full chain, every texel `value`.
std::vector<std::byte> bc4_dds(std::uint8_t value, unsigned levels = 3) {
    const auto side = 1u << (levels - 1);
    ByteWriter w;
    for (char c : std::string_view("DDS ")) w.le(static_cast<std::uint8_t>(c));
    w.le<std::uint32_t>(124);
    w.le<std::uint32_t>(0x21007);
    w.le<std::uint32_t>(side);
    w.le<std::uint32_t>(side);
    w.zeros(8);
    w.le<std::uint32_t>(levels);
    w.zeros(44);
    w.le<std::uint32_t>(32);
    w.le<std::uint32_t>(0x4);
    for (char c : std::string_view("ATI1")) w.le(static_cast<std::uint8_t>(c));
    w.zeros(20);
    w.le<std::uint32_t>(0x1000);
    w.zeros(16);
    for (unsigned level = 0; level < levels; ++level) {
        const unsigned blocks = ((side >> level) + 3) / 4;
        for (unsigned i = 0; i < blocks * blocks; ++i) {
            w.le(value);
            w.le(value);
            w.zeros(6);
        }
    }
    return w.take();
}

int red_of(const Image& img, std::uint32_t x, std::uint32_t y) { return pixel(to_rgba8(img), x, y)[0]; }

} // namespace

TEST_CASE("png: RGBA round trip through the writer, and decode_texture takes it") {
    auto data = rgba_png(2, {{kRed, {10, 20, 30, 40}}, {kBlue, kGreen}});
    CHECK(is_png(data));
    auto img = decode_texture(data);
    REQUIRE(img);
    CHECK(img->width == 2);
    CHECK(img->height == 2);
    CHECK(pixel(*img, 0, 0) == kRed);
    CHECK(pixel(*img, 1, 0) == Px{10, 20, 30, 40});
    CHECK(pixel(*img, 0, 1) == kBlue);
    CHECK(describe_texture(data) == "PNG");
}

TEST_CASE("png: the filters, grey at 1 bit, a palette with tRNS, 16-bit RGB") {
    // RGB 8-bit, 2 x 2: row 0 Sub-filtered, row 1 Paeth-filtered.
    //   row 0: (10,20,30) (15,25,35)  -> sub: 10 20 30 | 5 5 5
    //   row 1: (12,22,32) (20,30,40)  -> paeth with a=left, b=up, c=up-left:
    //     x0: a=0,b=10,c=0 -> pred b=10 -> 2; ... computed below
    std::vector<unsigned char> lines = {1, 10, 20, 30, 5, 5, 5};
    {
        int up[6] = {10, 20, 30, 15, 25, 35}, cur[6] = {12, 22, 32, 20, 30, 40};
        lines.push_back(4);
        for (int i = 0; i < 6; ++i) {
            int a = i >= 3 ? cur[i - 3] : 0, b = up[i], c = i >= 3 ? up[i - 3] : 0;
            int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
            int pred = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            lines.push_back(static_cast<unsigned char>(cur[i] - pred));
        }
    }
    auto rgb = decode_png(png(2, 2, 8, 2, 0, lines));
    REQUIRE(rgb);
    CHECK(pixel(*rgb, 1, 0) == Px{15, 25, 35, 255});
    CHECK(pixel(*rgb, 0, 1) == Px{12, 22, 32, 255});
    CHECK(pixel(*rgb, 1, 1) == Px{20, 30, 40, 255});

    // Grey, 1 bit, 3 x 1: 1 0 1; Up and Average on a single row act on zeros above.
    auto grey = decode_png(png(3, 1, 1, 0, 0, {2, 0b10100000}));
    REQUIRE(grey);
    CHECK(pixel(*grey, 0, 0) == Px{255, 255, 255, 255});
    CHECK(pixel(*grey, 1, 0) == Px{0, 0, 0, 255});

    // A 2-bit palette with index 1 see-through.
    auto pal = decode_png(png(2, 1, 2, 3, 0, {0, 0b01100000}, {{"PLTE", {1, 2, 3, 4, 5, 6, 7, 8, 9}}, {"tRNS", {255, 0}}}));
    REQUIRE(pal);
    CHECK(pixel(*pal, 0, 0) == Px{4, 5, 6, 0});
    CHECK(pixel(*pal, 1, 0) == Px{7, 8, 9, 255});

    // 16-bit RGB keeps the high bytes; tRNS keys a colour out.
    auto deep = decode_png(png(2, 1, 16, 2, 0, {0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0, 1, 0, 2, 0, 3},
                               {{"tRNS", {0, 1, 0, 2, 0, 3}}}));
    REQUIRE(deep);
    CHECK(pixel(*deep, 0, 0) == Px{0x12, 0x56, 0x9a, 255});
    CHECK(pixel(*deep, 1, 0) == Px{0, 0, 0, 0});

    std::string why;
    CHECK_FALSE(decode_png(png(2, 1, 8, 0, 0, {9, 1, 2}), &why)); // filter type 9
    CHECK(why == "bad filter type");
}

TEST_CASE("png: a header the image data cannot fill, or too many pixels, is refused before it allocates") {
    std::string why;
    // 16384 x 16384 RGBA at 16 bits wants 2 GiB of scanlines from a few bytes of IDAT.
    CHECK_FALSE(decode_png(png(16384, 16384, 16, 6, 0, {0, 0, 0}), &why));
    CHECK(why == "bad size");
    // 8192 x 8192 is allowed by size, but 64 MiB of 1-bit rows cannot come from a dozen bytes of deflate.
    CHECK_FALSE(decode_png(png(8192, 8192, 1, 0, 0, {0, 0}), &why));
    CHECK(why == "image data too short for its size");
    CHECK_FALSE(decode_png(png(8193, 8192, 1, 0, 0, {0, 0}), &why));
    CHECK(why == "bad size");
    // A real 1024 x 1024 1-bit image of zeros: 128 KiB of rows deflate to about 150 bytes, within the ratio.
    std::vector<unsigned char> rows;
    for (int y = 0; y < 1024; ++y) {
        rows.push_back(0);
        rows.insert(rows.end(), 128, 0);
    }
    auto big = decode_png(png(1024, 1024, 1, 0, 0, rows), &why);
    REQUIRE(big);
    CHECK(pixel(*big, 1023, 1023) == Px{0, 0, 0, 255});
}

TEST_CASE("png: rows are inflated one at a time, the filtered stream never held whole") {
    // 4096 x 2048 RGBA at 16 bits: 64 MiB of filtered rows for a 32 MiB image. Decoding once held the rows twice
    // (inflated and unfiltered) besides the image; the allocation guard fails any single request over 64 MiB.
    const std::uint32_t w = 4096, h = 2048;
    std::vector<unsigned char> rows;
    rows.reserve((std::size_t{w} * 8 + 1) * h);
    for (std::uint32_t y = 0; y < h; ++y) {
        rows.push_back(y == 0 ? 0 : 2); // none, then up
        for (std::uint32_t x = 0; x < w * 8; ++x) rows.push_back(y == 0 ? static_cast<unsigned char>(x * 7) : 0);
    }
    auto file = png(w, h, 16, 6, 0, rows);
    rows = {};
    std::string why;
    hailstone::fuzz::arm_allocation_guard(true);
    std::optional<Image> img;
    bool huge = false;
    try {
        img = decode_png(file, &why);
    } catch (const hailstone::fuzz::HugeAllocation&) {
        huge = true;
    }
    hailstone::fuzz::arm_allocation_guard(false);
    CHECK_FALSE(huge);
    REQUIRE_MESSAGE(img, why);
    // Each channel's high byte: pixel x's bytes are 8x .. 8x + 7, so R, G, B, A are (8x) * 7, (8x + 2) * 7, ...
    CHECK(pixel(*img, 1, h - 1) == Px{56, 70, 84, 98});
    CHECK(pixel(*img, 0, 0) == Px{0, 14, 28, 42});
}

TEST_CASE("png: a stream that ends before the image, or runs on past it, is refused") {
    std::string why;
    std::vector<unsigned char> lines = {0, 1, 2, 0, 3, 4};
    REQUIRE(decode_png(png(2, 2, 8, 0, 0, lines)));
    auto short_lines = lines;
    short_lines.pop_back();
    CHECK_FALSE(decode_png(png(2, 2, 8, 0, 0, short_lines), &why));
    CHECK(why == "bad image data");
    auto long_lines = lines;
    long_lines.push_back(9);
    CHECK_FALSE(decode_png(png(2, 2, 8, 0, 0, long_lines), &why));
    CHECK(why == "bad image data");
}

TEST_CASE("png: Adam7 interlacing puts each pass's pixels back in place") {
    // 3 x 3 grey: value = 10 y + x. Passes (x0, y0, dx, dy): 1 (0,0,8,8): (0,0); 2 (4,0): none; 3 (0,4): none;
    // 4 (2,0,4,4): (2,0); 5 (0,2,2,4): (0,2) (2,2); 6 (1,0,2,2): (1,0) (1,2); 7 (0,1,1,2): row 1.
    std::vector<unsigned char> lines = {0, 0,      // pass 1
                                        0, 2,      // pass 4
                                        0, 20, 22, // pass 5
                                        0, 1, 0, 21, // pass 6: two rows of one pixel
                                        0, 10, 11, 12}; // pass 7
    auto img = decode_png(png(3, 3, 8, 0, 1, lines));
    REQUIRE(img);
    for (std::uint32_t y = 0; y < 3; ++y)
        for (std::uint32_t x = 0; x < 3; ++x) {
            int v = static_cast<int>(10 * y + x);
            CHECK(pixel(*img, x, y) == Px{v, v, v, 255});
        }
}

TEST_CASE("texture overrides: by name in any case and extension, a zone's own first, turned as the original") {
    hailstone::test::ScratchDir dir_scratch("texture_overrides_test");
    auto dir = dir_scratch.path();
    write(dir / "kbarkd.png", rgba_png(1, {{kRed}, {kBlue}}));
    write(dir / "gfaydark" / "KBARKD.PNG", rgba_png(1, {{kGreen}, {kGreen}}));
    write(dir / "pack" / "leaf.png", rgba_png(2, {{kRed, kRed}, {kRed, kRed}}));
    write(dir / "notes.txt", {});

    TextureOverrides& o = texture_overrides();
    o.set_folder(dir);
    REQUIRE(o.find("KBARKD.BMP"));
    CHECK(o.find("KBARKD.BMP")->filename() == "kbarkd.png");
    CHECK(o.find("kbarkd.dds", "gfaydark")->filename() == "KBARKD.PNG");
    CHECK(o.find("kbarkd.bmp", "qeynos2")->filename() == "kbarkd.png");
    CHECK(o.find("leaf.bmp"));
    CHECK_FALSE(o.find("notes.bmp"));
    CHECK_FALSE(o.find("other.bmp"));

    // The override is upright; a BMP original read for a WLD mesh has its rows bottom first, so the override is
    // turned the same way. Without the flag (a character's texture: the caller turns it) it stays upright.
    std::optional<std::vector<std::byte>> original = bmp(1, {{kGreen}, {kGreen}});
    std::size_t before = o.applied();
    auto wld = decode_game_texture("kbarkd.bmp", original, {.wld_bmp_rows = true});
    REQUIRE(wld);
    CHECK(pixel(*wld, 0, 0) == kBlue);
    CHECK(pixel(*wld, 0, 1) == kRed);
    auto plain = decode_game_texture("kbarkd.bmp", original);
    REQUIRE(plain);
    CHECK(pixel(*plain, 0, 0) == kRed);
    CHECK(o.applied() == before + 2);

    // A masked texture's fully opaque override takes the original's cut-out (its palette index 0) at its own size:
    // here the original is a 24-bit BMP, all opaque, so nothing changes; and no override: the original.
    auto masked = decode_game_texture("leaf.bmp", original, {.palette_index0_transparent = true});
    REQUIRE(masked);
    CHECK(masked->width == 2);
    CHECK(pixel(*masked, 1, 1) == kRed);
    auto none = decode_game_texture("rock.bmp", original);
    REQUIRE(none);
    CHECK(pixel(*none, 0, 0) == kGreen);
    std::string why;
    CHECK_FALSE(decode_game_texture("rock.bmp", std::optional<std::vector<std::byte>>{}, {}, &why));
    CHECK(why == "not found");

    const std::filesystem::path packs = std::filesystem::temp_directory_path() / "hs" / "textures";
    CHECK(texture_folder_setting("", packs) == packs / "default");
    CHECK(texture_folder_setting("OFF", packs).empty());
    CHECK(texture_folder_setting("hd", packs) == packs / "hd");
    const std::filesystem::path elsewhere = std::filesystem::temp_directory_path() / "packs" / "hd";
    CHECK(texture_folder_setting(elsewhere.string(), packs) == elsewhere);

    o.set_folder({});
    CHECK_FALSE(o.find("KBARKD.BMP"));
    std::filesystem::remove_all(dir);
}

TEST_CASE("terrain skips an empty overlay before loading details and respects color overrides") {
    hailstone::test::ScratchDir dir("empty_overlay");
    auto& pack = texture_overrides();
    struct Restore {
        std::filesystem::path folder;
        ~Restore() { texture_overrides().set_folder(folder); }
    } restore{pack.folder()};
    pack.set_folder({});
    Zone zone;
    zone.name = "test";
    auto& mesh = zone.terrain.emplace_back();
    mesh.vertices.resize(3);
    mesh.vertices[1].position = {0, 1, 0};
    mesh.vertices[2].position = {1, 0, 0};
    mesh.indices = {0, 1, 2};
    mesh.parts = {{0, 3, 0, true}, {0, 3, 1, false}};
    mesh.materials.resize(2);
    mesh.materials[0].eqg_shader = EqgShader::TerrainTile;
    mesh.materials[0].frames = {"base.bmp"};
    zone.generated_files["base.bmp"] = bmp(1, {{kGreen}});
    auto& overlay = mesh.materials[1];
    overlay.eqg_shader = EqgShader::TerrainTile;
    overlay.effect.overlay = overlay.effect.empty_overlay = true;
    overlay.effect.textures = {"", "detail.bmp"};
    overlay.effect.detail_scale.w = 1;
    overlay.frames = {"__terrain_test_0_1_c.png"};
    const auto& original = zone.generated_files[overlay.frames.front()] = rgba_png(1, {{{255, 0, 0, 0}}});
    const auto counts = [&] {
        auto p = render::ZoneRenderer::prepare(zone, {}, 8);
        REQUIRE(p);
        return render::ZoneRenderer::prepared_counts(*p);
    };
    write(dir.path() / "unrelated.png", rgba_png(1, {{kBlue}}));
    for (const auto& folder : {std::filesystem::path{}, dir.path()}) {
        pack.set_folder(folder);
        const auto n = counts();
        CHECK(n.triangles == 1);
        CHECK(n.textures == 2); // white and the base
        CHECK(n.absent == 0);   // no detail lookup
        CHECK(n.blended_ground_draws == 0);
    }
    SUBCASE("a little coverage") {
        overlay.effect.empty_overlay = false;
        zone.generated_files[overlay.frames.front()] = rgba_png(2, {{{0, 0, 0, 0}, {0, 0, 0, 1}}});
    }
    SUBCASE("zone override") { write(dir.path() / zone.name / overlay.frames.front(), rgba_png(1, {{kBlue}})); }
    SUBCASE("alpha-reading variant") { write(dir.path() / "__terrain_test_0_1_c.k.png", rgba_png(1, {{kBlue}})); }
    SUBCASE("content override") {
        char hex[17];
        std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(texture_content_hash(original)));
        write(dir.path() / "by-hash" / (std::string(hex) + ".png"), rgba_png(1, {{kBlue}}));
    }
    pack.set_folder(dir.path());
    const auto n = counts();
    CHECK(n.triangles == 2);
    CHECK(n.blended_ground_draws == 1);
    CHECK(n.absent == 1);
    CHECK(n.undecodable == 0);
    CHECK(mesh.parts.size() == 2);
}

TEST_CASE("zone texture preparation skips unused pack maps and separates missing, invalid and full slots") {
    using render::ZoneRenderer;
    Zone zone;
    auto& mesh = zone.terrain.emplace_back();
    mesh.vertices.resize(3);
    mesh.vertices[1].position = {0, 1, 0};
    mesh.vertices[2].position = {1, 0, 0};
    mesh.vertices[1].uv = {0, 1};
    mesh.vertices[2].uv = {1, 0};
    mesh.indices = {0, 1, 2};
    mesh.parts.push_back({0, 3, 0, true});
    auto& material = mesh.materials.emplace_back();
    material.frames = {"stone.bmp"};
    const auto count = [&](std::uint32_t slots = 8, bool maps = true) {
        render::ZoneRenderOptions options;
        options.material_maps = maps;
        auto p = ZoneRenderer::prepare(zone, options, slots);
        REQUIRE(p);
        return ZoneRenderer::prepared_counts(*p);
    };
    hailstone::test::ScratchDir dir("zone_pack_lookup");
    auto& pack = texture_overrides();
    struct Restore {
        std::filesystem::path folder;
        bool maps;
        ~Restore() {
            texture_overrides().set_folder(folder);
            texture_overrides().set_material_maps(maps);
        }
    } restore{pack.folder(), pack.material_maps()};
    pack.set_material_maps(true);
    pack.set_folder({});
    CHECK(count().absent == 1);
    zone.generated_files["stone.bmp"] = {std::byte{0}};
    CHECK(count().undecodable == 1);
    zone.generated_files["stone.bmp"] = bmp(1, {{kRed}});
    CHECK(count(1).out_of_slots == 1);
    CHECK(count().pack_map_lookups == 0);
    CHECK(count().tangents == 0);
    write(dir.path() / "stone.n.dds", bc4_dds(30));
    write(dir.path() / "stone.r.dds", bc4_dds(20));
    write(dir.path() / "stone.h.dds", bc4_dds(50));
    pack.set_folder(dir.path());
    CHECK(count(8, false).pack_map_lookups == 0);
    CHECK(count(8, false).tangents == 0);
    pack.set_material_maps(false);
    CHECK(count().pack_map_lookups == 0);
    CHECK(count().tangents == 0);
    pack.set_material_maps(true);
    CHECK(count().textures == 5); // white, diffuse, normal, roughness, height
    CHECK(count().tangents == 3);
    material.effect.specular = true;
    CHECK(count().pack_map_lookups == 0);
    material.effect.specular = false;
    material.effect.normal_map = "native.bmp";
    CHECK(count().textures == 5); // missing native map still permits a pack
    zone.generated_files["native.bmp"] = bmp(1, {{kBlue}});
    CHECK(count().textures == 3);
    CHECK(count().pack_map_lookups == 0);
    CHECK(count(8, false).tangents == 3); // native maps are independent of the pack setting
    auto plain = mesh;
    plain.materials.front().effect.normal_map.clear();
    for (auto& v : plain.vertices) v.position.x += 1.0f; // apart, or the two triangles share their vertices
    zone.terrain.push_back(std::move(plain));
    CHECK(count(8, false).tangents == 3);
    CHECK(count().tangents == 6);
}

TEST_CASE("zone texture preparation shares identical terrain images after individual pack overrides") {
    test::ScratchDir dir("terrain_slots");
    struct Restore {
        std::filesystem::path folder;
        ~Restore() { texture_overrides().set_folder(folder); }
    } restore{texture_overrides().folder()};
    texture_overrides().set_folder({});
    Zone zone;
    auto& mesh = zone.terrain.emplace_back();
    mesh.vertices.resize(3);
    mesh.vertices[1].position = {0, 1, 0};
    mesh.vertices[2].position = {1, 0, 0};
    mesh.indices = {0, 1, 2};
    mesh.parts.push_back({0, 3, 0, true});
    mesh.parts.push_back({0, 3, 1, true});
    for (const char* name : {"__terrain_a.bmp", "__terrain_b.bmp"}) {
        auto& m = mesh.materials.emplace_back();
        m.eqg_shader = EqgShader::TerrainTile;
        m.frames = {name};
        m.effect.detail_scale.w = 2.0f;
        m.effect.textures = {name};
        zone.generated_files[name] = bmp(1, {{kRed}});
    }
    auto count = [&](std::uint32_t slots) {
        const auto p = render::ZoneRenderer::prepare(zone, {}, slots);
        REQUIRE(p);
        return render::ZoneRenderer::prepared_counts(*p);
    };
    auto same = count(3); // white, one color, one linear mask
    CHECK(same.textures == 3);
    CHECK(same.data_textures == 1);
    CHECK(same.out_of_slots == 0);
    write(dir.path() / "__terrain_b.png", rgba_png(1, {{kBlue}}));
    texture_overrides().set_folder(dir.path());
    CHECK(count(3).out_of_slots == 2);
    CHECK(count(5).textures == 5);
    texture_overrides().set_folder({});
    // The same pixels in a different shape cannot share an image.
    zone.generated_files["__terrain_a.bmp"] = bmp(2, {{kRed, kRed}});
    zone.generated_files["__terrain_b.bmp"] = bmp(1, {{kRed}, {kRed}});
    CHECK(count(5).textures == 5);
    // Identical base level, different authored lower mip.
    zone.generated_files["__terrain_a.bmp"] = bc4_dds(15);
    auto& other = zone.generated_files["__terrain_b.bmp"];
    other = bc4_dds(15);
    other.back() = std::byte{1};
    CHECK(count(5).textures == 5);
}

TEST_CASE("zone texture preparation separates real diffuse maps from water and lava normals") {
    Zone zone;
    auto& mesh = zone.terrain.emplace_back();
    mesh.vertices.resize(3);
    mesh.vertices[1].position = {0, 1, 0};
    mesh.vertices[2].position = {1, 0, 0};
    mesh.indices = {0, 1, 2};
    mesh.parts.push_back({0, 3, 0, true});
    auto& m = mesh.materials.emplace_back();
    zone.generated_files["normal.bmp"] = bmp(2, {{kBlue, kRed}, {kRed, kBlue}});
    zone.generated_files["diffuse.bmp"] = bmp(1, {{kRed}});
    m.effect.textures = {"normal.bmp"};
    for (auto shader : {EqgShader::Water, EqgShader::LavaH}) {
        m.eqg_shader = shader;
        for (const char* name : {"normal.bmp", "diffuse.bmp", "missing.bmp"}) {
            m.frames = {name};
            const auto p = render::ZoneRenderer::prepare(zone, {}, 8);
            REQUIRE(p);
            auto counts = render::ZoneRenderer::prepared_counts(*p);
            CHECK(counts.textures == (m.frames.front() == "diffuse.bmp" ? 3u : 2u));
            CHECK(counts.data_textures == 1);
            CHECK(counts.absent == (m.frames.front() == "missing.bmp" ? 1u : 0u));
        }
    }
    m.frames = {"normal.bmp"};
    auto bytes = [&] {
        const auto p = render::ZoneRenderer::prepare(zone, {}, 2);
        REQUIRE(p);
        return render::ZoneRenderer::prepared_bytes(*p);
    };
    zone.generated_files["normal.bmp"] = bc4_dds(55);
    const auto authored = bytes(); // three compressed blocks, 24 bytes
    auto& single = zone.generated_files["normal.bmp"];
    single[28] = std::byte{1}; // level 0 only
    single.resize(136);
    CHECK(bytes() == authored + 40); // expanded to 4 × 4 RGBA for linear mip generation
}

TEST_CASE("texture packs: by content hash before name, the masked variant, maps, files with mips used as stored") {
    hailstone::test::ScratchDir dir_scratch("texture_pack_test");
    auto dir = dir_scratch.path();
    const std::vector<std::byte> city1 = bmp(1, {{kRed}}), city2 = bmp(1, {{kBlue}});
    const std::uint64_t h1 = texture_content_hash(city1);
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h1));
    write(dir / "w1.dds", bc4_dds(10));
    write(dir / "by-hash" / (std::string(hex) + ".dds"), bc4_dds(20));
    write(dir / "by-hash" / (std::string(hex) + ".n.dds"), bc4_dds(30));
    write(dir / "leaf.dds", bc4_dds(40));
    write(dir / "leaf.m.dds", bc4_dds(50));
    write(dir / "leaf.r.dds", bc4_dds(60));
    write(dir / "leaf.h.dds", bc4_dds(70));

    TextureOverrides& o = texture_overrides();
    o.set_folder(dir);
    CHECK(o.has_hashed());
    CHECK(texture_content_hash({}) == 0xcbf29ce484222325ull);
    CHECK_FALSE(o.find(hex)); // by-hash/ files are found only by hash

    // The archive whose w1 hashes to the by-hash file gets it; another w1 gets the named one. Both keep their mips
    // and compression: a built pack's rows are already the WLD meshes'.
    std::optional<std::vector<std::byte>> a = city1, b = city2;
    TextureMapSource source;
    auto first = decode_game_texture("w1.bmp", a, {.wld_bmp_rows = true}, nullptr, {}, &source);
    REQUIRE(first);
    CHECK(source.hash == h1);
    CHECK(source.bmp);
    const auto saved = decode_texture_map_from_source("w1.bmp", source, TextureMap::Normal, true);
    REQUIRE(saved);
    CHECK(red_of(*saved, 0, 0) == 30);
    CHECK(first->format == PixelFormat::BC4);
    CHECK(first->mips.size() == 3);
    CHECK(red_of(*first, 0, 0) == 20);
    auto second = decode_game_texture("w1.bmp", b, {.wld_bmp_rows = true});
    REQUIRE(second);
    CHECK(red_of(*second, 0, 0) == 10);
    // A caller wanting a BMP's rows upright gets it decoded and turned.
    auto upright = decode_game_texture("w1.bmp", b);
    REQUIRE(upright);
    CHECK(upright->format == PixelFormat::RGBA8);
    CHECK(upright->mips.size() == 1);

    // Masked materials take the .m variant of an 8-bit BMP's texture (here any BMP); others the plain one.
    CHECK(red_of(*decode_game_texture("leaf.bmp", b, {.palette_index0_transparent = true, .wld_bmp_rows = true}), 0, 0) == 50);
    CHECK(red_of(*decode_game_texture("leaf.bmp", b, {.wld_bmp_rows = true}), 0, 0) == 40);

    // Maps are found as the colour is.
    auto normal = decode_texture_map("w1.bmp", a, TextureMap::Normal, true);
    REQUIRE(normal);
    CHECK(red_of(*normal, 0, 0) == 30);
    CHECK_FALSE(decode_texture_map("w1.bmp", b, TextureMap::Normal, true));
    auto rough = decode_texture_map("LEAF.BMP", b, TextureMap::Roughness, true);
    REQUIRE(rough);
    CHECK(red_of(*rough, 0, 0) == 60);
    CHECK_FALSE(decode_texture_map("leaf.bmp", b, TextureMap::Normal, true));
    auto height = decode_texture_map("leaf.bmp", b, TextureMap::Height, true);
    REQUIRE(height);
    CHECK(red_of(*height, 0, 0) == 70);
    CHECK_FALSE(decode_texture_map("w1.bmp", a, TextureMap::Height, true));

    o.set_folder({});
    CHECK_FALSE(o.has_hashed());
    std::filesystem::remove_all(dir);
}

TEST_CASE("texture overrides: the Options window's texture pack choice") {
    hailstone::test::ScratchDir dir("texture_packs");
    const std::filesystem::path packs = dir.path() / "textures";
    std::filesystem::create_directories(packs / "hd");
    std::filesystem::create_directories(packs / "default");
    std::filesystem::create_directories(packs / "hd-high");
    std::ofstream(packs / "notes.txt") << "not a pack";
    const auto names = texture_pack_names(packs);
    CHECK(names == std::vector<std::string>{"default", "hd", "hd-high"});
    CHECK(texture_pack_names(dir.path() / "missing").empty());
    // the choice list is "Off", then the names
    CHECK(texture_pack_choice("off", names) == 0);
    CHECK(texture_pack_choice("OFF", names) == 0);
    CHECK(texture_pack_choice("", names) == 1); // the pack "default"
    CHECK(texture_pack_choice("hd-high", names) == 3);
    CHECK(texture_pack_choice("/somewhere/else", names) == -1);
    CHECK(texture_pack_choice("gone", names) == -1);
    CHECK(texture_pack_value(0, names) == "off");
    CHECK(texture_pack_value(1, names) == "");
    CHECK(texture_pack_value(2, names) == "hd");
    CHECK_FALSE(texture_pack_value(4, names));
    CHECK_FALSE(texture_pack_value(-1, names));
    // each choice stores what reads back as itself
    for (int c = 0; c <= 3; ++c) CHECK(texture_pack_choice(*texture_pack_value(c, names), names) == c);
}

TEST_CASE("texture overrides: the folder changes while other threads look textures up") {
    // A character's own settings change the pack at zone-in while models load on other threads: a lookup sees the
    // old index or the new one, never one being built or freed.
    hailstone::test::ScratchDir dir_scratch("texture_overrides_swap");
    const auto dir = dir_scratch.path();
    for (int i = 0; i < 300; ++i) write(dir / ("zone" + std::to_string(i % 7)) / ("tex" + std::to_string(i) + ".png"), {});
    TextureOverrides& o = texture_overrides();
    o.set_folder({});
    std::atomic<bool> done{false};
    std::atomic<int> found{0}, wrong{0}, started{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 3; ++t)
        readers.emplace_back([&, t] {
            ++started;
            for (int i = 0; !done; ++i) {
                const std::string name = "TEX" + std::to_string((i * 7 + t) % 300) + ".BMP";
                auto file = o.find(name, "zone" + std::to_string(i % 7));
                if (!file) continue;
                ++found;
                if (file->stem() != "tex" + std::to_string((i * 7 + t) % 300)) ++wrong;
            }
        });
    // The swaps start once every reader runs, and go on past 40 until a reader has found a file: under Wine a thread
    // could start after 40 swaps were over, and the run checked nothing.
    while (started < 3) std::this_thread::yield();
    for (int i = 0; i < 40 || (found == 0 && i < 100000); ++i) o.set_folder(i % 2 ? std::filesystem::path() : dir);
    done = true;
    for (auto& r : readers) r.join();
    o.set_folder({});
    CHECK(found > 0);
    CHECK(wrong == 0);
}

TEST_CASE("texture overrides: a character's pack, and back to the one before, keeps what was read of each") {
    // A window showing boxes whose characters use different packs goes back and forth between two: the one before
    // comes back with its generation, so the M2 tables kept for it (PackKept) are used again, not read anew.
    hailstone::test::ScratchDir dir_scratch("texture_overrides_use_folder");
    const auto a = dir_scratch.path() / "a";
    const auto b = dir_scratch.path() / "b";
    write(a / "one.png", {});
    write(b / "two.png", {});
    TextureOverrides& o = texture_overrides();
    o.set_folder(a);
    const std::uint64_t ga = o.generation();
    o.use_folder(a); // (the one in use: nothing)
    CHECK(o.generation() == ga);
    o.use_folder(b);
    const std::uint64_t gb = o.generation();
    CHECK(gb != ga);
    CHECK(o.find("two.bmp"));
    o.use_folder(a);
    CHECK(o.generation() == ga);
    CHECK(o.find("one.bmp"));
    CHECK_FALSE(o.find("two.bmp"));
    o.use_folder(b);
    CHECK(o.generation() == gb);
    // None, then a: b was the one before, so a is read again, with a new generation.
    o.use_folder({});
    o.use_folder(a);
    CHECK(o.generation() != ga);
    // set_folder reads the folder again, even the same one (a pack edited on disk).
    const std::uint64_t again = o.generation();
    o.set_folder(a);
    CHECK(o.generation() != again);
    o.set_folder({});

    struct Tables {
        std::uint64_t generation = 0;
    };
    PackKept<Tables> kept;
    kept.keep(std::make_shared<Tables>(Tables{1}));
    kept.keep(std::make_shared<Tables>(Tables{2}));
    bool back = true;
    CHECK(kept.find(2, &back));
    CHECK_FALSE(back);
    CHECK(kept.find(1, &back));
    CHECK(back);                   // (the one before: now the newest again)
    CHECK(kept.find(1, &back));
    CHECK_FALSE(back);
    kept.keep(std::make_shared<Tables>(Tables{3}));
    CHECK(kept.find(1));
    CHECK_FALSE(kept.find(2)); // (the oldest went)
}

TEST_CASE("zone streaming: prepare keeps only the small chain unless another draw needs the full image") {
    test::ScratchDir dir("zone_cpu_mips");
    auto& pack = texture_overrides();
    struct Restore {
        std::filesystem::path folder;
        bool maps;
        ~Restore() {
            texture_overrides().set_folder(folder);
            texture_overrides().set_material_maps(maps);
        }
    } restore{pack.folder(), pack.material_maps()};
    write(dir.path() / "stone.dds", bc4_dds(10, 10));
    write(dir.path() / "stone.r.dds", bc4_dds(20, 10));
    pack.set_folder(dir.path());
    pack.set_material_maps(true);
    Zone zone;
    auto& mesh = zone.terrain.emplace_back();
    mesh.vertices.resize(3);
    mesh.vertices[1].position = {0, 1, 0};
    mesh.vertices[2].position = {1, 0, 0};
    mesh.indices = {0, 1, 2};
    mesh.parts.push_back({0, 3, 0, true});
    mesh.materials.emplace_back().frames = {"stone.bmp"};
    auto bytes = [&](std::uint32_t max_side, std::size_t textures = 3) {
        const auto p = render::ZoneRenderer::prepare(zone, {}, 8, {max_side, 8u << 20});
        REQUIRE(p);
        CHECK(render::ZoneRenderer::prepared_counts(*p).textures == textures);
        return render::ZoneRenderer::prepared_bytes(*p);
    };
    // Each 512-square BC4 top level has 128 x 128 eight-byte blocks.
    CHECK(bytes(0) == bytes(4096) + 2 * 128 * 128 * 8);
    CHECK(bytes(256) == bytes(0));
    mesh.parts.push_back({0, 3, 1, true});
    mesh.materials.emplace_back().frames = {"stone.bmp", "stone.bmp"};
    CHECK(bytes(4096) == bytes(0));
    // A masked variant has its own colour slot, but both draws share the roughness map.
    mesh.materials.back().frames = {"stone.bmp"};
    mesh.materials.back().blend = BlendMode::Masked;
    CHECK(bytes(0, 4) == bytes(4096, 4) + 128 * 128 * 8);
}

TEST_CASE("zone streaming: the tail and the reread keep the resolved colour variant and data map") {
    test::ScratchDir dir("zone_stream");
    auto& pack = texture_overrides();
    struct Restore {
        std::filesystem::path folder;
        bool maps;
        ~Restore() {
            texture_overrides().set_folder(folder);
            texture_overrides().set_material_maps(maps);
        }
    } restore{pack.folder(), pack.material_maps()};
    write(dir.path() / "stone.dds", bc4_dds(10, 10));
    write(dir.path() / "stone.k.dds", bc4_dds(30, 10));
    write(dir.path() / "stone.r.dds", bc4_dds(60, 10));
    pack.set_folder(dir.path());
    pack.set_material_maps(true);
    PackMipSource colour, rough;
    TextureMapSource source;
    auto tail = decode_game_texture("stone.bmp", std::optional<std::vector<std::byte>>{},
                                    {.wld_bmp_rows = true, .reads_alpha = true}, nullptr, {}, &source, &colour);
    REQUIRE(tail);
    REQUIRE(colour.file == dir.path() / "stone.k.dds");
    CHECK(colour.drop == 1);
    CHECK(colour.header_bytes == 128);
    CHECK(colour.offset == 128 + 128 * 128 * 8);
    CHECK(tail->width == 256);
    CHECK(tail->height == 256);
    CHECK(tail->mips.size() == 9);
    CHECK(red_of(*tail, 0, 0) == 30);
    auto map = decode_texture_map_from_source("stone.bmp", source, TextureMap::Roughness, true, {}, &rough);
    REQUIRE(map);
    PackMipSource actor;
    auto actor_map = decode_texture_map("stone.bmp", std::nullopt, TextureMap::Roughness, true, {}, &actor);
    REQUIRE(actor_map);
    CHECK(actor_map->width == 256);
    CHECK(actor.file == rough.file);
    CHECK(actor.offset == rough.offset);
    CHECK(actor.drop == rough.drop);
    // A caller without a streaming source still gets the original full image.
    auto ordinary = decode_texture_map_from_source("stone.bmp", source, TextureMap::Roughness, true);
    REQUIRE(ordinary);
    CHECK(ordinary->width == 512);
    CHECK(ordinary->mips.size() == 10);
    pack.set_folder({});
    const auto reread = colour.reload();
    REQUIRE(reread);
    REQUIRE(reread->width == 512);
    REQUIRE(reread->mips.size() == 10);
    CHECK(std::equal(tail->mips.begin(), tail->mips.end(), reread->mips.begin() + 1, reread->mips.end()));
    auto saved = rough.reload();
    REQUIRE(saved);
    REQUIRE(saved->mips.size() == 10);
    CHECK(std::equal(map->mips.begin(), map->mips.end(), saved->mips.begin() + 1, saved->mips.end()));
    CHECK(saved->mips == ordinary->mips);
    auto changed = rough;
    changed.modified += std::filesystem::file_time_type::duration{1};
    CHECK_FALSE(changed.reload());
    // Simulate a replacement with an unchanged timestamp and size.
    write(rough.file, bc4_dds(61, 10));
    rough.modified = std::filesystem::last_write_time(rough.file);
    CHECK_FALSE(rough.reload());
    auto updated = bc4_dds(30, 10);
    updated[32] = std::byte{1}; // reserved header field, leaving the mip data unchanged
    write(colour.file, updated);
    colour.modified = std::filesystem::last_write_time(colour.file);
    CHECK_FALSE(colour.reload());
    std::filesystem::remove(colour.file);
    CHECK_FALSE(colour.reload());
}

TEST_CASE("zone streaming: DX10 ranges use whole blocks and refuse ambiguous or incomplete chains") {
    auto header = [](unsigned format, unsigned width, unsigned levels, unsigned count = 1) {
        ByteWriter w;
        w.bytes(std::as_bytes(std::span("DDS ", 4)));
        w.le<std::uint32_t>(124);
        w.zeros(4);
        w.le<std::uint32_t>(3);
        w.le(width);
        w.zeros(8);
        w.le(levels);
        w.zeros(44);
        w.le<std::uint32_t>(32);
        w.le<std::uint32_t>(0x4);
        w.bytes(std::as_bytes(std::span("DX10", 4)));
        w.zeros(40);
        w.le(format);
        w.le<std::uint32_t>(3);
        w.zeros(4);
        w.le(count);
        w.zeros(4);
        return w.take();
    };
    for (unsigned format : {83u, 98u, 99u}) {
        const auto bytes = header(format, 4096, 6);
        REQUIRE(bytes.size() == 148);
        // 4096 x 3 through 128 x 1. Each mip occupies exactly one block row.
        constexpr auto size = 148 + (1024 + 512 + 256 + 128 + 64 + 32) * 16;
        auto plan = dds_mip_tail(bytes, size, 4096);
        REQUIRE(plan);
        CHECK(plan->format == (format == 83 ? PixelFormat::BC5 : PixelFormat::BC7));
        CHECK(plan->width == 256);
        CHECK(plan->height == 1);
        CHECK(plan->levels == 2);
        CHECK(plan->drop == 4);
        CHECK(plan->offset == size - (64 + 32) * 16);
        CHECK_FALSE(dds_mip_tail(bytes, size, 2048));
        CHECK_FALSE(dds_mip_tail(bytes, size - 1, 4096));
        CHECK_FALSE(dds_mip_tail(bytes, size + 1, 4096));
        CHECK_FALSE(dds_mip_tail(header(format, 4096, 6, 2), size, 4096));
        CHECK_FALSE(dds_mip_tail(header(format, 4096, 5), size - 32 * 16, 4096));
        CHECK_FALSE(dds_mip_tail(header(format, 8192, 7), size + 2048 * 16, 8192));
        CHECK_FALSE(dds_mip_tail(header(77, 4096, 6), size, 4096)); // BC3
        for (std::size_t n = 0; n < bytes.size(); ++n)
            CHECK_FALSE(dds_mip_tail(std::span(bytes).first(n), size, 4096));
    }
}

TEST_CASE("zone streaming: memory pressure, camera movement and a failed reload preserve the budget") {
    using namespace render::zone_stream;
    CHECK(detail_budget(800, 100, 0) == 100);
    CHECK(detail_budget(800, 750, 80) == 50);
    CHECK(detail_budget(800, 820, 80) == 0);
    CHECK(detail_budget(0, 0, 0) == 0);
    std::array<Demand, 4> demand{{{80, 120, true}, {70, 105}, {20, 105}, {10, 10, false, false, true}}};
    std::array<std::size_t, 4> order{3, 2, 1, 0};
    select(demand, order, 100, 110);
    CHECK(demand[0].wanted); // within the wider exit distance
    CHECK_FALSE(demand[1].wanted);
    CHECK(demand[2].wanted);
    CHECK_FALSE(demand[3].wanted);
    demand[0].distance = 140;
    select(demand, order, 100, 110);
    CHECK_FALSE(demand[0].wanted);
    CHECK(demand[1].wanted);
    CHECK(demand[2].wanted);
    select(demand, order, 0, 110);
    for (const auto& d : demand) CHECK_FALSE(d.wanted);
}
