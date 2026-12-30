#pragma once

// Classic (WLD) character models: skeleton, rigidly skinned mesh, materials
// and animation clips, independent of the renderer. Format notes and sources:
// docs/formats/characters.md.
//
// A model is the actor "<CODE>_ACTORDEF" (0x14) -> 0x11 -> skeleton 0x10.
// Each skeleton node names a 0x13 track (e.g. HUMPE_TRACK) whose first frame
// is the rest pose. Animations are other 0x13 tracks named
// "<clip><bone track>", e.g. L01HUMPE_TRACK; a clip code is a letter and two
// digits (C01 combat, L01 walk, L02 run, P01 stand, O01 idle, D02 hit ...).
// Every vertex belongs to one node (0x36 vertex pieces) and is stored in that
// node's space, so skinning is one bone matrix per vertex.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <compare>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "assets/item_model_hooks.h"
#include "assets/model_points.h"
#include "assets/model.h"
#include "assets/pfs.h"
#include "assets/spell_effects.h"
#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "core/game_dir.h"
#include "core/profile.h"
#include "assets/wld.h"

namespace hailstone { class GameDir; }
namespace hailstone::game {
struct ActorLook;
struct Appearance;
struct AppearanceData;
} // namespace hailstone::game

namespace hailstone::assets {

// A bone's local transform: local = T(translation) * R(rotation) * S(scale).
struct BonePose {
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f}; // normalised
    glm::vec3 translation{0.0f};
    glm::vec3 scale{1.0f}; // uniform for WLD tracks; EQG tracks store three
};

// WLD clips keep their encoded keys and convert only the poses sampled by the renderer. EQG and fixture keys
// stay owned; mutable access to a WLD view detaches it without changing another model or animation alias.
class BoneFrames {
public:
    using value_type = BonePose;
    using size_type = std::size_t;
    using iterator = std::vector<BonePose>::iterator;
    class const_iterator {
    public:
        using value_type = BonePose;
        using reference = BonePose;
        using difference_type = std::ptrdiff_t;
        // Dereferencing decodes a value, so to C++17 algorithms this is only an input iterator (as iota_view's);
        // C++20 ranges see a random-access one.
        using iterator_category = std::input_iterator_tag;
        using iterator_concept = std::random_access_iterator_tag;
        struct pointer {
            BonePose value;
            const BonePose* operator->() const { return &value; }
        };
        const_iterator() = default;
        reference operator*() const { return (*owner_)[index_]; }
        pointer operator->() const { return {**this}; }
        reference operator[](difference_type n) const { return *(*this + n); }
        const_iterator& operator++() { ++index_; return *this; }
        const_iterator operator++(int) { auto old = *this; ++*this; return old; }
        const_iterator& operator--() { --index_; return *this; }
        const_iterator operator--(int) { auto old = *this; --*this; return old; }
        const_iterator& operator+=(difference_type n) {
            index_ = static_cast<size_type>(static_cast<difference_type>(index_) + n); return *this;
        }
        const_iterator& operator-=(difference_type n) { return *this += -n; }
        friend const_iterator operator+(const_iterator i, difference_type n) { i += n; return i; }
        friend const_iterator operator+(difference_type n, const_iterator i) { return i + n; }
        friend const_iterator operator-(const_iterator i, difference_type n) { i -= n; return i; }
        friend difference_type operator-(const_iterator a, const_iterator b) {
            return static_cast<difference_type>(a.index_) - static_cast<difference_type>(b.index_);
        }
        auto operator<=>(const const_iterator&) const = default;

    private:
        friend class BoneFrames;
        const_iterator(const BoneFrames* owner, size_type index) : owner_(owner), index_(index) {}
        const BoneFrames* owner_ = nullptr;
        size_type index_ = 0;
    };

    BoneFrames() = default;
    BoneFrames(std::initializer_list<BonePose> frames) : storage_(std::vector<BonePose>(frames)) {}
    BoneFrames(std::vector<BonePose> frames) : storage_(std::move(frames)) {}
    BoneFrames(const BoneFrames&) = default;
    BoneFrames& operator=(const BoneFrames&) = default;
    BoneFrames(BoneFrames&& other) noexcept;
    BoneFrames& operator=(BoneFrames&& other) noexcept;
    BoneFrames& operator=(std::initializer_list<BonePose> frames) { assign(frames); return *this; }
    BoneFrames& operator=(std::vector<BonePose> frames) { storage_ = std::move(frames); return *this; }

    static BoneFrames from_wld(wld::TrackFrames frames, glm::vec3 scale_multiplier = glm::vec3(1.0f));
    bool encoded() const;
    bool mapped() const;
    size_type size() const;
    bool empty() const { return size() == 0; }
    size_type capacity() const;
    size_type decoded_capacity() const;
    // Owned payload only; mapped backing is separate from model-private memory. Shared encoded owners count once.
    std::size_t owned_payload_bytes(std::unordered_set<const void*>& seen) const;
    BonePose operator[](size_type i) const;
    BonePose at(size_type i) const;
    BonePose front() const { return (*this)[0]; }
    BonePose back() const { return (*this)[size() - 1]; }
    BonePose& operator[](size_type i) { return materialize()[i]; }
    BonePose& at(size_type i);
    BonePose& front() { return materialize().front(); }
    BonePose& back() { return materialize().back(); }
    BonePose* data() { return materialize().data(); }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    const_iterator cbegin() const { return begin(); }
    const_iterator cend() const { return end(); }
    iterator begin() { return materialize().begin(); }
    iterator end() { return materialize().end(); }
    void reserve(size_type count) { materialize().reserve(count); }
    void resize(size_type count) { materialize().resize(count); }
    void resize(size_type count, const BonePose& pose) { materialize().resize(count, pose); }
    void push_back(const BonePose& pose) { materialize().push_back(pose); }
    void push_back(BonePose&& pose) { materialize().push_back(std::move(pose)); }
    template<class... Args> BonePose& emplace_back(Args&&... args) {
        return materialize().emplace_back(std::forward<Args>(args)...);
    }
    void clear() {
        if (auto* owned = std::get_if<std::vector<BonePose>>(&storage_)) owned->clear();
        else storage_.emplace<std::vector<BonePose>>();
    }
    void assign(size_type count, const BonePose& pose) { storage_ = std::vector<BonePose>(count, pose); }
    void assign(std::initializer_list<BonePose> frames) { storage_ = std::vector<BonePose>(frames); }
    template<class It> void assign(It first, It last) { storage_ = std::vector<BonePose>(first, last); }

private:
    struct WldFrames {
        wld::TrackFrames frames;
        glm::vec3 scale_multiplier{1.0f};
    };
    std::vector<BonePose>& materialize();
    std::variant<std::vector<BonePose>, WldFrames> storage_;
};

// Copies share key data. Builders detach on mutation; readers receive sampled values. WLD tracks may retain
// encoded immutable backing. Constant tracks keep their logical length so interpolation and looping stay unchanged.
class AnimationTrack {
public:
    using StorageSet = std::unordered_set<const void*>;
    AnimationTrack() = default;
    AnimationTrack(std::initializer_list<BonePose> keys);
    AnimationTrack(BoneFrames frames);
    AnimationTrack(const AnimationTrack&) = default;
    AnimationTrack& operator=(const AnimationTrack&) = default;
    AnimationTrack(AnimationTrack&& other) noexcept;
    AnimationTrack& operator=(AnimationTrack&& other) noexcept;
    static AnimationTrack from_wld(wld::TrackFrames frames, glm::vec3 scale_multiplier = glm::vec3(1.0f));
    std::size_t size() const { return count_; }
    bool empty() const { return count_ == 0; }
    bool encoded() const { return encoded_ && encoded_->encoded(); }
    bool mapped() const { return encoded_ && encoded_->mapped(); }
    std::size_t decoded_capacity() const { return keys_ ? keys_->capacity() : 0; }
    BonePose operator[](std::size_t i) const;
    BonePose front() const { return (*this)[0]; }
    BonePose back() const { return (*this)[count_ - 1]; }
    void push_back(const BonePose& key);
    void reserve(std::size_t count);
    void resize(std::size_t count);
    void clear() { keys_.reset(); encoded_.reset(); count_ = 0; encoded_constant_ = false; }
    // Stored keys can be encoded file views rather than decoded poses. Sampling uses the logical frame count.
    std::size_t stored_keys() const {
        return encoded_ ? (encoded_constant_ && count_ ? 1 : encoded_->size()) : (keys_ ? keys_->size() : 0);
    }
    const void* storage_id() const { return encoded_ ? static_cast<const void*>(encoded_.get()) : keys_.get(); }
    std::size_t storage_bytes(StorageSet& seen) const;
private:
    friend struct CharacterModel;
    std::shared_ptr<std::vector<BonePose>> keys_;
    std::shared_ptr<const BoneFrames> encoded_;
    std::size_t count_ = 0;
    bool encoded_constant_ = false;
    std::vector<BonePose>& writable();
    void compact();
    std::uint64_t hash() const;
    bool share_if_equal(const AnimationTrack& other);
};

