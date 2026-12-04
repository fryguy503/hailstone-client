// The hooks extensions register (core/extensions.h, docs/extensions.md): texture decoders (assets/texture.h), model
// loaders (assets/model_overrides.h) and zone hooks (assets/zone_hooks.h).

#include <doctest/doctest.h>

#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#include "assets/item_model_hooks.h"
#include "game/effect_hooks.h"
#include "assets/model_overrides.h"
#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "assets/zone_hooks.h"
#include "core/byte_io.h"
#include "core/config.h"
#include "core/extensions.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

std::vector<std::byte> bytes_of(std::string_view s) {
    std::vector<std::byte> out(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) out[i] = static_cast<std::byte>(s[i]);
    return out;
}

// "HSTX" then one RGBA texel.
bool hstx_matches(std::span<const std::byte> data) {
    return data.size() >= 4 && data[0] == std::byte{'H'} && data[1] == std::byte{'S'} && data[2] == std::byte{'T'} &&
           data[3] == std::byte{'X'};
}
std::optional<Image> hstx_decode(std::span<const std::byte> data, const TextureOptions&, std::string* error) {
    if (data.size() != 8) {
        if (error) *error = "HSTX: not one texel";
        return std::nullopt;
    }
    Image img;
    img.width = img.height = 1;
    img.mips.emplace_back(data.begin() + 4, data.end());
    return img;
}
std::string hstx_describe(std::span<const std::byte>) { return "HSTX"; }

bool any_matches(std::span<const std::byte>) { return true; }
std::optional<Image> refuse_decode(std::span<const std::byte>, const TextureOptions&, std::string* error) {
    if (error) *error = "claimed by the catch-all";
    return std::nullopt;
}
std::string catch_all_describe(std::span<const std::byte>) { return "catch-all"; }

// A 1x1 24-bit BMP, bottom-up.
std::vector<std::byte> one_pixel_bmp() {
    ByteWriter w;
    w.le<std::uint8_t>('B');
    w.le<std::uint8_t>('M');
    w.le<std::uint32_t>(58);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(54);
    w.le<std::uint32_t>(40);
    w.le<std::int32_t>(1);
    w.le<std::int32_t>(1);
    w.le<std::uint16_t>(1);
    w.le<std::uint16_t>(24);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(4);
    w.le<std::int32_t>(2835);
    w.le<std::int32_t>(2835);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(0);
    for (std::uint8_t b : {std::uint8_t{30}, std::uint8_t{20}, std::uint8_t{10}, std::uint8_t{0}}) w.le(b);
    return w.take();
}

Mesh one_triangle(float x) {
    Mesh m;
    for (glm::vec3 p : {glm::vec3(x, 0, 0), glm::vec3(1, 0, 0), glm::vec3(0, 1, 0)}) {
        Vertex v;
        v.position = p;
        m.vertices.push_back(v);
    }
    m.indices = {0, 1, 2};
    m.parts = {{0, 3, 0, true}};
    m.materials.emplace_back();
    return m;
}

std::optional<LoadedModel> test_loader(const std::filesystem::path& path, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text != "triangle") {
        if (error) *error = "not a test model";
        return std::nullopt;
    }
    return LoadedModel{one_triangle(9.0f), 0};
}
std::optional<LoadedModel> throwing_loader(const std::filesystem::path&, std::string*) {
    throw std::runtime_error("loader threw");
}

void write_text(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
}

void add_marker(Zone& zone) {
    Placement p;
    p.actor = "HOOKED";
    zone.placements.push_back(p);
}
void throwing_hook(Zone&) { throw std::runtime_error("hook threw"); }

} // namespace

