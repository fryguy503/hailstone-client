// An animation pack installed as an add-on and then played (docs/addons.md "Animation packs"): the package goes
// through the installer, its key through installed.txt, and the reader opens the installed files by their exact
// names, so on a case-sensitive file system (Linux) this is the path a player's install takes.

#include <doctest/doctest.h>

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>

#include "addon_test_util.h"
#include "app/addon_install.h"
#include "assets/animation_packs.h"
#include "assets/gltf_character.h"
#include "core/pack_seal.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::addon_test;
namespace fs = std::filesystem;

namespace {

assets::BonePose pose(glm::vec3 t, float degrees) {
    assets::BonePose p;
    p.translation = t;
    p.rotation = glm::angleAxis(glm::radians(degrees), glm::vec3(0, 0, 1));
    return p;
}

// A root, a hip and a hand point, as animation_packs_test's.
assets::CharacterModel model() {
    assets::CharacterModel m;
    m.code = "TST";
    m.source = "test";
    m.bone_names = {"TST_TRACK", "TSTPE_TRACK", "TSTR_POINT_TRACK"};
    m.parents = {-1, 0, 1};
    m.order = {0, 1, 2};
    assets::AnimationClip rest;
    rest.tracks = {assets::AnimationTrack{pose({0, 0, 1}, 90)}, assets::AnimationTrack{pose({1, 0, 0}, 0)},
                   assets::AnimationTrack{pose({0, 0, 2}, 0)}};
    m.clips[""] = rest;
    return m;
}

assets::CharacterMesh mesh() {
    assets::CharacterMesh me;
    auto vert = [](glm::vec3 p, std::uint16_t bone) {
        assets::SkinnedVertex v;
        v.position = p;
        v.normal = {0, 0, 1};
        v.bones = {bone, 0, 0, 0};
        return v;
    };
    me.vertices = {vert({0.5f, 0, 0}, 0), vert({0, 0.5f, 0}, 1), vert({0, 0, 0.5f}, 2)};
    me.indices = {0, 1, 2};
    assets::MeshPart part;
    part.index_count = 3;
    me.parts = {part};
    me.materials = {assets::Material{}};
    return me;
}

std::string text_of(const std::vector<std::byte>& v) { return {reinterpret_cast<const char*>(v.data()), v.size()}; }

} // namespace

TEST_CASE("Animation pack add-on: a sealed pack installed from its package plays with the key installed.txt keeps") {
    test::ScratchDir dir("animation_pack_install");
    // The pack: TST's L03, two frames, sealed under the pack's key.
    assets::CharacterModel file = model();
    assets::AnimationClip jump;
    jump.frame_ms = 50;
    jump.frame_count = 2;
    jump.tracks = {assets::AnimationTrack{pose({0, 0, 1}, 90)},
                   assets::AnimationTrack{pose({1, 0, 0}, 10), pose({1, 0, 0}, 50)},
                   assets::AnimationTrack{pose({0, 0, 2}, 0)}};
    file.clips["L03"] = jump;
    PackKey key{};
    key.fill(5);
    const auto sealed = seal_pack_file(assets::write_character_glb(file, mesh(), {}), key, "TST", PackNonce{});

    auto parsed = parse_addon_manifest("hailstone-addon 1\nname moves\nkind animation\nversion 1.0.0\npack_key " +
                                       pack_key_hex(key) + "\npackage any 1 " + std::string(64, '0') + " p.zip\n");
    REQUIRE(parsed);
    const fs::path zip = dir.path() / "pkg.zip";
    put_file(zip, zip_of({{"TST.hsglb", text_of(sealed)}, {"pack.ini", "title Moves\n"}}));
    std::string why;
    auto files = app::unpack_addon(dir.path(), *parsed, zip, this_platform(), &why);
    REQUIRE_MESSAGE(files, why);
    app::InstalledAddon a;
    a.name = parsed->name;
    a.kind = parsed->kind;
    a.source = "owner/moves";
    a.version = parsed->version_text;
    a.pack_key = parsed->pack_key;
    a.files = std::move(*files);
    REQUIRE_MESSAGE(app::apply_addon(dir.path(), a, &why), why);

    // As the app does: the pack chosen, and the installed packs' keys from installed.txt.
    const fs::path pack = app::addon_folder(dir.path(), AddonKind::Animation, "moves");
    REQUIRE(fs::is_regular_file(pack / "TST.hsglb"));
    assets::set_animation_packs({pack});
    assets::set_animation_pack_keys(app::installed_animation_pack_keys(dir.path()));
    auto played = [] {
        assets::CharacterModel mo = model();
        assets::AnimationClip own;
        own.frame_count = 7;
        mo.clips["L03"] = own;
        assets::apply_animation_packs(mo);
        return mo.clip("L03")->frame_count;
    };
    CHECK(played() == 2);

    // Removed: its key goes with its record, and a copy of its files left behind does not play.
    const fs::path copy = dir.path() / "TST.hsglb";
    fs::copy_file(pack / "TST.hsglb", copy);
    REQUIRE_MESSAGE(app::remove_addon(dir.path(), "moves", &why), why);
    // Restore the file at the original path. A different folder would miss even a stale key.
    fs::create_directories(pack);
    fs::copy_file(copy, pack / "TST.hsglb");
    CHECK(played() == 2); // the reader still has the old key until it reloads
    const auto remaining = app::installed_animation_pack_keys(dir.path());
    CHECK(remaining.empty());
    assets::set_animation_pack_keys(remaining);
    CHECK(played() == 7);
    assets::set_animation_packs({});
    assets::set_animation_pack_keys({});
}

// (The installer, make_addon.py and seal-pack refusing such names: addon_install_test, test_make_animation_addon.py.)
TEST_CASE("Animation pack add-on: the names the client opens on every system") {
    CHECK(valid_animation_filename("DAM.glb"));
    CHECK(valid_animation_filename("DAM.hsglb"));
    CHECK(valid_animation_filename("ELF_2.ini"));
    CHECK(valid_animation_filename("pack.ini"));
    for (const char* name : {"dam.glb", "DAM.GLB", "Dam.ini", "DAM.Hsglb", "notes.ini", "Pack.ini", ".glb",
                             "DAM.glb.bak", "DAM", "D-M.glb"})
        CHECK_MESSAGE(!valid_animation_filename(name), name);
}