// A part of an M2 creature (assets/m2/m2_creatures.h) whose colour, alpha or texture motion a clip changes from the
// stand's, by its material's animation (Material::animation, the same object in every mesh dressed from the model).
// A spawn playing the clip draws the part as the animation gives it on the clip's M2 sequence at the clip's time
// (MaterialAnimation::sample_in, clip_source_time_ms), and not at all under the cut (render/actor_renderer.cpp
// prepare): CM2Model::AnimateMT @0x0082F0F0 animates a batch's colour, alpha and texture transform on the sequence
// the model plays.
struct ClipPartLook {
    const MaterialAnimation* animation = nullptr;
};

struct AnimationClip {
    static constexpr float kMsPerSecond = 1000.0f;
    std::uint32_t frame_ms = 100;  // 0x13 frame time; 100 ms when the tracks give none
    std::uint32_t frame_count = 1; // longest track
    // The clip's own period in ms, when the file gives one (an EQG clip's last key time). nullopt: frame_count x
    // frame_ms. An explicit 0 is a real (single-key) period, not "no duration".
    std::optional<std::uint32_t> duration_ms;
    // An animation pack's clip settings (its manifest's [clip <name>]): loop or play once whatever the slot does,
    // and a rate multiplier. Unset for the game's own clips but their pack_game copies.
    std::optional<bool> pack_loop;
    float pack_speed = 1.0f;
    bool from_pack = false; // read from an animation pack (assets/animation_packs.h)
    // A copy of the model's own clip a pack's [clip game:<code>] gives settings, kept as "game:<code>": it plays at
    // the game's rates (the styled female's doubled attacks too), times its pack_speed.
    bool pack_game = false;
    // The time of each frame in ms, when the frames are not evenly spaced: an EQG clip's last frame sits at the
    // .ani's last key time, not on the resampled grid. Empty: frame i is at i x frame_ms.
    std::vector<std::uint32_t> frame_times_ms;
    // One key list per bone, at least one key each. Bones the clip does not
    // animate hold their rest pose.
    std::vector<AnimationTrack> tracks;
    bool borrowed = false; // taken from the animation donor model
    // An M2 creature's parts whose look this clip changes from the stand's; empty for every other model.
    std::vector<ClipPartLook> part_looks;
    // An M2 creature's: the M2 sequence the clip was sampled from, and whether backwards (its emitters' tracks play
    // it: MeshGlow::spawn_bones). -1 for every other model.
    std::int32_t source_sequence = -1;
    bool source_backwards = false;
    // An M2 creature's walk, run or swim (m2_locomotion_animation): how far it carries the model in a second at rate
    // 1, in EQ units at an actor scale of 1 (the M2 sequence's move speed x the conversion's scale). 0 for every
    // other clip: EQ's own rate rule plays it (game::own_stride_rate).
    float move_speed = 0.0f;
    // An M2 creature's: the cross-fade into it from another of the creature's clips, in ms (its M2 sequence's blend
    // time; 0: none), as render::GroupTrack::start fades. -1 for every other clip: EQ's cross-fade times.
    std::int32_t blend_ms = -1;

    float duration_seconds() const { return static_cast<float>(length_ms()) / kMsPerSecond; }
    // The clip's length in ms: its own period when the file gives one, else frame_count x frame_ms.
    std::uint32_t length_ms() const { return duration_ms.value_or(frame_count * frame_ms); }
};

// The ms into `clip` that `seconds` is: wrapped by its length when `loop`, else held at its end (a corpse's last
// frame).
float clip_time_ms(const AnimationClip& clip, float seconds, bool loop);
// The ms into its M2 sequence (AnimationClip::source_sequence) that `seconds` into `clip` is: counted back from the
// end for a clip played backwards.
std::uint32_t clip_source_time_ms(const AnimationClip& clip, float seconds, bool loop);
// The M2 sequence a spawn blends out of: `previous` (an M2 creature's clip, faded out) at `seconds`, weighing 1 -
// `weight`, `weight` the weight of the clip that plays now. nullopt for a clip of no M2 sequence, or none left.
std::optional<SequenceBlend> clip_blend_from(const AnimationClip* previous, float seconds, bool loop, float weight);

// The clip's length in ms as the original's virtual getter returns it (0x406740's crouch window, CalcAnimLength):
// the .ani's last key time, not the resampled grid's end.
inline std::uint32_t clip_length_ms(const AnimationClip& clip) { return clip.length_ms(); }

