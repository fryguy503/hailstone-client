// Animation packs: a model's clips read from a pack's binary glTF (assets/animation_packs.h,
// docs/research/animation-packs.md). The files are made by chrdump's writer (assets/gltf_character.h), so a clip
// written and read back must come out as it went in.

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/quaternion.hpp>

#include "assets/animation_packs.h"
#include "assets/gltf_character.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

BonePose pose(glm::vec3 t, float degrees, glm::vec3 axis) {
    BonePose p;
    p.translation = t;
    p.rotation = glm::angleAxis(glm::radians(degrees), glm::normalize(axis));
    return p;
}

// A root, a hip and a hand point, resting as `hip_rest_degrees` turns the hip about X.
CharacterModel model(float hip_rest_degrees) {
    CharacterModel m;
    m.code = "TST";
    m.source = "test";
    m.bone_names = {"TST_TRACK", "TSTPE_TRACK", "TSTR_POINT_TRACK"};
    m.parents = {-1, 0, 1};
    m.order = {0, 1, 2};
    AnimationClip rest;
    rest.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, hip_rest_degrees, {1, 0, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    m.clips[""] = rest;
    return m;
}

CharacterMesh mesh() {
    CharacterMesh me;
    auto vert = [](glm::vec3 p, std::uint16_t bone) {
        SkinnedVertex v;
        v.position = p;
        v.normal = {0, 0, 1};
        v.bones = {bone, 0, 0, 0};
        return v;
    };
    me.vertices = {vert({0.5f, 0, 0}, 0), vert({0, 0.5f, 0}, 1), vert({0, 0, 0.5f}, 2)};
    me.indices = {0, 1, 2};
    MeshPart part;
    part.index_count = 3;
    me.parts = {part};
    me.materials = {Material{}};
    return me;
}

// The same rotation (q and -q are one turn).
bool same(const glm::quat& a, const glm::quat& b) { return std::abs(glm::dot(a, b)) > 0.9999f; }
bool same(const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b) < 1e-4f; }

std::span<const std::byte> bytes(const std::vector<std::byte>& v) { return {v.data(), v.size()}; }

} // namespace

TEST_CASE("Animation packs: clip code names") {
    CHECK(pack_clip_code_name("L01"));
    CHECK(pack_clip_code_name("C01B"));
    CHECK(pack_clip_code_name("L01_2H"));
    CHECK_FALSE(pack_clip_code_name("l01"));
    CHECK_FALSE(pack_clip_code_name("L1"));
    CHECK_FALSE(pack_clip_code_name("L01_"));
    CHECK_FALSE(pack_clip_code_name("P01_RPG_1H_Up!"));
    CHECK(pack_clip_code_name("P01_RPG"));
}

