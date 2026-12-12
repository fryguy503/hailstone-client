#pragma once

// M2 models (docs/formats/m2.md), versions 264 and 272 with an external skin file (<name>00.skin): the models of a
// reference data folder and of the archives made for it (docs/m2-models.md "Checked against"); and the chunked kind
// (MD21) of versions 272 and 274, whose skins, textures, .anim files and skeleton are files named by number
// (M2Model::skin_files ...). Read: the vertices in their rest pose, the skin's triangles, a material per batch, and the
// skeleton's animation (sequences, global sequences, bones and their tracks, the sequences kept in .anim files read
// on request), and the particle emitters and ribbons (run by assets/m2/m2_particles.h). Lights and cameras are not
// read yet.
//
// Refused with an error that says why: other versions (the older 256 and 263 among them, which keep their skins
// inside the model), and damaged files.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "assets/model.h"

namespace hailstone::assets {

struct M2Vertex {
    glm::vec3 position{0.0f}; // the rest pose, model units
    std::array<std::uint8_t, 4> bone_weights{};
    std::array<std::uint8_t, 4> bone_indices{};
    glm::vec3 normal{0.0f, 0.0f, 1.0f};
    std::array<glm::vec2, 2> uv{};
};

struct M2Texture {
    std::uint32_t type = 0;  // 0: the file named; else a texture the game's data tables give (not resolved here)
    std::uint32_t flags = 0; // 0x1 wrap in x, 0x2 wrap in y
    std::string file;        // as stored ("World\\...\\Tree.blp"); empty for a type other than 0
    std::uint32_t file_id = 0; // a chunked model's (TXID): the file by its number, 0 none; `file` is then empty
};

struct M2Material {
    std::uint16_t flags = 0; // 0x1 unlit, 0x2 unfogged, 0x4 two-sided, 0x8 no depth test, 0x10 no depth write
    std::uint16_t blend = 0; // 0 opaque, 1 alpha key, 2 alpha, 3 no-alpha add, 4 add, 5 modulate, 6 modulate 2x, 7
};

// An animation sequence (a walk, a stand ...). Its tracks' keys are in the model when `in_model()`, else in the file
// m2_anim_name names, read by read_m2_anim; an alias has none and plays the sequence `alias_next` names.
struct M2Sequence {
    std::uint16_t id = 0;        // the animation's kind (0 stand, 4 walk, 5 run ...)
    std::uint16_t variation = 0; // which of the kind's variations
    std::uint32_t duration = 0;  // ms
    float move_speed = 0.0f;
    std::uint32_t flags = 0; // 0x20: its keys are in the model; 0x40: an alias
    std::int16_t frequency = 0;
    std::uint32_t replay_min = 0, replay_max = 0;
    std::uint32_t blend_time = 0; // ms
    glm::vec3 bounds_min{0.0f}, bounds_max{0.0f}; // the box the model stays in while it plays
    float bounds_radius = 0.0f;
    std::int16_t next_variation = -1; // the next sequence of the same id, or -1
    std::uint16_t alias_next = 0;
    bool in_model() const { return (flags & 0x20) != 0; }
    bool alias() const { return (flags & 0x40) != 0; }
};

// How a scalar track's values are stored in the file; all are read as floats.
enum class M2Stored : std::uint8_t {
    Float,   // a 32-bit float
    Fixed16, // a signed 16-bit fraction: n / 32767
    UInt16,  // an unsigned 16-bit number (a texture cell)
    UInt8,   // a byte (visibility: 0 hidden)
    QuatFloats, // a rotation track's: four floats (x, y, z, w), as texture transforms keep them
    // A newer emitter's gravity (flag M2ParticleFlags::kCompressedGravity): a direction's x and y as signed bytes
    // (n / 128), its z the rest of a unit length, and a signed 16-bit strength (n * 0.04238648; below 0 turns z
    // over). Read as the pull downward, the direction's z times the strength turned over (docs/unknowns.md).
    CompressedGravity,
};

// An animated value: per sequence, keys at times (ms from the sequence's start, or into a global sequence).
template <class T>
struct M2Track {
    enum Interpolation : std::uint16_t { kNone = 0, kLinear = 1, kBezier = 2, kHermite = 3 };
    std::uint16_t interpolation = kNone;
    std::int16_t global_sequence = -1; // into M2Model::global_loops: the track keeps that clock, not a sequence's
    M2Stored stored = M2Stored::Float;  // a float track's storage
    struct Keys {
        std::vector<std::uint32_t> times;
        std::vector<T> values;
        std::vector<T> in_tangents, out_tangents; // bezier and hermite only, one a key
        bool loaded = false;                      // false: in an .anim file not read yet
        // Where the keys are: the model, or the sequence's .anim file.
        std::uint32_t time_count = 0, time_offset = 0, value_count = 0, value_offset = 0;
    };
    std::vector<Keys> sequences; // by sequence index; empty: not animated
    bool animated() const {
        for (const Keys& k : sequences)
            if (k.time_count) return true;
        return false;
    }
};

struct M2Bone {
    std::int32_t key_bone = -1; // a named bone (an arm, the head ...), or -1
    std::uint32_t flags = 0;    // 0x8 spherical billboard, 0x10/0x20/0x40 cylindrical, 0x200 transformed
    std::int16_t parent = -1;
    std::uint16_t submesh = 0;
    M2Track<glm::vec3> translation;
    M2Track<glm::quat> rotation;
    M2Track<glm::vec3> scale;
    glm::vec3 pivot{0.0f};
};

// A batch's animated colour (0..1) and alpha.
struct M2Color {
    M2Track<glm::vec3> color;
    M2Track<float> alpha;
};

// A batch's animated texture coordinates: moved by the translation, then scaled and turned about (0.5, 0.5).
struct M2TextureTransform {
    M2Track<glm::vec3> translation;
    M2Track<glm::quat> rotation;
    M2Track<glm::vec3> scaling;
};

// A value over a particle's life: keys at fractions of it (0 birth, 1 death). One key: that value throughout; two:
// from the first to the second; three: through the middle key at its time; more: between the two around.
template <class T>
struct M2LifeTrack {
    std::vector<float> times; // 0..1
    std::vector<T> values;
};

// A particle emitter (docs/formats/m2.md "Particles"). Flags as the file stores them (M2ParticleFlags).
struct M2ParticleEmitter {
    std::uint32_t id = 0;
    std::uint32_t flags = 0;
    glm::vec3 position{0.0f}; // in its bone's frame
    std::uint16_t bone = 0;
    std::uint16_t texture = 0; // into M2Model::textures
    std::string geometry_model, recursion_model; // models a particle is drawn as, or spawns emitters of; empty: none
    std::uint8_t blend = 0;        // 0 opaque, 1 alpha key, 2 alpha, 3 no-alpha add, 4 add, 5 modulate, 6 modulate 2x
    std::uint8_t emitter_type = 0; // 1 plane, 2 sphere, 3 spline; others emit from a point
    std::int16_t priority_plane = 0;
    std::uint16_t rows = 1, cols = 1; // the texture's grid of cells
    M2Track<float> speed, variation, latitude, longitude, gravity, life;
    float life_variation = 0.0f;
    M2Track<float> emission_rate;
    float emission_rate_variation = 0.0f;
    M2Track<float> width, length, zsource;
    M2LifeTrack<glm::vec3> color; // 0..255
    M2LifeTrack<float> alpha;     // 0..1
    M2LifeTrack<glm::vec2> scale; // half the quad's width and height
    glm::vec2 scale_variation{0.0f};
    M2LifeTrack<float> head_cell, tail_cell;
    float tail_length = 0.0f;
    float twinkle_fps = 0.0f, twinkle_on_off = 1.0f;
    float twinkle_scale_min = 1.0f, twinkle_scale_max = 1.0f;
    float initial_velocity_scale = 0.0f;
    float drag = 0.0f;
    float initial_spin = 0.0f, initial_spin_variation = 0.0f;
    // The rate and its variation: the file's fields after the initial spin, the variation first, as the client loads
    // them (CM2Model's emitter setup), whatever other documentation calls them.
    float spin = 0.0f, spin_variation = 0.0f;
    glm::vec3 tumble_min{0.0f}, tumble_max{0.0f};
    glm::vec3 wind{0.0f};
    float wind_time = 0.0f;
    float follow_speed1 = 0.0f, follow_scale1 = 0.0f, follow_speed2 = 0.0f, follow_scale2 = 0.0f;
    std::vector<glm::vec3> spline;
    M2Track<float> visibility; // 0: does not emit
};

// The particle flags read here.
namespace M2ParticleFlags {
constexpr std::uint32_t kInEmitterFrame = 0x10;    // particles move with the emitter
constexpr std::uint32_t kScaleWithModel = 0x20;    // their size times the model's scale
constexpr std::uint32_t kInheritVelocity = 0x40;   // they take the emitter's velocity
constexpr std::uint32_t kDieBehind = 0x80;         // a sphere's: die once they move away past the emitter
constexpr std::uint32_t kStraightUp = 0x100;       // a sphere's: fly straight up
constexpr std::uint32_t kTumbleSign = 0x200;       // a model particle's tumble a random way about each axis
constexpr std::uint32_t kClampTail = 0x400;        // a tail no longer than the particle's age
constexpr std::uint32_t kAlongPath = 0x800;        // emitted along the path the emitter moved this frame
constexpr std::uint32_t kProjectToGround = 0x2000; // placed on the ground (not done here)
constexpr std::uint32_t kBurst = 0x8000;           // the rate emitted at once when it turns on, not each second
constexpr std::uint32_t kRandomCell = 0x10000;     // a random texture cell when there is no head cell track
constexpr std::uint32_t kHead = 0x20000;           // a quad at the particle
constexpr std::uint32_t kTail = 0x40000;           // a quad trailing it
constexpr std::uint32_t kScaleXYApart = 0x80000;   // its width and height vary apart
constexpr std::uint32_t kCompressedGravity = 0x800000; // a newer emitter's: its gravity keys compressed (M2Stored)
constexpr std::uint32_t kPackedTextures = 0x10000000;  // a newer emitter's: its texture field three 5-bit indices
} // namespace M2ParticleFlags

// A ribbon emitter: a strip of edges left behind a moving point.
struct M2Ribbon {
    std::uint32_t id = 0;
    std::uint16_t bone = 0;
    glm::vec3 position{0.0f};
    std::vector<std::uint16_t> textures, materials;
    M2Track<glm::vec3> color; // 0..1
    M2Track<float> alpha, height_above, height_below;
    float edges_per_second = 0.0f, edge_lifetime = 0.0f, gravity = 0.0f;
    std::uint16_t rows = 1, cols = 1;
    M2Track<float> texture_slot, visibility;
    std::int16_t priority_plane = 0;
};

// A point other models attach to (a glow on a weapon, a spell's hand effect), by its id: on a bone, at a place in
// the bone's frame (CM2Model::AttachToParent: the parent's attachment of that id, through the id lookup).
struct M2Attachment {
    std::uint32_t id = 0;
    std::uint16_t bone = 0;
    glm::vec3 position{0.0f};
};

// A chunked model's .anim file (its AFID chunk): the file of the sequence of that id and variation.
struct M2AnimFile {
    std::uint16_t id = 0, variation = 0;
    std::uint32_t file_id = 0;
};

struct M2Model {
    std::uint32_t version = 0;
    std::string name;
    std::uint32_t global_flags = 0;
    std::uint32_t skin_profiles = 0; // skin files <name>00.skin .. ; 00 is the most detailed
    // The chunked kind (MD21) names the files it uses by number, not by its own name:
    bool chunked = false;
    std::vector<std::uint32_t> skin_files; // SFID: the skin profiles' (00 first), then lower detail ones
    std::vector<M2AnimFile> anim_files;    // AFID: the .anim files of the sequences kept outside the model
    std::uint32_t skeleton_file = 0;       // SKID: a shared skeleton (.skel) holding its bones and sequences, or 0
    std::vector<std::uint32_t> skeleton_files; // the .skel files read for it: SKID's, then each parent's (SKPD)
    std::vector<M2Vertex> vertices;
    std::vector<M2Texture> textures;
    std::vector<M2Material> materials;
    std::vector<std::uint16_t> texture_lookup; // a batch's texture combo index -> textures
    glm::vec3 bounds_min{0.0f}, bounds_max{0.0f};
    float bounds_radius = 0.0f;
    // Animation. A model whose animation cannot be read keeps its mesh: these are empty, with the reason here.
    std::vector<std::uint32_t> global_loops; // ms, a global sequence each
    std::vector<M2Sequence> sequences;
    std::vector<M2Bone> bones;
    std::string animation_error;
    // Tracks whose times were out of order, of which only the keys from the last one out of order on are kept.
    std::uint32_t trimmed_tracks = 0;
    // Tracks other than the bones' whose keys in an .anim file lie past its end: left at rest (read_m2_anim).
    std::uint32_t unfit_anim_tracks = 0;
    // The batches' animated colours, transparencies (texture weights) and texture transforms, and the lookups their
    // combos index (M2Skin::Batch transparency_combo, transform_combo, uv_combo). Read with the animation.
    std::vector<M2Color> colors;
    std::vector<M2Track<float>> texture_weights;
    std::vector<M2TextureTransform> texture_transforms;
    std::vector<std::uint16_t> transparency_lookup, transform_lookup;
    std::vector<std::int16_t> uv_lookup; // which texture coordinates a batch uses: 0, 1, or -1 (environment)
    // Particle emitters and ribbons. A model whose emitters cannot be read keeps the rest: these are empty, with the
    // reason here.
    std::vector<M2ParticleEmitter> particle_emitters;
    std::vector<M2Ribbon> ribbons;
    std::string particle_error;
    // Attachments, and the lookup from an attachment id to its index (0xffff: none). A model whose attachments
    // cannot be read keeps the rest: these are empty, with the reason here.
    std::vector<M2Attachment> attachments;
    std::vector<std::uint16_t> attachment_lookup;
    std::string attachment_error;
};

// The attachment of id `id` (CM2Model::AttachToParent's lookup: past the lookup, or an index past the attachments,
// is none), or null.
const M2Attachment* m2_attachment(const M2Model& model, std::uint32_t id);

struct M2Skin {
    struct Section {
        std::uint16_t id = 0;         // geoset id: kind * 100 + variant (0: always shown)
        std::uint32_t first_vertex = 0, vertex_count = 0;
        // Into M2Skin::indices. The file keeps the index start's high 16 bits apart (its "level"); this is whole.
        std::uint32_t first_index = 0, index_count = 0;
    };
    struct Batch {
        std::uint8_t flags = 0;
        std::int8_t priority = 0;
        std::uint16_t shader = 0;
        std::uint16_t section = 0;    // into sections
        std::uint16_t color = 0xFFFF; // colour animation, 0xFFFF none
        std::uint16_t material = 0;   // into M2Model::materials
        std::uint16_t layer = 0;      // 0: the base layer; more: layers drawn over it
        std::uint16_t texture_count = 0;
        std::uint16_t texture_combo = 0; // into M2Model::texture_lookup
        std::uint16_t uv_combo = 0, transparency_combo = 0, transform_combo = 0;
    };
    std::vector<std::uint16_t> vertices; // the skin's vertex k is the model's vertices[k]
    std::vector<std::uint16_t> indices;  // triangles, three a face, into `vertices`
    std::vector<Section> sections;
    std::vector<Batch> batches;
};

// nullopt with *error set when `data` is not an M2 read here, or is damaged.
std::optional<M2Model> read_m2(std::span<const std::byte> data, std::string* error = nullptr);
// A file named by number (assets/file_ids.h), its bytes, or nullopt when it is not there.
using M2FileReader = std::function<std::optional<std::vector<std::byte>>(std::uint32_t id)>;
// The same, a chunked model that names a shared skeleton (SKID) taking its sequences, bones, attachments and .anim
// files from it, read with `skeletons` (the .skel of a number), its parents (SKPD) merged in (docs/formats/m2.md
// "Shared skeletons"). A skeleton that is not there or does not read: the model's animation_error says why, and it
// keeps its mesh. Without this, such a model has no bones or sequences and stands at rest.
std::optional<M2Model> read_m2(std::span<const std::byte> data, std::string* error, const M2FileReader& skeletons);
std::optional<M2Skin> read_m2_skin(std::span<const std::byte> data, std::string* error = nullptr);

// The skin file that goes with model file `m2_name` ("x\\Tree.m2" -> "x\\Tree00.skin"), profile 0.
std::string m2_skin_name(std::string_view m2_name);
// The skin files to look for, in order, for model file `m2_name` whose bytes are `m2`: a chunked model's first skin
// by its number (SFID, named as assets/file_ids.h says), then m2_skin_name's (a chunked model's loose files named as
// the models of a reference data folder are).
std::vector<std::string> m2_skin_names(std::string_view m2_name, std::span<const std::byte> m2);
// A model's name as a data table gives it, as a file: an .mdx or .mdl name (any case) is the .m2 of that name, as
// CM2Cache::CreateShared reads it ("Spells\\Glow.mdx" -> "Spells\\Glow.m2"); any other name as it is.
std::string m2_file_name(std::string_view name);

// The .anim file of sequence `s` of model file `m2_name` ("x\\Wolf.m2", id 69 variation 0 -> "x\\Wolf0069-00.anim").
std::string m2_anim_name(std::string_view m2_name, const M2Sequence& s);
// The same for a model whose .anim files are `files` (M2Model::anim_files): a chunked model's file of the sequence by
// its number (AFID, named as assets/file_ids.h says) when it gives one.
std::string m2_anim_name(std::string_view m2_name, std::span<const M2AnimFile> files, const M2Sequence& s);
// Reads the keys of sequence `sequence` from its .anim file's bytes into every track. False with *error set when its
// bone tracks do not fit the file, or a bone key is not finite or past kM2MaxAnimKey (nothing of it is kept);
// another track that does not fit is left at rest and counted (M2Model::unfit_anim_tracks). A sequence in the model,
// or already read: true at once. A chunked .anim file (AFM2) gives the keys of its AFM2 chunk, the bones' from its AFSB
// chunk when it has one; one of an AFSB chunk alone, the bones' keys only.
bool read_m2_anim(M2Model& model, std::size_t sequence, std::span<const std::byte> anim, std::string* error = nullptr);
// The largest bone key (a translation, rotation or scale part) an .anim file may hold. An .anim made for another
// model (one archive's model with an earlier archive's .anim files) can fit its file and read as numbers up to 1e38
// or NaN, flinging the model's vertices to infinity. A reference data folder's .anim keys reach about 16, but its
// models' own keys reach 2.7e12 (a part moved far off to hide it, Mimiron's torso); the smallest of 708 such
// mismatched files' largest key is 3.3e20. The limit sits four orders from each (docs/unknowns.md).
inline constexpr float kM2MaxAnimKey = 1e16f;
// The sequence whose keys `sequence` plays: itself, or the one its alias chain ends at.
std::size_t m2_keyed_sequence(const M2Model& model, std::size_t sequence);

// A track's value in sequence `sequence` (after its aliases) at `time` ms into it, or into the global sequence the
// track keeps, at `global_time` ms from any start. Before its first key the first, after its last the last; keys not
// read (an .anim not loaded) or none: `rest`.
glm::vec3 m2_sample(const M2Track<glm::vec3>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                    std::uint32_t global_time, glm::vec3 rest);
glm::quat m2_sample(const M2Track<glm::quat>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                    std::uint32_t global_time, glm::quat rest);
float m2_sample(const M2Track<float>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                std::uint32_t global_time, float rest);
// The same, mixed with the track's value in `from`'s sequence at its time by its weight, as M2AnimateTrack @0x0082B340
// mixes a track with its bone's secondary sequence while the model blends into a new one: lerp, slerp for a rotation.
// A track on a global sequence, or `from` null or weighing 0: the value above.
glm::vec3 m2_sample(const M2Track<glm::vec3>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                    std::uint32_t global_time, glm::vec3 rest, const SequenceBlend* from);
glm::quat m2_sample(const M2Track<glm::quat>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                    std::uint32_t global_time, glm::quat rest, const SequenceBlend* from);
float m2_sample(const M2Track<float>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                std::uint32_t global_time, float rest, const SequenceBlend* from);
// The secondary sequence's weight `remaining` (1 at the blend's start, 0 at its end) of the way through a blend
// (CM2Model::AnimateMT's bone pass): t * t * (3 - 2t), clamped to 0..1.
float m2_blend_weight(float remaining);
// A track's first value in its first sequence, as a model's emitters start from (CM2Model's setup), or `rest`.
float m2_first_value(const M2Track<float>& track, float rest);

// A life track at `t` (0..1 of the particle's life), as the client's part tracks are read (PartTrackKeys @0x009793B0).
glm::vec3 m2_life_sample(const M2LifeTrack<glm::vec3>& track, float t, glm::vec3 rest);
glm::vec2 m2_life_sample(const M2LifeTrack<glm::vec2>& track, float t, glm::vec2 rest);
float m2_life_sample(const M2LifeTrack<float>& track, float t, float rest);

// Each bone's matrix, model space to model space, in sequence `sequence` at `time` ms (global sequences at
// `global_time`): the parent's, then the bone's translation, rotation and scale about its pivot. A vertex's posed
// place is the sum of its bones' matrices times it, by its weights (m2_skin_vertex).
// `view`, the turn from model space to the camera's frame (x right, y up, z ahead: m2_camera_frame): billboard bones
// (flags 0x8 spherical, 0x10, 0x20 and 0x40 about their x, y or z) are turned to face it, keeping their size and
// their pivot's place, and their children with them. Without it they are not turned.
std::vector<glm::mat4> m2_pose(const M2Model& model, std::size_t sequence, std::uint32_t time,
                               std::uint32_t global_time = 0, const glm::mat3* view = nullptr);
// m2_pose into `out` (made the bones' size), for a caller that poses every frame: nothing is allocated once `out` has
// room. When each bone's parent comes before it, as the files keep them, the bones are made in their order.
void m2_pose(const M2Model& model, std::size_t sequence, std::uint32_t time, std::uint32_t global_time,
             const glm::mat3* view, std::vector<glm::mat4>& out);
// Bone `bone` (model space) of a billboard `kind` turned to the camera (CM2Model::AnimateMT's bone pass, flags
// 0x78), in the camera's frame as the client poses it: `view` takes model space there (x right, y up, z ahead).
// Its axes there are set, then scaled by its own size, and it is moved so its pivot stays where it was. Spherical
// (8): its own turn `local` with its x towards the eye, y to the right, z up. About an axis (16 x, 32 y, 64 z): that
// axis kept, the next one level across the view and the third square to both. Another mix of the flags is left as
// it is (Hailstone's; the client turns none of them and scales it a second time).
glm::mat4 m2_billboarded(const glm::mat4& bone, const glm::mat3& local, std::uint32_t kind, const glm::vec3& pivot,
                         const glm::mat3& view);
// Whether no bone of `model` moves: none is a billboard, and no track has more than one key in a sequence
// (m2_posed_batch's test). Its pose is then the same at any time and from any view.
bool m2_still(const M2Model& model);
// The turn from a model placed by `placed` (model space to the world; its scale is taken out) to the frame of a
// camera with view matrix `camera_view` (the world to the eye, looking down its -z): m2_pose's `view`.
glm::mat3 m2_camera_frame(const glm::mat4& camera_view, const glm::mat4& placed);
// `v` posed by `bones` (m2_pose's): position and normal. A vertex with no weight, or a bone past the list, is left.
M2Vertex m2_skin_vertex(const M2Vertex& v, const std::vector<glm::mat4>& bones);
// m2_skin_vertex's position alone, for a caller that needs no normal.
glm::vec3 m2_skin_position(const M2Vertex& v, const std::vector<glm::mat4>& bones);

// The colour and alpha `batch` draws with: its colour track's (white without one) with that track's alpha times its
// transparency weight's (CM2Model's batch alpha, CM2SceneRender's diffuse).
// Blended from `from` when given (each track on its own, by the root bone's blend: CM2Model::AnimateMT).
glm::vec4 m2_batch_color(const M2Model& model, const M2Skin::Batch& batch, std::size_t sequence, std::uint32_t time,
                         std::uint32_t global_time, const SequenceBlend* from = nullptr);
// The alpha under which the reference client draws no batch: CM2Scene::Animate @0x00821A20 skips it each frame, its
// alpha being the model's times its colour's alpha times its transparency weight, on the sequence the model plays
// (CM2Model::AnimateMT @0x0082F0F0).
inline constexpr float kM2UnseenAlpha = 0.0001f;
// Whether `batch` is seen at some time of sequence `sequence` (after its aliases): m2_batch_color's alpha at least
// kM2UnseenAlpha, sampled every 33 ms and at its end. Keys in an .anim file not read count as none (at rest).
bool m2_batch_seen(const M2Model& model, const M2Skin::Batch& batch, std::size_t sequence);
// Its texture coordinates' transform (CM2Model::AnimateTextureTransformsMT): the translation first, then the scale
// and the rotation about (0.5, 0.5). The identity without one. Applied as glm::vec2(m * glm::vec3(uv, 1)).
glm::mat3 m2_batch_uv_transform(const M2Model& model, const M2Skin::Batch& batch, std::size_t sequence,
                                std::uint32_t time, std::uint32_t global_time, const SequenceBlend* from = nullptr);
// Which of a vertex's texture coordinates `batch` uses (0 or 1; 0 for the environment map, not done).
std::size_t m2_batch_uv_set(const M2Model& model, const M2Skin::Batch& batch);

// Whether `batch` hangs from a bone that moves: a billboard (flags 0x78), one whose translation, rotation or scale
// has a track of more than one key, or one under such a bone. A held item's still mesh is drawn unposed, so such a
// batch is drawn with its particles as an effect instead (Hailstone's split, docs/m2-models.md "Item models").
bool m2_posed_batch(const M2Model& model, const M2Skin& skin, const M2Skin::Batch& batch);
// Whether a held item's M2 has parts for that effect: a particle emitter, a ribbon, or a posed batch whose texture is
// a file (one on the replaceable texture, the item's own, stays in the still mesh).
bool m2_has_item_effects(const M2Model& model, const M2Skin& skin);
// The colour, transparency and texture motion of `batch` of `model` as a material animation (assets::Material), its
// sequence `sequence` (the first unless given) looping on the scene's clock and its global sequences on theirs; null
// when the batch has no colour, transparency or texture transform track.
std::shared_ptr<const MaterialAnimation> m2_batch_animation(std::shared_ptr<const M2Model> model,
                                                            const M2Skin::Batch& batch, std::size_t sequence = 0);
// The batch an animation m2_batch_animation made is of, or null for any other animation.
const M2Skin::Batch* m2_animation_batch(const MaterialAnimation& animation);


// The static mesh of `model` with `skin`, in the model's own frame (x forward, y left, z up: the zone's handedness, so
// only a scale and a turn place it), front faces as Mesh::front_ccw says. One part per drawn batch, each with a
// material of its texture (by file name, frames[0]) and blend. A batch is left out, and its reason added to
// `skipped`, when it is a layer over another, its texture is not a file (a replaceable texture), or its blend has no
// equivalent here (modulate): docs/formats/m2.md "What is drawn". A batch `leave_out` names (by its index) is left out
// without a reason: one drawn elsewhere. A batch whose triangles use a skin vertex past the model's is left out too
// (each such vertex a placeholder). nullopt with *error set when the skin does not fit the model (none of its
// vertices is the model's, or its triangles name vertices it does not have).
// `animate` (the same model, shared): drawn as a held item is, every batch with its material animation
// (m2_batch_animation of sequence `animate_sequence`; each such batch a material of its own), the layers over another
// too, an added one with alpha (blend 4) scaled by it; a batch on the environment map is left out (not drawn yet).
std::optional<Mesh> m2_static_mesh(const M2Model& model, const M2Skin& skin,
                                   std::vector<std::string>* skipped = nullptr, std::string* error = nullptr,
                                   const std::function<bool(std::size_t)>& leave_out = {},
                                   std::shared_ptr<const M2Model> animate = nullptr,
                                   std::size_t animate_sequence = 0);

} // namespace hailstone::assets