// WLD vertices follow one bone (weights {1, 0, 0, 0}) and are stored in
// that bone's space; EQG vertices blend up to four bones and are stored in
// model (bind) space, so their bones carry inverse bind matrices.
struct SkinnedVertex {
    glm::vec3 position{0.0f};
    glm::vec3 normal{0.0f, 0.0f, 1.0f};
    glm::vec2 uv{0.0f};
    std::array<std::uint16_t, 4> bones{};
    glm::vec4 weights{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec2 uv2{0.0f}; // EQG v3's second texture coordinates
    // The texture's u direction in the vertex's own skin space, w its handedness there (assets/mesh_tangents.h;
    // add_character_tangents); all 0: none, the shaders' per-pixel frame.
    glm::vec4 tangent{0.0f};
};

// Geometry of a model in one appearance (armour textures, head and robe
// meshes, held items). Bones are the model's.
// An always-on actor emitter (assets/model_points.h ModelEmitter) of a
// dressed mesh: the body's own or a held item's, hanging from `bone` (a bone
// of the model; its frame) through `local` (the model point's matrix, in that
// frame).
struct ObjectAnimation;

struct MeshEmitter {
    MeshEmitter() = default;
    MeshEmitter(int at, const glm::mat4& transform, const ModelEmitter& entry, std::string code,
                std::shared_ptr<const EmitterDefinition> definition = {})
        : bone(at), local(transform), emitter(entry), model_code(std::move(code)), cloud(std::move(definition)) {}
    int bone = -1;
    glm::mat4 local{1.0f};
    std::uint32_t held_item = 0; // IT number on the hand bone, zero for the body and helm
    ModelEmitter emitter;
    std::string model_code; // the point-owning model's moddat.ini PESFactor
    // A classic skeleton's 0x34 cloud, converted through wld_particles. Shared by the model and its dressed meshes;
    // null for an EQG .prt entry, whose emitter index addresses actoremittersnew.edd.
    std::shared_ptr<const EmitterDefinition> cloud{};
    // A held WLD skeleton's directly authored default tracks. Its sampled motion precedes the baked rest matrix
    // in `local`; named character clips are not selected for an attached item.
    std::shared_ptr<const ObjectAnimation> cloud_animation{};
    std::uint32_t cloud_animation_node = 0;
    bool secondary = false;
    bool head = false;
    bool operator==(const MeshEmitter&) const = default;
};

// How an EQ item sits at one of a model's hand points (an M2 creature's: a [race n] block's grip keys,
// docs/m2-models.md "Grips"): EQ's items are made for EQ's grip bones, an M2 hand's attachment has a place and its
// bone's own axes.
// Moved `offset` (in the point's frame; the model's units: EQ's at an actor scale of 1), then turned `turn` degrees
// about the point's up axis (z), `tilt` about its left (y) and `roll` about its forward (x), as an item override's
// turn, tilt and roll are.
struct HandGrip {
    float turn = 0.0f, tilt = 0.0f, roll = 0.0f;
    glm::vec3 offset{0.0f};
    bool operator==(const HandGrip&) const = default;
};
// A model's hand points, in this order: ARMR_WEAP (an M2's attachment 1), ARML_WEAP (2), ARML_SHLD (0).
inline constexpr std::size_t kGripRight = 0, kGripLeft = 1, kGripShield = 2;
using HandGrips = std::array<HandGrip, 3>;
// A hand point's pose in its bone's frame: at `at`, moved and turned by `grip`.
BonePose hand_grip_pose(const glm::vec3& at, const HandGrip& grip);
// The part of a model's code that tells its grips: empty for none, else "G" and a number, the same for the same grips.
std::string hand_grips_code(const HandGrips& grips);

// An M2 creature's bone that moves apart from its clip (assets/m2/m2_creatures.h): its translation, rotation or
// scale on a global sequence, a loop of its own clock (the scene's, not the clip's), sampled every step_ms over the
// loop; and whether it is a billboard, turned to face the camera. m2_creature_compose poses it.
struct LiveBone {
    template <class T>
    struct Loop {
        std::uint32_t loop_ms = 0, step_ms = 0;
        std::vector<T> values; // empty: the clip's
    };
    std::uint32_t bone = 0;
    std::uint32_t billboard = 0; // the M2 bone's flags 0x78: 8 spherical, 16, 32, 64 about x, y, z; 0 none
    glm::vec3 pivot{0.0f};       // in the model's units
    Loop<glm::vec3> translation; // the M2 track's value, in the model's units
    Loop<glm::quat> rotation;
    Loop<glm::vec3> scale;
};

// A held item's glow (assets/item_model_hooks.h ItemGlow, an extension's): a model played over and over, hanging from
// `bone` (the bone the item is held by; its frame is the item's own space) through `local`.
struct MeshGlow {
    int bone = -1;
    glm::mat4 local{1.0f};
    std::uint32_t held_item = 0; // different items can use the same glow on the same hand
    std::string model;
    float scale = 1.0f;
    bool own = false; // the item's own model's particles and ribbons (ItemGlow::own)
    // The model's own M2 (an M2 creature's, assets/m2/m2_creatures.h): its emitters and ribbons on the spawn's drawn
    // bones (the model's first bones are the M2's, in order), its tracks on the M2 sequence the spawn's clip was made
    // of (AnimationClip::source_sequence); `scale` is the conversion's, M2 units to the model's. `bone` and `local`
    // are unused (game::EffectRun::set_spawn_pose).
    bool spawn_bones = false;
    bool secondary = false;
    bool head = false;
    bool operator==(const MeshGlow&) const = default;
};

// A number no other mesh or model made in this run has, so a mesh freed and another made at its address are told
// apart (app/actor_emitters.h keys an actor's emitters by it, SpellPoints a model's points). A copy is another mesh
// and gets a new one; a move keeps it and leaves the source a new one.
class MeshSerial {
public:
    MeshSerial() : value_(next()) {}
    MeshSerial(const MeshSerial&) : value_(next()) {}
    MeshSerial& operator=(const MeshSerial& o) {
        if (this != &o) value_ = next();
        return *this;
    }
    MeshSerial(MeshSerial&& o) noexcept : value_(o.value_) { o.value_ = next(); }
    MeshSerial& operator=(MeshSerial&& o) noexcept {
        if (this != &o) {
            value_ = o.value_;
            o.value_ = next();
        }
        return *this;
    }
    std::uint64_t value() const { return value_; }

private:
    static std::uint64_t next() noexcept;
    std::uint64_t value_;
};

enum class AttachmentSlot : std::uint8_t { Body, Primary, Secondary, Head };

struct CharacterMesh {
    struct SkinBinding {
        std::uint16_t host_bone = 0;
        glm::mat4 local{1.0f};
    };
    // A held item's own moving bones (ItemBones): skin_bindings[first ..] are its bones, one each, all hanging from
    // the hand's bone through the same `local` (the item's space into the hand bone's vertex space). Posed, each is
    // that, then `place` (the item's model space to its space), the bone's pose, and `place`'s inverse, so the item's
    // vertices keep their placed positions; at rest the pose is none and the binding as it stands.
    struct PosedBones {
        std::shared_ptr<const BonePoser> poser;
        std::uint32_t first = 0;
        glm::mat4 place{1.0f}, place_inverse{1.0f};
    };
    // What append_skin_bones poses PosedBones with: the scene clock (ms), the camera (the world to the eye; null:
    // nothing turns to face it) and the instance (the model's space to the world).
    struct PoseClock {
        std::uint64_t time_ms = 0;
        const glm::mat4* camera_view = nullptr;
        glm::mat4 instance{1.0f};
    };
    MeshSerial serial;
    // Attachment palette entries after the model's own bones. A WLD host's
    // raw bone matrix needs a separate inverse bind for each EQG influence.
    std::vector<SkinBinding> skin_bindings;
    std::vector<PosedBones> posed;
    // Appends skin_bindings' entries to `bones` (the model's skinned palette). With `clock`, posed bones are posed at
    // its time; without, at rest. False when a binding's host is past the palette.
    bool append_skin_bones(std::vector<glm::mat4>& bones, const PoseClock* clock = nullptr) const;
    std::vector<MeshEmitter> emitters;
    std::vector<MeshGlow> glows; // drawn by app::ActorGlows
    std::vector<SkinnedVertex> vertices;
    std::vector<std::uint32_t> indices; // triangle list
    std::vector<MeshPart> parts;
    std::vector<Material> materials;
    // Per material: tint 0xAARRGGBB multiplied into the texture (a zero
    // high byte = none).
    std::vector<std::uint32_t> tints;
    // How far equipment can reach in the model's clips, found once when dressed. Zero without attachments.
    float held_reach = 0.0f;
    std::uint32_t first_held_vertex = 0; // attached geometry follows the body vertices
    // The index range of each separately attached item, and its box in the host bone's frame. A moving item
    // uses its rest box so its own animation does not keep switching the camera fade on and off.
    struct Attachment {
        AttachmentSlot slot = AttachmentSlot::Body;
        int bone = -1;
        glm::vec3 lo{0.0f}, hi{0.0f};
        std::uint32_t first_index = 0, index_count = 0;
    };
    std::array<Attachment, 3> attachments{};
    AttachmentSlot attachment_slot(std::uint32_t index) const {
        for (const auto& a : attachments)
            if (index >= a.first_index && index - a.first_index < a.index_count) return a.slot;
        return AttachmentSlot::Body;
    }
    std::size_t retained_bytes(std::unordered_set<const EmitterDefinition*>* shared_clouds = nullptr,
                              std::unordered_set<const ObjectAnimation*>* shared_animations = nullptr) const;
};

// What a spawn holds, as an animation pack's `style=` condition reads it (docs/research/animation-packs.md "Weapon
// styles"): one bit each; the two-handed kinds (2S, 2B, 2P) are not told apart yet and read as 2H.
enum PackStyle : std::uint8_t {
    kPackStyleNone = 1,
    kPackStyle1H = 2,
    kPackStyle2H = 4,
    kPackStyleDW = 8,
    kPackStyleSH = 16,
    kPackStyleAll = 31,
};

// The kind of a held weapon, as an animation pack's `weapon=` condition reads it: one bit each (Other: a held item
// of no listed kind, a bow or a hand-to-hand weapon say).
enum PackWeapon : std::uint8_t {
    kPackWeapon1HS = 1,
    kPackWeapon2HS = 2,
    kPackWeapon1HP = 4,
    kPackWeapon1HB = 8,
    kPackWeapon2HB = 16,
    kPackWeapon2HP = 32,
    kPackWeaponOther = 64,
};
// A hand's item type for pack_weapons: an EQEmu ItemType, or one of these (game::kHeldNothing / kHeldUnknown).
inline constexpr std::uint8_t kPackHandNothing = 0xfe, kPackHandUnknown = 0xff;

// A manifest's [set <name>]: how successive plays of a slot vary (docs/research/animation-packs.md "Variety").
// What is read so far: `single` (one animation, `pick` or `sequence`), `combo` (one animation or `pick`, played
// whole on the play that starts it) and `combo_every` (a number or a range).
struct PackSet {
    enum class Mode : std::uint8_t { One, Pick, Sequence };
    Mode single_mode = Mode::One;
    std::vector<std::string> single;
    bool combo_pick = false;
    std::vector<std::string> combo;
    std::uint32_t combo_every_min = 0, combo_every_max = 0; // single plays between combos; 0: no combo
};

// Chooses which animation of a set a spawn's current play of a slot is: one per play, the same however often it
// is asked during that play (render/actor_packs.h SpawnPackPlays keeps each spawn's counts, for either renderer).
class PackChooser {
public:
    virtual ~PackChooser() = default;
    virtual const std::string* choose(std::string_view slot, const PackSet& set) const = 0;
};

// A spawn's state as a pack's rules read it.
struct PackState {
    std::uint8_t style = kPackStyleNone; // one PackStyle bit
    bool combat = false;                 // aggressive (the player-state flags the EQG ready stance reads)
    std::uint8_t class_id = 0;           // the spawn's class (1 warrior .. 16 berserker)
    const PackChooser* chooser = nullptr; // for sets; none: a set plays its first single animation
    std::uint8_t weapons = 0;            // PackWeapon bits of the weapons held (a shield is not one)
    bool weapons_known = false;          // at least one weapon is held, and every held one's kind is known
};
// Sets `state`'s weapons from each hand's item type (an ItemType, kPackHandNothing or kPackHandUnknown).
void set_pack_weapons(PackState& state, std::uint8_t primary, std::uint8_t secondary);

// A manifest's name for the model's own clip of a code (`-> game:L01`, `[clip game:L01]`), and the name its copy with
// a pack's settings is kept under in CharacterModel::clips (AnimationClip::pack_game).
inline constexpr std::string_view kPackGamePrefix = "game:";
// A manifest's name for one of its [set <name>] sections (`-> set:OneHandSwings`).
inline constexpr std::string_view kPackSetPrefix = "set:";

// One `when ... -> clip` line of a pack's manifest (default: every style, either combat state, any class).
struct PackRule {
    std::uint8_t styles = kPackStyleAll; // PackStyle bits it matches
    bool combat_only = false;            // `combat`
    std::vector<std::uint8_t> classes;   // `class=WAR,PAL`: class ids; empty: any
    // `weapon=1HS,1HP`: PackWeapon bits; it matches only when every weapon held is known and of those kinds (an
    // unknown one does not match, so a rule below it plays). 0: any.
    std::uint8_t weapons = 0;
    std::string clip;                    // an animation name, "game:<code>" (the model's own clip) or "set:<name>"
};

struct CharacterModel {
    std::string code;   // "HUM"
    std::string source; // archive and WLD the actor came from
    std::vector<std::string> bone_names; // the nodes' 0x13 track names
    std::vector<std::int32_t> parents;   // -1 for a root
    std::vector<std::uint32_t> order;    // parents before children
    std::vector<SkinnedVertex> vertices;
    std::vector<std::uint32_t> indices;  // triangle list
    std::vector<MeshPart> parts;
    std::vector<Material> materials;
    // Clip code -> clip. "" is the rest pose (one frame).
    std::map<std::string, AnimationClip, std::less<>> clips;
    // A generated seated pose for compatible classic models. It has no animation code in the game files.
    std::optional<AnimationClip> classic_riding_pose;
    // EQG models: classic codes answered by a track of `clips` (eqg_character::classic_aliases: "C05" ->
    // "SLPR_BA_1"); clip() follows them.
    std::map<std::string, std::string, std::less<>> clip_aliases;
    // Models with a tunic point (InitAnimationTracks' +0x34, the Luclin ones): code -> its variant B ("P01" ->
    // "P01B"), the track of holding column 1. PlayerClient_UpdateHoldingAnimation gives a spawn holding anything
    // a column from 1 to 7, and 0x4b1210 takes column 1 for those the model has no variant of (no model ships
    // C..H); with nothing held it plays column 0, `clips` as they are. clip(code, true) follows these.
    std::map<std::string, std::string, std::less<>> held_aliases;
    std::string animation_donor; // model whose clips fill in missing ones, or empty
    // Animation packs (assets/animation_packs.h): each slot's manifest rules, tried in order when the slot plays
    // (clip(code, holding, PackState)). The clips they name are in `clips` under their own names.
    std::map<std::string, std::vector<PackRule>, std::less<>> pack_rules;
    std::map<std::string, PackSet, std::less<>> pack_sets; // the sets the rules name, by name
    // The model's own clip of each code a pack replaced outright (an animation named by a clip code, and the held
    // take it covers), or none where the model had none: what clip() gives while the packs are switched off
    // (assets::animation_packs_enabled, /debug_anipack).
    std::map<std::string, std::optional<AnimationClip>, std::less<>> pack_originals;
    // EQG models: the bind pose's inverse per bone (vertices are in bind
    // space). Empty for WLD models, whose vertices are in bone space.
    std::vector<glm::mat4> inverse_bind;
    bool eqg = false;
    // An M2 creature's neck and head for head tracking (render/head_look.h), from its key bones
    // (assets::m2_head_look_bones); -1: none, and on every other model, whose neck and head are found by their names.
    std::int32_t key_neck = -1, key_head = -1;
    // Their joints, in the model's units: the bone's model-space matrix turns this point (an M2 bone's pivot) to
    // where the joint is posed. A WLD or EQG bone's joint is its matrix's origin, which these zeros give.
    glm::vec3 key_neck_at{0.0f}, key_head_at{0.0f};
    // EQG models: the moddat.ini code whose ROffset lowers the root (game/spawn_heights.h eqg_root_drop), when it is
    // not `code`: an extension's model drawn for a race (assets/actor_model_hooks.h) takes the race's EQ model's.
    std::string root_offset_code;
    bool luclin = false; // from a Luclin player-model archive (global<code>_chr)
    // The model has a TUNIC_POINT dag: InitAnimationTracks @0x407800's +0x34, which 0x4afc90 reads as its
    // new_model flag (D05 and a styled model's gender-1 animations 2 / 4 play at twice the rate).
    bool tunic_point = false;
    // Rest-pose bounds in model space (Z up, the front faces +X).
    glm::vec3 bounds_min{0.0f};
    glm::vec3 bounds_max{0.0f};
    // Some WLD rigs lift the entire body above the rest pose to hover. Keep a stable name height and
    // a reach across animations for these rigs, separate from the rest box and the file's radius.
    struct HoverBounds {
        float top, reach;
    };
    std::optional<HoverBounds> hover;
    float standing_top() const { return hover ? hover->top : bounds_max.z; }
    void measure_wld_bounds();
    // The skeleton's bounding radius (WLD 0x10 flag 2), unscaled; 0 when the
    // file gives none. The actor's GetBoundingRadius is this x its scale.
    float bounding_radius = 0.0f;
    // Actor role 6 resolves the authored <code>_BLD_DAG, independently of its track name.
    int blood_bone = -1;
    int name_bone = -1; // authored actor role 0, independent of spell points
    // EQG models: the named points of `<code>.pts` beside the mesh (spell
    // points, assets/model_points.h). WLD models build theirs from the bone
    // names (assets::wld_model_points), so this stays empty for them.
    std::vector<ModelPoint> points;
    // EQG models: `<code>.prt`'s actor emitters on those points.
    std::vector<ModelEmitter> emitters;
    // Classic skeleton clouds remain on their authored bones, so animations move their origins and axes too.
    std::vector<MeshEmitter> clouds;
    // An extension's glows on the model itself (an M2 creature's own emitters: MeshGlow::spawn_bones), put in every
    // mesh made of it, before its held items' own.
    std::vector<MeshGlow> glows;
    // An M2 creature's bones on global sequences or billboards, by bone (m2_creature_compose); empty for every other
    // model.
    std::vector<LiveBone> live_bones;
    // The extension's look this model is (an M2 creature's CreatureDisplayInfo row), and the scale and skins (the
    // files in place of the look's own; empty: its own) its race's block gives it: what /debug_m2_creature_change
    // prints for the block. 0: none.
    std::int32_t look = 0;
    float look_scale = 1.0f;
    float look_held_scale = 1.0f; // the block's held_scale (held_scale below is it times the creature's own scale)
    std::array<std::string, 3> look_skins;
    // How much bigger than EQ's own size the items it holds are drawn: an M2 creature's own scale (its look's x its
    // race block's scale x its held_scale), so an item keeps its size in the creature's hand whatever size the creature is drawn at; 1 for
    // every other model.
    float held_scale = 1.0f;
    // An M2 creature's hand points (kGripRight, kGripLeft, kGripShield): each bone, -1 for none; its place in its
    // bone's frame before its grip; and the grips every clip poses them in (with_grips).
    std::array<std::int32_t, 3> grip_bones{-1, -1, -1};
    std::array<glm::vec3, 3> grip_places{};
    HandGrips grips{};
    MeshSerial serial; // tells this model from one later made at its address (SpellPoints keys by it)
    // Grows when a pack reload changes the clips of this built model in place (assets::merge_pack_reload), so what was
    // measured from a clip is measured again (render::HeadLookRig).
    std::uint32_t clip_revision = 0;

