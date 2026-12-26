// M2 creatures (assets/m2/m2_creatures.h): the conversion into a character model, the creature tables, the animation
// fallbacks, eq_race_model_overrides.txt, and new races through the actor model hook (assets/actor_model_hooks.h).

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "assets/actor_model_hooks.h"
#include "assets/character.h"
#include "assets/dbc/dbc.h"
#include "assets/m2/m2.h"
#include "assets/m2/m2_creatures.h"
#include "assets/mpq/mpq_archive_set.h"
#include "core/byte_io.h"
#include "game/appearance.h"
#include "game/sound_rules.h"
#include "game/eq_names.h"
#include "game/race_models.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

glm::quat about_z(float degrees) { return glm::angleAxis(glm::radians(degrees), glm::vec3(0, 0, 1)); }

// Keys for sequence `seq` of `count` sequences.
template <class T>
void keyed(M2Track<T>& track, std::size_t count, std::size_t seq, std::vector<std::uint32_t> times,
           std::vector<T> values) {
    track.interpolation = M2Track<T>::kLinear;
    track.sequences.resize(count);
    for (auto& k : track.sequences) k.loaded = true;
    auto& k = track.sequences[seq];
    k.time_count = static_cast<std::uint32_t>(times.size());
    k.value_count = static_cast<std::uint32_t>(values.size());
    k.times = std::move(times);
    k.values = std::move(values);
}

M2Sequence sequence(std::uint16_t id, std::uint32_t duration, std::uint16_t variation = 0) {
    M2Sequence s;
    s.id = id;
    s.variation = variation;
    s.duration = duration;
    s.flags = 0x20; // its keys in the model
    return s;
}

M2Vertex vertex(glm::vec3 p, std::uint8_t bone, std::uint8_t weight = 255) {
    M2Vertex v;
    v.position = p;
    v.bone_indices = {bone, 0, 0, 0};
    v.bone_weights = {weight, 0, 0, 0};
    return v;
}

// A DBC table: `fields` 4-byte fields a row, the string fields as offsets str() gives.
struct Dbc {
    std::uint32_t fields = 0;
    std::vector<std::vector<std::uint32_t>> rows;
    std::string strings = std::string(1, '\0');
    std::uint32_t str(std::string_view s) {
        const auto at = static_cast<std::uint32_t>(strings.size());
        strings += s;
        strings += '\0';
        return at;
    }
    DbcTable table() const {
        ByteWriter w;
        w.bytes(std::span(reinterpret_cast<const std::byte*>("WDBC"), 4));
        w.le(static_cast<std::uint32_t>(rows.size()));
        w.le(fields);
        w.le(fields * 4);
        w.le(static_cast<std::uint32_t>(strings.size()));
        for (const auto& r : rows)
            for (std::uint32_t i = 0; i < fields; ++i) w.le(i < r.size() ? r[i] : 0u);
        w.bytes(std::span(reinterpret_cast<const std::byte*>(strings.data()), strings.size()));
        const auto bytes = w.take();
        auto t = read_dbc(bytes);
        REQUIRE(t);
        return *t;
    }
};

std::uint32_t float_bits(float f) {
    std::uint32_t u = 0;
    std::memcpy(&u, &f, sizeof u);
    return u;
}

AnimationTable test_animations() {
    AnimationTable t;
    t.add({0, "Stand", 0, 147});
    t.add({4, "Walk", 0, 0});
    t.add({5, "Run", 0, 4});
    t.add({16, "AttackUnarmed", 0, 0});
    t.add({17, "Attack1H", 0, 16});
    t.add({95, "Kick", 0, 16});
    t.add({96, "SitGroundDown", 0x42, 0});
    t.add({97, "SitGround", 0x62, 96});
    t.add({98, "SitGroundUp", 0x52, 96});
    t.add({147, "Closed", 0x20, 146});
    t.add({146, "Close", 0x10, 148});
    t.add({148, "Open", 0x13, 146});
    t.add({200, "Loop", 0, 200});
    return t;
}

// A two-bone creature: a root turning about z through its pivot, and a child moving up, with a stand and a walk.
// Batches: the body (geoset 0, file texture), a skin batch (geoset 101, replaceable texture 11) and another variant
// (geoset 102). Attachments: the right hand (1) on the child, the nameplate (18) on the root.
struct TestCreature {
    M2Model model;
    M2Skin skin;
};

TestCreature test_creature() {
    TestCreature c;
    M2Model& m = c.model;
    m.sequences = {sequence(0, 1000), sequence(4, 660)};
    M2Bone root, child;
    root.pivot = {0, 0, 1};
    keyed(root.rotation, 2, 1, {0, 660}, {about_z(0), about_z(90)});
    child.parent = 0;
    child.pivot = {1, 0, 1};
    keyed(child.translation, 2, 1, {0, 660}, {glm::vec3(0), glm::vec3(0, 0, 0.5f)});
    keyed(child.scale, 2, 0, {0, 1000}, {glm::vec3(1), glm::vec3(2)});
    m.bones = {root, child};
    m.vertices = {vertex({0, 0, 0}, 0), vertex({1, 0, 1}, 1), vertex({2, 0, 1}, 1, 128),
                  vertex({0, 1, 0}, 0, 0)}; // the last: no weight
    m.vertices[2].bone_indices[1] = 0;
    m.vertices[2].bone_weights[1] = 127;
    m.textures = {M2Texture{0, 0, "Creature\\Test\\Body.blp"}, M2Texture{11, 0, ""}};
    m.materials = {M2Material{0, 0}};
    m.texture_lookup = {0, 1};
    m.attachments = {M2Attachment{1, 1, {1, 0, 1}}, M2Attachment{18, 0, {0, 0, 2}}};
    m.attachment_lookup.assign(19, 0xffff);
    m.attachment_lookup[1] = 0;
    m.attachment_lookup[18] = 1;

    M2Skin& s = c.skin;
    s.vertices = {0, 1, 2, 3};
    s.indices = {0, 1, 2, 0, 2, 3, 1, 2, 3};
    s.sections = {M2Skin::Section{0, 0, 4, 0, 3}, M2Skin::Section{101, 0, 4, 3, 3}, M2Skin::Section{102, 0, 4, 6, 3}};
    M2Skin::Batch body, skin101, skin102;
    body.section = 0;
    body.texture_combo = 0;
    skin101.section = 1;
    skin101.texture_combo = 1;
    skin102.section = 2;
    skin102.texture_combo = 1;
    s.batches = {body, skin101, skin102};
    return c;
}

// A converted model's vertex at `seconds` into `clip`, posed as the renderer poses it.
glm::vec3 posed(const CharacterModel& m, const AnimationClip& clip, float seconds, std::size_t v) {
    std::vector<glm::mat4> bones;
    m.sample(clip, seconds, false, bones);
    m.skin(bones);
    const SkinnedVertex& sv = m.vertices[v];
    glm::vec3 p(0.0f);
    for (int i = 0; i < 4; ++i)
        if (sv.weights[i] > 0.0f) p += sv.weights[i] * glm::vec3(bones[sv.bones[static_cast<std::size_t>(i)]] *
                                                                 glm::vec4(sv.position, 1.0f));
    return p;
}

bool near(glm::vec3 a, glm::vec3 b) { return glm::length(a - b) < 1e-3f; }

} // namespace

