// The UI font's faces (ui/font_faces.h): the 'name' table's family and style, and a family's regular and bold files.
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <imgui.h>

#include "core/path_utf8.h"
#include "scratch_dir.h"
#include "ui/font_faces.h"
#include "ui/imgui_layer.h"

using namespace hailstone::ui;

namespace {

void be16(std::vector<unsigned char>& d, std::uint16_t v) {
    d.push_back(static_cast<unsigned char>(v >> 8));
    d.push_back(static_cast<unsigned char>(v));
}
void be32(std::vector<unsigned char>& d, std::uint32_t v) {
    be16(d, static_cast<std::uint16_t>(v >> 16));
    be16(d, static_cast<std::uint16_t>(v));
}

// A TrueType file holding only a name table with the Windows platform's family (1) and subfamily (2),
// given as UTF-16BE bytes.
std::vector<unsigned char> font_file_utf16(const std::vector<unsigned char>& f, const std::vector<unsigned char>& st) {
    std::vector<unsigned char> name;
    be16(name, 0);
    be16(name, 2);
    be16(name, 6 + 2 * 12);
    for (int i = 0; i < 2; ++i) {
        be16(name, 3);
        be16(name, 1);
        be16(name, 0x409);
        be16(name, static_cast<std::uint16_t>(i + 1));
        be16(name, static_cast<std::uint16_t>(i == 0 ? f.size() : st.size()));
        be16(name, static_cast<std::uint16_t>(i == 0 ? 0 : f.size()));
    }
    name.insert(name.end(), f.begin(), f.end());
    name.insert(name.end(), st.begin(), st.end());
    std::vector<unsigned char> d;
    be32(d, 0x00010000);
    be16(d, 1);
    be16(d, 16);
    be16(d, 0);
    be16(d, 0);
    be32(d, 0x6e616d65); // 'name'
    be32(d, 0);
    be32(d, 12 + 16);
    be32(d, static_cast<std::uint32_t>(name.size()));
    d.insert(d.end(), name.begin(), name.end());
    return d;
}

std::vector<unsigned char> utf16(const std::string& s) {
    std::vector<unsigned char> out;
    for (char c : s) {
        out.push_back(0);
        out.push_back(static_cast<unsigned char>(c));
    }
    return out;
}

std::vector<unsigned char> font_file(const std::string& family, const std::string& style) {
    return font_file_utf16(utf16(family), utf16(style));
}

} // namespace

TEST_CASE("UI fonts: built-in chat glyphs draw curly quotes with straight quote shapes") {
    const ImFontConfig cfg = detail::ui_font_config();
    ImFontAtlas atlas;
    ImFont* font = atlas.AddFontDefault(&cfg);
    REQUIRE(font);
    REQUIRE(detail::build_ui_font_atlas(atlas));
    // Since ImGui 1.92 a glyph comes from the font at a size (ImFontBaked), made on demand.
    ImFontBaked* baked = font->GetFontBaked(font->LegacySize);
    REQUIRE(baked);
    const ImFontGlyph* apostrophe = baked->FindGlyphNoFallback('\'');
    const ImFontGlyph* quote = baked->FindGlyphNoFallback('"');
    REQUIRE(apostrophe);
    REQUIRE(quote);
    // A remapped codepoint is its own glyph entry (1.92) carrying the target's shape.
    auto same_shape = [](const ImFontGlyph* a, const ImFontGlyph* b) {
        return a && b && a->AdvanceX == b->AdvanceX && a->X0 == b->X0 && a->Y0 == b->Y0 && a->X1 == b->X1 &&
               a->Y1 == b->Y1 && a->Visible == b->Visible; // (its own atlas rectangle, so its UVs differ)
    };
    CHECK(same_shape(baked->FindGlyphNoFallback(0x2018), apostrophe));
    CHECK(same_shape(baked->FindGlyphNoFallback(0x2019), apostrophe));
    CHECK(same_shape(baked->FindGlyphNoFallback(0x201c), quote));
    CHECK(same_shape(baked->FindGlyphNoFallback(0x201d), quote));
    CHECK(baked->GetCharAdvance(0x2019) == apostrophe->AdvanceX);
}