    const AnimationClip* clip(std::string_view code) const;
    // The clip a spawn plays for `code`, `holding` when PlayerClient_UpdateHoldingAnimation gives it a column other
    // than 0: its variant B when the model has one (held_aliases), else clip(code), as 0x4b1210 falls back.
    const AnimationClip* clip(std::string_view code, bool holding) const;
    // The same, the model's own clip as it was before any pack replaced it (pack_originals), whether or not the packs
    // are switched on: what a manifest's `game:<code>` plays. Null when the model has none of the code.
    const AnimationClip* own_clip(std::string_view code, bool holding) const;
    // The same for a spawn in `state`: a slot a pack's manifest gives rules plays the first rule's clip that
    // matches (its `game:` target: the model's own clip of that code, or its "game:<code>" copy where the pack gives
    // that clip settings); else clip(code, holding). With the packs
    // switched off (assets::animation_packs_enabled) the rules are passed over and clip() gives pack_originals.
    const AnimationClip* clip(std::string_view code, bool holding, const PackState& state) const;
    // First of the codes that exists, else the rest pose.
    const AnimationClip& first_clip(std::initializer_list<std::string_view> codes, bool holding = false) const;
    // The WLD rider's authored run or idle animation, with a seated pose for classic player models that lack it.
    const AnimationClip& riding_clip(bool running, bool holding = false) const;

