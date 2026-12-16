#include "game/appearance.h"

#include <algorithm>
#include <iterator>

#include "assets/item_model_hooks.h"
#include "game/animation_types.h"
#include "game/appearance_data.h"
#include "game/race_models.h"
#include "net/commerce_compat_packets.h"

namespace hailstone::game {
Spawn WorldState::make_preview_actor(const Spawn& base, const net::CommercePreviewForm& form) const {
    auto spawn = base;
    auto& a = spawn.appearance;
    if (form.race && form.race != 0xffff && form.race != 0xffffffffu) spawn.race = static_cast<std::uint16_t>(form.race);
    if (form.gender != 0xff) spawn.gender = form.gender;
    const bool pc_model = game::is_pc_model_race(spawn.race);
    if (pc_model) a.texture = game::kNoTexture;
    else if (form.texture != 0xff) a.texture = form.texture;
    if (form.helm != 0xff) a.helm = form.helm;
    if (form.face < 0xff) a.face = static_cast<std::uint8_t>(form.face);
    if (form.eye_color1 != 0xff) a.eye_color1 = form.eye_color1;
    if (form.eye_color2 != 0xff) a.eye_color2 = form.eye_color2;
    if (form.hair_style != 0xff) a.hair_style = form.hair_style;
    if (form.hair_color != 0xff) a.hair_color = form.hair_color;
    if (form.beard != 0xff) a.beard = form.beard;
    if (form.beard_color != 0xff) a.beard_color = form.beard_color;
    if (form.npc_tint) a.npc_tint = form.npc_tint;
    if (form.heritage != 0xffffffffu) a.drakkin_heritage = form.heritage;
    if (form.tattoo != 0xffffffffu) a.drakkin_tattoo = form.tattoo;
    if (form.details != 0xffffffffu) a.drakkin_details = form.details;
    for (std::size_t i = 0; i < form.equipment.size(); ++i) {
        const auto& equip = form.equipment[i];
        a.material[i] = equip[0];
        a.material_variation[i] = equip[1];
        a.elite_material[i] = equip[2];
        a.hero_forge[i] = equip[3];
        a.new_armor_type[i] = equip[4];
        a.tint[i] = form.tints[i];
        if (i > 0 && i < 7 && form.texture != 0xff && pc_model) {
            a.material[i] = form.texture;
            a.material_variation[i] = a.elite_material[i] = a.hero_forge[i] = a.new_armor_type[i] = 0;
        }
    }
    set_heights(spawn, 0.0f, 1.0f);
    return spawn;
}

    // PlayerZoneClient::IsInvisible @0x5a1850 (rof2decomp spawn_visibility.cpp). The spawn itself is invisible only
    // to a GM (virtual +0xdc, PlayerClient_IsGM @0x597f40) whose hide mode (+0x338) is 3001; corpses (type >= 2) and
    // spawns at 0 HP never are; PlayerBase::HasProperty(0x64) (body type 100, or 100 in the property list) always is.
    bool spawn_invisible(const Spawn& viewer, const Spawn& target, std::int32_t see_invisible_rank, bool group_member) {
        if (viewer.id == target.id) return viewer.gm && target.invis_rank == 3001;
        if (target.is_corpse || target.hp_percent == 0) return false;
        if (target.has_property(100)) return true;
        if (target.invis_rank <= 0) return false;
        if (see_invisible_rank >= target.invis_rank) return target.gm && !viewer.gm;
        // PcClient's awareness override (0x5801d0 / 0x4493c0) checks the
        // player's group, with no equivalent raid exemption.
        return !group_member;
    }

    void apply_name_invisibility(std::string& name, NameInvisibility invisibility) {
        if (name.empty()) return;
        if (invisibility.undead) {
            name.insert(name.begin(), '[');
            name.push_back(']');
        }
        if (invisibility.normal) {
            name.insert(name.begin(), '(');
            name.push_back(')');
        }
    }

	std::uint8_t new_armor_bits(std::uint8_t spawn_type, bool local_player, bool group_member, bool raid_member) {
		if (spawn_type == 1) return 0x10;
		if (spawn_type != 0) return 0;
		std::uint8_t bits = 0x08;
		if (local_player) bits |= 0x01 | 0x02; // IsSelfOrGroupMember counts the local player too
		if (group_member) bits |= 0x02;
		if (raid_member) bits |= 0x04;
		return bits;
	}

	bool appearance_new_armor_filtered(const Appearance& a, std::uint32_t filter) {
		return (filter & a.new_armor_bits) == 0;
	}

	void resolve_new_armor_filter(Appearance& a, std::uint32_t filter) {
		a.new_armor_bits = appearance_new_armor_filtered(a, filter) ? 0 : kNewArmorAllBits;
	}