TEST_CASE("UI fonts: the shipped Roboto is MacroQuest's RobotoRegular, with FontAwesome 4.7's icons merged in") {
    ImFontAtlas atlas;
    detail::add_bundled_fonts(atlas, HAILSTONE_CLIENT_FONTS_DIR, 2.0f);
    REQUIRE(atlas.Fonts.Size == 2);
    ImFont* regular = atlas.Fonts[0];
    ImFont* large = atlas.Fonts[1];
    CHECK(std::string(regular->GetDebugName()) == detail::kRobotoFontName);
    CHECK(std::string(large->GetDebugName()) == detail::kRobotoLargeFontName);
    CHECK(regular->LegacySize == 32.0f); // 16 px, 22 px, times the scale
    CHECK(large->LegacySize == 44.0f);
    REQUIRE(detail::build_ui_font_atlas(atlas));
    // Roboto alone, to see that the icons replace none of its letters.
    ImFontAtlas plain;
    const ImFontConfig cfg = detail::ui_font_config();
    ImFont* roboto =
        plain.AddFontFromFileTTF((std::string(HAILSTONE_CLIENT_FONTS_DIR) + "/Roboto-Regular.ttf").c_str(), 32.0f, &cfg);
    REQUIRE(roboto);
    REQUIRE(detail::build_ui_font_atlas(plain));
    ImFontBaked* plain_baked = roboto->GetFontBaked(32.0f);
    REQUIRE(plain_baked);
    for (ImFont* font : {regular, large}) {
        ImFontBaked* baked = font->GetFontBaked(font->LegacySize);
        REQUIRE(baked);
        CHECK(baked->FindGlyphNoFallback('A'));
        CHECK(baked->FindGlyphNoFallback(0xf14c)); // E3's FAExternalLinkSquare
        CHECK(baked->FindGlyphNoFallback(0xf013)); // FontAwesome's cog
        CHECK(baked->FindGlyphNoFallback(0xe5d1)); // Material Icons' fullscreen_exit, as MQ merges it
    }
    for (ImWchar c : {ImWchar('A'), ImWchar('g'), ImWchar(' '), ImWchar('0')}) {
        const ImFontGlyph* merged = regular->GetFontBaked(32.0f)->FindGlyphNoFallback(c);
        const ImFontGlyph* own = plain_baked->FindGlyphNoFallback(c);
        REQUIRE(merged);
        REQUIRE(own);
        CHECK(merged->AdvanceX == own->AdvanceX);
    }
    // No folder, or one without Roboto: nothing added.
    ImFontAtlas none;
    detail::add_bundled_fonts(none, {}, 1.0f);
    detail::add_bundled_fonts(none, HAILSTONE_TEST_DATA_DIR, 1.0f);
    CHECK(none.Fonts.Size == 0);
}

TEST_CASE("UI fonts: FontAwesome's icons merge into the UI's own face, replacing none of its glyphs") {
    // MQ scripts draw icons.FA_LOCK in their window's font, the default one: the player's face, here Roboto Bold.
    const std::string dir = HAILSTONE_CLIENT_FONTS_DIR;
    const ImFontConfig cfg = detail::ui_font_config();
    ImFontAtlas atlas, plain;
    ImFont* face = atlas.AddFontFromFileTTF((dir + "/Roboto-Bold.ttf").c_str(), 18.0f, &cfg);
    ImFont* alone = plain.AddFontFromFileTTF((dir + "/Roboto-Bold.ttf").c_str(), 18.0f, &cfg);
    REQUIRE(face);
    REQUIRE(alone);
    CHECK(detail::merge_icons(atlas, dir, 18.0f));
    CHECK(atlas.Fonts.Size == 1); // merged into the face, not a font of its own
    REQUIRE(detail::build_ui_font_atlas(atlas));
    REQUIRE(detail::build_ui_font_atlas(plain));
    ImFontBaked* baked = face->GetFontBaked(18.0f);
    ImFontBaked* plain_baked = alone->GetFontBaked(18.0f);
    REQUIRE(baked);
    REQUIRE(plain_baked);
    CHECK(baked->FindGlyphNoFallback(0xf023)); // FA_LOCK
    CHECK(baked->FindGlyphNoFallback(0xf09c)); // FA_UNLOCK
    CHECK(baked->FindGlyphNoFallback(0xe5d1)); // MD_FULLSCREEN_EXIT (Material Icons)
    CHECK(baked->FindGlyphNoFallback(0xe8b8)); // MD_SETTINGS
    CHECK_FALSE(plain_baked->FindGlyphNoFallback(0xf023));
    CHECK_FALSE(plain_baked->FindGlyphNoFallback(0xe5d1));
    for (ImWchar c : {ImWchar('A'), ImWchar('g'), ImWchar(' '), ImWchar('0')}) {
        const ImFontGlyph* g = baked->FindGlyphNoFallback(c);
        const ImFontGlyph* p = plain_baked->FindGlyphNoFallback(c);
        REQUIRE(g);
        REQUIRE(p);
        CHECK(g->AdvanceX == p->AdvanceX);
    }
    // No icon file: nothing merged.
    ImFontAtlas none;
    none.AddFontFromFileTTF((dir + "/Roboto-Bold.ttf").c_str(), 18.0f, &cfg);
    CHECK_FALSE(detail::merge_icons(none, HAILSTONE_TEST_DATA_DIR, 18.0f));
    CHECK_FALSE(detail::merge_icons(none, {}, 18.0f));
}