TEST_CASE("texture decoders: a registered format decodes after the built-in ones and before TGA") {
    const std::size_t before = texture_decoder_count();
    CHECK_FALSE(register_texture_decoder({hstx_matches, nullptr, hstx_describe}));
    REQUIRE(register_texture_decoder({hstx_matches, hstx_decode, hstx_describe}));

    const auto texel = bytes_of("HSTX\x01\x02\x03\x04");
    std::string error;
    auto img = decode_texture(texel, {}, &error);
    REQUIRE(img);
    CHECK(img->width == 1);
    CHECK(img->mips[0][2] == std::byte{3});
    CHECK(describe_texture(texel) == "HSTX");
    // Matched but refused: its error comes back.
    CHECK_FALSE(decode_texture(bytes_of("HSTX\x01"), {}, &error));
    CHECK(error == "HSTX: not one texel");

    // A decoder that claims everything never takes a built-in format with a magic.
    REQUIRE(register_texture_decoder({any_matches, refuse_decode, catch_all_describe}));
    auto bmp = decode_texture(one_pixel_bmp(), {}, &error);
    REQUIRE(bmp);
    CHECK(bmp->mips[0][0] == std::byte{10});
    CHECK(describe_texture(one_pixel_bmp()).starts_with("BMP"));
    CHECK(describe_texture(bytes_of("????")) == "catch-all");

    truncate_texture_decoders_for_tests(before);
    CHECK(texture_decoder_count() == before);
    CHECK_FALSE(decode_texture(texel));
}

TEST_CASE("model loaders: a registered file kind replaces a zone object as a .glb does") {
    const std::size_t before = model_loader_count();
    CHECK_FALSE(register_model_loader(".glb", test_loader));
    CHECK_FALSE(register_model_loader("hstest", test_loader));
    CHECK_FALSE(register_model_loader(".hs-test", test_loader));
    CHECK_FALSE(register_model_loader(".hstest", nullptr));

    test::ScratchDir dir("model_loaders");
    write_text(dir.path() / "models" / "qeytoqrg" / "tree1.hstest", "triangle");
    write_text(dir.path() / "models" / "qeytoqrg" / "house1.hstest", "something else");
    write_text(dir.path() / "models" / "qeytoqrg" / "shak.hsthrow", "anything");
    Zone zone;
    zone.name = "qeytoqrg";
    zone.objects["TREE1_ACTORDEF"] = one_triangle(0.0f);
    zone.objects["HOUSE1_ACTORDEF"] = one_triangle(0.0f);
    zone.objects["SHAK_ACTORDEF"] = one_triangle(0.0f);

    // Indexed before the loaders exist: their files are not models yet.
    texture_overrides().set_folder(dir.path());
    CHECK(apply_model_overrides(zone) == 0);

    // Registered afterwards (in any case): the next zone indexes the folder again and takes them.
    REQUIRE(register_model_loader(".HSTest", test_loader));
    CHECK_FALSE(register_model_loader(".hstest", test_loader));
    REQUIRE(register_model_loader(".hsthrow", throwing_loader));
    const std::size_t applied = apply_model_overrides(zone);
    texture_overrides().set_folder({});
    CHECK(model_overrides().size() == 3);
    CHECK(applied == 1);
    REQUIRE(zone.draw_objects.contains("TREE1_ACTORDEF"));
    CHECK(zone.draw_objects["TREE1_ACTORDEF"].vertices[0].position.x == 9.0f);
    CHECK(zone.draw_objects["TREE1_ACTORDEF"].name == "TREE1_ACTORDEF");
    // Refused (an error, or a throw): the game's mesh is drawn.
    CHECK_FALSE(zone.draw_objects.contains("HOUSE1_ACTORDEF"));
    CHECK_FALSE(zone.draw_objects.contains("SHAK_ACTORDEF"));
    CHECK(zone.objects["TREE1_ACTORDEF"].vertices[0].position.x == 0.0f);

    truncate_model_loaders_for_tests(before);
    CHECK(model_loader_count() == before);
}