TEST_CASE("M2 creatures: a model converted poses as the M2 does, with its skin, geosets, points and clips") {
    TestCreature c = test_creature();
    CreatureConversion how;
    how.code = "M2C7";
    how.scale = 2.0f;
    how.geosets = 0x2; // group 100: variant 102 alone
    how.skins = {"Creature\\Test\\TestSkin.blp", "", ""};
    std::vector<std::string> notes;
    const CharacterModel m = m2_creature_model(c.model, c.skin, test_animations(), how, &notes);

    CHECK(m.code == "M2C7");
    CHECK(m.eqg);
    // The body and variant 102; the skin in replaceable texture 11.
    REQUIRE(m.parts.size() == 2);
    std::set<std::string> textures;
    for (const MeshPart& p : m.parts) textures.insert(m.materials[p.material].frames.at(0));
    CHECK(textures == std::set<std::string>{"Creature\\Test\\Body.blp", "Creature\\Test\\TestSkin.blp"});
    CHECK(m.parts[1].first_index == 3); // 101's triangle left out, 102's kept
    for (const auto& r : m.inverse_bind) CHECK(r == glm::mat4(1.0f));

    // Clips by EQ's tags, the classic codes as aliases; Run falls back to Walk, Attack1H to Stand through the table.
    CHECK(m.clips.contains("STND_BA_1"));
    CHECK(m.clips.contains("WALK_BA_1"));
    CHECK(m.clips.contains("NRUN_BA_1"));
    CHECK(m.clips.contains("SLPR_BA_1"));
    CHECK(m.clip_aliases.at("P01") == "STND_BA_1");
    CHECK(m.clip_aliases.at("L01") == "WALK_BA_1");
    CHECK(m.clip_aliases.at("L02") == "NRUN_BA_1");
    CHECK(m.clip("C05") != nullptr);
    // A tag whose animation the table does not name is left to EQ's fallbacks (no Walkbackwards row here).
    CHECK_FALSE(m.clips.contains("BWLK_BA_1"));
    const AnimationClip* walk = m.clip("L01");
    REQUIRE(walk);
    CHECK(walk->duration_ms == 660u);

    // Every frame poses each vertex where the M2 poses it, twice the size.
    for (std::uint32_t ms : {0u, 33u, 330u, 627u, 660u}) {
        const auto bones = m2_pose(c.model, 1, ms);
        for (std::size_t v = 0; v < 3; ++v) {
            const glm::vec3 want = 2.0f * m2_skin_position(c.model.vertices[v], bones);
            CHECK(near(posed(m, *walk, static_cast<float>(ms) / 1000.0f, v), want));
        }
    }
    const AnimationClip* stand = m.clip("P01");
    REQUIRE(stand);
    const auto stand_bones = m2_pose(c.model, 0, 990);
    CHECK(near(posed(m, *stand, 0.99f, 2), 2.0f * m2_skin_position(c.model.vertices[2], stand_bones)));
    // A vertex no bone moves stays put.
    CHECK(near(posed(m, *walk, 0.5f, 3), glm::vec3(0, 2, 0)));

    // The right hand at its attachment, moving with its bone; the nameplate bone; the base spell point at the feet.
    // Found by name, as EQG dressing finds the hands (character_dress.cpp).
    const auto at = std::find(m.bone_names.begin(), m.bone_names.end(), "ARMR_WEAP");
    REQUIRE(at != m.bone_names.end());
    const auto hand = at - m.bone_names.begin();
    std::vector<glm::mat4> world;
    m.sample(*walk, 0.66f, false, world);
    const glm::vec3 want_hand = 2.0f * glm::vec3(m2_pose(c.model, 1, 660)[1] * glm::vec4(1, 0, 1, 1));
    CHECK(near(glm::vec3(world[static_cast<std::size_t>(hand)][3]), want_hand));
    REQUIRE(m.name_bone >= 0);
    CHECK(m.bone_names[static_cast<std::size_t>(m.name_bone)] == "HEAD_NAME");
    REQUIRE_FALSE(m.points.empty());
    CHECK(m.points.front().name == "SPELLPOINT_DEFAULT");
    CHECK(m.bounds_max.x == doctest::Approx(4.0f));
}

TEST_CASE("M2 creatures: each clip names its M2 sequence; a model's emitters and ribbons are a glow of it") {
    TestCreature c = test_creature();
    CreatureConversion how;
    how.code = "M2C10";
    how.scale = 2.0f;
    how.animations["NRUN"] = AnimationChoice{"Walk", 0};
    // Without emitters or ribbons, or without the file: no glow.
    CharacterModel m = m2_creature_model(c.model, c.skin, test_animations(), how);
    CHECK(m.glows.empty());
    REQUIRE(m.clip("P01"));
    CHECK(m.clip("P01")->source_sequence == 0);
    REQUIRE(m.clip("L01"));
    CHECK(m.clip("L01")->source_sequence == 1);
    CHECK_FALSE(m.clip("L01")->source_backwards);
    // A walk keeps its move speed at the conversion's scale; a stand has none.
    CHECK(m.clip("L01")->move_speed == 0.0f);
    c.model.sequences[1].move_speed = 2.5f;
    m = m2_creature_model(c.model, c.skin, test_animations(), how);
    CHECK(m.clip("L01")->move_speed == doctest::Approx(5.0f));
    CHECK(m.clip("P01")->move_speed == 0.0f);
    CHECK(m2_locomotion_animation(4));
    CHECK(m2_locomotion_animation(5));
    CHECK_FALSE(m2_locomotion_animation(0));
    CHECK_FALSE(m2_locomotion_animation(1));
    c.model.particle_emitters.emplace_back();
    CHECK(m2_creature_model(c.model, c.skin, test_animations(), how).glows.empty());

    how.file = "Creature\\Test\\Test.m2";
    m = m2_creature_model(c.model, c.skin, test_animations(), how);
    REQUIRE(m.glows.size() == 1);
    CHECK(m.glows[0].spawn_bones);
    CHECK(m.glows[0].model == "Creature\\Test\\Test.m2");
    CHECK(m.glows[0].scale == 2.0f);
    // Every mesh made of it carries it.
    CHECK(m.default_mesh().glows.size() == 1);

    // A clip's M2 time: wrapped when it loops, held at its end when not, counted back when played backwards.
    AnimationClip clip;
    clip.duration_ms = 1000;
    CHECK(clip_source_time_ms(clip, 1.25f, true) == 250u);
    CHECK(clip_source_time_ms(clip, 1.25f, false) == 1000u);
    clip.source_backwards = true;
    CHECK(clip_source_time_ms(clip, 0.25f, true) == 750u);
}

TEST_CASE("M2 creatures: bones on a global sequence keep the scene's clock; billboards face the camera") {
    TestCreature c = test_creature();
    M2Model& mm = c.model;
    // The root turns on a global sequence of 400 ms, whatever the clip; the child is a billboard about z.
    mm.global_loops = {400};
    mm.bones[0].rotation = {};
    keyed(mm.bones[0].rotation, 1, 0, {0, 200, 400}, {about_z(0), about_z(90), about_z(180)});
    mm.bones[0].rotation.global_sequence = 0;
    mm.bones[1].flags = 0x40;
    CreatureConversion how;
    how.code = "M2C11";
    how.scale = 2.0f;
    const CharacterModel m = m2_creature_model(mm, c.skin, test_animations(), how);
    REQUIRE(m.live_bones.size() == 2);
    CHECK(m.live_bones[0].bone == 0);
    CHECK(m.live_bones[0].billboard == 0);
    CHECK(m.live_bones[0].rotation.loop_ms == 400);
    CHECK_FALSE(m.live_bones[0].rotation.values.empty());
    CHECK(m.live_bones[0].translation.values.empty());
    CHECK(m.live_bones[1].bone == 1);
    CHECK(m.live_bones[1].billboard == 0x40);
    CHECK(m.live_bones[1].rotation.values.empty());

    // Posed as the M2 is (m2_pose), at the conversion's scale: any clip time, from a camera or none, at clock times
    // on the loop's 33 ms samples (between them the loop is mixed from its samples, not its keys) and past the loop.
    const glm::mat3 view =
        m2_camera_frame(glm::lookAt(glm::vec3(5, -3, 2), glm::vec3(0), glm::vec3(0, 0, 1)), glm::mat4(1.0f));
    const AnimationClip& stand = *m.clip("P01");
    for (const glm::mat3* facing : {&view, static_cast<const glm::mat3*>(nullptr)})
        for (const std::uint32_t global : {0u, 99u, 264u, 1299u})
            for (const float t : {0.0f, 0.5f}) {
                CAPTURE(global);
                CAPTURE(t);
                std::vector<BonePose> local;
                m.sample_local(stand, t, true, local);
                std::vector<glm::mat4> world;
                m2_creature_compose(m, local, global, facing, world);
                const auto expect = m2_pose(mm, 0, static_cast<std::uint32_t>(t * 1000.0f), global, facing);
                for (std::size_t i = 0; i < 2; ++i)
                    for (const glm::vec3 p : {mm.bones[i].pivot, glm::vec3(1, 2, 3)})
                        CHECK(glm::length(glm::vec3(world[i] * glm::vec4(p * 2.0f, 1.0f)) -
                                          2.0f * glm::vec3(expect[i] * glm::vec4(p, 1.0f))) < 0.01f);
            }

    // A model without live bones composes as CharacterModel::compose.
    const CharacterModel plain = m2_creature_model(test_creature().model, c.skin, test_animations(), how);
    CHECK(plain.live_bones.empty());
    std::vector<BonePose> local;
    plain.sample_local(*plain.clip("L01"), 0.3f, true, local);
    std::vector<glm::mat4> a, b;
    m2_creature_compose(plain, local, 123, &view, a);
    plain.compose(local, b);
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) CHECK(a[i] == b[i]);
}