    // Local bone poses at a time; frames are interpolated (slerp / lerp).
    // Looping clips wrap, others hold their last frame.
    void sample_local(const AnimationClip& clip, float time_seconds, bool loop, std::vector<BonePose>& out) const;
    // Model-space bone matrices from local poses.
    void compose(std::span<const BonePose> local, std::vector<glm::mat4>& out) const;
    void sample(const AnimationClip& clip, float time_seconds, bool loop, std::vector<glm::mat4>& out) const;
    // Skinning matrices from model-space bone matrices (× inverse bind).
    void skin(std::vector<glm::mat4>& bones) const;
    // The bone named <code><suffix> (e.g. "R_POINT_TRACK"), else any bone
    // named <3 letters><suffix>, else -1.
    int find_bone(std::string_view suffix) const;
    // CHierarchicalModel::FindBoneByName @0x10047b50 for "<code><name>_DAG": a
    // name ending in DAG is compared on its first strlen - 3 characters, so
    // the first bone starting with "<code><name>_" wins. Falls back to the
    // same name after any three-letter code (a borrowed skeleton).
    int find_bone_prefix(std::string_view name) const;
    // PlayerClient_AttachRiderToMount's dag 0xe on a mount's model (SetBone +0x19c, in this order: "CHEST03_MOUNT01",
    // "<rider code>_MOUNT01", then, when neither is set, "<code>RIDER_DAG"): the exact "<rider code>_MOUNT01", else
    // the exact "CHEST03_MOUNT01" (SetBone @0x10041140 keeps the dag's bone when a name is not found), else
    // find_bone_prefix("RIDER"); -1 when it has none.
    int mount_point_bone(std::string_view rider_code) const;
    // The model's default geometry as a mesh.
    CharacterMesh default_mesh() const;
    struct MemoryBreakdown {
        std::size_t animation_bytes = 0, geometry_bytes = 0, other_bytes = 0;
        std::size_t total() const { return animation_bytes + geometry_bytes + other_bytes; }
    };
    // Shares identical tracks within this model. Copied clips/models already share keys by copy-on-write.
    void compact_animations();
    // Animation includes clips, aliases and skeleton arrays; geometry includes materials. Other includes the
    // object, identifying strings, points and emitters. Uses owned payload sizes with no allocator overhead.
    // A shared set counts track payloads once across multiple models in a cache snapshot.
    MemoryBreakdown memory_breakdown(AnimationTrack::StorageSet* shared_tracks = nullptr,
                                    std::unordered_set<const EmitterDefinition*>* shared_clouds = nullptr,
                                    std::unordered_set<const ObjectAnimation*>* shared_animations = nullptr) const;
    std::size_t retained_bytes() const; // estimate: object and owned payload sizes, excluding allocator overhead
};

// `model` with its hand points in `grips` (every clip's pose of them, its grips, and its code's grip part), for trying
// a grip on a spawn in game (/debug_m2_creature_grip). A model without hand points comes back as it was.
CharacterModel with_grips(const CharacterModel& model, const HandGrips& grips);

// A skeleton built without a body: no supported mesh of its own and no cloud (race 127's IVM). It is kept for the
// items it holds; before those were dressed onto it, it was not built at all.
bool bodiless_skeleton(const CharacterModel& model);
// Bounds of a dressed mesh in model space in the model's rest pose: its vertices skinned as the renderer skins them
// (the inverse bind for EQG, the mesh's skin bindings), its emitters at their bones' frames. A skeleton without a
// supported body mesh (race 127's IVM) has its held items here; its own bounds are empty. False when the mesh has
// neither vertices nor emitters.
// `clip`: the pose to take instead of the rest pose, at its first frame.
bool dressed_bounds(const CharacterModel& model, const CharacterMesh& mesh, glm::vec3& lo, glm::vec3& hi,
                    const AnimationClip* clip = nullptr);
// The mesh's tangents (assets/mesh_tangents.h, docs/graphics.md "Mesh tangents"), into each vertex's `tangent`: worked
// out in the model's rest pose, the vertices skinned as the renderer skins them (so a triangle across two WLD bones
// is measured whole), then turned back into each vertex's skin space, the handedness with it, so actor.vert skins
// them as it skins the normals. Does nothing with display.mesh_tangents off.
void add_character_tangents(const CharacterModel& model, CharacterMesh& mesh);
// How far from the model origin a dressed mesh's vertices and emitters can be in any pose the model's clips sample,
// blended or layered: each bone's origin reaches its parent's plus its longest key translation stretched by the
// parent's largest scale. A conservative radius for a moving actor, found without posing it.
float dressed_reach(const CharacterModel& model, const CharacterMesh& mesh);

// An archive with validated WLD resource indices; full WLD payloads materialize on first use.
struct CharacterArchive {
    std::shared_ptr<const PfsArchive> archive;
    std::vector<wld::WldFile> wlds;
    // Opened as the original opens the Luclin player models and GlobalLoad.txt lines whose fourth FLAGS letter is
    // 'T' (long_track_archives): a track of more than 15 keys plays at half its interval (EQGraphicsDX9 0x1001b26e).
    bool halves_long_tracks = false;

    // Storage accounting. archive_bytes() is the archive file's size: file-backed bytes live in the page cache and
    // are shared, owned_bytes() of it is in private heap. parsed_bytes() estimates the WLD data itself, which is
    // private; scoped model construction releases decoded payloads, keeping the resource index.
    std::size_t archive_bytes() const;
    std::size_t owned_bytes() const;
    std::size_t parsed_bytes() const;
};

// Opens and parses a character archive; nullptr when the file does not exist.
// Throws std::runtime_error when it is malformed.
std::shared_ptr<const CharacterArchive> load_character_archive(const GameDir& game, std::string_view file,
                                                               bool halves_long_tracks = false);

// The classic character archives the original client loads at start-up, in
// load order: GlobalLoad.txt's _chr entries (phases 1-4), global5/7_chr,
// then Resources/GlobalLoad_chr.txt's S3D entries. EQG entries are skipped.
// Also the equipment archives (GlobalLoad.txt flag E: gequip*, IT models)
// and the extended armour textures global17..23_amr. With `luclin`, the
// Luclin player-model archives enabled in Hailstone load after phase 2.
std::vector<std::string> global_character_archives(const GameDir& game, bool luclin = false);
// The resource level each global archive loads at, by its file name (as
// global_character_archives lists it): a GlobalLoad.txt line whose FLAGS start
// with 'T' loads at 0, otherwise at 2 (CDisplay::InitWorld @0x492093); every
// other global archive (Luclin, global5/7, _amr, GlobalLoad_chr.txt) at 0.
std::unordered_map<std::string, int> global_archive_levels(const GameDir& game);
// The global archives whose long tracks play at half their interval (CharacterArchive::halves_long_tracks), by file
// name as global_character_archives lists them: the load request's byte +0xe, which reaches the archive's loader
// byte +0x30 (CS3DFile::Open 0x100c0470). CDisplay::InitWorld sets it for a GlobalLoad.txt line whose fourth FLAGS
// letter is 'T' (@0x492063) and for the Luclin player models' global<code>_chr2 and _chr (@0x492507, @0x492597:
// 0x1010000); the classic global_chr, the armor, Global NPC Models (global5/7_chr) and zone _chr loads leave it 0.
std::unordered_set<std::string> long_track_archives(const GameDir& game, bool luclin = false);
// The Luclin player-model archives the shared settings enable
// (global<code>_chr2.s3d, global<code>_chr.s3d), in the client's race order.
std::vector<std::string> luclin_character_archives(const GameDir& game);
// The zone's own character archives: <zone>_chr2, <zone>2_chr, <zone>_chr and
// the S3D entries of <zone>_chr.txt.
std::vector<std::string> zone_character_archives(const GameDir& game, std::string_view zone);
// Whether a "code,file" line of a _chr.txt names an S3D (file.s3d) rather than
// an EQG: RoF2's rule, the code and file differ in their first three letters;
// the live client's lists also name S3Ds that share them ("kob,kob_chr"), so
// such a file is an S3D when file.s3d exists.
bool chr_txt_entry_is_s3d(const GameDir& game, std::string_view code, std::string_view file);

class EqgCharacterStore;
class ModelArchiveStore;
class SharedCharacterCache;

// The names a build looked up in a CharacterLibrary's tables (actors, meshes, tracks, files ...), each as its table's
// letter and the name: what the result depends on. While one is alive on a thread, every lookup on that thread is
// added to it; when it ends its names join the one alive before it (a model built inside a dress counts for both).
// A cached result hands its names on in the same way. SharedCharacterCache keeps results from the global archives
// between zones by them: a zone's own archives that define none of the names cannot change the result.
class CharacterLookups {
public:
    using Names = std::shared_ptr<const std::vector<std::string>>;
    CharacterLookups();
    ~CharacterLookups();
    CharacterLookups(const CharacterLookups&) = delete;
    CharacterLookups& operator=(const CharacterLookups&) = delete;
    // The names so far, sorted.
    Names names() const;
    static bool active();
    static void note(char table, std::string_view name);
    static void note(const Names& names);

private:
    void note_one(char table, std::string_view name);
    // Lookups by the host and the scene module share the same per-thread chain.
    static constinit thread_local CharacterLookups* current_;
    CharacterLookups* parent_;
    std::unordered_set<std::string> names_;
};

// Resources/npct.ini, itmt.ini, NewArmorTagData.txt, NewArmorAdjData.txt,
// PlayerCustomization.txt and the initial ActorNewArmorFilter.
std::shared_ptr<const game::AppearanceData> load_appearance_data(const GameDir& game);

namespace detail {
inline constexpr int kMaxResourceLevel = 7;
struct TrackLoc {
    const wld::WldFile* wld = nullptr;
    wld::TrackRef ref{};
    bool halves_long = false; // its archive's CharacterArchive::halves_long_tracks
    // The resource levels the name has a definition at, one bit each.
    std::uint8_t levels = 0;
};
struct FragmentLoc {
    const wld::WldFile* first = nullptr;
    wld::Ref ref = 0;
    // The resource levels the name has a definition at, one bit each.
    std::uint8_t levels = 0;
    const wld::Fragment* fragment() const { return first ? first->at(ref) : nullptr; }
};
static_assert(sizeof(void*) != 8 || (sizeof(TrackLoc) == 24 && sizeof(FragmentLoc) == 16));

// A clip's code, "L01", or with a Luclin take's fourth letter, "C01A".
struct ClipCode {
    std::array<char, 4> letters{}; // the fourth is 0 for a code of three
    ClipCode() = default;
    explicit ClipCode(std::string_view code) {
        std::copy_n(code.begin(), std::min(code.size(), letters.size()), letters.begin());
    }
    std::string_view view() const { return {letters.data(), letters[3] ? std::size_t{4} : std::size_t{3}}; }
    bool operator==(const ClipCode&) const = default;
};

// CharacterLibrary's name tables over a list of archives, built archive by archive in load order (see
// kZoneResourceLevel for how a name's definitions resolve).
struct CharacterTables {
    // "HUM" -> the WLD and positive actor reference; no decoded fragment is pinned by indexing.
    std::unordered_map<std::string, FragmentLoc> actors;
    // These exact names belong to the retained immutable WLDs, like TrackLoc's pointers.
    std::unordered_map<std::string_view, TrackLoc> tracks;
    // Every actor definition by WLD and code, not only the one found ("WOL" in wol_v2_chr.wld -> its actor).
    std::map<std::pair<const wld::WldFile*, std::string>, FragmentLoc> actor_wlds;
    // Bone track name -> clip codes that animate it ("HUMPE_TRACK" -> L01, P01 ...).
    std::unordered_map<std::string, std::vector<ClipCode>> clips_by_bone;
    std::unordered_map<std::string, std::size_t> files; // lower-case name -> archive index
    // "HUMHE01_DMSPRITEDEF" -> the mesh fragment.
    std::unordered_map<std::string, FragmentLoc> meshes;
    // Materials of the Luclin model and armour WLDs ("HUMCH0101_MDF").
    std::unordered_map<std::string, FragmentLoc> luclin_materials;
    // Material definitions of the other archives, by the same name. A Luclin body variant some models only
    // have as a classic definition (HAMLG0303_MDF is in global_chr, not globalham_chr) still resolves through
    // these, as the graphics DLL's by-name material resources do; consulted only on a miss above.
    std::unordered_map<std::string, FragmentLoc> other_materials;
    std::unordered_map<std::string, FragmentLoc> luclin_parts; // "IT1012"