TEST_CASE("zone hooks: each runs in order on the zone; one that throws does not stop the rest") {
    const std::size_t before = zone_hook_count();
    CHECK_FALSE(register_zone_hook(nullptr));
    REQUIRE(register_zone_hook(throwing_hook));
    REQUIRE(register_zone_hook(add_marker));
    Zone zone;
    zone.name = "qeytoqrg";
    // The hooks registered before these (an extension's) run too.
    CHECK(run_zone_hooks(zone) == before + 1);
    REQUIRE_FALSE(zone.placements.empty());
    CHECK(zone.placements.back().actor == "HOOKED");
    truncate_zone_hooks_for_tests(before);
    CHECK(zone_hook_count() == before);
}

namespace item_source {

std::optional<ExtraItemModel> find(std::uint32_t number) {
    if (number == 1000000007u) throw std::runtime_error("broken");
    if (number != 1000000005u) return std::nullopt;
    ExtraItemModel m;
    m.mesh.vertices.resize(3);
    m.mesh.indices = {0, 1, 2};
    return m;
}
std::optional<std::vector<std::byte>> read(std::string_view name) {
    if (name != "item.tex") return std::nullopt;
    return std::vector<std::byte>{std::byte{7}};
}
HeldKind kind(std::uint32_t number) {
    if (number == 1000000007u) throw std::runtime_error("broken");
    return number == 1000000005u ? HeldKind::Shield : HeldKind::Default;
}
bool has(std::uint32_t number) { return number == 1000000008u; }

} // namespace item_source

TEST_CASE("item model sources: the first to answer gives the model, its files and how it is held") {
    const std::size_t before = item_model_source_count();
    CHECK_FALSE(register_item_model_source(ItemModelSource{}));
    REQUIRE(register_item_model_source(ItemModelSource{item_source::find, item_source::read, item_source::kind}));
    const auto model = find_extra_item_model(1000000005u);
    REQUIRE(model);
    CHECK(model->mesh.indices.size() == 3);
    CHECK_FALSE(find_extra_item_model(1000000006u));
    CHECK_FALSE(find_extra_item_model(1000000007u)); // a source that throws is logged and skipped
    CHECK(read_extra_item_file("item.tex") == std::vector<std::byte>{std::byte{7}});
    CHECK_FALSE(read_extra_item_file("other.tex"));
    CHECK(extra_held_kind(1000000005u) == HeldKind::Shield);
    CHECK(extra_held_kind(1000000007u) == HeldKind::Default);
    // Without its own has, a source is asked by find.
    CHECK(has_extra_item_model(1000000005u));
    CHECK_FALSE(has_extra_item_model(1000000006u));
    CHECK_FALSE(has_extra_item_model(1000000007u));
    // With one, that answers (here, for a number its find has nothing for).
    REQUIRE(register_item_model_source(ItemModelSource{item_source::find, nullptr, nullptr, item_source::has}));
    CHECK(has_extra_item_model(1000000008u));
    // A source with only a model: no files, no say in how it is held.
    REQUIRE(register_item_model_source(ItemModelSource{item_source::find, nullptr, nullptr}));
    CHECK(extra_held_kind(1000000006u) == HeldKind::Default);
    truncate_item_model_sources_for_tests(before);
    CHECK_FALSE(find_extra_item_model(1000000005u));
}