TEST_CASE("UI fonts: installed regular and bold faces retain their typographic chat glyphs") {
    const auto faces = scan_font_faces(system_font_dirs());
    FontFiles files;
    for (const char* family : {"Arial", "Liberation Sans", "DejaVu Sans", "Noto Sans"}) {
        files = find_font_family(faces, family);
        if (!files.regular.empty() && !files.bold.empty()) break;
    }
    if (files.regular.empty() || files.bold.empty()) return; // headless hosts can run with only the built-in font

    const ImFontConfig cfg = detail::ui_font_config();
    ImFontAtlas atlas;
    ImFont* regular = atlas.AddFontFromFileTTF(hailstone::path_utf8(files.regular).c_str(), 14.0f, &cfg);
    ImFont* bold = atlas.AddFontFromFileTTF(hailstone::path_utf8(files.bold).c_str(), 20.0f, &cfg);
    REQUIRE(regular);
    REQUIRE(bold);
    REQUIRE(detail::build_ui_font_atlas(atlas));
    constexpr ImWchar codepoints[] = {0x00e9, 0x2014, 0x2019, 0x201d, 0x2026};
    for (ImFont* font : {regular, bold}) {
        ImFontBaked* baked = font->GetFontBaked(font->LegacySize);
        REQUIRE(baked);
        for (ImWchar codepoint : codepoints) {
            const ImFontGlyph* glyph = baked->FindGlyphNoFallback(codepoint);
            REQUIRE(glyph);
            CHECK(glyph->Codepoint == codepoint);
            CHECK(glyph->Visible);
        }
    }
}

TEST_CASE("font faces: the name table's family and style") {
    auto face = parse_font_face(font_file("Test Sans", "Bold Italic"));
    REQUIRE(face);
    CHECK(face->family == "Test Sans");
    CHECK(face->style == "Bold Italic");
    CHECK(face->bold);
    CHECK(face->italic);
    face = parse_font_face(font_file("Test Sans", "SemiBold"));
    REQUIRE(face);
    CHECK_FALSE(face->bold);
    std::vector<unsigned char> junk(64, 7);
    CHECK_FALSE(parse_font_face(junk));
}

TEST_CASE("font faces: UTF-16 surrogate pairs, and U+FFFD for an unpaired half") {
    // A (U+1D400 as D835 DC00) B; a high surrogate before 'C'; a lone low surrogate; a high one at the end.
    std::vector<unsigned char> f = {0, 'A', 0xd8, 0x35, 0xdc, 0x00, 0, 'B', 0xd8, 0x00, 0, 'C', 0xdc, 0x01, 0xd8, 0x01};
    auto face = parse_font_face(font_file_utf16(f, utf16("Regular")));
    REQUIRE(face);
    CHECK(face->family == "A\xf0\x9d\x90\x80" "B\xef\xbf\xbd" "C\xef\xbf\xbd\xef\xbf\xbd");
}

TEST_CASE("font faces: a family's regular and bold files, by name in any case") {
    std::vector<FontFace> faces;
    auto add = [&](std::string family, std::string style, std::string file) {
        FontFace f = *parse_font_face(font_file(family, style));
        f.file = file;
        faces.push_back(f);
    };
    add("Test Sans", "Bold", "bold.ttf");
    add("Test Sans", "Light", "light.ttf");
    add("Test Sans", "Regular", "regular.ttf");
    add("Test Sans", "Italic", "italic.ttf");
    add("Other", "Book", "other.ttf");
    FontFiles files = find_font_family(faces, "test sans");
    CHECK(files.regular == "regular.ttf");
    CHECK(files.bold == "bold.ttf");
    CHECK(find_font_family(faces, "Other").regular == "other.ttf");
    CHECK(find_font_family(faces, "Missing").regular.empty());
    auto families = font_families(faces);
    REQUIRE(families.size() == 2);
    CHECK(families[0] == "Other");
}

