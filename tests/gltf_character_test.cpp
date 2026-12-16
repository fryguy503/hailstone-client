// A character model written as a skinned, animated binary glTF for Blender (assets/gltf_character.h, chrdump --gltf;
// docs/research/animation-packs.md "Export: the model into Blender").

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <cgltf.h>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "assets/gltf_character.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

// glTF (x, y, z) is EQ (x, -z, y).
glm::vec3 to_gltf(const glm::vec3& v) { return {v.x, v.z, -v.y}; }
const glm::mat4 kToGltf(glm::mat3(glm::vec3(1, 0, 0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0)));

BonePose pose(glm::vec3 t, float degrees, glm::vec3 axis, float scale = 1.0f) {
    BonePose p;
    p.translation = t;
    p.rotation = glm::angleAxis(glm::radians(degrees), glm::normalize(axis));
    p.scale = glm::vec3(scale);
    return p;
}

// A root, a pelvis and a hand point; a triangle on the three, and one on a held item's bone past the model's.
struct Sample {
    CharacterModel model;
    CharacterMesh mesh;
};

Sample sample() {
    Sample s;
    CharacterModel& m = s.model;
    m.code = "TST";
    m.source = "test";
    m.bone_names = {"TST_TRACK", "TSTPE_TRACK", "TSTR_POINT_TRACK"};
    m.parents = {-1, 0, 1};
    m.order = {0, 1, 2};
    AnimationClip rest;
    rest.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})}, AnimationTrack{pose({1, 0, 0}, 30, {1, 0, 0})},
                   AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1})}};
    m.clips[""] = rest;

    AnimationClip walk;
    walk.frame_ms = 50;
    walk.frame_count = 3;
    walk.borrowed = true;
    walk.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                   AnimationTrack{pose({1, 0, 0}, 0, {0, 1, 0}), pose({1, 0, 0}, 40, {0, 1, 0}),
                                  pose({1, 0, 0}, 80, {0, 1, 0})}};
    m.clips["L01"] = walk; // the point has no track: it holds its rest pose

    AnimationClip stand;
    stand.frame_ms = 100;
    stand.frame_count = 4;
    stand.tracks = {AnimationTrack{pose({0, 0, 1}, 90, {0, 0, 1})},
                    AnimationTrack{pose({1, 0, 0}, 0, {0, 0, 1}), pose({2, 0, 0}, 0, {0, 0, 1}, 2.0f)},
                    AnimationTrack{pose({0, 0, 2}, 0, {0, 0, 1}), pose({0, 0, 2}, 0, {0, 0, 1}),
                                   pose({0, 0, 2}, 0, {0, 0, 1}), pose({0, 0, 3}, 0, {0, 0, 1})}};
    m.clips["P01"] = stand; // the pelvis's two keys wrap over four frames, and the second scales

    auto vert = [](glm::vec3 p, std::uint16_t bone) {
        SkinnedVertex v;
        v.position = p;
        v.normal = {0, 0, 1};
        v.uv = {0.25f, 0.75f};
        v.bones = {bone, 0, 0, 0};
        return v;
    };
    s.mesh.vertices = {vert({0.5f, 0, 0}, 0), vert({0, 0.5f, 0}, 1), vert({0, 0, 0.5f}, 2), vert({0, 0, 0}, 7)};
    s.mesh.indices = {0, 1, 2, 0, 1, 3};
    MeshPart part;
    part.index_count = 6;
    s.mesh.parts = {part};
    Material skin;
    skin.name = "TSTCH0101_MDF";
    skin.frames = {"tstch0101.bmp"};
    s.mesh.materials = {skin};
    return s;
}

struct Parsed {
    cgltf_data* data = nullptr;
    std::vector<std::byte> bytes;
    ~Parsed() { cgltf_free(data); }
    std::string_view json() const {
        std::uint32_t length = 0;
        std::memcpy(&length, bytes.data() + 12, 4);
        return {reinterpret_cast<const char*>(bytes.data()) + 20, length};
    }
};

void parse(Parsed& p, std::vector<std::byte> bytes) {
    p.bytes = std::move(bytes);
    cgltf_options options{};
    REQUIRE(cgltf_parse(&options, p.bytes.data(), p.bytes.size(), &p.data) == cgltf_result_success);
    REQUIRE(cgltf_load_buffers(&options, p.data, nullptr) == cgltf_result_success);
    REQUIRE(cgltf_validate(p.data) == cgltf_result_success);
}

const cgltf_animation* animation(const cgltf_data* d, std::string_view name) {
    for (cgltf_size i = 0; i < d->animations_count; ++i)
        if (d->animations[i].name && name == d->animations[i].name) return &d->animations[i];
    return nullptr;
}

const cgltf_animation_channel* channel(const cgltf_animation* a, const cgltf_node* node,
                                       cgltf_animation_path_type path) {
    for (cgltf_size i = 0; i < a->channels_count; ++i)
        if (a->channels[i].target_node == node && a->channels[i].target_path == path) return &a->channels[i];
    return nullptr;
}