TEST_CASE("M2 creatures: a newer client's row shows the geoset variants it picks, its other groups hidden") {
    // CreatureDisplayInfoGeosetData's (index, value) pairs: (index + 1) x 100 + value, sorted, each once; past the
    // eighth group too (index 19: 2004).
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> pairs{{1, 3}, {0, 3}, {19, 4}, {0, 3}};
    CHECK(geoset_ids_of(pairs) == std::vector<std::uint16_t>{103, 203, 2004});
    CHECK(geoset_ids_of({}).empty());

    TestCreature c = test_creature(); // the body (geoset 0), variants 101 and 102
    CreatureConversion how;
    how.code = "M2C8";
    how.skins = {"Creature\\Test\\TestSkin.blp", "", ""};
    auto drawn = [&](std::vector<std::uint16_t> ids) {
        how.geoset_ids = std::move(ids);
        const CharacterModel m = m2_creature_model(c.model, c.skin, test_animations(), how);
        std::size_t triangles = 0;
        for (const MeshPart& p : m.parts) triangles += p.index_count / 3;
        return triangles;
    };
    // Variant 101 alone, with the body; 102 alone; a group the model has none of named: its grouped parts hidden.
    CHECK(drawn({101}) == 2);
    CHECK(drawn({102}) == 2);
    CHECK(drawn({101, 102}) == 3);
    CHECK(drawn({201}) == 1);
    // None picked: the 3.3.5 rule (geosets 0: every variant).
    CHECK(drawn({}) == 3);
}

TEST_CASE("M2 creatures: EQ's items sit at the hand points in the race's grips") {
    TestCreature c = test_creature();
    CreatureConversion how;
    how.code = "M2C13";
    how.scale = 2.0f;
    auto hand = [](const CharacterModel& m, std::string_view name) -> BonePose {
        const auto it = std::find(m.bone_names.begin(), m.bone_names.end(), name);
        REQUIRE(it != m.bone_names.end());
        std::vector<BonePose> local;
        m.sample_local(*m.clip(""), 0.0f, false, local);
        return local[static_cast<std::size_t>(it - m.bone_names.begin())];
    };
    // Without a grip: the attachment's place (scaled), in its bone's own axes.
    const CharacterModel plain = m2_creature_model(c.model, c.skin, test_animations(), how);
    BonePose p = hand(plain, "ARMR_WEAP");
    CHECK(glm::length(p.translation - glm::vec3(2, 0, 2)) < 1e-4f);
    CHECK(std::abs(std::abs(glm::dot(p.rotation, glm::quat(1, 0, 0, 0))) - 1.0f) < 1e-4f);
    // A quarter turn about the point's left axis (tilt), moved forward first.
    how.grips[kGripRight] = CreatureGrip{0.0f, 90.0f, 0.0f, glm::vec3(0.5f, 0.0f, 0.0f)};
    const CharacterModel gripped = m2_creature_model(c.model, c.skin, test_animations(), how);
    p = hand(gripped, "ARMR_WEAP");
    CHECK(glm::length(p.translation - glm::vec3(2.5f, 0, 2)) < 1e-4f);
    // Its forward axis (x) now points down (-z), as glm::rotate's 90 degrees about y turns it.
    CHECK(glm::length(p.rotation * glm::vec3(1, 0, 0) - glm::vec3(0, 0, -1)) < 1e-4f);
    // Turned, then tilted, then rolled, as an item override's placement turns it (glm::rotate's, z then x here).
    how.grips[kGripRight] = CreatureGrip{90.0f, 0.0f, 90.0f, glm::vec3(0.0f)};
    p = hand(m2_creature_model(c.model, c.skin, test_animations(), how), "ARMR_WEAP");
    const glm::mat3 expect = glm::mat3(glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0, 0, 1)) *
                                       glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0)));
    const glm::mat3 got = glm::mat3_cast(p.rotation);
    for (int col = 0; col < 3; ++col) CHECK(glm::length(got[col] - expect[col]) < 1e-4f);

    // Its hand points, as a model made without grips keeps them; another grip tried on it (/debug_m2_creature_grip):
    // every clip's pose of the point, its grips and its code's grip part, the rest as it was.
    CHECK(plain.grip_bones[kGripRight] >= 0);
    CHECK(plain.grip_bones[kGripLeft] < 0); // the test creature has no attachment 2
    CHECK(glm::length(plain.grip_places[kGripRight] - glm::vec3(2, 0, 2)) < 1e-4f);
    HandGrips grips{};
    grips[kGripRight] = HandGrip{0.0f, 90.0f, 0.0f, glm::vec3(0.5f, 0.0f, 0.0f)};
    const CharacterModel regripped = with_grips(plain, grips);
    CHECK(regripped.grips == grips);
    CHECK(regripped.code == "M2C13" + hand_grips_code(grips));
    for (const char* clip : {"", "P01", "L01"}) {
        CAPTURE(clip);
        std::vector<BonePose> local;
        regripped.sample_local(*regripped.clip(clip), 0.2f, true, local);
        const BonePose q = local[static_cast<std::size_t>(regripped.grip_bones[kGripRight])];
        CHECK(glm::length(q.translation - glm::vec3(2.5f, 0, 2)) < 1e-4f);
        CHECK(glm::length(q.rotation * glm::vec3(1, 0, 0) - glm::vec3(0, 0, -1)) < 1e-4f);
    }
    CHECK(regripped.vertices.size() == plain.vertices.size());
    // Back to none: the code without its grip part, as made.
    CHECK(with_grips(regripped, HandGrips{}).code == "M2C13");
    // A model without hand points comes back as it was.
    CharacterModel other;
    other.code = "X";
    CHECK(with_grips(other, grips).code == "X");
}

TEST_CASE("M2 creatures: a model without held-item hand points holds EQ's items at its spell hand points") {
    TestCreature c = test_creature();
    // Its right hand's spell point (22) in place of attachment 1, and a left one (21); no shield point.
    c.model.attachments = {M2Attachment{22, 1, {1, 0, 1}}, M2Attachment{21, 0, {0, 1, 0}},
                           M2Attachment{18, 0, {0, 0, 2}}};
    c.model.attachment_lookup.assign(23, 0xffff);
    c.model.attachment_lookup[22] = 0;
    c.model.attachment_lookup[21] = 1;
    c.model.attachment_lookup[18] = 2;
    CreatureConversion how;
    how.code = "M2C13";
    how.scale = 2.0f;
    std::vector<std::string> notes;
    const CharacterModel m = m2_creature_model(c.model, c.skin, test_animations(), how, &notes);
    REQUIRE(m.grip_bones[kGripRight] >= 0);
    REQUIRE(m.grip_bones[kGripLeft] >= 0);
    CHECK(m.grip_bones[kGripShield] < 0); // a shield goes to the left hand (character_dress.cpp)
    CHECK(m.bone_names[static_cast<std::size_t>(m.grip_bones[kGripRight])] == "ARMR_WEAP");
    CHECK(m.bone_names[static_cast<std::size_t>(m.grip_bones[kGripLeft])] == "ARML_WEAP");
    CHECK(m.parents[static_cast<std::size_t>(m.grip_bones[kGripRight])] == 1);
    CHECK(m.parents[static_cast<std::size_t>(m.grip_bones[kGripLeft])] == 0);
    CHECK(glm::length(m.grip_places[kGripRight] - glm::vec3(2, 0, 2)) < 1e-4f);
    CHECK(glm::length(m.grip_places[kGripLeft] - glm::vec3(0, 2, 0)) < 1e-4f);
    CHECK(std::any_of(notes.begin(), notes.end(),
                      [](const std::string& n) { return n.find("spell hand points 22 and 21") != std::string::npos; }));

    CHECK(m.held_scale == 1.0f);

    // The look's and block's scale reach the items it holds (CharacterModel::held_scale); none given or nonsense: 1.
    how.held_scale = 0.2f;
    CHECK(m2_creature_model(c.model, c.skin, test_animations(), how).held_scale == doctest::Approx(0.2f));
    how.held_scale = -1.0f;
    CHECK(m2_creature_model(c.model, c.skin, test_animations(), how).held_scale == 1.0f);
    how.held_scale = 1.0f;

    // A model with its own held-item point keeps it over the spell point.
    c.model.attachments.push_back(M2Attachment{1, 0, {3, 0, 0}});
    c.model.attachment_lookup[1] = 3;
    const CharacterModel own = m2_creature_model(c.model, c.skin, test_animations(), how);
    REQUIRE(own.grip_bones[kGripRight] >= 0);
    CHECK(glm::length(own.grip_places[kGripRight] - glm::vec3(6, 0, 0)) < 1e-4f);
}

