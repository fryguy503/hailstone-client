#pragma once

// Spawn appearance rules that do not depend on the model files: which
// dressing path a spawn uses and how armour updates change it. Sources:
// the original's OP_WearChange handling, EQPlayer::UnSerializeSpawn and
// PlayerClient::ApplyBodyTexture, RefreshEquipSlot and SetHead.

#include <cstdint>
#include <string>

#include "game/world_state.h"
#include "net/player_packets.h"

namespace hailstone::game {

class ActorTagTable; // game/appearance_data.h

// Visible equipment slots (WearChange / spawn order).
enum EquipSlot : std::uint8_t {
    kSlotHead = 0,
    kSlotChest = 1,
    kSlotArms = 2,
    kSlotWrists = 3,
    kSlotHands = 4,
    kSlotLegs = 5,
    kSlotFeet = 6,
    kSlotPrimary = 7,
    kSlotSecondary = 8,
};
inline constexpr std::uint8_t kNoTexture = 0xff; // Appearance::texture: per-slot armour

// PlayerZoneClient::LegalPlayerRace @0049deb0: races that wear armour per
// slot (< 13, 128, 130, 330, 522).
bool is_pc_model_race(std::uint32_t race);
// Remote signed HP is unavailable; the server percentage gates living targets.
bool spawn_invisible(const Spawn& viewer, const Spawn& target, std::int32_t see_invisible_rank, bool group_member);

// The marks round an invisible spawn's name (GameConnection::name_invisibility): normal is the original's "(Name)"
// (PlayerClient::SetNameSpriteState @0x58e2d0), undead Hailstone's "[Name]"; both make "([Name])".
struct NameInvisibility {
    bool normal = false;
    bool undead = false;
};

void apply_name_invisibility(std::string& name, NameInvisibility invisibility);

// PlayerClient_ApplyNewArmorFilter @0x595de0 (re/src/game/spawn/armor_filter.cpp): the ActorNewArmorFilter bits
// that show a spawn's hero's forge armour, by its Type (PlayerClient +0x125: 0 PC, 1 NPC, 2+ corpse). An NPC
// has 0x10; a player 8, with 1 when it is the local player, 2 when it is the local player or a group member
// (IsSelfOrGroupMember) and 4 when it is a raid member; a corpse none (its flag stays 1, hero's forge hidden).
inline constexpr std::uint8_t kNewArmorAllBits = 0x1f;
std::uint8_t new_armor_bits(std::uint8_t spawn_type, bool local_player, bool group_member, bool raid_member);
// ActorClient +0x1ac: hero's forge armour is not shown under `filter`.
bool appearance_new_armor_filtered(const Appearance& a, std::uint32_t filter);
// Collapses Appearance::new_armor_bits to what `filter` makes of them (kNewArmorAllBits shown, 0 hidden), so two
// appearances the filter draws alike compare equal and share a dressing.
void resolve_new_armor_filter(Appearance& a, std::uint32_t filter);
// The original Options Display page's hero's forge ("new armor") choices as ActorNewArmorFilter masks, in the
// page's order: None, Me, My Group, My Raid, All PCs, Me + NPCs, Group + NPCs, Raid + NPCs, All. The original's
// table kArmorFilters @0xb39298 (read from the RoF2 eqgame.exe), stored and saved as it is. Bits: 1 self, 2 group,
// 4 raid, 8 every player, 0x10 NPCs; 8 alone covers the narrower player bits, so All PCs is 8 and All is 24.
inline constexpr std::uint32_t kHeroForgeArmorFilters[] = {0u, 1u, 3u, 7u, 8u, 17u, 19u, 23u, 24u};
inline constexpr int kHeroForgeArmorFilterCount = 9;
// Which of the nine a filter is: COptionsWnd::SyncDisplayPage's FilterChoice @0x701a20 takes the entry equal to
// it, else the last (All). Hailstone (an extension) first also matches a filter that draws as one of them (what
// the local player, a group member, a raid member, another player and an NPC each show under it), so a mask an
// earlier build saved (15, 31) or one written by hand still reads as the choice it draws as.
int hero_forge_armor_index(std::uint32_t filter);

// The unserializer's fold (@00591acb): for a PC-model race a TextureType
// >= 0 becomes the material of slots 1-6 and TextureType becomes -1.
void normalize_appearance(Appearance& a, std::uint32_t race);

// The appearance a spawn of `race` is drawn with. A race outside
// is_pc_model_race shows no armour colours (slots 0-6): seen in the RoF2
// client with a player under a skeleton illusion in dyed armour, whose bones
// stay undyed although the server re-sends every slot's tint after
// OP_Illusion. Where the original drops them is not found
// (docs/unknowns.md); SwapBodyMaterial itself has no race rule.
Appearance drawn_appearance(const Appearance& a, std::uint32_t race);

// OP_WearChange. Returns false when the client ignores it: a body
// slot of a spawn with a fixed body texture, or a slot >= 9.
bool apply_wear_change(Appearance& a, std::uint8_t slot, std::uint32_t material, std::uint32_t hero_forge,
                       std::uint32_t tint, std::uint32_t variation = 0, std::uint32_t elite_material = 0,
                       std::uint32_t new_armor_type = 0);

// Material numbers. 10..16 on the chest are robes (the arms and wrists then
// show the chest's texture); robe textures are CLK04..CLK10.
inline bool is_robe(std::uint32_t chest_material) { return chest_material >= 10 && chest_material <= 16; }

// The material a body slot (0-6) is drawn with: the slot's own material, the
// chest's for arms and wrists under a robe, else the body texture for NPCs.
// The head is bare unless show_helm (SwapHead @00594210).
std::uint32_t effective_material(const Appearance& a, int slot);

// How PlayerClient::HandleMaterialEx @0x594e50 (RefreshEquipSlot) dresses body slot `slot` (1-6) of a Luclin model.
// With a hero's forge id and the filter clear (`filtered` false) the slot is drawn in its +0x10 new armour type
// (EQEmu sends 0) and untinted; filtered, the id is dropped and the slot keeps its own material and tint. Under a
// robe the arms and wrists, and a Froglok's (330) legs, are dressed with the actor's chest record instead (its
// ActorEquipment.Chest, PlayerClient +0xf44): `chest_drawn`, the material ActorClient::SwapBodyMaterial @0x4099f0
// recorded when it drew the chest (so a forge chest's new armour type, not the material as sent), the chest's
// recorded tint `chest_tint` (ArmorColor[1], +0xf00) and the chest's forge id as the chest's own step left it
// (ArmorSlots_SetNewArmorId @0x58b480: 0 when filtered). The chest must already be dressed.
struct LuclinSlotDress {
    std::uint32_t material = 0;
    std::uint32_t tint = 0;
    bool no_tint = false;
    bool from_chest = false; // dressed with the chest's record (a robe's sleeves)
};
LuclinSlotDress luclin_slot_dress(const Appearance& a, std::uint32_t race, int slot, bool filtered,
                                  std::int32_t chest_drawn, std::uint32_t chest_tint);

// 0x40a5b0 (ActorBase, @0x40a5b0): the head material ids 0xf0 / 0xf1 of
// the old models by the actor's race and gender (female: gender 1): 0xf0 is a
// per-race helm item, 0xf1 the head 3 (Ogres a helm, Barbarians the 0xf0 one);
// any other id, or a race outside 1-12 and 128, stays as it is.
std::uint32_t map_head_material(std::uint32_t race, std::uint8_t gender, std::uint32_t id);

// What PlayerClient::SwapHead @0x594210 puts on an old (classic) model for
// head material `material`: the head mesh
// <code>HE<variant>, plus an item IT<item> held on the head point when
// item != 0. 0xf0..0xff map through map_head_material; a result still
// >= 0xf0 is that item with HE00. 7 is 2 (3 for Iksar). Vah Shir (130) wear
// helmets as items only (1..3 and 0xf0 -> IT0x295.. / IT0x29a..).
struct HeadModel {
    std::uint32_t variant = 0;
    std::uint32_t item = 0;
};
HeadModel head_model(std::uint32_t race, std::uint8_t gender, std::uint32_t material, std::uint32_t hero_forge = 0);

// CDisplay::IsShield @0x489d70: whether a secondary's item model IT<n> is a shield, which PlayerClient::SetHeldModel
// shows on bone slot 5 (<code>SHIELD_POINT_DAG / ARML_SHLD) instead of slot 4 (L_POINT / ARML_WEAP). It asks
// Resources\ActorTagInfo.txt's table (`tags`) when that file loaded, and a model the table does not list as a shield
// is held in the hand. Without the file it falls back to a fixed list of model numbers (is_stock_shield_model).
// Texture names do not count either way.
bool is_shield_model(std::uint32_t item_model, const ActorTagTable* tags);
bool is_stock_shield_model(std::uint32_t item_model);

// PlayerClient_UpdateHoldingAnimation @0x58d780: whether a spawn's holding column (+0x334) is other than 0, which
// on a tunic-point model plays its variant B tracks (assets::CharacterModel::held_aliases). The column is 1..7 when
// either hand's model kind (+0x119c / +0x11a0, 0x489ec0) is set, and a kind is 0 only for no model.
inline bool holds_item(const Appearance& a) {
    return a.material[kSlotPrimary] != 0 || a.material[kSlotSecondary] != 0;
}

inline bool holds_instrument(const Spawn& s) { return (s.player_state & net::kPlayerStateInstrument) != 0; }

// Hailstone: each hand's item type as the client knows it (Spawn::hand_item_type), for an animation pack's `weapon=`
// rules. kHeldNothing for an empty hand or a shield in the secondary (is_shield_model), kHeldUnknown for a held model
// whose type was not learned for that model, else the EQEmu ItemType (0 1HS, 2 1HP, 3 1HB ...).
inline constexpr std::uint8_t kHeldNothing = 0xfe, kHeldUnknown = 0xff;
inline constexpr std::uint8_t kHeldType1HP = 2; // ItemType 2: one-handed piercing
struct HeldTypes {
    std::uint8_t primary = kHeldNothing, secondary = kHeldNothing;
};
HeldTypes held_types(const Spawn& s, const ActorTagTable* tags);
// Learns a spawn's primary item type from an attack the server sent (OP_Animation): a primary piercing attack (C02)
// is a one-handed piercer. The others leave what is known: C05 is a slashing or a blunt one-hander alike, C03 and C04
// do not tell the two-handed kinds apart by one name, and the secondary's attack (C06) is every kind's.
void learn_held_type_from_attack(Spawn& s, std::uint8_t action);

} // namespace hailstone::game