void check_mat(const glm::mat4& a, const glm::mat4& b) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) CHECK(a[c][r] == doctest::Approx(b[c][r]).epsilon(1e-4));
}

} // namespace

TEST_CASE("character glTF: bones are nodes at the rest pose, turned to Y up at the root") {
    Sample s = sample();
    Parsed p;
    parse(p, write_character_glb(s.model, s.mesh, std::vector<std::string>{"TSTCH0101_MDF.png"}));
    const cgltf_data* d = p.data;
    REQUIRE(d->nodes_count == 4);
    CHECK(std::string_view(d->nodes[0].name) == "TST_TRACK");
    CHECK(std::string_view(d->nodes[1].name) == "TSTPE_TRACK");
    CHECK(std::string_view(d->nodes[2].name) == "TSTR_POINT_TRACK");
    CHECK(d->nodes[0].parent == nullptr);
    CHECK(d->nodes[1].parent == &d->nodes[0]);
    CHECK(d->nodes[2].parent == &d->nodes[1]);

    std::vector<BonePose> rest = {s.model.clips.at("").tracks[0][0], s.model.clips.at("").tracks[1][0],
                                  s.model.clips.at("").tracks[2][0]};
    std::vector<glm::mat4> world;
    s.model.compose(rest, world);
    for (std::size_t b = 0; b < 3; ++b) {
        float m[16];
        cgltf_node_transform_world(&d->nodes[b], m);
        check_mat(glm::make_mat4(m), kToGltf * world[b]);
        // Only the root carries the turn: a child's local transform is EQ's own.
        if (b) {
            CHECK(d->nodes[b].translation[0] == doctest::Approx(rest[b].translation.x));
            CHECK(d->nodes[b].translation[2] == doctest::Approx(rest[b].translation.z));
        }
    }

    REQUIRE(d->skins_count == 1);
    REQUIRE(d->skins[0].joints_count == 3);
    CHECK(d->nodes[3].skin == &d->skins[0]);
    for (std::size_t b = 0; b < 3; ++b) {
        CHECK(d->skins[0].joints[b] == &d->nodes[b]);
        float inv[16], m[16];
        REQUIRE(cgltf_accessor_read_float(d->skins[0].inverse_bind_matrices, b, inv, 16));
        cgltf_node_transform_world(&d->nodes[b], m);
        check_mat(glm::make_mat4(m) * glm::make_mat4(inv), glm::mat4(1.0f));
    }
    CHECK(std::string_view(p.json()).find("\"hailstone_character\":\"TST\"") != std::string_view::npos);
}

TEST_CASE("character glTF: the mesh at its rest place, counter-clockwise, without a held item's triangles") {
    Sample s = sample();
    Parsed p;
    parse(p, write_character_glb(s.model, s.mesh, std::vector<std::string>{"TSTCH0101_MDF.png"}));
    const cgltf_data* d = p.data;
    REQUIRE(d->meshes_count == 1);
    REQUIRE(d->meshes[0].primitives_count == 1);
    const cgltf_primitive& prim = d->meshes[0].primitives[0];
    REQUIRE(prim.indices);
    REQUIRE(prim.indices->count == 3); // the triangle on bone 7 is left out

    std::vector<BonePose> rest = {s.model.clips.at("").tracks[0][0], s.model.clips.at("").tracks[1][0],
                                  s.model.clips.at("").tracks[2][0]};
    std::vector<glm::mat4> world;
    s.model.compose(rest, world);
    const cgltf_accessor* positions = nullptr;
    const cgltf_accessor* joints = nullptr;
    for (cgltf_size i = 0; i < prim.attributes_count; ++i) {
        if (prim.attributes[i].type == cgltf_attribute_type_position) positions = prim.attributes[i].data;
        if (prim.attributes[i].type == cgltf_attribute_type_joints) joints = prim.attributes[i].data;
    }
    REQUIRE(positions);
    REQUIRE(joints);
    CHECK(positions->count == 3);
    // WLD triangles are clockwise from the front: written as (0, 2, 1).
    const cgltf_size order[3] = {0, 2, 1};
    for (cgltf_size k = 0; k < 3; ++k) {
        const cgltf_size i = cgltf_accessor_read_index(prim.indices, k);
        const SkinnedVertex& src = s.mesh.vertices[order[k]];
        float at[3];
        REQUIRE(cgltf_accessor_read_float(positions, i, at, 3));
        const glm::vec3 want = to_gltf(glm::vec3(world[src.bones[0]] * glm::vec4(src.position, 1.0f)));
        CHECK(at[0] == doctest::Approx(want.x));
        CHECK(at[1] == doctest::Approx(want.y));
        CHECK(at[2] == doctest::Approx(want.z));
        cgltf_uint j[4];
        REQUIRE(cgltf_accessor_read_uint(joints, i, j, 4));
        CHECK(j[0] == src.bones[0]);
    }
    REQUIRE(d->images_count == 1);
    CHECK(std::string_view(d->images[0].uri) == "TSTCH0101_MDF.png");
    REQUIRE(prim.material);
    CHECK(std::string_view(prim.material->name) == "TSTCH0101_MDF");
}