TEST_CASE("M2 creatures: a model's code differs by its scale, as its dressed meshes are cached by it") {
    CHECK(creature_code(16880, 1.0f) == "M2C16880");
    CHECK(creature_code(16880, 0.5f) == "M2C16880S0.5");
    CHECK(creature_code(16880, 2.0f) == "M2C16880S2");
    CHECK(creature_code(16880, 2.0f) != creature_code(16881, 2.0f));
    // Grips other than none: a code of their own, the same for the same grips.
    std::array<CreatureGrip, 3> grips{};
    CHECK(creature_code(16880, 1.0f, grips) == "M2C16880");
    grips[kGripRight].tilt = 90.0f;
    const std::string gripped = creature_code(16880, 1.0f, grips);
    CHECK(gripped.starts_with("M2C16880G"));
    CHECK(creature_code(16880, 1.0f, grips) == gripped);
    grips[kGripRight].tilt = -90.0f;
    CHECK(creature_code(16880, 1.0f, grips) != gripped);
    // Skins given: a code of their own, the same for the same files, another for the same file in another slot.
    const std::array<std::string, 3> skins{"fileid\\4036661.blp", "", ""};
    const std::string skinned = creature_code(16880, 1.0f, {}, skins);
    CHECK(skinned.starts_with("M2C16880K"));
    CHECK(creature_code(16880, 1.0f, {}, skins) == skinned);
    CHECK(creature_code(16880, 1.0f, {}, {"", "fileid\\4036661.blp", ""}) != skinned);
    CHECK(creature_code(16880, 1.0f, {}, {}) == "M2C16880");
    // A held_scale other than 1: a code of its own, as its dressed meshes differ.
    CHECK(creature_code(16880, 1.0f, {}, {}, 1.0f) == "M2C16880");
    CHECK(creature_code(16880, 0.5f, {}, {}, 3.0f) == "M2C16880S0.5H3");
    // The pack's made models are kept by this code too, so a held= tried after the row was drawn makes it anew.
    CHECK(creature_code(28506, 1.0f, {}, {}, 4.0f) != creature_code(28506, 1.0f));
}

TEST_CASE("M2 creatures: a pack's animation choice, and a model with nothing drawn refused") {
    TestCreature c = test_creature();
    CreatureConversion how;
    how.code = "M2C8";
    how.animations["STND"] = AnimationChoice{"Walk", 0};
    how.animations["SLPR"] = AnimationChoice{"NoSuchAnimation", 0};
    std::vector<std::string> notes;
    const CharacterModel m = m2_creature_model(c.model, c.skin, test_animations(), how, &notes);
    REQUIRE(m.clip("P01"));
    CHECK(m.clip("P01")->duration_ms == 660u);
    CHECK(std::any_of(notes.begin(), notes.end(),
                      [](const std::string& n) { return n.find("NoSuchAnimation") != n.npos; }));
    CHECK_FALSE(m.clips.contains("SLPR_BA_1"));

    // Every batch hidden by its geosets: nothing to draw.
    c.skin.batches.resize(2);
    c.skin.batches[0].section = 1;
    how.geosets = 0x2;
    CHECK_THROWS(m2_creature_model(c.model, c.skin, test_animations(), how));
}

TEST_CASE("M2 creatures: a missing animation follows AnimationData's fallbacks, backwards, and the last resort") {
    const AnimationTable t = test_animations();
    M2Model m;
    m.sequences = {sequence(4, 100), sequence(0, 100), sequence(0, 100, 1), sequence(96, 100)};
    // Its own, by variation.
    auto c = m2_choose_sequence(m, 0, 1, t);
    REQUIRE(c);
    CHECK(c->index == 2);
    CHECK_FALSE(c->fell_back);
    // Run -> Walk.
    c = m2_choose_sequence(m, 5, 0, t);
    REQUIRE(c);
    CHECK(c->id == 4);
    CHECK(c->mode == 0);
    CHECK(c->fell_back);
    CHECK_FALSE(c->last_resort);
    // SitGroundUp (0x10) -> SitGroundDown, backwards; SitGround (0x20, going forward) -> SitGroundDown, mode 3.
    c = m2_choose_sequence(m, 98, 0, t);
    REQUIRE(c);
    CHECK(c->id == 96);
    CHECK(c->mode == 1);
    c = m2_choose_sequence(m, 97, 0, t);
    REQUIRE(c);
    CHECK(c->id == 96);
    CHECK(c->mode == 3);
    // A row naming itself, or none: the last resort, Stand.
    c = m2_choose_sequence(m, 200, 0, t);
    REQUIRE(c);
    CHECK(c->id == 0);
    CHECK(c->index == 1);
    CHECK(c->last_resort);
    CHECK(m2_choose_sequence(m, 9999, 0, t)->last_resort);
    // Without a stand, Closed; without that, the first.
    m.sequences = {sequence(4, 100), sequence(147, 100)};
    CHECK(m2_choose_sequence(m, 9999, 0, t)->id == 147);
    m.sequences = {sequence(4, 100)};
    CHECK(m2_choose_sequence(m, 9999, 0, t)->id == 4);
    CHECK_FALSE(m2_choose_sequence(M2Model{}, 0, 0, t));
    // The loop Close <-> Open ends: Close's fallback is Open, Open's Close.
    CHECK(m2_choose_sequence(m, 146, 0, t)->last_resort);
}

TEST_CASE("M2 creatures: a part's alpha follows the clip played; a part no clip shows is left out") {
    // As the DreadLord's bats and the fire elemental's spare bracers: hidden at the stand, shown at its death.
    TestCreature c = test_creature();
    CreatureConversion how;
    how.code = "M2C9";
    how.geosets = 0x2; // the body and variant 102
    how.skins = {"Creature\\Test\\TestSkin.blp", "", ""}; // 102's texture
    // 102: its transparency weight 0 all through the stand, fading in over the walk.
    c.model.texture_weights.resize(2);
    keyed(c.model.texture_weights[0], 2, 0, {0, 1000}, {0.0f, 0.00005f});
    keyed(c.model.texture_weights[0], 2, 1, {0, 660}, {0.0f, 1.0f});
    c.model.transparency_lookup = {0, 1};
    c.skin.batches[2].texture_count = 1;
    c.skin.batches[2].transparency_combo = 0;
    // Unseen in the stand (0.00005 at its end is under the cut), seen in the walk; the body, with no track, in both.
    CHECK_FALSE(m2_batch_seen(c.model, c.skin.batches[2], 0));
    CHECK(m2_batch_seen(c.model, c.skin.batches[2], 1));
    CHECK(m2_batch_seen(c.model, c.skin.batches[0], 0));
    std::vector<std::string> notes;
    CharacterModel m = m2_creature_model(c.model, c.skin, test_animations(), how, &notes);
    REQUIRE(m.parts.size() == 2);
    CHECK(notes.end() == std::find_if(notes.begin(), notes.end(), [](const std::string& n) {
              return n.find("seen in none") != n.npos;
          }));
    // Its material animation plays the stand (every spawn's shared alpha: 0); the walk names it, played on its own
    // sequence at the clip's time.
    const auto& animation = m.materials[m.parts[1].material].animation;
    REQUIRE(animation);
    glm::vec4 color(0.0f);
    glm::mat3 uv(1.0f);
    animation->sample(500, color, uv);
    CHECK(color.a < 0.0001f);
    REQUIRE(m.clip("P01"));
    CHECK(m.clip("P01")->part_looks.empty()); // the stand's own: the shared records
    const AnimationClip* walk = m.clip("L01");
    REQUIRE(walk);
    REQUIRE(walk->part_looks.size() == 1); // the body's look is the stand's: not named
    CHECK(walk->part_looks[0].animation == animation.get());
    REQUIRE(walk->source_sequence == 1);
    auto walk_alpha = [&](float seconds, bool loop) {
        glm::vec4 sampled(0.0f);
        glm::mat3 u(1.0f);
        REQUIRE(animation->sample_in(1, clip_source_time_ms(*walk, seconds, loop), 0, nullptr, sampled, u));
        return sampled.a;
    };
    CHECK(walk_alpha(0.0f, true) == doctest::Approx(0.0f));
    CHECK(walk_alpha(0.33f, true) == doctest::Approx(0.5f).epsilon(0.01));
    CHECK(walk_alpha(0.66f + 0.33f, true) == doctest::Approx(0.5f).epsilon(0.01)); // looped
    CHECK(walk_alpha(5.0f, false) == doctest::Approx(1.0f));                         // a one-shot held at its end
    // A clip that plays the walk for another tag shares it.
    REQUIRE(m.clip("L02"));
    CHECK(m.clip("L02")->part_looks.size() == 1);

    // Unseen in every clip kept: left out.
    keyed(c.model.texture_weights[0], 2, 1, {0, 660}, {0.0f, 0.0f});
    notes.clear();
    m = m2_creature_model(c.model, c.skin, test_animations(), how, &notes);
    CHECK(m.parts.size() == 1);
    CHECK(std::any_of(notes.begin(), notes.end(),
                      [](const std::string& n) { return n.find("seen in none of its animations") != n.npos; }));

    // A colour's alpha counts the same: the body unseen in both, left out too, which leaves nothing to draw.
    c.model.colors.resize(1);
    keyed(c.model.colors[0].alpha, 2, 0, {0}, {0.0f});
    keyed(c.model.colors[0].alpha, 2, 1, {0}, {0.0f});
    c.skin.batches[0].color = 0;
    CHECK_THROWS(m2_creature_model(c.model, c.skin, test_animations(), how));
}