	int hero_forge_armor_index(std::uint32_t filter) {
		// What each kind of spawn shows under a filter, as a signature to compare the nine choices by.
		auto signature = [](std::uint32_t f) {
			const std::uint8_t kinds[] = {new_armor_bits(0, true, false, false), new_armor_bits(0, false, true, false),
			                              new_armor_bits(0, false, false, true), new_armor_bits(0, false, false, false),
			                              new_armor_bits(1, false, false, false)};
			std::uint32_t sig = 0;
			for (std::uint8_t bits : kinds) sig = (sig << 1) | ((f & bits) != 0 ? 1u : 0u);
			return sig;
		};
		for (int i = 0; i < kHeroForgeArmorFilterCount; ++i)
			if (kHeroForgeArmorFilters[static_cast<std::size_t>(i)] == filter) return i;
		const std::uint32_t want = signature(filter);
		for (int i = 0; i < kHeroForgeArmorFilterCount; ++i)
			if (signature(kHeroForgeArmorFilters[static_cast<std::size_t>(i)]) == want) return i;
		return kHeroForgeArmorFilterCount - 1;
	}

	bool is_pc_model_race(std::uint32_t race) {
		race = rules_race(race);
		return race <= 12 || race == 128 || race == 130 || race == 330 || race == 522;
	}

	void normalize_appearance(Appearance& a, std::uint32_t race) {
		if (!is_pc_model_race(race)) return;
		if (a.texture != kNoTexture)
			for (int s = kSlotChest; s <= kSlotFeet; ++s) a.material[static_cast<std::size_t>(s)] = a.texture;
		a.texture = kNoTexture;
	}

	Appearance drawn_appearance(const Appearance& a, std::uint32_t race) {
		Appearance out = a;
		if (!is_pc_model_race(race))
			for (int s = kSlotHead; s <= kSlotFeet; ++s) out.tint[static_cast<std::size_t>(s)] = 0;
		// PlayerClient::SetHeldModel @0x5923f0 returns before it sets any point when GetRace (vtable +0x88, the
		// current race, an illusion's included) is the werewolf's.
		if (race == Race::Werewolf) out.held_models = false;
		return out;
	}

	bool apply_wear_change(Appearance& a, std::uint8_t slot, std::uint32_t material, std::uint32_t hero_forge,
		std::uint32_t tint, std::uint32_t variation, std::uint32_t elite_material, std::uint32_t new_armor_type) {
		if (slot >= 9) return false;
		if (slot < kSlotPrimary && a.texture != kNoTexture) return false; // fixed body texture
		// material -1 resets the slot (the actor part goes back to its default).
		a.material[slot] = material == 0xffffffffu ? 0 : material;
		a.material_variation[slot] = variation;
		a.elite_material[slot] = elite_material;
		a.tint[slot] = tint;
		a.hero_forge[slot] = hero_forge;
		a.new_armor_type[slot] = new_armor_type;
		return true;
	}

	std::uint32_t effective_material(const Appearance& a, int slot) {
		if (slot < 0 || slot > kSlotFeet) return 0;
		if (a.texture != kNoTexture) return slot == kSlotHead ? a.helm : a.texture;
		auto s = static_cast<std::size_t>(slot);
		if (slot == kSlotHead) {
			if (!a.show_helm) return 0;
			// SwapHead: material 7 is drawn as 2 on old (non new-style) models
			// (3 for Iksar, which this function cannot tell).
			return a.material[0] == 7 ? 2 : a.material[0];
		}
		if ((slot == kSlotArms || slot == kSlotWrists) && is_robe(a.material[kSlotChest])) return a.material[kSlotChest];
		return a.material[s];
	}

	LuclinSlotDress luclin_slot_dress(const Appearance& a, std::uint32_t race, int slot, bool filtered,
	                                  std::int32_t chest_drawn, std::uint32_t chest_tint) {
		LuclinSlotDress d;
		if (slot < kSlotChest || slot > kSlotFeet) return d;
		const bool sleeve = slot == kSlotArms || slot == kSlotWrists || (slot == kSlotLegs && race == 330);
		if (sleeve && chest_drawn >= 0 && is_robe(static_cast<std::uint32_t>(chest_drawn))) {
			d.material = static_cast<std::uint32_t>(chest_drawn);
			d.tint = chest_tint;
			d.no_tint = a.hero_forge[kSlotChest] != 0 && !filtered;
			d.from_chest = true;
			return d;
		}
		const auto s = static_cast<std::size_t>(slot);
		d.no_tint = a.hero_forge[s] != 0 && !filtered;
		d.material = d.no_tint ? a.new_armor_type[s] : a.material[s];
		d.tint = a.tint[s];
		return d;
	}

	namespace {