TEST_CASE("character glTF: a clip is an animation of its frames") {
    Sample s = sample();
    Parsed p;
    parse(p, write_character_glb(s.model, s.mesh, {}));
    const cgltf_data* d = p.data;
    CHECK(d->images_count == 0);
    CHECK(d->animations_count == 2); // the rest pose is not one
    const cgltf_animation* walk = animation(d, "L01");
    REQUIRE(walk);

    // The pelvis's three keys at the clip's 50 ms.
    const auto* turn = channel(walk, &d->nodes[1], cgltf_animation_path_type_rotation);
    REQUIRE(turn);
    REQUIRE(turn->sampler->input->count == 3);
    CHECK(turn->sampler->interpolation == cgltf_interpolation_type_linear);
    for (cgltf_size f = 0; f < 3; ++f) {
        float t = 0, q[4];
        REQUIRE(cgltf_accessor_read_float(turn->sampler->input, f, &t, 1));
        CHECK(t == doctest::Approx(0.05 * static_cast<double>(f)));
        REQUIRE(cgltf_accessor_read_float(turn->sampler->output, f, q, 4));
        const glm::quat want = s.model.clips.at("L01").tracks[1][f].rotation;
        CHECK(std::abs(glm::dot(glm::quat(q[3], q[0], q[1], q[2]), want)) == doctest::Approx(1.0));
    }
    // A channel that does not change has one key; the root's carries the turn to Y up.
    const auto* root = channel(walk, &d->nodes[0], cgltf_animation_path_type_rotation);
    REQUIRE(root);
    REQUIRE(root->sampler->output->count == 1);
    float q[4];
    REQUIRE(cgltf_accessor_read_float(root->sampler->output, 0, q, 4));
    const glm::quat want = glm::quat_cast(glm::mat3(kToGltf)) * s.model.clips.at("L01").tracks[0][0].rotation;
    CHECK(std::abs(glm::dot(glm::quat(q[3], q[0], q[1], q[2]), want)) == doctest::Approx(1.0));
    // Every bone is keyed, the point at its rest pose although the clip has no track for it.
    const auto* point = channel(walk, &d->nodes[2], cgltf_animation_path_type_translation);
    REQUIRE(point);
    float t[3];
    REQUIRE(cgltf_accessor_read_float(point->sampler->output, 0, t, 3));
    CHECK(t[2] == doctest::Approx(2.0));
    // Scale only where a pose scales the bone: the pelvis (in P01), in every clip.
    CHECK(channel(walk, &d->nodes[1], cgltf_animation_path_type_scale));
    CHECK_FALSE(channel(walk, &d->nodes[0], cgltf_animation_path_type_scale));
    CHECK_FALSE(channel(walk, &d->nodes[2], cgltf_animation_path_type_scale));

    // A shorter track wraps over the clip's frames.
    const cgltf_animation* stand = animation(d, "P01");
    REQUIRE(stand);
    const auto* move = channel(stand, &d->nodes[1], cgltf_animation_path_type_translation);
    REQUIRE(move);
    REQUIRE(move->sampler->output->count == 4);
    const float xs[4] = {1, 2, 1, 2};
    for (cgltf_size f = 0; f < 4; ++f) {
        REQUIRE(cgltf_accessor_read_float(move->sampler->output, f, t, 3));
        CHECK(t[0] == doctest::Approx(xs[f]));
    }
    const auto* grow = channel(stand, &d->nodes[1], cgltf_animation_path_type_scale);
    REQUIRE(grow);
    REQUIRE(cgltf_accessor_read_float(grow->sampler->output, 1, t, 3));
    CHECK(t[0] == doctest::Approx(2.0));

    const std::string_view json = p.json();
    CHECK(json.find("\"name\":\"L01\",\"samplers\"") != std::string_view::npos);
    CHECK(json.find("\"hailstone_frame_ms\":50,\"hailstone_borrowed\":true") != std::string_view::npos);
    CHECK(json.find("\"hailstone_frame_ms\":100,\"hailstone_borrowed\":false") != std::string_view::npos);
}

TEST_CASE("character glTF: an EQG model's classic codes are animations over the same keys") {
    Sample s = sample();
    s.model.clip_aliases["C05"] = "P01";
    Parsed p;
    parse(p, write_character_glb(s.model, s.mesh, {}));
    const cgltf_animation* stand = animation(p.data, "P01");
    const cgltf_animation* alias = animation(p.data, "C05");
    REQUIRE(stand);
    REQUIRE(alias);
    REQUIRE(alias->samplers_count == stand->samplers_count);
    CHECK(alias->samplers[0].output == stand->samplers[0].output);
}