TEST_CASE("M2 creatures: a part's colour and texture motion follow the clip played too") {
    TestCreature c = test_creature();
    CreatureConversion how;
    how.code = "M2C12";
    // The body: white and still through the stand; red, and its texture sliding along u, through the walk.
    c.model.colors.resize(1);
    keyed(c.model.colors[0].color, 2, 0, {0}, {glm::vec3(1.0f)});
    keyed(c.model.colors[0].color, 2, 1, {0}, {glm::vec3(1.0f, 0.0f, 0.0f)});
    c.skin.batches[0].color = 0;
    c.model.texture_transforms.resize(1);
    keyed(c.model.texture_transforms[0].translation, 2, 1, {0, 660}, {glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f)});
    c.model.transform_lookup = {0};
    c.skin.batches[0].transform_combo = 0;
    const CharacterModel m = m2_creature_model(c.model, c.skin, test_animations(), how);
    const auto& animation = m.materials[m.parts[0].material].animation;
    REQUIRE(animation);
    CHECK(m.clip("P01")->part_looks.empty());
    const AnimationClip* walk = m.clip("L01");
    REQUIRE(walk);
    REQUIRE(walk->part_looks.size() == 1);
    CHECK(walk->part_looks[0].animation == animation.get());
    glm::vec4 color(0.0f);
    glm::mat3 uv(1.0f);
    REQUIRE(animation->sample_in(1, clip_source_time_ms(*walk, 0.33f, true), 0, nullptr, color, uv));
    CHECK(color.r == doctest::Approx(1.0f));
    CHECK(color.g == doctest::Approx(0.0f));
    CHECK(glm::vec2(uv * glm::vec3(0.0f, 0.0f, 1.0f)).x == doctest::Approx(0.5f).epsilon(0.01));
    // The stand's own, on the shared records: white, not moved.
    animation->sample(330, color, uv);
    CHECK(color.g == doctest::Approx(1.0f));
    CHECK(glm::vec2(uv * glm::vec3(0.0f, 0.0f, 1.0f)).x == doctest::Approx(0.0f));
    // Blending into the walk from the stand, which still weighs a quarter: each track mixed (M2AnimateTrack).
    const SequenceBlend from{0, 0, 0.25f};
    REQUIRE(animation->sample_in(1, 330, 0, &from, color, uv));
    CHECK(color.r == doctest::Approx(1.0f));
    CHECK(color.g == doctest::Approx(0.25f));
    CHECK(glm::vec2(uv * glm::vec3(0.0f, 0.0f, 1.0f)).x == doctest::Approx(0.375f).epsilon(0.01));
    CHECK(m2_blend_weight(0.0f) == 0.0f);
    CHECK(m2_blend_weight(0.5f) == doctest::Approx(0.5f));
    CHECK(m2_blend_weight(0.25f) == doctest::Approx(0.15625f));
    CHECK(m2_blend_weight(2.0f) == 1.0f);

    // A track on a global sequence runs on the scene's clock whatever the clip: no clip names the part for it.
    TestCreature g = test_creature();
    g.model.global_loops = {1000};
    g.model.texture_transforms.resize(1);
    keyed(g.model.texture_transforms[0].translation, 1, 0, {0, 1000},
          {glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f)});
    g.model.texture_transforms[0].translation.global_sequence = 0;
    g.model.transform_lookup = {0};
    g.skin.batches[0].transform_combo = 0;
    const CharacterModel gm = m2_creature_model(g.model, g.skin, test_animations(), how);
    REQUIRE(gm.clip("L01"));
    CHECK(gm.clip("L01")->part_looks.empty());
    // Nor does it blend: the clock's value whatever the sequences.
    const SequenceBlend half{1, 0, 0.5f};
    CHECK(m2_sample(g.model.texture_transforms[0].translation, g.model, 0, 0, 500, glm::vec3(0.0f), &half).x ==
          doctest::Approx(0.5f));
    // The clips' blend times: the M2 sequences' own.
    CHECK(gm.clip("L01")->blend_ms == 0);
    g.model.sequences[1].blend_time = 250;
    CHECK(m2_creature_model(g.model, g.skin, test_animations(), how).clip("L01")->blend_ms == 250);
}

TEST_CASE("M2 creatures: the default animations name real tags; the creature tables give a row's look") {
    for (const CreatureAnimation& a : creature_animations()) {
        CHECK(a.tag.size() == 4);
        CHECK_FALSE(a.name.empty());
    }

    Dbc displays{16, {}}, models{28, {}}, anims{8, {}};
    std::vector<std::uint32_t> d(16, 0), dm(16, 0), mrow(28, 0), guard(16, 0);
    d[0] = 11416;
    d[1] = 300;
    d[4] = float_bits(1.5f);
    d[6] = displays.str("WolfSkinGrey");
    d[8] = displays.str("WolfEyes");
    d[14] = 0x21;
    dm[0] = 11417;
    dm[1] = 999; // no such model
    guard[0] = 176; // an NPC of a player race: its CreatureDisplayInfoExtra row (field 3) dresses it
    guard[1] = 300;
    guard[3] = 41;
    displays.rows = {d, dm, guard};
    mrow[0] = 300;
    mrow[2] = models.str("Creature\\Wolf\\Wolf.mdx");
    mrow[4] = float_bits(2.0f);
    models.rows = {mrow};
    anims.rows = {{4, anims.str("Walk"), 0, 1, 0x6, 0, 4, 0}};
    const auto tables = CreatureDbcTables::from(displays.table(), models.table(), anims.table());
    const auto look = tables.look(11416);
    REQUIRE(look);
    CHECK(look->model == "Creature\\Wolf\\Wolf.m2");
    CHECK(look->skins[0] == "Creature\\Wolf\\WolfSkinGrey.blp");
    CHECK(look->skins[1].empty());
    CHECK(look->skins[2] == "Creature\\Wolf\\WolfEyes.blp");
    CHECK(look->geosets == 0x21u);
    CHECK(look->scale == doctest::Approx(3.0f));
    CHECK(look->extended == 0);
    CHECK_FALSE(character_npc(*look));
    const auto npc = tables.look(176);
    REQUIRE(npc);
    CHECK(npc->extended == 41);
    CHECK(character_npc(*npc)); // whatever its model is called
    CHECK_FALSE(tables.look(11417));
    CHECK_FALSE(tables.look(1));
    CHECK(tables.looks().size() == 2);
    // Its model's other rows go with it, any case; a creature's stay.
    CreatureLook bare = *look, wolf = *look;
    bare.display = 302;
    bare.model = "fileid\\1000764.m2";
    CreatureLook dressed = bare;
    dressed.display = 176;
    dressed.model = "FILEID\\1000764.M2";
    dressed.extended = 41;
    const auto kept = without_character_npcs({wolf, bare, dressed});
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].display == 11416);
    // A named model's other rows stay: its folder tells what it is (one of Creature\LilliansSoul's rows is dressed).
    CreatureLook soul = *look, soul_npc = *look;
    soul.display = 50000;
    soul.model = soul_npc.model = "Creature\\LilliansSoul\\LilliansSoul.m2";
    soul_npc.display = 50001;
    soul_npc.extended = 7;
    const auto souls = without_character_npcs({soul, soul_npc});
    REQUIRE(souls.size() == 1);
    CHECK(souls[0].display == 50000);
    CHECK(tables.animations().id_of("walk") == 4u);
    REQUIRE(tables.animations().row(4));
    CHECK(tables.animations().row(4)->flags == 0x6u);
}