TEST_CASE("Animation packs: a written clip reads back as it was") {
    CharacterModel m = model(30.0f);
    AnimationClip walk;
    walk.frame_ms = 50;
    walk.frame_count = 3;
    walk.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1}), pose({0, 0.5f, 1}, 90, {0, 0, 1}),
                                  pose({0, 1, 1.5f}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, 0, {0, 1, 0}), pose({1, 0, 0}, 40, {0, 1, 0}),
                                  pose({1, 0, 0}, 80, {0, 1, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    m.clips["L01"] = walk;
    const std::vector<std::byte> glb = write_character_glb(m, mesh(), {});

    const CharacterModel target = model(30.0f);
    const PackClips read = read_pack_clips(bytes(glb), target);
    REQUIRE_FALSE(read.refused);
    REQUIRE(read.clips.count("L01") == 1);
    const AnimationClip& c = read.clips.at("L01");
    CHECK(c.frame_ms == 50);
    CHECK(c.frame_count == 3);
    REQUIRE(c.tracks.size() == 3);
    for (std::size_t f = 0; f < 3; ++f) {
        const std::size_t key = f % walk.tracks[1].size();
        CHECK(same(c.tracks[1][f].rotation, walk.tracks[1][key].rotation));
        CHECK(same(c.tracks[0][f].translation, walk.tracks[0][f].translation)); // the root moves
        CHECK(same(c.tracks[2][f].translation, glm::vec3(0, 0, 2)));             // other bones keep their length
    }
    // The model's "" clip is the rest pose; it is a clip code's name neither, so only L01 is read.
    CHECK(read.clips.size() == 1);
}

TEST_CASE("Animation packs: calibration maps the file's rest onto the model's") {
    // The file's model rests its hip 30 degrees about X; the target model rests it at 75. A clip that holds the
    // file's rest must play the target's rest.
    CharacterModel m = model(30.0f);
    AnimationClip still;
    still.frame_ms = 100;
    still.frame_count = 2;
    still.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                    AnimationTrack{pose({1, 0, 0}, 30, {1, 0, 0}), pose({1, 0, 0}, 30, {1, 0, 0})},
                    AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    m.clips["P01"] = still;
    const CharacterModel target = model(75.0f);
    const PackClips read = read_pack_clips(bytes(write_character_glb(m, mesh(), {})), target);
    REQUIRE(read.clips.count("P01") == 1);
    const AnimationClip& c = read.clips.at("P01");
    for (std::size_t f = 0; f < c.frame_count; ++f)
        CHECK(same(c.tracks[1][f].rotation, glm::angleAxis(glm::radians(75.0f), glm::vec3(1, 0, 0))));
}

TEST_CASE("Animation packs: names the manifest asks for, and refusals") {
    CharacterModel m = model(0.0f);
    AnimationClip still;
    still.tracks = {AnimationTrack{pose({0, 0, 1}, 0, {0, 0, 1})}};
    m.clips["P01"] = still;
    const std::vector<std::byte> glb = write_character_glb(m, mesh(), {});
    const CharacterModel target = model(0.0f);

    // One key everywhere: a one-frame pose at the classic 100 ms.
    const PackClips plain = read_pack_clips(bytes(glb), target);
    REQUIRE(plain.clips.count("P01") == 1);
    CHECK(plain.clips.at("P01").frame_count == 1);
    CHECK(plain.clips.at("P01").frame_ms == 100);

    // Garbage is refused whole.
    const std::vector<std::byte> junk(64, std::byte{7});
    const PackClips bad = read_pack_clips(bytes(junk), target);
    CHECK(bad.refused);
    CHECK(bad.clips.empty());

    // A model with none of the file's joints refuses it.
    CharacterModel other = model(0.0f);
    other.bone_names = {"XYZ_TRACK", "XYZPE_TRACK", "XYZR_POINT_TRACK"};
    CHECK(read_pack_clips(bytes(glb), other).refused);
    CHECK(read_pack_clips(bytes(glb), other).other_skeleton);
}

TEST_CASE("Animation packs: clips the manifest does not name are skipped in one debug line") {
    CharacterModel m = model(0.0f);
    AnimationClip still;
    still.tracks = {AnimationTrack{pose({0, 0, 1}, 0, {0, 0, 1})}};
    m.clips["P01"] = still;
    m.clips["C05_RPG_1H_Base_C7"] = still;
    m.clips["L01_RPG_1H_Base_Swing20"] = still;
    m.clips["C05_RPG_1H_Base_F1"] = still;
    const std::vector<std::byte> glb = write_character_glb(m, mesh(), {});
    const CharacterModel target = model(0.0f);

    // The manifest names one of the three long names; the clip code needs no naming.
    const PackClips read =
        read_pack_clips(bytes(glb), target, [](std::string_view n) { return n == "C05_RPG_1H_Base_F1"; });
    CHECK(read.clips.count("P01") == 1);
    CHECK(read.clips.count("C05_RPG_1H_Base_F1") == 1);
    CHECK(read.clips.count("C05_RPG_1H_Base_C7") == 0);
    CHECK(read.clips.count("L01_RPG_1H_Base_Swing20") == 0);
    for (const auto& line : read.log) CHECK(line.find("skipped") == std::string::npos); // (debug only)
    std::size_t skipped_lines = 0;
    for (const auto& line : read.debug_log)
        if (line.find("skipped") != std::string::npos) {
            ++skipped_lines;
            CHECK(line.starts_with("2 animations skipped"));
            CHECK(line.find("\"C05_RPG_1H_Base_C7\"") != std::string::npos);
            CHECK(line.find("\"L01_RPG_1H_Base_Swing20\"") != std::string::npos);
        }
    CHECK(skipped_lines == 1);

    // All named: no line.
    const PackClips all = read_pack_clips(bytes(glb), target, [](std::string_view) { return true; });
    CHECK(all.debug_log.empty());
}

TEST_CASE("Animation packs: a file is refused, unlogged, for a skeleton it does not name whole") {
    // The donor's file (ELM.glb, the Luclin wood elf) met by a classic model that borrows ELM's clips: its joint
    // names, renamed to the model's code, match only some of its bones. It played a broken body; it is not this
    // model's file.
    CharacterModel donor = model(0.0f);
    donor.code = "ELM";
    donor.bone_names = {"ELM_TRACK", "ELMPE_TRACK", "ELMR_POINT_TRACK"};
    AnimationClip walk;
    walk.tracks = {AnimationTrack{pose({0, 0, 1}, 0, {0, 0, 1})}};
    donor.clips["L01"] = walk;
    const std::vector<std::byte> glb = write_character_glb(donor, mesh(), {});

    CharacterModel classic = model(0.0f);
    classic.code = "HLM";
    classic.bone_names = {"HLM_TRACK", "HLMPE_TRACK", "HLMCH_TRACK"}; // its own chest, no R_POINT the file has
    const PackClips read = read_pack_clips(bytes(glb), classic, {}, "ELM");
    CHECK(read.refused);
    CHECK(read.other_skeleton);
    CHECK(read.clips.empty());
    CHECK(read.log.empty());

    // One more bone than the file names is enough to refuse it.
    CharacterModel more = model(0.0f);
    more.code = "HLM";
    more.bone_names = {"HLM_TRACK", "HLMPE_TRACK", "HLMR_POINT_TRACK", "HLMHE_TRACK"};
    more.parents = {-1, 0, 1, 1};
    more.order = {0, 1, 2, 3};
    more.clips[""].tracks.push_back(AnimationTrack{pose({0, 0, 1}, 0, {0, 0, 1})});
    CHECK(read_pack_clips(bytes(glb), more, {}, "ELM").other_skeleton);

    // The Luclin borrower names every bone the donor's file does: read, as before.
    CharacterModel luclin = model(0.0f);
    luclin.code = "DAM";
    luclin.bone_names = {"DAM_TRACK", "DAMPE_TRACK", "DAMR_POINT_TRACK"};
    const PackClips lent = read_pack_clips(bytes(glb), luclin, {}, "ELM");
    CHECK_FALSE(lent.refused);
    CHECK(lent.clips.count("L01") == 1);
}

TEST_CASE("Animation packs: the Options window's one-pack choice") {
    hailstone::test::ScratchDir dir("animation_pack_choice");
    const std::filesystem::path packs = dir.path() / "animations";
    std::filesystem::create_directories(packs / "mine");
    std::filesystem::create_directories(packs / "animation_test");
    std::ofstream(packs / "notes.txt") << "not a pack";
    const auto names = animation_pack_names(packs);
    CHECK(names == std::vector<std::string>{"animation_test", "mine"});
    CHECK(animation_pack_names(dir.path() / "missing").empty());
    // the list is "Off", then the names
    CHECK(animation_pack_choice("", names) == 0);
    CHECK(animation_pack_choice("off", names) == 0);
    CHECK(animation_pack_choice(" Off ", names) == 0);
    CHECK(animation_pack_choice("animation_test", names) == 1);
    CHECK(animation_pack_choice(" mine ", names) == 2);
    // what one entry cannot show: several packs, a path, a folder that is gone
    CHECK(animation_pack_choice("mine, animation_test", names) == -1);
    CHECK(animation_pack_choice("/somewhere/else", names) == -1);
    CHECK(animation_pack_choice("gone", names) == -1);
    CHECK(animation_pack_value(0, names) == "off");
    CHECK(animation_pack_value(2, names) == "mine");
    CHECK_FALSE(animation_pack_value(3, names));
    CHECK_FALSE(animation_pack_value(-1, names));
    // each choice stores what reads back as itself, and what the packs' setting reads as that pack
    for (int c = 0; c <= 2; ++c) {
        const std::string v = *animation_pack_value(c, names);
        CHECK(animation_pack_choice(v, names) == c);
        CHECK(animation_pack_setting(v, packs).size() == (c == 0 ? 0u : 1u));
    }
}

TEST_CASE("Animation packs: the setting and the manifest's slot defaults") {
    const std::filesystem::path packs = "/data/animations";
    auto list = animation_pack_setting(" animation_test , other ", packs);
    REQUIRE(list.size() == 2);
    CHECK(list[0] == packs / "animation_test");
    CHECK(list[1] == packs / "other");
    CHECK(animation_pack_setting("", packs).empty());
    CHECK(animation_pack_setting("Off", packs).empty());

    const PackManifest m = parse_pack_manifest(
        "## a comment\n"
        "[L01]\n"
        "when style=1H,SH        -> L01_RPG_1H_Up\n"
        "default                 -> L01_RPG_None\n"
        "\n"
        "[p01]\n"
        "default -> game:P01\n"
        "[C05]\n"
        "default -> set:OneHandBase\n"
        "[set OneHandBase]\n"
        "single = pick C05_A, C05_B\n"
        "[clip L01_RPG_None]\n"
        "loop = yes\n");
    // L01's two rules in order; P01's game clip; C05's set plays the game's for now.
    REQUIRE(m.slots.count("L01") == 1);
    const auto& l01 = m.slots.at("L01");
    REQUIRE(l01.size() == 2);
    CHECK(l01[0].styles == (kPackStyle1H | kPackStyleSH));
    CHECK(l01[0].clip == "L01_RPG_1H_Up");
    CHECK(l01[1].styles == kPackStyleAll);
    CHECK(l01[1].clip == "L01_RPG_None");
    CHECK(m.slots.at("P01").at(0).clip == "game:P01");
    CHECK(m.slots.at("C05").at(0).clip == "set:OneHandBase");
    REQUIRE(m.sets.count("OneHandBase") == 1);
    CHECK(m.sets.at("OneHandBase").single_mode == PackSet::Mode::Pick);
    CHECK(m.sets.at("OneHandBase").single == std::vector<std::string>{"C05_A", "C05_B"});
    REQUIRE(m.clip_settings.count("L01_RPG_None") == 1);
    CHECK(m.clip_settings.at("L01_RPG_None").loop == true);
}

TEST_CASE("Animation packs: a slot's rules choose by style and combat, and clip settings parse") {
    const PackManifest m = parse_pack_manifest(
        "[P02]\n"
        "when style=2H combat    -> P02_2H_Base\n"
        "when style=2H           -> P02_2H_Up\n"
        "when style=SH           -> game:P02\n"
        "when swimming           -> P02_Swim\n"
        "default                 -> P02_None\n"
        "[clip P02_2H_Up]\n"
        "speed = 1.48\n"
        "loop = no\n");
    REQUIRE(m.slots.at("P02").size() == 4); // the swimming rule is not read yet: skipped and logged
    CHECK_FALSE(m.log.empty());
    CHECK(std::abs(m.clip_settings.at("P02_2H_Up").speed - 1.48f) < 1e-6f);
    CHECK(m.clip_settings.at("P02_2H_Up").loop == false);

    CharacterModel mo = model(0.0f);
    AnimationClip game, none, up, base;
    game.frame_count = 1;
    none.frame_count = 2;
    up.frame_count = 3;
    base.frame_count = 4;
    mo.clips["P02"] = game;
    mo.clips["P02_None"] = none;
    mo.clips["P02_2H_Up"] = up;
    mo.clips["P02_2H_Base"] = base;
    mo.pack_rules["P02"] = m.slots.at("P02");
    auto frames = [&](std::uint8_t style, bool combat) {
        return mo.clip("P02", false, PackState{style, combat})->frame_count;
    };
    CHECK(frames(kPackStyle2H, true) == 4);
    CHECK(frames(kPackStyle2H, false) == 3);
    CHECK(frames(kPackStyleSH, false) == 1);   // game:P02
    CHECK(frames(kPackStyleNone, false) == 2); // the default
    CHECK(frames(kPackStyleDW, true) == 2);
    CHECK(mo.clip("P02", false)->frame_count == 1); // without a state: the model's own
}

TEST_CASE("Animation packs: a pack's clip covers the held take, and a donor's file reaches its borrower") {
    test::ScratchDir dir("animation_packs");
    const std::filesystem::path pack = dir.path() / "test";
    std::filesystem::create_directories(pack);
    auto write = [](const std::filesystem::path& file, const std::vector<std::byte>& bytes) {
        std::ofstream out(file, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    // The donor's file: made on a model coded ELM, its joints named ELM..., one clip L03.
    CharacterModel donor = model(0.0f);
    donor.code = "ELM";
    donor.bone_names = {"ELM_TRACK", "ELMPE_TRACK", "ELMR_POINT_TRACK"};
    AnimationClip jump;
    jump.frame_ms = 50;
    jump.frame_count = 2;
    jump.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, 10, {0, 1, 0}), pose({1, 0, 0}, 50, {0, 1, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    donor.clips["L03"] = jump;
    write(pack / "ELM.glb", write_character_glb(donor, mesh(), {}));

    // The borrower: coded DAM, borrowing ELM's clips, with a held take of L03.
    CharacterModel dam = model(0.0f);
    dam.code = "DAM";
    dam.bone_names = {"DAM_TRACK", "DAMPE_TRACK", "DAMR_POINT_TRACK"};
    dam.animation_donor = "ELM";
    AnimationClip game_jump;
    game_jump.tracks = {AnimationTrack{pose({0, 0, 1}, 0, {0, 0, 1})}};
    dam.clips["L03"] = game_jump;
    dam.clips["L03B"] = game_jump;
    dam.held_aliases["L03"] = "L03B";

    set_animation_packs({pack});
    const std::size_t given = apply_animation_packs(dam);
    set_animation_packs({});
    CHECK(given == 2);
    REQUIRE(dam.clips.at("L03").frame_count == 2);
    CHECK(dam.clips.at("L03B").frame_count == 2); // armed, the same jump
    CHECK(same(dam.clips.at("L03B").tracks[1][1].rotation, glm::angleAxis(glm::radians(50.0f), glm::vec3(0, 1, 0))));
}

namespace {
// Always the n-th single, as a chooser would on some play.
struct FixedChooser : PackChooser {
    std::size_t n = 0;
    mutable std::string out;
    const std::string* choose(std::string_view, const PackSet& set) const override {
        out = set.single[n % set.single.size()];
        return &out;
    }
};
} // namespace

TEST_CASE("Animation packs: sets and class rules") {
    const PackManifest m = parse_pack_manifest(
        "[T04]\n"
        "when class=WAR,PAL -> set:BuffArmed\n"
        "default            -> game:T04\n"
        "[set BuffArmed]\n"
        "single      = pick T04_A, T04_B\n"
        "combo       = pick T04_C1, T04_C2\n"
        "combo_every = 3-5\n");
    const auto& rules = m.slots.at("T04");
    REQUIRE(rules.size() == 2);
    CHECK(rules[0].classes == std::vector<std::uint8_t>{1, 3});
    const PackSet& set = m.sets.at("BuffArmed");
    CHECK(set.combo_pick);
    CHECK(set.combo.size() == 2);
    CHECK(set.combo_every_min == 3);
    CHECK(set.combo_every_max == 5);

    CharacterModel mo = model(0.0f);
    AnimationClip game, a, b;
    game.frame_count = 1;
    a.frame_count = 2;
    b.frame_count = 3;
    mo.clips["T04"] = game;
    mo.clips["T04_A"] = a;
    mo.clips["T04_B"] = b;
    mo.pack_rules["T04"] = rules;
    mo.pack_sets = m.sets;
    FixedChooser second;
    second.n = 1;
    PackState warrior{kPackStyle1H, false, 1, &second};
    CHECK(mo.clip("T04", false, warrior)->frame_count == 3);
    warrior.chooser = nullptr; // no chooser: the first single
    CHECK(mo.clip("T04", false, warrior)->frame_count == 2);
    const PackState wizard{kPackStyle2H, false, 12, &second};
    CHECK(mo.clip("T04", false, wizard)->frame_count == 1); // not a warrior or paladin: the game's
}

TEST_CASE("Animation packs: switched off at run time, a model plays its own clips") {
    // A pack that replaced L03 outright and gives P01 a rule.
    test::ScratchDir dir("animation_packs_switch");
    const std::filesystem::path pack = dir.path() / "test";
    std::filesystem::create_directories(pack);
    CharacterModel file = model(0.0f);
    AnimationClip jump;
    jump.frame_ms = 50;
    jump.frame_count = 2;
    jump.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, 10, {0, 1, 0}), pose({1, 0, 0}, 50, {0, 1, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    file.clips["L03"] = jump;
    file.clips["P01_X"] = jump;
    {
        const auto glb = write_character_glb(file, mesh(), {});
        std::ofstream out(pack / (file.code + ".glb"), std::ios::binary);
        out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        std::ofstream ini(pack / (file.code + ".ini"));
        ini << "[P01]\ndefault -> P01_X\n";
    }
    CharacterModel mo = model(0.0f);
    AnimationClip own_jump, own_stand;
    own_jump.frame_count = 7;
    own_stand.frame_count = 9;
    mo.clips["L03"] = own_jump;
    mo.clips["P01"] = own_stand;
    set_animation_packs({pack});
    apply_animation_packs(mo);
    set_animation_packs({});
    const PackState none{kPackStyleNone, false, 0, nullptr};
    REQUIRE(mo.clip("L03")->frame_count == 2);
    REQUIRE(mo.clip("P01", false, none)->frame_count == 2);

    set_animation_packs_enabled(false);
    CHECK(mo.clip("L03")->frame_count == 7);                 // the replaced code: the model's own
    CHECK(mo.clip("L03", true, none)->frame_count == 7);
    CHECK(mo.clip("P01", false, none)->frame_count == 9);    // the slot's rule passed over
    set_animation_packs_enabled(true);
    CHECK(mo.clip("L03")->frame_count == 2);                 // on again: the pack's, with no rebuild
    CHECK(mo.clip("P01", false, none)->frame_count == 2);

    CHECK(debug_anipack_switch("disable", true) == false);
    CHECK(debug_anipack_switch(" ON ", false) == true);
    CHECK(debug_anipack_switch("", true) == false);          // no word: the other way
    CHECK_FALSE(debug_anipack_switch("maybe", true).has_value());
}

TEST_CASE("Animation packs: clip settings reach the game's own clips and clips named by a code") {
    test::ScratchDir dir("animation_packs_game_settings");
    const std::filesystem::path pack = dir.path() / "test";
    std::filesystem::create_directories(pack);
    // The pack's file replaces L01 outright (its clip named by the code); its manifest plays the game's L03 and C01,
    // and the game's own L01 in L02.
    CharacterModel file = model(0.0f);
    AnimationClip walk;
    walk.frame_ms = 50;
    walk.frame_count = 2;
    walk.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, 10, {0, 1, 0}), pose({1, 0, 0}, 50, {0, 1, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    file.clips["L01"] = walk;
    {
        const auto glb = write_character_glb(file, mesh(), {});
        std::ofstream out(pack / (file.code + ".glb"), std::ios::binary);
        out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        std::ofstream ini(pack / (file.code + ".ini"));
        ini << "[L03]\ndefault -> game:L03\n"
               "[L02]\ndefault -> game:L01\n"
               "[clip game:L01]\nspeed = 0.75\n"
               "[C01]\ndefault -> game:c01\n"
               "[D01]\ndefault -> set:Jumps\n"
               "[set Jumps]\nsingle = Game:l03\n"
               "[clip Game:l03]\nspeed = 1.5\nloop = no\n"
               "[clip game:C01]\nspeed = 0.5\n"
               "[clip game:L09]\nspeed = 2\n"
               "[clip L01]\nspeed = 1.25\n";
    }
    CharacterModel mo = model(0.0f);
    AnimationClip own_jump, held_jump, own_walk, held_walk, own_swing;
    own_jump.frame_count = 7;
    held_jump.frame_count = 8;
    own_walk.frame_count = 9;
    held_walk.frame_count = 10;
    own_swing.frame_count = 11;
    mo.clips["L03"] = own_jump;
    mo.clips["L03B"] = held_jump;
    mo.held_aliases["L03"] = "L03B";
    mo.clips["L01"] = own_walk;
    mo.clips["L01B"] = held_walk;
    mo.held_aliases["L01"] = "L01B";
    mo.clips["C01"] = own_swing;
    set_animation_packs({pack});
    apply_animation_packs(mo);
    const PackState none{kPackStyleNone, false, 0, nullptr};

    // The game's L03 where the rule names it: its own frames at the pack's settings, the held take's too.
    const AnimationClip* jump = mo.clip("L03", false, none);
    REQUIRE(jump);
    CHECK(jump->frame_count == 7);
    CHECK(jump->pack_speed == doctest::Approx(1.5f));
    CHECK(jump->pack_loop == std::optional<bool>(false));
    CHECK(jump->pack_game);
    const AnimationClip* held = mo.clip("L03", true, none);
    REQUIRE(held);
    CHECK(held->frame_count == 8);
    CHECK(held->pack_speed == doctest::Approx(1.5f));
    // The code as the rule writes it, in any case; a model with no held take of it plays the one copy.
    REQUIRE(mo.clip("C01", true, none));
    CHECK(mo.clip("C01", true, none)->frame_count == 11);
    CHECK(mo.clip("C01", true, none)->pack_speed == doctest::Approx(0.5f));
    // A set's pick of it (`game:` and the code in any case): the same copy, its held take's when holding.
    REQUIRE(mo.clip("D01", true, none));
    CHECK(mo.clip("D01", true, none)->frame_count == 8);
    CHECK(mo.clip("D01", true, none)->pack_speed == doctest::Approx(1.5f));
    CHECK(mo.clip("D01", false, none)->frame_count == 7);
    // The model's own clip where no rule names it keeps the game's rate; a code the model lacks gets no copy.
    CHECK(mo.clip("L03")->pack_speed == doctest::Approx(1.0f));
    CHECK_FALSE(mo.clip("L03")->pack_game);
    CHECK_FALSE(mo.clips.contains("game:L09"));

    // A clip named by its code takes its [clip] settings, and so does the held take it covers.
    CHECK(mo.clip("L01")->frame_count == 2);
    CHECK(mo.clip("L01")->pack_speed == doctest::Approx(1.25f));
    CHECK(mo.clip("L01", true)->frame_count == 2);
    CHECK(mo.clip("L01", true)->pack_speed == doctest::Approx(1.25f));

    // `game:L01` where the pack also gives an L01: the model's own walk and its held take, at the game settings.
    const AnimationClip* own = mo.clip("L02", false, none);
    REQUIRE(own);
    CHECK(own->frame_count == 9);
    CHECK(own->pack_speed == doctest::Approx(0.75f));
    CHECK(own->pack_game);
    REQUIRE(mo.clip("L02", true, none));
    CHECK(mo.clip("L02", true, none)->frame_count == 10);

    // Switched off, the rules are passed over: the game's clip at the game's rate.
    set_animation_packs_enabled(false);
    CHECK(mo.clip("L03", false, none)->pack_speed == doctest::Approx(1.0f));
    set_animation_packs_enabled(true);

    // Read again with no pack: the copies go with the rest of what the packs gave.
    set_animation_packs({});
    reapply_animation_packs(mo);
    CHECK_FALSE(mo.clips.contains("game:L03"));
    CHECK_FALSE(mo.clips.contains("game:L03B"));
    CHECK(mo.clip("L01")->frame_count == 9);
    CHECK(mo.clip("L03", false, none)->pack_speed == doctest::Approx(1.0f));
}

TEST_CASE("Animation packs: game:<code> plays the model's own clip where the pack gives that code too") {
    test::ScratchDir dir("animation_packs_game_own");
    const std::filesystem::path pack = dir.path() / "test";
    std::filesystem::create_directories(pack);
    // The pack replaces L01, and a rule with no [clip game:L01] settings plays the game's own L01 in L02.
    CharacterModel file = model(0.0f);
    AnimationClip walk;
    walk.frame_ms = 50;
    walk.frame_count = 2;
    walk.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, 10, {0, 1, 0}), pose({1, 0, 0}, 50, {0, 1, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    file.clips["L01"] = walk;
    file.clips["T06"] = walk;
    file.clips["game:T07"] = walk;
    {
        const auto glb = write_character_glb(file, mesh(), {});
        std::ofstream out(pack / (file.code + ".glb"), std::ios::binary);
        out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        std::ofstream ini(pack / (file.code + ".ini"));
        ini << "[L02]\ndefault -> game:L01\n"
               "[T01]\ndefault -> T06\n"
               "[T02]\ndefault -> game:T06\n"
               "[clip game:T06]\nspeed = 2\n"
               "[T03]\ndefault -> set:missing\n"
               "[set missing]\nsingle = pick game:T07\n";
    }
    CharacterModel mo = model(0.0f);
    AnimationClip own_walk, held_walk;
    own_walk.frame_count = 9;
    held_walk.frame_count = 10;
    mo.clips["L01"] = own_walk;
    mo.clips["L01B"] = held_walk;
    mo.held_aliases["L01"] = "L01B";
    set_animation_packs({pack});
    apply_animation_packs(mo);
    const PackState none{kPackStyleNone, false, 0, nullptr};
    CHECK(mo.clip("L01")->frame_count == 2); // the pack's
    REQUIRE(mo.clip("L02", false, none));
    CHECK(mo.clip("L02", false, none)->frame_count == 9);
    CHECK_FALSE(mo.clip("L02", false, none)->from_pack);
    CHECK(mo.clip("L02", true, none)->frame_count == 10);
    // Neither a named replacement nor a GLB animation literally named game:T07 is a native clip.
    CHECK(mo.clip("T01", false, none) == mo.clip("T06"));
    CHECK(mo.clip("T06") != nullptr);
    CHECK_FALSE(mo.clip("T02", false, none));
    CHECK_FALSE(mo.clip("T03", false, none));
    CHECK_FALSE(mo.clips.contains("game:T06"));
    CHECK_FALSE(mo.clips.contains("game:T07"));
    set_animation_packs_enabled(false);
    CHECK_FALSE(mo.clip("T06"));
    set_animation_packs_enabled(true);
    set_animation_packs({});
}

TEST_CASE("Animation packs: weapon rules match only weapons known to be of their kinds") {
    const PackManifest m = parse_pack_manifest(
        "[P01]\n"
        "when style=1H,SH weapon=1HS,1HP -> P01_Lowered\n"
        "when style=DW weapon=1hs,1hp    -> P01_DW_Lowered\n"
        "when weapon=sword               -> P01_Never\n"
        "default                         -> P01_Level\n");
    REQUIRE(m.slots.at("P01").size() == 3); // `weapon=sword` names no kind: skipped and logged
    CHECK_FALSE(m.log.empty());
    CHECK(m.slots.at("P01")[0].weapons == (kPackWeapon1HS | kPackWeapon1HP));
    CHECK(m.slots.at("P01")[2].weapons == 0);

    CharacterModel mo = model(0.0f);
    AnimationClip level, lowered, dw_lowered;
    level.frame_count = 1;
    lowered.frame_count = 2;
    dw_lowered.frame_count = 3;
    mo.clips["P01_Level"] = level;
    mo.clips["P01_Lowered"] = lowered;
    mo.clips["P01_DW_Lowered"] = dw_lowered;
    mo.pack_rules["P01"] = m.slots.at("P01");
    auto frames = [&](std::uint8_t style, std::uint8_t primary, std::uint8_t secondary) {
        PackState st{style, false};
        set_pack_weapons(st, primary, secondary);
        return mo.clip("P01", false, st)->frame_count;
    };
    constexpr std::uint8_t k1HS = 0, k1HP = 2, k1HB = 3, kBow = 5;
    CHECK(frames(kPackStyle1H, k1HS, kPackHandNothing) == 2);
    CHECK(frames(kPackStyleSH, k1HP, kPackHandNothing) == 2);        // the shield is not a weapon
    CHECK(frames(kPackStyle1H, k1HB, kPackHandNothing) == 1);        // a mace stands level
    CHECK(frames(kPackStyle1H, kPackHandUnknown, kPackHandNothing) == 1); // not known: level
    CHECK(frames(kPackStyleDW, k1HS, k1HP) == 3);
    CHECK(frames(kPackStyleDW, k1HS, k1HB) == 1);              // lowered only when both are
    CHECK(frames(kPackStyleDW, k1HS, kPackHandUnknown) == 1);  // another player's secondary is never known
    CHECK(frames(kPackStyle1H, kBow, kPackHandNothing) == 1);

    PackState st;
    set_pack_weapons(st, kPackHandNothing, kPackHandNothing);
    CHECK(st.weapons == 0);
    CHECK_FALSE(st.weapons_known); // nothing held matches no weapon= rule
    set_pack_weapons(st, 35, kPackHandNothing);
    CHECK(st.weapons == kPackWeapon2HP);
    CHECK(st.weapons_known);
}

TEST_CASE("Animation packs: a comment after a line's content is not part of it") {
    const PackManifest m = parse_pack_manifest(
        "[L01]\n"
        "when class=WIZ,MAG  -> game:L01   ## a caster: the game's own\n"
        "when style=DW weapon=1HS,1HP\t# lowered -> never read\n"
        "default             -> L01_Pack #note\n"
        "[set Casts]\n"
        "single = pick T04_A, T04_B   ## and the game's\n"
        "[clip L01_Pack]\n"
        "speed = 0.5   # half\n");
    const auto& rules = m.slots.at("L01");
    REQUIRE(rules.size() == 2); // the second line has no `->` once its comment goes
    CHECK(rules[0].clip == "game:L01");
    CHECK(rules[1].clip == "L01_Pack");
    CHECK(m.sets.at("Casts").single == std::vector<std::string>{"T04_A", "T04_B"});
    CHECK(std::abs(m.clip_settings.at("L01_Pack").speed - 0.5f) < 1e-6f);
}

namespace {
void write_bytes(const std::filesystem::path& file, const std::vector<std::byte>& bytes) {
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
AnimationClip two_frames(float degrees) {
    AnimationClip c;
    c.frame_ms = 50;
    c.frame_count = 2;
    c.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                AnimationTrack{pose({1, 0, 0}, 10, {0, 1, 0}), pose({1, 0, 0}, degrees, {0, 1, 0})},
                AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    return c;
}
} // namespace

TEST_CASE("Animation packs: /debug_anipack_play reads an animation no manifest names") {
    test::ScratchDir dir("animation_packs_play");
    const std::filesystem::path pack = dir.path() / "test";
    std::filesystem::create_directories(pack);
    CharacterModel file = model(0.0f);
    file.clips["C05_RPG_Swing_A"] = two_frames(40);
    file.clips["C05_RPG_Swing_B"] = two_frames(60);
    file.clips["C03_RPG_Swing_B"] = two_frames(70);
    write_bytes(pack / "TST.glb", write_character_glb(file, mesh(), {}));
    {
        std::ofstream ini(pack / "TST.ini");
        ini << "[clip C05_RPG_Swing_A]\nspeed = 1.5\n";
    }
    const CharacterModel mo = model(0.0f);
    set_animation_packs({pack});
    const auto whole = read_pack_animation(pack_skeleton(mo), "c05_rpg_swing_a"); // any case
    const auto short_name = read_pack_animation(mo, "RPG_Swing_A");            // the slot code left off
    const auto two = read_pack_animation(mo, "rpg_swing_b");                   // fits two: neither
    const auto part = read_pack_animation(mo, "swing");
    const auto missing = read_pack_animation(mo, "RPG_Nothing");
    const auto all = list_pack_animations(mo);
    const auto bs = list_pack_animations(mo, "swing_b");
    set_animation_packs({});
    REQUIRE(all.size() == 1);
    CHECK(all[0].names.size() == 3);
    REQUIRE(bs.size() == 1);
    CHECK(bs[0].names == std::vector<std::string>{"C03_RPG_Swing_B", "C05_RPG_Swing_B"});
    REQUIRE(whole.found.has_value());
    CHECK(whole.found->name == "C05_RPG_Swing_A");
    CHECK(whole.found->file.filename() == "TST.glb");
    CHECK(whole.found->clip.frame_count == 2);
    CHECK(whole.found->clip.from_pack);
    CHECK(whole.found->clip.pack_speed == doctest::Approx(1.5f)); // the manifest's [clip] settings, no slot names it
    REQUIRE(short_name.found.has_value());
    CHECK(short_name.found->name == "C05_RPG_Swing_A");
    CHECK_FALSE(two.found.has_value());
    CHECK(two.near.size() == 2);
    CHECK_FALSE(part.found.has_value());
    CHECK(part.near.size() == 3);
    CHECK_FALSE(missing.found.has_value());
    CHECK(missing.near.empty());
    CHECK(missing.files == 1);
}

TEST_CASE("Animation packs: /debug_anipack reload lays the files in again, the clips where they were") {
    test::ScratchDir dir("animation_packs_reload");
    const std::filesystem::path pack = dir.path() / "test";
    std::filesystem::create_directories(pack);
    auto write_pack = [&](float jump_degrees, std::string_view ini_text) {
        CharacterModel file = model(0.0f);
        file.clips["L03"] = two_frames(jump_degrees);
        file.clips["P01_X"] = two_frames(20);
        file.clips["P01_Y"] = two_frames(30);
        write_bytes(pack / "TST.glb", write_character_glb(file, mesh(), {}));
        std::ofstream ini(pack / "TST.ini");
        ini << ini_text;
    };
    write_pack(50, "[P01]\ndefault -> P01_X\n");

    auto built = std::make_shared<CharacterModel>(model(0.0f));
    AnimationClip own_jump, own_stand;
    own_jump.frame_count = 7;
    own_stand.frame_count = 9;
    built->clips["L03"] = own_jump;
    built->clips["P01"] = own_stand;
    set_animation_packs({pack});
    apply_animation_packs(*built);
    const AnimationClip* jump = &built->clips.at("L03"); // a layer playing it holds this
    REQUIRE(built->pack_rules.at("P01").front().clip == "P01_X");

    SUBCASE("in place") {
        write_pack(80, "[P01]\ndefault -> P01_Y\n");
        CharacterModel fresh = *built;
        CHECK(reapply_animation_packs(fresh) == 2);
        CHECK_FALSE(fresh.clips.contains("P01_X")); // no longer named: not read
        merge_pack_reload(*built, std::move(fresh));
        CHECK(&built->clips.at("L03") == jump); // the same clip, its new frames
        CHECK(same(jump->tracks[1][1].rotation, glm::angleAxis(glm::radians(80.0f), glm::vec3(0, 1, 0))));
        CHECK(built->pack_rules.at("P01").front().clip == "P01_Y");
        CHECK(built->clips.contains("P01_Y"));
        CHECK(built->pack_originals.at("L03")->frame_count == 7); // the model's own, still known
    }
    SUBCASE("a code the pack no longer gives is the model's own again") {
        {
            CharacterModel file = model(0.0f);
            file.clips["P01_X"] = two_frames(20);
            write_bytes(pack / "TST.glb", write_character_glb(file, mesh(), {}));
        }
        CharacterModel fresh = *built;
        reapply_animation_packs(fresh);
        merge_pack_reload(*built, std::move(fresh));
        CHECK(&built->clips.at("L03") == jump);
        CHECK(jump->frame_count == 7);
        CHECK_FALSE(jump->from_pack);
        CHECK(built->pack_originals.empty());
    }
    SUBCASE("on the reader thread, for the models noted") {
        write_pack(80, "[P01]\ndefault -> P01_Y\n");
        auto mutex = std::make_shared<std::recursive_mutex>();
        note_pack_model(built, mutex);
        REQUIRE(start_animation_pack_reload());
        CHECK_FALSE(start_animation_pack_reload()); // one at a time
        const auto result = finish_animation_pack_reload(true);
        REQUIRE(result.has_value());
        CHECK(result->models >= 1);
        CHECK(built->pack_rules.at("P01").front().clip == "P01_Y");
        CHECK(&built->clips.at("L03") == jump);
        CHECK_FALSE(finish_animation_pack_reload(true).has_value()); // nothing running
    }
    set_animation_packs({});
}

TEST_CASE("Animation packs: a sealed file plays with its pack's key, and a plain file beside it wins") {
    test::ScratchDir dir("animation_packs_sealed");
    const std::filesystem::path pack = dir.path() / "sealed";
    std::filesystem::create_directories(pack);
    CharacterModel file = model(0.0f);
    AnimationClip jump;
    jump.frame_ms = 50;
    jump.frame_count = 2;
    jump.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, 10, {0, 1, 0}), pose({1, 0, 0}, 50, {0, 1, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    file.clips["L03"] = jump;
    const auto glb = write_character_glb(file, mesh(), {});
    PackKey key{};
    key.fill(7);
    {
        const auto sealed = seal_pack_file(glb, key, file.code, PackNonce{});
        std::ofstream out(pack / (file.code + ".hsglb"), std::ios::binary);
        out.write(reinterpret_cast<const char*>(sealed.data()), static_cast<std::streamsize>(sealed.size()));
    }
    auto applied = [&]() {
        CharacterModel mo = model(0.0f);
        AnimationClip own;
        own.frame_count = 7;
        mo.clips["L03"] = own;
        apply_animation_packs(mo);
        return mo.clip("L03")->frame_count;
    };
    set_animation_packs({pack});
    set_animation_pack_keys({});
    CHECK(applied() == 7); // no key: the model's own
    PackKey other{};
    other.fill(8);
    set_animation_pack_keys({{pack, other}});
    CHECK(applied() == 7); // the wrong key
    set_animation_pack_keys({{pack / ".", key}}); // the same folder, spelled another way
    REQUIRE(animation_pack_key(pack).has_value());
    CHECK(applied() == 2);
    {
        const auto names = list_pack_animations(model(0.0f));
        REQUIRE(names.size() == 1);
        CHECK(names[0].file.filename() == "TST.hsglb");
    }

    // A creator's plain file laid over the installed sealed one is read instead.
    AnimationClip walk = jump;
    walk.frame_count = 3;
    walk.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, 10, {0, 1, 0}), pose({1, 0, 0}, 50, {0, 1, 0}),
                                  pose({1, 0, 0}, 70, {0, 1, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    file.clips["L03"] = walk;
    {
        const auto plain = write_character_glb(file, mesh(), {});
        std::ofstream out(pack / (file.code + ".glb"), std::ios::binary);
        out.write(reinterpret_cast<const char*>(plain.data()), static_cast<std::streamsize>(plain.size()));
    }
    CHECK(applied() == 3);
    set_animation_packs({});
    set_animation_pack_keys({});
}