TEST_CASE("font faces: a file whose name is not ASCII is found") {
    // On Windows path::string() is in the ANSI code page and throws for a name it cannot show; the scan must not.
    hailstone::test::ScratchDir dir("font_faces");
    const std::filesystem::path file = dir.path() / std::filesystem::path(u8"Schrift-\u00e4\u65e5\u672c.ttf");
    {
        auto bytes = font_file("Test Sans", "Regular");
        std::ofstream out(file, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    std::vector<std::filesystem::path> dirs{dir.path()};
    auto faces = scan_font_faces(dirs);
    REQUIRE(faces.size() == 1);
    CHECK(faces[0].family == "Test Sans");
    CHECK(faces[0].file == file);
}

// read_font_face reads the table directory and the name table alone: a name table far into the file is found, and an
// offset past the end of the file (up to 4 GB, or one whose sum with the length wraps) is no face. (These pass on the
// old code too, where the 4 GB image usually allocates and the read then falls short: the sparse-file case below is
// the one that shows the fix.)
TEST_CASE("font faces: the name table at any offset, and a broken offset is no face") {
    hailstone::test::ScratchDir dir("font_faces_offset");
    auto write = [&](const std::string& name, const std::vector<unsigned char>& d) {
        const auto path = dir.path() / name;
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
        return path;
    };
    auto set32 = [](std::vector<unsigned char>& d, std::size_t at, std::uint32_t v) {
        for (std::size_t k = 0; k < 4; ++k) d[at + k] = static_cast<unsigned char>(v >> (24 - 8 * k));
    };
    const auto plain = font_file("Far Sans", "Regular");
    // The name table moved 100000 bytes in (past the 4 KB the directory is read from).
    std::vector<unsigned char> far(plain.begin(), plain.begin() + 28);
    far.resize(100000, 0);
    far.insert(far.end(), plain.begin() + 28, plain.end());
    set32(far, 12 + 8, 100000);
    auto face = read_font_face(write("far.ttf", far));
    REQUIRE(face);
    CHECK(face->family == "Far Sans");

    std::vector<unsigned char> broken = plain;
    set32(broken, 12 + 8, 0xfff00000u);
    CHECK_FALSE(read_font_face(write("huge.ttf", broken)));
    set32(broken, 12 + 8, 0xfffffff0u); // + its length wraps in 32 bits
    CHECK_FALSE(read_font_face(write("wrap.ttf", broken)));
}

#ifndef _WIN32
// A name table that really is near 4 GB in (a sparse file: the gap takes no disk here, where NTFS would write it), its
// offset's sum with its length wrapping in 32 bits. Read into an image of its own size, it is found; an image sized
// from that sum was a few bytes long and the table was read 4 GB past it (a crash even without the sanitizer).
TEST_CASE("font faces: a name table near 4 GB in, its end past 32 bits, is read into a buffer of its size") {
    hailstone::test::ScratchDir dir("font_faces_sparse");
    std::vector<unsigned char> plain = font_file("Edge Sans", "Regular");
    const std::uint32_t offset = 0xfffffff0u;
    REQUIRE(plain.size() - 28 > 0x10); // so offset + length passes 2^32
    for (std::size_t k = 0; k < 4; ++k) plain[12 + 8 + k] = static_cast<unsigned char>(offset >> (24 - 8 * k));
    const auto path = dir.path() / "edge.ttf";
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(plain.data()), 28);
        out.seekp(static_cast<std::streamoff>(offset));
        out.write(reinterpret_cast<const char*>(plain.data() + 28), static_cast<std::streamsize>(plain.size() - 28));
        REQUIRE(out);
    }
    auto face = read_font_face(path);
    REQUIRE(face);
    CHECK(face->family == "Edge Sans");
}
#endif

TEST_CASE("Font faces: the browser build's fonts are families with a regular file the UI can load") {
    const std::filesystem::path dir = std::filesystem::path(HAILSTONE_CLIENT_FONTS_DIR).parent_path() / "web/fonts";
    const auto faces = scan_font_faces(std::array{dir});
    const auto families = font_families(faces);
    CHECK(families.size() == 10);
    for (const auto& family : families) {
        CAPTURE(family);
        const auto files = find_font_family(faces, family);
        CHECK_FALSE(files.regular.empty());
        CHECK(files.bold.empty() == (family == "MedievalSharp")); // drawn in one weight only
        ImFontAtlas atlas;
        const ImFontConfig cfg = detail::ui_font_config();
        REQUIRE(atlas.AddFontFromFileTTF(hailstone::path_utf8(files.regular).c_str(), 16.0f, &cfg));
        CHECK(detail::build_ui_font_atlas(atlas));
    }
}