TEST_CASE("M2 creatures: eq_race_model_overrides.txt: [race n] blocks, their keys, and what is refused") {
    std::vector<std::string> problems;
    const auto blocks = parse_eq_race_model_overrides(R"(
[race 42]
creaturedisplay = 11416
texture1 = 11417
texture0 = 11418
scale = 1.5
skin2 = Creature\Wolf\WolfSkinGrey.blp
skin1 =   fileid\4036661.blp
STDA = ReadyUnarmed
C05 = Attack1H 2
P01 = Stand
grip_left = 0 0 180
grip = 0 90 0 0.5 0 -1
held_scale = 2.5
[race 12000]
like = 42
name = Dire Panther
name_plural = Dire Panthers
creaturedisplay = 1234
[race 54]
scale = 2
[race 55]
texture255 = 1
creaturedisplay = 0
colour = red
XXZZ = Walk
[race 70000]
creaturedisplay = 1
[model 5]
creaturedisplay = 1
[race 56]
like = 100000
C05 = Attack1H x
grip = 90 0
held_scale = 0
skin3 =
skin4 = x.blp
)",
                                                      &problems);
    REQUIRE(blocks.size() == 2);
    const EqRaceModelOverride& wolf = blocks[0];
    CHECK(wolf.race == 42u);
    CHECK(wolf.creaturedisplay == 11416);
    CHECK(wolf.textures == std::map<std::uint8_t, std::int32_t>{{0, 11418}, {1, 11417}});
    CHECK(wolf.scale == doctest::Approx(1.5f));
    CHECK(wolf.held_scale == doctest::Approx(2.5f));
    CHECK(wolf.skins ==
          std::array<std::string, 3>{"fileid\\4036661.blp", "Creature\\Wolf\\WolfSkinGrey.blp", ""});
    CHECK(wolf.animations.at("STDA").name == "ReadyUnarmed");
    CHECK(wolf.animations.at("SLPR").name == "Attack1H");
    CHECK(wolf.animations.at("SLPR").variation == 2);
    CHECK(wolf.animations.at("STND").name == "Stand");
    // grip for the hands, the left one's own key over it, though given first.
    CHECK(wolf.grips[kGripRight] == CreatureGrip{0.0f, 90.0f, 0.0f, glm::vec3(0.5f, 0.0f, -1.0f)});
    CHECK(wolf.grips[kGripShield] == wolf.grips[kGripRight]);
    CHECK(wolf.grips[kGripLeft] == CreatureGrip{0.0f, 0.0f, 180.0f, glm::vec3(0.0f)});
    const EqRaceModelOverride& panther = blocks[1];
    CHECK(panther.grips == std::array<CreatureGrip, 3>{}); // none given
    CHECK(panther.like == 42u);
    CHECK(panther.held_scale == 1.0f); // none given
    CHECK(panther.name == "Dire Panther");
    CHECK(panther.name_plural == "Dire Panthers");
    auto said = [&](std::string_view what) {
        return std::any_of(problems.begin(), problems.end(),
                           [&](const std::string& p) { return p.find(what) != std::string::npos; });
    };
    CHECK(said("[race 54] gives no creaturedisplay"));
    CHECK(said("texture0 to texture254"));
    CHECK(said("colour is not a key"));
    CHECK(said("xxzz is not a key"));
    CHECK(said("a race is 1 to 65535"));
    CHECK(said("[model 5] is not a block of this file"));
    CHECK(said("like: an EQ race"));
    CHECK(said("its variation"));
    CHECK(said("grip: a turn, a tilt and a roll"));
    CHECK(said("skin3: a texture file"));
    CHECK(said("skin4 is not a key"));
    CHECK(said("held_scale: a number above 0"));
    // The template's own blocks are commented out: it reads as no blocks, without a problem.
    problems.clear();
    CHECK(parse_eq_race_model_overrides(eq_race_model_overrides_template(), &problems).empty());
    CHECK(problems.empty());
}

namespace {

std::map<std::uint32_t, std::uint32_t> g_like;

ActorModelSource test_race_source() {
    ActorModelSource s;
    s.has = [](std::uint32_t race) { return race == 12000; };
    s.find = [](std::uint32_t, std::uint8_t, std::uint8_t, std::string_view) -> std::shared_ptr<const CharacterModel> {
        return nullptr;
    };
    s.like = [](std::uint32_t race) -> std::uint32_t {
        const auto it = g_like.find(race);
        return it == g_like.end() ? 0 : it->second;
    };
    s.race_name = [](std::uint32_t race, bool plural) -> std::string {
        if (race != 12000) return {};
        return plural ? "Dire Panthers" : "Dire Panther";
    };
    return s;
}

} // namespace

TEST_CASE("New races: a race with no row takes the rules of the race it is like; a race RoF2 has keeps its own") {
    const std::size_t before = actor_model_source_count();
    REQUIRE(register_actor_model_source(test_race_source()));
    g_like = {{12000, 42}, {12001, 216}, {12002, 1}, {42, 1}, {12003, 60000}};

    CHECK(game::rules_race(12000) == 42u);
    const auto* row = game::find_race_model(12000, 0);
    REQUIRE(row);
    CHECK(row->race == 42);
    CHECK(game::rules_race(42) == 42u); // RoF2's wolf keeps its own, whatever the pack says
    CHECK(game::find_race_model(42, 0)->race == 42);
    CHECK(game::is_mount_race(12001)); // like a horse
    CHECK(game::is_pc_model_race(12002)); // like a human
    CHECK(game::rules_race(12003) == 12003u); // like a race with no row: its own
    CHECK_FALSE(game::find_race_model(12003, 0));
    CHECK(game::rules_race(12999) == 12999u); // no like
    CHECK(game::race_name(12000) == "Dire Panther");
    CHECK(extra_race_name(12000, true) == "Dire Panthers");
    CHECK(game::race_name(12999) == "Race 12999");
    CHECK(has_extra_actor_model(12000));
    CHECK_FALSE(has_extra_actor_model(42));

    g_like.clear();
    truncate_actor_model_sources_for_tests(before);
    CHECK(game::rules_race(12000) == 12000u);
}

TEST_CASE("M2 creatures: every CreatureDisplayInfo row of a real archive folder converts or says why") {
    const char* env = std::getenv("HAILSTONE_MPQ_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_MPQ_DIR is not set: skipped");
        return;
    }
    const auto set = MpqArchiveSet::open(env);
    REQUIRE(set);
    std::vector<std::string> problems;
    const auto tables = CreatureDbcTables::read(*set, &problems);
    CHECK(problems.empty());
    CHECK(tables.animations().id_of("Stand") == 0u);
    CHECK(tables.animations().id_of("Walk") == 4u);
    for (const CreatureAnimation& a : creature_animations()) {
        INFO(a.tag, " ", a.name);
        CHECK(tables.animations().id_of(a.name));
    }
    // Each model once (the first row naming it), sampled as HAILSTONE_M2_SAMPLE says.
    std::map<std::string, CreatureLook> models;
    for (CreatureLook& l : tables.looks()) models.try_emplace(l.model, std::move(l));
    std::size_t sample = models.size();
    if (const char* s = std::getenv("HAILSTONE_M2_SAMPLE"); s && *s)
        sample = std::max<std::size_t>(1, std::strtoul(s, nullptr, 10));
    const std::size_t step = std::max<std::size_t>(1, models.size() / sample);
    std::size_t made = 0, missing = 0, refused = 0, walking = 0, i = 0;
    std::map<std::string, std::size_t> why;
    for (const auto& [name, look] : models) {
        if (i++ % step) continue;
        const auto m2 = set->read(name);
        std::optional<std::vector<std::byte>> skin;
        if (m2)
            for (const std::string& skin_name : m2_skin_names(name, *m2))
                if ((skin = set->read(skin_name))) break;
        if (!m2 || !skin) {
            ++missing;
            continue;
        }
        auto model = read_m2(*m2);
        auto s = read_m2_skin(*skin);
        if (!model || !s) {
            ++refused;
            continue;
        }
        CreatureConversion how;
        how.code = "M2C" + std::to_string(look.display);
        how.scale = kM2ToEqScale * look.scale;
        how.geosets = look.geosets;
        how.skins = look.skins;
        const std::vector<M2AnimFile> anim_files = model->anim_files;
        how.read_anim = [&](const M2Sequence& q) { return set->read(m2_anim_name(name, anim_files, q)); };
        try {
            const CharacterModel c = m2_creature_model(std::move(*model), *s, tables.animations(), how);
            ++made;
            if (c.clip("L01")) ++walking;
            CHECK(c.clip("P01") != nullptr);
            for (const auto& [code, clip] : c.clips)
                for (const auto& track : clip.tracks) CHECK_FALSE(track.empty());
        } catch (const std::exception& e) {
            ++why[e.what()];
        }
    }
    MESSAGE(made << " models made (" << walking << " walk), " << missing << " missing, " << refused
                 << " not read, " << why.size() << " reasons refused");
    for (const auto& [w, n] : why) MESSAGE(n << " x " << w);
    CHECK(made > 0);
}