		// The head material a race's 0xf0 helm becomes, by gender, in the order of
		// the male ids. The Barbarian (2) takes 0x219 / 0x212 for 0xf0 and 0xf1.
		struct RaceHelm {
			std::uint32_t race;
			std::uint32_t male;
			std::uint32_t female;
		};
		constexpr RaceHelm kRaceHelms[] = {
			{6, 0x221, 0x21c},  {8, 0x22d, 0x226},   {4, 0x235, 0x231},  {3, 0x23f, 0x23a},
			{12, 0x249, 0x244}, {7, 0x253, 0x24e},   {5, 0x25d, 0x258},  {11, 0x267, 0x262},
			{1, 0x273, 0x26c},  {128, 0x27b, 0x276}, {10, 0x285, 0x280}, {9, 0x28f, 0x28a},
		};

	} // namespace

	std::uint32_t map_head_material(std::uint32_t race, std::uint8_t gender, std::uint32_t id) {
		if (id != 0xf0 && id != 0xf1) return id;
		const bool female = gender != 0;
		if (race == 2) return female ? 0x212 : 0x219;
		for (const RaceHelm& helm : kRaceHelms) {
			if (helm.race != race) continue;
			if (id == 0xf0) return female ? helm.female : helm.male;
			// 0xf1: the Ogre (10) has a helm of its own; the other races take 3.
			return race == 10 ? (female ? 0x281u : 0x286u) : 3u;
		}
		return id;
	}

	HeadModel head_model(std::uint32_t race, std::uint8_t gender, std::uint32_t material, std::uint32_t hero_forge) {
		if (race == 130) { // Vah Shir: helmets are items (IT<n>), else none ("0")
			std::uint32_t m = material;
			bool item;
			if (m > 0x297) {
				item = m >= 0x29a && m <= 0x29c;
			}
			else if (m >= 0x295) {
				item = true;
			}
			else if (m != 0 && (m <= 3 || m == 0xf0)) {
				if (m == 0xf0) m = 3;
				m += gender == 1 ? 0x294 : 0x299;
				item = true;
			}
			else {
				item = false;
			}
			return { 0, item ? m : 0 };
		}
		std::uint32_t v = material;
		bool mapped = false;
		if (v - 0xf0 <= 0xf) {
			v = map_head_material(race, gender, v);
			mapped = true;
		}
		if (v == 7) v = race == 128 ? 3 : 2;
		if (v >= 0xf0 && mapped) return { 0, v }; // IT<v> on the head point, head HE00
		// A material above 0xf1 not mapped names the head by the record's +0x10.
		return { v > 0xf1 ? hero_forge : v, 0 };
	}

	bool is_shield_model(std::uint32_t m, const ActorTagTable* tags) {
		// An extension's item model that says how it is held (assets/item_model_hooks.h; not the original's).
		if (const assets::HeldKind k = assets::extra_held_kind(m); k != assets::HeldKind::Default)
			return k == assets::HeldKind::Shield;
		if (tags && tags->loaded()) return tags->is_shield(m);

		return is_stock_shield_model(m);
	}

	bool is_stock_shield_model(std::uint32_t m) {
		if (m - 200u <= 28u || m - 11001u <= 19u || m - 10530u <= 14u || m - 10664u <= 7u) return true;
		if (m >= 11496u && m <= 11497u) return true;
		static constexpr std::uint32_t kSingles[] = { 10691, 10729, 10730, 67367, 10738, 10754, 10772, 10775, 10781,
													 10790, 10826, 10827, 10832, 10833, 10849, 10850, 10857, 10858,
													 11356, 11364, 11372, 11391, 11399, 14000, 11443 };
		return std::find(std::begin(kSingles), std::end(kSingles), m) != std::end(kSingles);
	}

HeldTypes held_types(const Spawn& s, const ActorTagTable* tags) {
    HeldTypes out;
    std::uint8_t* hand[2] = {&out.primary, &out.secondary};
    for (std::size_t i = 0; i < 2; ++i) {
        const std::uint32_t model = s.appearance.material[i == 0 ? kSlotPrimary : kSlotSecondary];
        if (model == 0 || (i == 1 && is_shield_model(model, tags))) continue;
        *hand[i] = s.hand_item_model[i] == model ? s.hand_item_type[i] : kHeldUnknown;
    }
    return out;
}

void learn_held_type_from_attack(Spawn& s, std::uint8_t action) {
    // mech::attack_animation: C02 is the primary's attack for every skill but the ones with their own animation
    // (slashing and blunt C05, two-handed C03, bash, kicks, hand to hand ...): in practice the piercers'.
    if (action != static_cast<std::uint8_t>(AnimationType::Piercing)) return;
    const std::uint32_t model = s.appearance.material[kSlotPrimary];
    if (model == 0) return;
    s.hand_item_type[0] = kHeldType1HP;
    s.hand_item_model[0] = model;
}

} // namespace hailstone::game
