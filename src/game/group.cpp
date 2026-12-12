#include "game/group.h"
#include "game/world_state.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <string_view>
#include <tuple>

namespace hailstone::game {

namespace {

bool iequals(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

bool istarts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && iequals(s.substr(0, prefix.size()), prefix);
}

// cmd_pet @0x4e2150's whole-word comparisons, in its order (the eqstr ids it
// loads, with their eqstr_us.txt texts).
struct Word {
    std::uint32_t eqstr;
    const char* text;
    std::uint32_t command;
    // The pet window's toggle byte the word writes (cmd_pet's CPetInfoWnd_FlipButtonToggleState /
    // SetButtonToggleState calls; the command indexes 4..13).
    PetToggleAction toggle = PetToggleAction::None;
    int index = 0;
    int index2 = 0;
};
constexpr auto F = PetToggleAction::Flip, N = PetToggleAction::On, O = PetToggleAction::Off,
               B = PetToggleAction::OnOff;
constexpr Word kWords[] = {
    {7512, "report health", 0},   {7515, "health report", 0}, {6144, "report", 0},   {7516, "health", 0},
    {7521, "who leader", 1},      {7520, "leader", 1},        {713, "follow", 4, B, 4, 5}, {6841, "guard", 5, B, 5, 4},
    {7518, "sit", 6, F, 6},       {6844, "sit on", 7, N, 6},  {6845, "sit off", 8, O, 6}, {7505, "as you were", 9, F, 7},
    {697, "stop", 9, F, 7},       {6836, "stop on", 10, N, 7}, {6837, "stop off", 11, O, 7}, {6851, "regroup", 31, F, 8},
    {6849, "regroup on", 32, N, 8}, {6850, "regroup off", 33, O, 8}, {7502, "taunt", 12, F, 9}, {7517, "taunt on", 13, N, 9},
    {7514, "taunt off", 14, O, 9}, {7503, "notaunt", 14, O, 9}, {7509, "no taunt", 14, O, 9}, {7513, "hold", 15, F, 10},
    {690, "hold on", 16, N, 10},  {691, "hold off", 17, O, 10}, {6840, "ghold", 18, F, 11}, {6839, "ghold on", 19, N, 11},
    {6842, "ghold off", 20, O, 11}, {9299, "focus", 24, F, 13}, {692, "focus on", 25, N, 13}, {693, "focus off", 26, O, 13},
    {3272, "feign", 27},          {694, "spellhold", 21, F, 12}, {695, "spellhold on", 22, N, 12}, {9300, "no cast", 22, N, 12},
    {696, "spellhold off", 23, O, 12}, {7500, "back off", 28}, {7501, "calm down", 28}, {7504, "get lost", 29},
    {6848, "leave", 29},          {13103, "target", 30},      {705, "qattack", 3},
};
// The attack words (eqstr 13092..13101), compared as prefixes; a name may follow.
constexpr const char* kAttackWords[] = {"attack", "kill", "kick", "maim", "slay", "murder", "execute", "sack", "destroy", "whack"};

} // namespace

const Spawn* SpawnNameLookup::find(const WorldState& w, std::string_view name, bool display, const GroupMember* member) {
    if (name.empty()) return nullptr;
    refresh(w);
    key_.clear();
    for (char c : name) key_ += ascii_lower(c);
    const Spawn* best = nullptr;
    const auto rank = [member](const Spawn& s) {
        return std::tuple{s.is_corpse, member && member->merc && !s.mercenary, s.is_npc, s.id};
    };
    const auto consider = [&](const Index& index) {
        auto [it, end] = index.equal_range(key_);
        for (; it != end; ++it) {
            const auto candidate = w.spawns.find(it->second);
            if (candidate == w.spawns.end()) continue;
            const auto& s = candidate->second;
            if (member) {
                if (s.is_npc && !s.mercenary && !member->merc) continue;
                if (member->merc && !s.is_npc && !s.mercenary) continue;
                if (Spawn::GetSpawnType(&s) == eSpawnType::MOUNT) continue;
            }
            if (!best || rank(s) < rank(*best)) best = &s;
        }
    };
    consider(exact_);
    // An explicitly identified mercenary outranks an unmarked NPC used only as a fallback.
    if (display && (!best || best->is_corpse || (member && member->merc && !best->mercenary))) consider(shown_);
    return best;
}

const Spawn* SpawnNameLookup::pet_of(const WorldState& w, std::uint32_t owner) {
    if (!owner) return nullptr;
    refresh(w);
    if (owners_dirty_) {
        pets_.clear();
        for (const auto& [id, s] : w.spawns)
            if (s.pet_owner_id) pets_.emplace(s.pet_owner_id, id);
        owners_dirty_ = false;
    }
    // Recheck live flags at lookup. Mercenaries can carry MasterID too. RoF2 reads the owner's PetID
    // (+0x2b4) instead; which spawns it can name is not traced (docs/unknowns.md "Group pet targeting").
    const Spawn* best = nullptr;
    auto [it, end] = pets_.equal_range(owner);
    for (; it != end; ++it) {
        const auto candidate = w.spawns.find(it->second);
        if (candidate == w.spawns.end()) continue;
        const auto& s = candidate->second;
        if (s.pet_owner_id == owner && s.id != owner && s.targetable && !s.is_corpse && !s.temp_pet &&
            !s.mercenary && Spawn::GetSpawnType(&s) == eSpawnType::PET && (!best || s.id < best->id))
            best = &s;
    }
    return best;
}

void SpawnNameLookup::refresh(const WorldState& w) {
    if (&w == world_ && w.spawn_set_serial == serial_ && w.spawns.size() == count_) return;
    exact_.clear();
    shown_.clear();
    pets_.clear();
    owners_dirty_ = false;
    for (const auto& [id, s] : w.spawns) {
        if (s.pet_owner_id) pets_.emplace(s.pet_owner_id, id);
        std::string key;
        for (char c : s.name) key += ascii_lower(c);
        std::string shown;
        for (char c : display_name(s.name)) shown += ascii_lower(c);
        // Some servers send a clean group name with only the numeric suffix removed.
        const auto n = key.find_last_not_of("0123456789") + 1;
        if (n && n < key.size() && key.compare(0, n, shown) != 0) shown_.emplace(key.substr(0, n), id);
        if (shown != key) shown_.emplace(std::move(shown), id);
        exact_.emplace(std::move(key), id);
    }
    world_ = &w;
    serial_ = w.spawn_set_serial;
    count_ = w.spawns.size();
}

int GroupState::count() const {
    int n = 0;
    for (const auto& m : slots) n += !m.name.empty();
    return n;
}

int GroupState::slot_of(const std::string& name) const {
    if (name.empty()) return -1;
    for (int i = 0; i < kGroupSlots; ++i)
        if (iequals(slots[static_cast<std::size_t>(i)].name, name)) return i;
    return -1;
}

bool GroupState::has_member(const std::string& name) const { return slot_of(name) >= 0; }

bool GroupState::is_leader(const std::string& name) const { return !leader.empty() && iequals(leader, name); }

bool GroupState::add(const std::string& name, std::uint32_t level, bool merc, const std::string& owner) {
    if (name.empty() || has_member(name)) return false;
    for (auto& m : slots) {
        if (!m.name.empty()) continue;
        m = {};
        m.name = name;
        m.level = level;
        m.merc = merc;
        m.owner_name = owner;
        active = true;
        return true;
    }
    return false;
}

bool GroupState::remove(const std::string& name, std::uint32_t spawn_id) {
    int i = slot_of(name);
    if (i < 0) return false;
    slots[static_cast<std::size_t>(i)] = {};
    if (is_leader(name)) leader.clear();
    if (spawn_id != 0) {
        mana_percent.erase(spawn_id);
        endurance_percent.erase(spawn_id);
    }
    if (count() == 0) clear();
    return true;
}

void GroupState::clear() {
    slots = {};
    leader.clear();
    active = false;
    mana_percent.clear();
    endurance_percent.clear();
}

std::optional<ParsedPetCommand> parse_pet_command(const std::string& args) {
    std::string_view a = args;
    while (!a.empty() && a.front() == ' ') a.remove_prefix(1);
    while (!a.empty() && a.back() == ' ') a.remove_suffix(1);
    for (const Word& w : kWords) {
        if (!iequals(a, w.text)) continue;
        ParsedPetCommand p;
        p.command = w.command;
        p.uses_target = w.command == 3;
        p.leader_target = w.command == 1;
        p.toggle = w.toggle;
        p.toggle_index = w.index;
        p.toggle_index2 = w.index2;
        return p;
    }
    for (const char* word : kAttackWords) {
        std::string_view wv = word;
        if (!istarts_with(a, wv)) continue;
        ParsedPetCommand p;
        p.command = 2;
        std::string_view rest = a.substr(wv.size());
        while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
        if (rest.empty()) {
            p.uses_target = true;
        } else {
            // Spaces become underscores, as spawn names have them.
            p.named_target.assign(rest);
            std::replace(p.named_target.begin(), p.named_target.end(), ' ', '_');
            // A spawn id (Hailstone's extension, ParsedPetCommand::target_id): digits alone, above 0.
            std::uint32_t id = 0;
            const char* end = rest.data() + rest.size();
            const auto [at, ec] = std::from_chars(rest.data(), end, id);
            if (ec == std::errc() && at == end && id != 0) p.target_id = id;
        }
        return p;
    }
    return std::nullopt;
}

} // namespace hailstone::game