TEST_CASE("M2 creatures: sound kinds by name, in EQ's order") {
    std::set<std::string_view> names;
    for (std::size_t k = 0; k < kRaceSoundKinds; ++k) {
        CHECK(race_sound_kind(race_sound_kind_name(k)) == k);
        names.insert(race_sound_kind_name(k));
    }
    CHECK(names.size() == kRaceSoundKinds);
    CHECK(kRaceSoundKinds == game::kSoundKinds);
    CHECK(race_sound_kind("loop") == static_cast<std::size_t>(game::SoundKind::Loop3d));
    CHECK(race_sound_kind("Death") == static_cast<std::size_t>(game::SoundKind::Death));
    CHECK(race_sound_kind("gasp2") == static_cast<std::size_t>(game::SoundKind::Gasp2));
    CHECK(race_sound_kind("attack3") == static_cast<std::size_t>(game::SoundKind::Attack3));
    CHECK(race_sound_kind("swimattack") == static_cast<std::size_t>(game::SoundKind::SwimAttack));
    CHECK(race_sound_kind("crouchwalk") == static_cast<std::size_t>(game::SoundKind::CrouchWalk));
    CHECK_FALSE(race_sound_kind("roar"));
    CHECK(race_sound_kind_name(kRaceSoundKinds).empty());
}

TEST_CASE("M2 creatures: a race block's sounds keys") {
    std::vector<std::string> problems;
    const auto blocks = parse_eq_race_model_overrides("[race 42]\n"
                                                      "creaturedisplay = 11416\n"
                                                      "sounds = Creature\n"
                                                      "sound_death = Sound\\Wolf\\Death.wav\n"
                                                      "sound_hit1 = a.wav 50, b.wav 25\n"
                                                      "sound_idle1 = none\n"
                                                      "sound_roar = x.wav\n"
                                                      "sounds = loud\n"
                                                      "sound_hit2 =\n",
                                                      &problems);
    REQUIRE(blocks.size() == 1);
    const EqRaceModelOverride& o = blocks[0];
    CHECK(o.creature_sounds);
    const std::size_t death = *race_sound_kind("death"), hit1 = *race_sound_kind("hit1"),
                      idle1 = *race_sound_kind("idle1");
    REQUIRE(o.sounds.count(death));
    REQUIRE(o.sounds.at(death).size() == 1);
    CHECK(o.sounds.at(death)[0].file == "Sound\\Wolf\\Death.wav");
    REQUIRE(o.sounds.at(hit1).size() == 2);
    CHECK(o.sounds.at(hit1)[1].file == "b.wav");
    CHECK(o.sounds.at(hit1)[1].weight == 25);
    REQUIRE(o.sounds.count(idle1));
    CHECK(o.sounds.at(idle1).empty()); // none: silent
    CHECK(o.sounds.size() == 3);
    REQUIRE(problems.size() == 3); // sound_roar, sounds = loud, an empty sound_hit2
    CHECK(problems[0].find("sound_roar") != std::string::npos);
    CHECK(problems[1].find("sounds") != std::string::npos);
    CHECK(problems[2].find("sound_hit2") != std::string::npos);
    CHECK_FALSE(parse_eq_race_model_overrides("[race 1]\ncreaturedisplay = 5\nsounds = eq\n")[0].creature_sounds);
}

TEST_CASE("M2 creatures: a creature's sounds from CreatureSoundData and SoundEntries, and EQ's kinds of them") {
    Dbc displays{16, {}}, models{28, {}}, sound_data{38, {}}, entries{30, {}};
    std::vector<std::uint32_t> d(16, 0), m(28, 0), sd(38, 0);
    d[0] = 11416;
    d[1] = 300;
    d[2] = 7; // its CreatureSoundData row
    displays.rows = {d};
    m[0] = 300;
    m[2] = models.str("Creature\\Wolf\\Wolf.mdx");
    models.rows = {m};
    sd[0] = 7;
    sd[1] = 1;  // exertion
    sd[3] = 2;  // injury
    sd[6] = 3;  // death
    sd[15] = 4; // the second fidget
    sd[24] = 5; // loop
    sound_data.rows = {sd};
    const std::uint32_t folder = entries.str("Sound\\Creature\\Wolf");
    auto entry = [&](std::uint32_t id, std::vector<std::pair<const char*, std::uint32_t>> files) {
        std::vector<std::uint32_t> r(30, 0);
        r[0] = id;
        for (std::uint32_t i = 0; i < files.size(); ++i) {
            r[3 + i] = entries.str(files[i].first);
            r[13 + i] = files[i].second;
        }
        r[23] = folder;
        entries.rows.push_back(r);
    };
    entry(1, {{"Attack.wav", 1}});
    entry(2, {{"Hit1.wav", 3}, {"Hit2.wav", 0}});
    entry(3, {{"Death.wav", 1}});
    entry(4, {{"Howl.wav", 1}});
    entry(5, {{"Loop.wav", 1}});
    CreatureDbcTables tables = CreatureDbcTables::from(displays.table(), models.table(), std::nullopt);
    tables.set_sound_tables(sound_data.table(), entries.table());

    const auto look = tables.look(11416);
    REQUIRE(look);
    CHECK(look->sound_data == 7);
    const auto sounds = tables.sounds(7);
    REQUIRE(sounds);
    REQUIRE(sounds->injury.size() == 2);
    CHECK(sounds->injury[0].file == "Sound\\Creature\\Wolf\\Hit1.wav");
    CHECK(sounds->injury[0].weight == 3);
    CHECK(sounds->injury[1].weight == 1); // 0: as 1
    REQUIRE(sounds->fidget.size() == 1);
    CHECK(sounds->stand.empty());
    CHECK_FALSE(tables.sounds(8));
    CHECK_FALSE(tables.sounds(0));

    const auto kinds = eq_kind_sounds(*sounds);
    auto file_of = [&](const char* kind) {
        const auto& f = kinds[*race_sound_kind(kind)];
        return f.empty() ? std::string() : f.front().file;
    };
    CHECK(file_of("hit1") == "Sound\\Creature\\Wolf\\Hit1.wav");
    CHECK(file_of("hit4") == "Sound\\Creature\\Wolf\\Hit1.wav");
    CHECK(file_of("gasp1") == "Sound\\Creature\\Wolf\\Hit1.wav"); // no critical injury: the injury
    CHECK(file_of("death") == "Sound\\Creature\\Wolf\\Death.wav");
    CHECK(file_of("attack3") == "Sound\\Creature\\Wolf\\Attack.wav");
    CHECK(file_of("idle1") == "Sound\\Creature\\Wolf\\Howl.wav"); // no stand: a fidget
    CHECK(file_of("idle2") == "Sound\\Creature\\Wolf\\Howl.wav");
    CHECK(file_of("loop") == "Sound\\Creature\\Wolf\\Loop.wav");
    CHECK(file_of("walk").empty()); // steps stay EQ's
    CHECK(file_of("kick").empty());
}

TEST_CASE("M2 creatures: a race's sound table: the creature's kinds, silence for the rest, eq and none over them") {
    CreatureSounds creature;
    creature.id = 7;
    creature.death = {{"Death.wav", 1}};
    creature.injury = {{"Hit.wav", 1}};
    const auto blocks = parse_eq_race_model_overrides("[race 42]\n"
                                                      "creaturedisplay = 161\n"
                                                      "sounds = creature\n"
                                                      "sound_walk = eq\n"
                                                      "sound_hit2 = none\n"
                                                      "sound_kick = Kick.wav\n"
                                                      "sound_run = none\n"
                                                      "sound_run = eq\n"
                                                      "[race 43]\n"
                                                      "creaturedisplay = 161\n"
                                                      "sound_death = Mine.wav\n");
    REQUIRE(blocks.size() == 2);
    const auto at = [](std::string_view kind) { return *race_sound_kind(kind); };
    CHECK(blocks[0].eq_sounds == std::set<std::size_t>{at("walk"), at("run")});

    const auto table = race_sound_table(blocks[0], creature);
    REQUIRE(table[at("death")]);
    CHECK(table[at("death")]->front().file == "Death.wav");
    REQUIRE(table[at("hit1")]);
    CHECK(table[at("hit1")]->front().file == "Hit.wav");
    REQUIRE(table[at("hit2")]);
    CHECK(table[at("hit2")]->empty());          // none: silent
    REQUIRE(table[at("attack1")]);
    CHECK(table[at("attack1")]->empty());       // the creature has none: silent
    REQUIRE(table[at("swim")]);
    CHECK(table[at("swim")]->empty());
    CHECK_FALSE(table[at("walk")]);             // eq: EQ's own
    CHECK_FALSE(table[at("run")]);              // the last key wins
    REQUIRE(table[at("kick")]);
    CHECK(table[at("kick")]->front().file == "Kick.wav");

    // sounds = creature with no creature sounds (its row has none): EQ's, but for the block's own keys.
    const auto none = race_sound_table(blocks[0], std::nullopt);
    CHECK_FALSE(none[at("death")]);
    CHECK_FALSE(none[at("attack1")]);
    REQUIRE(none[at("kick")]);
    // Without sounds = creature: EQ's, but for the block's own keys, whatever the creature's.
    const auto own = race_sound_table(blocks[1], creature);
    REQUIRE(own[at("death")]);
    CHECK(own[at("death")]->front().file == "Mine.wav");
    CHECK_FALSE(own[at("hit1")]);
    CHECK_FALSE(own[at("walk")]);
}