    // Adds the archive at `index` of the library's list, at resource `level`. With `base`, these tables go on from
    // base's (base's archives come first and these hold only what the new archives add or change): a name takes
    // its level bits and clip list from there. With `names`, every name the archive defines is put in it, as
    // CharacterLookups notes them.
    void add(const CharacterArchive& archive, std::size_t index, int level, const CharacterTables* base,
             std::unordered_set<std::string>* names);
};

// A table seen through a library: `first`, then `second` (either may be null); every lookup is noted
// (CharacterLookups) as `Table` and the name.
template <char Table, class Map>
class TableView {
public:
    using key_type = typename Map::key_type;
    using mapped_type = typename Map::mapped_type;
    TableView(const Map* first, const Map* second) : first_(first), second_(second) {}
    const mapped_type* find(const key_type& k) const {
        note(k);
        for (const Map* m : {first_, second_})
            if (m)
                if (auto it = m->find(k); it != m->end()) return &it->second;
        return nullptr;
    }
    bool contains(const key_type& k) const { return find(k) != nullptr; }

private:
    static void note(std::string_view k) { CharacterLookups::note(Table, k); }
    template <class P>
    static void note(const std::pair<P, std::string>& k) { CharacterLookups::note(Table, k.second); }
    const Map* first_;
    const Map* second_;
};

// Appends a WLD mesh (0x36) to `out`: vertices bound by its vertex pieces, or
// to `owner` when it has none. Materials with the same name and frames are
// shared. Throws std::runtime_error when the pieces do not fit the skeleton.
void append_wld_mesh(const wld::WldFile& wld, const wld::Fragment& mesh, std::size_t bone_count,
                     std::int64_t owner, CharacterMesh& out);

// The ActorClient fields the appearance functions read (game/actor_look.h) for `model` in appearance `a`; `data`
// gives the new-armor filter (null: hero's forge hidden).
game::ActorLook look_of(const CharacterModel& model, const game::Appearance& a, const game::AppearanceData* data);
} // namespace detail

// The graphics DLL's resource level an archive's definitions are added at.
// CResourceManagerData's Add (0x100c77a0) drops a name already present at the
// same level and otherwise inserts at the head of the chain, and Find
// (0x100c7360) takes the first entry with level <= the lookup's maximum (3 at
// almost every call site): so within one level the first loaded definition
// wins, and across levels the latest. StartWorldDisplay's zone `_chr`
// requests pass level 2. CDisplay::InitWorld gives a GlobalLoad.txt line level
// 0 when its FLAGS start with 'T' and 2 otherwise (@0x492093); every NMS line
// starts with T, and GlobalLoad_chr.txt's S3D fallbacks load at 0 as well. So
// zone archives override global definitions.
inline constexpr int kZoneResourceLevel = 2;
inline constexpr int kGlobalResourceLevel = 0;

// The global character archives with their name tables, built once (CharacterArchiveCache) and shared by every zone's
// library, which indexes only its own archives on top.
class CharacterArchiveIndex {
public:
    // `levels` as CharacterLibrary's.
    explicit CharacterArchiveIndex(std::vector<std::shared_ptr<const CharacterArchive>> archives,
                                   std::vector<int> levels = {});
    CharacterArchiveIndex(const CharacterArchiveIndex&) = default;
    CharacterArchiveIndex(CharacterArchiveIndex&&) = default;
    CharacterArchiveIndex& operator=(CharacterArchiveIndex other) noexcept { swap(other); return *this; }
    void swap(CharacterArchiveIndex& other) noexcept;
    const std::vector<std::shared_ptr<const CharacterArchive>>& archives() const { return archives_; }

private:
    friend class CharacterLibrary;
    std::vector<std::shared_ptr<const CharacterArchive>> archives_;
    detail::CharacterTables tables_;
};

// Finds models, animation tracks and textures across a list of archives in
// load order. Actor, mesh and track names resolve as the DLL's resource
// table does (see kZoneResourceLevel); textures by the first archive.
class CharacterLibrary {
public:
    CharacterLibrary() = default;
    CharacterLibrary(const CharacterLibrary&) = default;
    CharacterLibrary(CharacterLibrary&&) = default;
    CharacterLibrary& operator=(CharacterLibrary other) noexcept { swap(other); return *this; }
    void swap(CharacterLibrary& other) noexcept;
    // `levels` gives each archive's resource level (default: kZoneResourceLevel). The archives from
    // `first_zone_archive` on are the zone's own (library_for_zone: after the global ones); what they define is
    // what no result of the shared cache may depend on here (set_shared_cache).
    explicit CharacterLibrary(std::vector<std::shared_ptr<const CharacterArchive>> archives,
                              std::vector<int> levels = {}, std::size_t first_zone_archive = SIZE_MAX);
    // The global archives of `globals` followed by the zone's own (at kZoneResourceLevel): the same tables as the
    // constructor above given both lists with first_zone_archive at the zone's, but only the zone's are indexed here.
    CharacterLibrary(std::shared_ptr<const CharacterArchiveIndex> globals,
                     std::vector<std::shared_ptr<const CharacterArchive>> zone_archives);

    // Loads the global archives and the zone's (zone may be empty); with
    // `luclin`, the Luclin player models the shared settings enable.
    static CharacterLibrary load(const GameDir& game, std::string_view zone, bool luclin = false);
    // Opens archives by file name; missing ones are skipped, broken ones logged. Those `halving` names
    // (long_track_archives) halve their long tracks.
    static std::vector<std::shared_ptr<const CharacterArchive>> open_archives(
        const GameDir& game, const std::vector<std::string>& names, const std::unordered_set<std::string>& halving = {});

    const std::vector<std::shared_ptr<const CharacterArchive>>& archives() const { return archives_; }
    // The shared index of the global archives this library was made on, or null.
    const CharacterArchiveIndex* global_index() const { return globals_.get(); }
    struct CacheMemory {
        std::size_t models = 0, model_bytes = 0;
        std::size_t model_animation_bytes = 0, model_geometry_bytes = 0, model_other_bytes = 0;
        std::size_t appearances = 0, appearance_bytes = 0;
        std::size_t items = 0, item_bytes = 0;
        // Parsed EQG sources, before dressing: variants share vertex, triangle and material-index arrays.
        std::size_t eqg_mesh_files = 0, eqg_geometry_sets = 0, eqg_geometry_bytes = 0;
    };
    // Unique model/appearance objects reachable from this library, its shared cache, EQG model cache and opened
    // standalone libraries. Item cache entries own copies and count separately. Excludes maps, lookup records,
    // EQG source metadata and materials, renderer-owned copies and allocator overhead; safe during dressing.
    CacheMemory cache_memory() const;
    bool has_model(std::string_view code) const;
    std::vector<std::string> model_codes() const;

    // Builds (and caches) a model; nullptr when the code has no skeletal
    // actor or the actor is malformed (logged once).
    std::shared_ptr<const CharacterModel> model(std::string_view code) const;
    // Models built before a spawn asks for them (assets/models_ahead.h). build_ahead builds and caches one that is
    // not here yet, without counting it as worn: model() does that when a spawn first asks. finish_ahead, once the
    // zone's spawns have their models, lets go of those nobody asked for, except what the last zone had already
    // (the shared cache drops that at the next zone change, as ever). The EQG store keeps
    // those built new here longer: through the next zone change, to the one after.
    void build_ahead(std::string_view code) const;
    struct AheadUse {
        std::size_t worn = 0;   // built ahead and worn
        std::size_t unworn = 0; // built ahead and let go
    };
    AheadUse finish_ahead() const;
    // The codes of the models handed out so far, sorted.
    std::vector<std::string> worn_models() const;
    // Builds a model without the cache; throws std::runtime_error with the reason.
    CharacterModel build(std::string_view code) const;

