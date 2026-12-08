#pragma once

// Item models an extension (core/extensions.h, docs/extensions.md) supplies: a mesh for the item model number
// IT<n> (an item's IDFile, the number the spawn and wear-change packets carry), drawn in a hand, on the ground and in
// the item preview in place of the game's model of that number, or where the game has none. Not the original's.
// Any number may be given one, replacing the game's model of it. Numbers from kFirstExtraItemModel up are left to
// such models alone (docs/m2-models.md "Item models"): no stock item uses them, so the game's archives are not searched
// for them, and a stock client, or Hailstone without the model, holds nothing.
//
// A source's functions may be called from any thread at once (characters are dressed in the background).

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "assets/bone_poser.h"
#include "assets/model.h"

namespace hailstone::assets {

// The first number of the extensions' own range (to 2,147,483,647, docs/m2-models.md "Item models").
inline constexpr std::uint32_t kFirstExtraItemModel = 1000000000;
// The numbers given to looks tried in game (ItemModelSource::try_look, /debug_m2_item_change): from here up, one a
// look tried, for as long as the client runs.
inline constexpr std::uint32_t kFirstTriedItemModel = 2000000000;

// How an item is held, where the game's own rules key on the model number (game::held_type,
// game::is_shield_model). Default: those rules decide.
enum class HeldKind : std::uint8_t { Default, Other, Blade, Shield, Whip };

// An item model's own bones, when parts of it move: held, its vertices hang from them, posed on the scene clock with
// the character that holds it (CharacterMesh::PosedBones). Each vertex of the item's mesh (in its order) hangs from up
// to four of `poser`'s bones by `bones` and `weights`, the bones posed in the model's own space; `place` takes that
// space to the item's (its scale, turns and offset), as the mesh's vertices were placed.
struct ItemBones {
    std::shared_ptr<const BonePoser> poser;
    std::vector<std::array<std::uint8_t, 4>> bones;
    std::vector<glm::vec4> weights;
    glm::mat4 place{1.0f};
};

struct ExtraItemModel {
    // In the item's own space, the grip at the origin, as the game's IT<n> models are (CharacterLibrary::item_mesh).
    // front_ccw: its triangles wind the EQG way. Drawn as it is on the ground and in the item preview.
    Mesh mesh;
    // Its moving parts' bones, for when it is held; null: it holds still.
    std::shared_ptr<const ItemBones> bones;
};

// A glow on an item: a model (an effect, played over and over for as long as the item is shown) at a place in the
// item's own space (the grip at the origin), at a size.
struct ItemGlow {
    std::string model;
    glm::vec3 position{0.0f};
    float scale = 1.0f;
    // The item's own model, not a glow: only its particles and ribbons play, its mesh drawing the rest (its moving
    // parts posed with it: ExtraItemModel::bones); turned as the item is, by `turn`.
    bool own = false;
    glm::mat3 turn{1.0f};
};

struct ItemModelSource {
    // The model for IT<number>, or nullopt: the next source, then the game's own archives, answer.
    std::optional<ExtraItemModel> (*find)(std::uint32_t number) = nullptr;
    // A file a model's materials name (a texture), or nullopt. May be null.
    std::optional<std::vector<std::byte>> (*read_file)(std::string_view name) = nullptr;
    // How IT<number> is held; Default when the source has no say. May be null. Called on every hit and swing sound,
    // so it should be cheap.
    HeldKind (*held_kind)(std::uint32_t number) = nullptr;
    // Whether find would give a model for IT<number>, without making a copy of it. May be null (find is asked).
    bool (*has)(std::uint32_t number) = nullptr;
    // The glows on IT<number>, whether the model is the source's or the game's; empty: none. May be null.
    std::vector<ItemGlow> (*glows)(std::uint32_t number) = nullptr;
    // A look to try in game (/debug_m2_item_change): `keys` a block's keys in the source's own file's form, one
    // "key = value" a line. A number of its own from kFirstTriedItemModel up that draws it (find, glows and held_kind
    // answer for it from then on), or 0 with the reason in `why`. May be null.
    std::uint32_t (*try_look)(std::string_view keys, std::string* why) = nullptr;
};

// Adds `source` for every later lookup; false when its find is null or 8 are registered.
bool register_item_model_source(const ItemModelSource& source);
std::size_t item_model_source_count();
// For tests that add one of their own: drops those after the first `count` (nothing may look meanwhile).
void truncate_item_model_sources_for_tests(std::size_t count);

// The first source's model for IT<number>, or nullopt. A source that throws is logged and skipped.
std::optional<ExtraItemModel> find_extra_item_model(std::uint32_t number);
// Whether find_extra_item_model would give one.
bool has_extra_item_model(std::uint32_t number);
// The first source's file of that name, or nullopt.
std::optional<std::vector<std::byte>> read_extra_item_file(std::string_view name);
// The first source's glows that are not empty, else none.
std::vector<ItemGlow> extra_item_glows(std::uint32_t number);
// The first source's kind other than Default, else Default.
HeldKind extra_held_kind(std::uint32_t number);
// The first source's number for a look tried in game (ItemModelSource::try_look), or 0 with the reason in `why` (the
// last source's, or that no source tries looks).
std::uint32_t try_extra_item_look(std::string_view keys, std::string* why = nullptr);

} // namespace hailstone::assets