TEST_CASE("M2 creatures: an animation choice by name or id") {
    std::string why;
    auto c = parse_animation_choice("Stand");
    REQUIRE(c);
    CHECK(c->name == "Stand");
    CHECK_FALSE(c->id);
    c = parse_animation_choice(" 0 2 ");
    REQUIRE(c);
    CHECK(c->id == 0u);
    CHECK(c->variation == 2);
    c = parse_animation_choice("1128");
    REQUIRE(c);
    CHECK(c->id == 1128u);
    CHECK_FALSE(parse_animation_choice("", &why));
    CHECK_FALSE(parse_animation_choice("Stand x", &why));
    CHECK(why.find("variation") != std::string::npos);
    CHECK_FALSE(parse_animation_choice("99999999999", &why)); // past 32 bits
    // A list, tried left to right.
    c = parse_animation_choice("0 2, 12345,Stand 1");
    REQUIRE(c);
    CHECK(c->id == 0u);
    CHECK(c->variation == 2);
    REQUIRE(c->then.size() == 2);
    CHECK(c->then[0].id == 12345u);
    CHECK(c->then[1].name == "Stand");
    CHECK(c->then[1].variation == 1);
    CHECK_FALSE(parse_animation_choice("0, , 4", &why));

    // A race block's key takes an id too.
    const auto blocks = parse_eq_race_model_overrides("[race 42]\ncreaturedisplay = 5\nSTND = 0\nCRMP = Death 1\n");
    REQUIRE(blocks.size() == 1);
    CHECK(blocks[0].animations.at("STND").id == 0u);
    CHECK(blocks[0].animations.at("CRMP").name == "Death");
    CHECK(blocks[0].animations.at("CRMP").variation == 1);
}

TEST_CASE("M2 creatures: eq_race_model_mappings.txt, written from AnimationData and read back") {
    std::vector<std::string> problems;
    const auto m = parse_eq_animation_mappings("# a comment\n"
                                               "STND = 0\n"
                                               "[m2 animation mapping]\n"
                                               "# Stand\n"
                                               "STND = 0      # its stand\n"
                                               "crmp = 1 2\n"
                                               "L01 = Walk\n"
                                               "XXXX = 4\n"
                                               "NRUN = run fast\n"
                                               "nothing here\n"
                                               "[other]\n"
                                               "WALK = 4\n",
                                               &problems);
    REQUIRE(m.size() == 3);
    CHECK(m.at("STND").id == 0u);
    CHECK(m.at("CRMP").id == 1u);
    CHECK(m.at("CRMP").variation == 2);
    CHECK(m.at("WALK").name == "Walk"); // L01: the walk's classic code
    REQUIRE(problems.size() == 6);       // before the header, XXXX, NRUN's value, no '=', [other], WALK after it
    CHECK(problems[0].starts_with("line 2: "));
    CHECK(problems[1].find("XXXX") != std::string::npos);

    // m2races' file: every default tag with its name above it, the ids of the names the table has.
    const std::string text = write_eq_animation_mappings(test_animations());
    CHECK(text.find("[m2 animation mapping]") != std::string::npos);
    CHECK(text.find("# Stand\nSTND = 0\n") != std::string::npos);
    CHECK(text.find("# Run\nNRUN = 5\n") != std::string::npos);
    CHECK(text.find("# Death\n# CRMP =") != std::string::npos); // the test table has no Death
    problems.clear();
    const auto back = parse_eq_animation_mappings(text, &problems);
    CHECK(problems.empty());
    CHECK(back.at("STND").id == 0u);
    CHECK(back.at("WALK").id == 4u);
    CHECK_FALSE(back.contains("CRMP"));
}

TEST_CASE("M2 creatures: a choice by id plays without AnimationData names (a CASC install's table has none)") {
    TestCreature c = test_creature();
    CreatureConversion how;
    how.code = "M2C9";
    // A table of ids and fallbacks alone, as a newer client's AnimationData gives it.
    AnimationTable ids;
    for (const std::uint32_t id : {0u, 4u, 5u, 16u, 17u, 147u}) ids.add(AnimationRow{id, {}, 0, 0});
    CHECK_FALSE(ids.id_of(""));
    std::vector<std::string> notes;
    const CharacterModel none = m2_creature_model(c.model, c.skin, ids, how, &notes);
    CHECK_FALSE(none.clip("P01")); // by name: nothing found
    how.animations["STND"] = *parse_animation_choice("4");
    const CharacterModel m = m2_creature_model(c.model, c.skin, ids, how);
    REQUIRE(m.clip("P01"));
    CHECK(m.clip("P01")->duration_ms == 660u); // the walk's sequence, by its id
    // A list: the first id the model has a sequence of, though the table has no row for the one before it.
    how.code = "M2C10";
    how.animations["STND"] = *parse_animation_choice("12345, 4, 0");
    const CharacterModel listed = m2_creature_model(c.model, c.skin, ids, how);
    REQUIRE(listed.clip("P01"));
    CHECK(listed.clip("P01")->duration_ms == 660u);
}

TEST_CASE("M2 creatures: head tracking's neck and head come from the key bones, not for a head on the body") {
    // A chain from the root: root (key 26), spine (key 4), chest, neck, head (key 6), jaw (key 7).
    auto chain = [](std::initializer_list<std::int32_t> keys) {
        M2Model m;
        std::int16_t parent = -1;
        for (const std::int32_t k : keys) {
            M2Bone b;
            b.key_bone = k;
            b.parent = parent++;
            m.bones.push_back(b);
        }
        return m;
    };
    std::int32_t neck = -1, head = -1;
    CHECK(m2_head_look_bones(chain({26, 4, -1, -1, 6, 7}), neck, head));
    CHECK(neck == 3);
    CHECK(head == 4);
    // A wolf's: the neck on an unkeyed bone above the root.
    CHECK(m2_head_look_bones(chain({26, -1, -1, 6}), neck, head));
    CHECK(neck == 2);

    // The head on the body: a spider's (its parent on the root), a murloc's (its parent on the spine), one on the
    // waist or the root itself, one that is a root.
    CHECK_FALSE(m2_head_look_bones(chain({26, -1, 6}), neck, head));
    CHECK(neck == -1);
    CHECK(head == -1);
    CHECK_FALSE(m2_head_look_bones(chain({26, 4, -1, 6}), neck, head));
    CHECK_FALSE(m2_head_look_bones(chain({26, -1, 5, 6}), neck, head));
    CHECK_FALSE(m2_head_look_bones(chain({-1, 26, 6}), neck, head));
    CHECK_FALSE(m2_head_look_bones(chain({6}), neck, head));
    CHECK_FALSE(m2_head_look_bones(chain({-1, -1, 6}), neck, head));
    // No head key bone.
    CHECK_FALSE(m2_head_look_bones(chain({26, -1, -1, 7}), neck, head));

    // The converted model keeps them, by bone (its bones keep the M2's numbers).
    TestCreature c = test_creature();
    CreatureConversion how;
    how.code = "M2HL";
    CHECK(m2_creature_model(c.model, c.skin, test_animations(), how).key_head == -1);
    M2Bone neck_bone, head_bone;
    neck_bone.parent = 1;
    neck_bone.pivot = {1, 0, 2};
    head_bone.parent = 2;
    head_bone.key_bone = 6;
    head_bone.pivot = {1.2f, 0, 2.3f};
    c.model.bones.push_back(neck_bone);
    c.model.bones.push_back(head_bone);
    const CharacterModel m = m2_creature_model(c.model, c.skin, test_animations(), how);
    CHECK(m.key_neck == 2);
    CHECK(m.key_head == 3);
}