namespace effect_source {

class Run final : public game::EffectRun {
public:
    bool update(float, const glm::mat4&) override { return true; }
    void layers(std::vector<game::EffectLayer>&) const override {}
};
bool broken(const game::SpellStageRequest& r, std::vector<game::StageEffect>& out, bool&) {
    out.push_back({std::make_unique<Run>(), false}); // dropped: it throws
    if (r.effect == 5) throw std::runtime_error("broken");
    return false;
}
// Effect 5's impact: one on the struck spawn and one on the caster. Spell 7's cast: answered with nothing.
bool five(const game::SpellStageRequest& r, std::vector<game::StageEffect>& out, bool& replaces) {
    if (r.spell == 7 && r.stage == game::EffectStage::Cast) {
        replaces = true;
        return true;
    }
    if (r.effect != 5 || r.stage != game::EffectStage::Impact) return false;
    out.push_back({std::make_unique<Run>(), false});
    out.push_back({std::make_unique<Run>(), true});
    replaces = true;
    return true;
}
// Spell 7's cast: a sound on the caster, beside the game's.
bool sound(const game::SpellStageRequest& r, std::vector<game::StageSound>& out, bool& replaces) {
    if (r.spell != 7 || r.stage != game::EffectStage::Cast) return false;
    out.push_back({"zap.wav", std::make_shared<const std::vector<std::byte>>(1, std::byte{9}), true});
    replaces = false;
    return true;
}
bool broken_sound(const game::SpellStageRequest& r, std::vector<game::StageSound>& out, bool&) {
    out.push_back({"x.wav", nullptr, false}); // dropped: it throws
    if (r.spell == 7) throw std::runtime_error("broken");
    return false;
}
std::optional<std::vector<std::byte>> texture(std::string_view name) {
    if (name != "fx.blp") return std::nullopt;
    return std::vector<std::byte>{std::byte{3}};
}

} // namespace effect_source

TEST_CASE("effect sources: the first to answer gives the effect; one that throws is skipped") {
    const std::size_t before = game::effect_source_count();
    CHECK_FALSE(game::register_effect_source(game::EffectSource{}));
    REQUIRE(game::register_effect_source({effect_source::broken, nullptr, nullptr, effect_source::broken_sound}));
    REQUIRE(game::register_effect_source({effect_source::five, effect_source::texture, nullptr, effect_source::sound}));
    bool replaces = false;
    std::vector<game::StageEffect> runs;
    CHECK(game::start_extra_spell_effect({0, 5, game::EffectStage::Impact}, runs, replaces));
    CHECK(replaces);
    REQUIRE(runs.size() == 2); // the broken source's is dropped
    CHECK_FALSE(runs[0].on_caster);
    CHECK(runs[1].on_caster);
    CHECK_FALSE(game::start_extra_spell_effect({0, 5, game::EffectStage::Cast}, runs, replaces));
    CHECK_FALSE(replaces);
    CHECK(runs.empty());
    CHECK_FALSE(game::start_extra_spell_effect({0, 6, game::EffectStage::Impact}, runs, replaces));
    CHECK(game::start_extra_spell_effect({7, 0, game::EffectStage::Cast}, runs, replaces)); // answered: nothing plays
    CHECK(replaces);
    CHECK(runs.empty());
    std::vector<game::StageSound> sounds;
    CHECK(game::start_extra_spell_sound({7, 0, game::EffectStage::Cast}, sounds, replaces));
    CHECK_FALSE(replaces);
    REQUIRE(sounds.size() == 1); // the broken source's is dropped
    CHECK(sounds[0].name == "zap.wav");
    CHECK(sounds[0].on_caster);
    CHECK_FALSE(game::start_extra_spell_sound({7, 0, game::EffectStage::Impact}, sounds, replaces));
    CHECK(sounds.empty());
    CHECK(game::read_extra_effect_texture("fx.blp") == std::vector<std::byte>{std::byte{3}});
    CHECK_FALSE(game::read_extra_effect_texture("other.blp"));
    game::truncate_effect_sources_for_tests(before);
    CHECK_FALSE(game::start_extra_spell_effect({0, 5, game::EffectStage::Impact}, runs, replaces));
}

TEST_CASE("extensions: every name built in is unique, and configuring twice is harmless") {

    const auto names = extensions::names();
    for (std::size_t i = 0; i < names.size(); ++i)
        for (std::size_t j = i + 1; j < names.size(); ++j) CHECK(names[i] != names[j]);
    Config config;
    extensions::configure(config);
    extensions::configure(config);
}
