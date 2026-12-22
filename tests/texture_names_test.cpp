// A headless box's UI names its pictures instead of loading them (ui/texture_names.h, docs/research/headless-boxes.md
// "Which windows are the box's").

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/game_dir.h"
#include "scratch_dir.h"
#include "ui/texture_ids.h"
#include "ui/texture_names.h"
#include "ui/ui_textures.h"

using namespace hailstone;

namespace {

// An uncompressed 32-bit TGA of `w` x `h` (Truevision TGA 2.0: type 2, top-left origin, 8 alpha bits).
void write_tga(const std::filesystem::path& file, int w, int h) {
    std::vector<unsigned char> bytes(18, 0);
    bytes[2] = 2;
    bytes[12] = static_cast<unsigned char>(w & 0xff);
    bytes[13] = static_cast<unsigned char>(w >> 8);
    bytes[14] = static_cast<unsigned char>(h & 0xff);
    bytes[15] = static_cast<unsigned char>(h >> 8);
    bytes[16] = 32;
    bytes[17] = 0x28;
    bytes.resize(bytes.size() + static_cast<std::size_t>(w * h * 4), 0x80);
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                 static_cast<std::streamsize>(bytes.size()));
}

} // namespace

TEST_CASE("Texture names: an id per name, the same for the run, told to the display once, never a pointer") {
    ui::TextureNames names;
    void* a = names.id("f:window01.tga");
    void* b = names.id("g:uifiles/default/dragitem1.dds");
    CHECK(a != b);
    CHECK(names.id("f:window01.tga") == a);
    CHECK(ui::TextureNames::named(a));
    CHECK_FALSE(ui::TextureNames::named(&names));
    CHECK_FALSE(ui::TextureNames::named(nullptr));
    CHECK(names.name(a) == std::string("f:window01.tga"));
    CHECK_FALSE(names.name(&names));
    // (the Lua drawing calls draw only live ids: a named one is)
    CHECK(ui::texture_id_live(a));
    const auto fresh = names.take_new();
    REQUIRE(fresh.size() == 2);
    CHECK(fresh[0].second == "f:window01.tga");
    CHECK(reinterpret_cast<void*>(static_cast<std::uintptr_t>(fresh[0].first)) == a);
    CHECK(names.take_new().empty());
    (void)names.id("f:window01.tga"); // (known: not told again)
    CHECK(names.take_new().empty());
    CHECK(names.all().size() == 2); // (a display that comes later hears them all)
}

TEST_CASE("Texture names: a box's UiTextures names its pictures, with the sizes and cells a display works out") {
    test::ScratchDir dir("hailstone_texture_names");
    write_tga(dir.path() / "uifiles" / "default" / "window01.tga", 80, 40);
    write_tga(dir.path() / "uifiles" / "default" / "spells01.tga", 256, 256);
    const GameDir game(dir.path());
    ui::TextureNames names;
    ui::UiTextures textures(game, names);

    const auto* t = textures.file("WINDOW01.tga"); // (any case: the name is the lower case one)
    REQUIRE(t);
    CHECK(t->width == 80);
    CHECK(t->height == 40);
    CHECK(ui::TextureNames::named(t->id));
    CHECK(names.name(t->id) == std::string("f:window01.tga"));
    CHECK(textures.file("window01.tga") == t);
    // A game file goes by its relative path.
    const auto* g = textures.game_file("uifiles/default/window01.tga");
    REQUIRE(g);
    CHECK(names.name(g->id) == std::string("g:uifiles/default/window01.tga"));
    // A spell icon: the stock grid's cell of the named sheet, its UVs from the sheet's size, as the display's.
    const auto cell = textures.spell_icon(0);
    REQUIRE(cell);
    CHECK(names.name(cell->id) == std::string("f:spells01.tga"));
    CHECK(cell->u0 == doctest::Approx(0.0f));
    CHECK(cell->u1 == doctest::Approx(40.0f / 256.0f));
    CHECK(cell->v1 == doctest::Approx(40.0f / 256.0f));
    // A missing file is no name.
    const std::size_t named = names.size();
    CHECK_FALSE(textures.file("missing.tga"));
    CHECK(names.size() == named);
}