    // A texture or other file from the archives (name matched case-insensitively),
    // then from the EQG archives opened for EQG models.
    std::optional<std::vector<std::byte>> read_file(std::string_view name, std::string_view item_archive = {}) const;
    bool has_file(std::string_view name) const;

    // EQG models (<code>.eqg, Resources/OnDemandResources.txt) for codes
    // without a WLD actor. Shared between the libraries of different zones.
    void set_eqg_store(std::shared_ptr<EqgCharacterStore> store) { eqg_ = std::move(store); }
    // Models no archive above has, from their own <code>_chr.s3d (ModelArchiveStore). Shared like the EQG store.
    void set_model_archive_store(std::shared_ptr<ModelArchiveStore> store) { own_ = std::move(store); }
    // Models, appearances and item models built from the global archives alone, kept between zones' libraries
    // (CharacterArchiveCache): this library takes one when the names it looked up (CharacterLookups) are none its
    // zone archives define, and gives it what it builds that way.
    void set_shared_cache(std::shared_ptr<SharedCharacterCache> cache) {
        shared_items_ = cache;
        shared_ = std::move(cache);
    }
    // Whether a result looked up `names` none of which this library's zone archives define (so it is the same here
    // as from the global archives alone).
    bool unaffected(const std::vector<std::string>& names) const;
    bool unaffected(const CharacterLookups::Names& names) const { return !names || unaffected(*names); }
    // Whether the model or dressed mesh at `p` is one of the shared cache's, and this library would hand it out
    // (render::ActorRenderer keeps its GPU copy across zones by this).
    bool shares(const void* p) const;
    // Thread safety: every call that reads or fills a cache (this library's, the shared cache, the EQG and
    // model-archive stores) holds this mutex, the others read only what the constructor made. So a library may be
    // used from several threads (render::ActorRenderer dresses on worker threads), one such call at a time. read_file
    // and the texture calls hold it only to find the file: unpacking and decoding run side by side. The libraries
    // CharacterArchiveCache makes share one, as they share the caches and stores.
    void set_mutex(std::shared_ptr<std::recursive_mutex> m) { mutex_ = std::move(m); }
    // The appearance tables (hero's forge, customization, NPC tints); may be null.
    void set_appearance_data(std::shared_ptr<const game::AppearanceData> data) { appearance_ = std::move(data); }
    const game::AppearanceData* appearance_data() const { return appearance_.get(); }
    // The hero's forge filter in force (AppearanceData::new_armor_filter; 0 without the tables: forge hidden),
    // and replacing it: the tables CharacterArchiveCache loads are shared by every zone's library, so a change
    // here is the change everywhere (the Options window's Hero's Forge setting, app/client_app_options.cpp).
    // Out of line (assets/character.cpp): AppearanceData is only forward-declared above.
    std::uint32_t new_armor_filter() const;
    void set_new_armor_filter(std::uint32_t filter) const;

    // A model's geometry in an appearance (src/assets/character_dress.cpp):
    // armour and face textures, helm and robe meshes, tints, held items.
    // Cached per model and appearance.
    std::shared_ptr<const CharacterMesh> dress(const CharacterModel& model, const game::Appearance& appearance) const;
    // PlayerClient_SetFHEB / SetFHEBColor (game/actor_look.h set_fheb, set_fheb_color) on `model` in appearance `a`:
    // whether the model took the feature (an IT part it has), with the features the call left written back into
    // `a` (src/assets/character_parts.cpp; the player customization window steps through them).
    std::uint32_t try_fheb(const CharacterModel& model, game::Appearance& a, std::uint32_t value, std::uint32_t type,
                           bool color) const;
    // A texture composed of layers ("layers:<file>+<file>...#<tint hex>",
    // the names dress() gives Luclin materials): later layers are blended
    // over the first by their alpha and multiplied by the tint.
    std::optional<Image> layered_texture(std::string_view key, std::string* error = nullptr) const;
    // A material's texture as the renderer uploads it: a "layers:" key (layered_texture), else the file decoded
    // (palette index 0 transparent when `masked`), BMP rows flipped to match the UVs. On failure nullopt, with the
    // reason in `error` (which file was not found or could not be decoded).
    std::optional<Image> texture(std::string_view name, bool masked, std::string* error = nullptr,
                                 std::string_view item_archive = {}) const;
    // A texture pack's normal or roughness map for the texture `name` (assets/texture_overrides.h), rows as
    // texture()'s; nullopt when there is none (always for a "layers:" key).
    std::optional<Image> texture_map(std::string_view name, TextureMap map, std::string_view item_archive = {}) const;
    // The codes the EQG store can build (Resources/OnDemandResources.txt), for tools.
    std::vector<std::string> eqg_model_codes() const;
    // The layer files of a Luclin or armour-archive material ("HUMCH0101_MDF"), or empty.
    std::vector<std::string> luclin_layers(std::string_view material) const;

    // Whether a source knows IT<number>. A known source can still have no drawable geometry.
    bool has_item(std::uint32_t number) const;
    // An item model's geometry in its own space (the grip point at the
    // origin), or nullptr: a WLD actor IT<n> of the equipment archives, else
    // an EQG one (OnDemandResources EQGM, e.g. arxmentisweapons.eqg's
    // IT12753) with its points and actor emitters. `eqg`: its triangles wind
    // the EQG way.
    struct ItemMesh {
        CharacterMesh mesh;
        bool eqg = false;
        std::vector<ModelPoint> points;
        std::vector<ModelEmitter> emitters;
        std::vector<ItemGlow> glows; // an extension's (extra_item_glows), in the item's own space
        std::shared_ptr<const ItemBones> bones; // an extension's moving parts (ExtraItemModel::bones), when held
    };
    using ItemPtr = std::shared_ptr<const ItemMesh>;
    ItemPtr item_mesh(std::uint32_t number) const;
    // Model viewer only. Count source data separately from usable triangles and optional effects.
    struct ItemReport {
        std::string source;
        bool known = false;
        std::size_t materials = 0, triangles = 0;
        std::size_t missing_diffuse = 0, missing_maps = 0, missing_points = 0, invalid_emitters = 0;
    };
    ItemReport inspect_item(std::uint32_t number, std::size_t definitions) const;
    // Any WLD actor "<code>_ACTORDEF" of these archives as a static mesh, as item_mesh builds IT<n>, or nullopt
    // (not cached: WorldObjects keeps its models).
    // The original keeps one actor definition table, so CDisplay::CreateActor finds a door's model in the
    // GlobalLoad archives too: global_obj.s3d's POKTELE500, the cities' Plane of Knowledge books.
    std::optional<ItemMesh> actor_mesh(const std::string& code) const;

private:
    using TrackLoc = detail::TrackLoc;
    using FragmentLoc = detail::FragmentLoc;
    using Tables = detail::CharacterTables;
    const TrackLoc* track(const std::string& name) const;
    // Whether a body with these materials can draw anything: false only when each is invisible, or masked with
    // every frame a game file whose decoded texels are all transparent (palette index 0). A frame that is missing,
    // will not decode or is not plain RGBA8 counts as one that may show.
    bool body_can_show(const std::vector<Material>& materials) const;

    std::vector<std::shared_ptr<const CharacterArchive>> archives_;
    // The global archives' tables (shared between zones), or null; tables_ holds what the rest of archives_ adds.
    std::shared_ptr<const CharacterArchiveIndex> globals_;
    Tables tables_;
    // A table as the resource rules resolve it: an actor, mesh, track or part this library's own archives took
    // overrides the global one (tables_ first); a file or Luclin material is the first archive's (globals first).
    template <char Table, class Map>
    detail::TableView<Table, Map> view(Map Tables::*table, bool own_first) const {
        const Map* global = globals_ ? &(globals_->tables_.*table) : nullptr;
        const Map* own = &(tables_.*table);
        return own_first ? detail::TableView<Table, Map>(own, global) : detail::TableView<Table, Map>(global, own);
    }
    auto actors() const { return view<'a'>(&Tables::actors, true); }
    auto tracks() const { return view<'t'>(&Tables::tracks, true); }
    auto actor_wlds() const { return view<'a'>(&Tables::actor_wlds, true); }
    auto clips_by_bone() const { return view<'c'>(&Tables::clips_by_bone, true); }
    auto files() const { return view<'f'>(&Tables::files, false); }
    auto meshes() const { return view<'m'>(&Tables::meshes, true); }
    auto luclin_materials() const { return view<'l'>(&Tables::luclin_materials, false); }
    auto other_materials() const { return view<'l'>(&Tables::other_materials, false); }
    auto luclin_parts() const { return view<'p'>(&Tables::luclin_parts, true); }
    // What the zone's own archives define, as CharacterLookups names them.
    std::unordered_set<std::string> zone_names_;
    // A result with the names it looked up (CharacterLookups), handed on when it is taken from the cache.
    template <class T>
    struct Cached {
        T value;
        CharacterLookups::Names lookups;
    };
    std::shared_ptr<std::recursive_mutex> mutex_ = std::make_shared<std::recursive_mutex>(); // set_mutex
    struct Lock : core::profile::LockGuard<std::recursive_mutex> {
        explicit Lock(std::recursive_mutex& mutex) : LockGuard(mutex, "wait for the character library") {}
    };
    enum class Ahead : std::uint8_t { No, Unworn, Worn }; // whether build_ahead made it, and a spawn asked since
    struct CachedModel {
        std::shared_ptr<const CharacterModel> value;
        CharacterLookups::Names lookups;
        Ahead ahead = Ahead::No;
        // Maximum origin distance and stretch per bone. Built under the library lock on first equipment.
        std::vector<glm::vec2> reach{};
    };
    mutable std::unordered_map<std::string, CachedModel> cache_;
    float equipment_reach(const CharacterModel& model, const CharacterMesh& mesh, std::size_t first_vertex,
                          std::size_t first_emitter) const;
    mutable std::unordered_map<std::string, Cached<std::shared_ptr<const CharacterMesh>>> dress_cache_;
    // Each distinct look holds a whole dressed mesh, and a zone can show many (NPC tints, armour sets): once the
    // zone or shared cache reaches this many, both drop meshes held only by the caches. The next sweep
    // waits until the larger cache has twice as many as were left (remember_dress).
    static constexpr std::size_t kDressSweep = 512;
    mutable std::size_t dress_sweep_at_ = kDressSweep;
    void remember_dress(std::string key, Cached<std::shared_ptr<const CharacterMesh>> entry) const;
    mutable std::unordered_map<std::uint32_t, Cached<ItemPtr>> item_cache_;
    // The texture pack (TextureOverrides::generation) the item models and the dresses holding them were built under.
    // An extension may give an item another model by the pack (the m2 extension's eq_item_model_overrides.txt), so
    // another pack drops them here and in the shared cache (check_item_pack, at each dress, item and share lookup).
    mutable std::optional<std::uint64_t> item_pack_;
    void clear_local_looks() const;
    void check_item_pack() const;
    // The 0x34 clouds' definitions by their WLD and name: a model built again (after its cache entry went) hands out
    // the same definition, so app::ActorEmitters, which registers each definition once by its address, does not
    // gather a new copy at every rebuild. Weak: a definition lives as long as a model, mesh or emitter holds it.
    mutable std::unordered_map<std::string, std::weak_ptr<const EmitterDefinition>> cloud_definitions_;
    std::shared_ptr<SharedCharacterCache> shared_;
    void build_item_mesh(std::uint32_t number, std::optional<ItemMesh>& out) const;
    std::shared_ptr<EqgCharacterStore> eqg_;
    std::shared_ptr<ModelArchiveStore> own_;
    std::shared_ptr<const game::AppearanceData> appearance_;
    // Standalone libraries participate only in the item pool. Their own actor and dress tables stay separate.
    friend class ModelArchiveStore;
    std::shared_ptr<SharedCharacterCache> shared_items_;

    CharacterMesh dress_wld(const CharacterModel& model, const game::Appearance& a) const;
    CharacterMesh dress_eqg(const CharacterModel& model, const game::Appearance& a) const;
    // src/assets/character_parts.cpp: the original's ActorClient functions
    // (game/actor_look.h) on Luclin-style models and on new (EQG) models of
    // the classic races (Drakkin).
    friend class DressEnv;
    void dress_luclin(const CharacterModel& model, const game::Appearance& a, CharacterMesh& mesh) const;
    void dress_new_model(const CharacterModel& model, const game::Appearance& a, CharacterMesh& mesh) const;
    void apply_npc_tint(const CharacterModel& model, const game::Appearance& a, CharacterMesh& mesh) const;
    CharacterModel build_actor(const std::string& code, const wld::WldFile& w, const wld::Fragment& actor) const;
    CharacterModel build_static_actor(const std::string& code, const wld::WldFile& w, const wld::ActorDef& actor) const;
    void attach_items(const CharacterModel& model, const game::Appearance& a, CharacterMesh& mesh) const;
};

// What zones' libraries share (CharacterLibrary::set_shared_cache): the models, appearances and item models built
// from the global archives alone, each with the names it looked up. The cache keys hold the source: an appearance is
// keyed by the shared model object it dresses, and a library takes an entry only when its own zone archives define
// none of the entry's names, so a zone's override is never served from here, nor kept here.
class SharedCharacterCache {
public:
    template <class T>
    struct Entry {
        T value;
        CharacterLookups::Names lookups;
        std::uint64_t used = 0; // the generation it was last handed out in
    };
    // A shared model or dressed mesh: its names, and for a mesh the model it dresses (valid only with it).
    struct Owner {
        CharacterLookups::Names lookups;
        const CharacterModel* model = nullptr;
    };

    // A new zone's library: what was not handed out since the last call is dropped (memory stays about one zone's
    // worth), then the generation moves on.
    void next_zone();
    std::uint64_t generation() const { return generation_; }
    // The texture pack (TextureOverrides::generation) a library builds under (CharacterLibrary::check_item_pack): when
    // it is another than the last one's, the item models and dressed meshes (which hold the items) are dropped, with
    // the meshes' owners. The models stay: no pack changes them.
    void item_pack(std::uint64_t pack);

    std::unordered_map<std::string, Entry<std::shared_ptr<const CharacterModel>>> models; // by code
    std::map<std::pair<const CharacterModel*, std::string>, Entry<std::shared_ptr<const CharacterMesh>>> dresses;
    std::unordered_map<std::uint32_t, Entry<CharacterLibrary::ItemPtr>> items;
    std::unordered_map<const void*, Owner> owners; // the models and dressed meshes above, by address

private:
    std::uint64_t generation_ = 1;
    std::optional<std::uint64_t> item_pack_;
};

// Keeps the parsed global archives between zones.
// A live asset folder keeps most models in their own <code>_chr.s3d and loads few of them up front: its
// Resources/GlobalLoad.txt has bea_chr where RoF2's has pbr_chr, so East Commonlands' black bears (PBR) are in no
// archive the zone opens. A model no global, zone or EQG archive has is read from <code>_chr.s3d when the asset
// folder has one, on first use. The library needs global animation donors, equipment and appearance rules,
// but must never retain one zone's archives or a reference back to this store.
class ModelArchiveStore {
public:
    struct Sources {
        std::shared_ptr<const CharacterArchiveIndex> globals;
        std::shared_ptr<EqgCharacterStore> eqg;
        std::shared_ptr<const game::AppearanceData> appearance;
        std::shared_ptr<std::recursive_mutex> mutex;
        std::shared_ptr<SharedCharacterCache> shared_items;
    };
    explicit ModelArchiveStore(GameDir game, Sources sources = {})
        : game_(std::move(game)), sources_(std::move(sources)) {}
    // With the character cache's mutex held. Only the global item pool bridges zone boundaries.
    void next_zone();
    // The library of <code>_chr.s3d when it exists and has the model; nullptr otherwise. Cached.
    std::shared_ptr<const CharacterLibrary> library(std::string_view code);
    // A library library() has already opened for the code, or nullptr.
    std::shared_ptr<const CharacterLibrary> opened(std::string_view code) const;
    // A file of the archives opened so far.
    std::optional<std::vector<std::byte>> read_file(std::string_view name) const;
    bool has_file(std::string_view name) const;

private:
    friend class CharacterLibrary; // cache diagnostics traverse the persistent standalone libraries
    GameDir game_;
    Sources sources_;
    std::unordered_map<std::string, std::shared_ptr<const CharacterLibrary>> libraries_; // "PBR" -> library or null
};

class CharacterArchiveCache {
public:
    CharacterArchiveCache() = default;
    // luclin: load the Luclin player models.
    explicit CharacterArchiveCache(bool luclin) : luclin_(luclin) {}
    // The global archives (loaded on first use) plus the zone's own.
    std::shared_ptr<const CharacterLibrary> library_for_zone(const GameDir& game, std::string_view zone);
    // Makes the next zone's library before its load asks for it (the last zone must be let go first: its renderer
    // asks its library what it may keep). library_for_zone hands it out once, for that zone; for another one it is
    // dropped and the library made as ever.
    std::shared_ptr<const CharacterLibrary> prepare(const GameDir& game, std::string_view zone);
    void drop_prepared();
    // Whether the global archives have been opened (make_library ran).
    bool loaded() const { return loaded_; }
    // Forgets the global archives, so the next library_for_zone reads them again (the game files' layers changed:
    // another server's assets folder). Libraries handed out keep what they hold.
    void clear() { *this = CharacterArchiveCache{luclin_}; }

private:
    std::shared_ptr<const CharacterLibrary> make_library(const GameDir& game, std::string_view zone);
    std::shared_ptr<const CharacterLibrary> prepared_;
    std::string prepared_zone_; // lower case
    std::shared_ptr<const CharacterArchiveIndex> globals_;
    std::shared_ptr<std::recursive_mutex> mutex_; // the libraries' (CharacterLibrary::set_mutex)
    std::shared_ptr<EqgCharacterStore> eqg_;
    std::shared_ptr<ModelArchiveStore> own_;
    std::shared_ptr<const game::AppearanceData> appearance_;
    std::shared_ptr<SharedCharacterCache> shared_;
    bool loaded_ = false;
    bool luclin_ = false;
};

} // namespace hailstone::assets
