#include "game/eq_names.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "assets/actor_model_hooks.h"

namespace hailstone::game {

namespace {

// Race ids 1-139 in order (index = id - 1).
constexpr std::string_view kRaces[] = {
    "Human", "Barbarian", "Erudite", "Wood Elf", "High Elf", "Dark Elf", "Half Elf", "Dwarf", "Troll", "Ogre",
    "Halfling", "Gnome", "Aviak", "Werewolf", "Brownie", "Centaur", "Golem", "Giant", "Trakanon", "Venril Sathir",
    "Evil Eye", "Beetle", "Kerran", "Fish", "Fairy", "Froglok", "Froglok Ghoul", "Fungusman", "Gargoyle", "Gasbag",
    "Gelatinous Cube", "Ghost", "Ghoul", "Giant Bat", "Giant Eel", "Giant Rat", "Giant Snake", "Giant Spider", "Gnoll",
    "Goblin", "Gorilla", "Wolf", "Bear", "Freeport Guard", "Demi Lich", "Imp", "Griffin", "Kobold", "Lava Dragon",
    "Lion", "Lizard Man", "Mimic", "Minotaur", "Orc", "Human Beggar", "Pixie", "Drachnid", "Solusek Ro",
    "Bloodgill", "Skeleton", "Shark", "Tunare", "Tiger", "Treant", "Vampire", "Statue of Rallos Zek",
    "Highpass Citizen", "Tentacle Terror", "Wisp", "Zombie", "Qeynos Citizen", "Ship", "Launch", "Piranha",
    "Elemental", "Puma", "Neriak Citizen", "Erudite Citizen", "Bixie", "Reanimated Hand", "Rivervale Citizen",
    "Scarecrow", "Skunk", "Snake Elemental", "Spectre", "Sphinx", "Armadillo", "Clockwork Gnome", "Drake",
    "Halas Citizen", "Alligator", "Grobb Citizen", "Oggok Citizen", "Kaladim Citizen", "Cazic Thule", "Cockatrice",
    "Daisy Man", "Elf Vampire", "Denizen", "Dervish", "Efreeti", "Froglok Tadpole", "Phinigel Autropos", "Leech",
    "Swordfish", "Felguard", "Mammoth", "Eye of Zomm", "Wasp", "Mermaid", "Harpy", "Fayguard", "Drixie",
    "Ghost Ship", "Clam", "Sea Horse", "Dwarf Ghost", "Erudite Ghost", "Sabertooth", "Wolf Elemental", "Gorgon",
    "Dragon Skeleton", "Innoruuk", "Unicorn", "Pegasus", "Djinn", "Invisible Man", "Iksar", "Scorpion", "Vah Shir",
    "Sarnak", "Draglock", "Drolvarg", "Mosquito", "Rhinoceros", "Xalgoz", "Kunark Goblin", "Yeti", "Iksar Citizen",
};

// Ids above the dense table that are common in play.
constexpr std::pair<std::uint32_t, std::string_view> kSparseRaces[] = {
    {240, "Teleport Man"},
    {330, "Froglok"},
    {522, "Drakkin"},
};

struct ClassNames {
    std::string_view name;
    std::string_view abbrev;
};

// Player classes 1-16 (index = id - 1).
constexpr ClassNames kClasses[] = {
    {"Warrior", "WAR"},   {"Cleric", "CLR"},      {"Paladin", "PAL"}, {"Ranger", "RNG"},
    {"Shadow Knight", "SHD"}, {"Druid", "DRU"},    {"Monk", "MNK"},    {"Bard", "BRD"},
    {"Rogue", "ROG"},     {"Shaman", "SHM"},      {"Necromancer", "NEC"}, {"Wizard", "WIZ"},
    {"Magician", "MAG"},  {"Enchanter", "ENC"},   {"Beastlord", "BST"}, {"Berserker", "BER"},
};

// NPC-only class ids.
constexpr std::pair<std::uint32_t, std::string_view> kNpcClasses[] = {
    {40, "Banker"},
    {41, "Merchant"},
    {59, "Discord Merchant"},
    {60, "Adventure Recruiter"},
    {61, "Adventure Merchant"},
    {62, "LDoN Treasure"},
    {63, "Tribute Master"},
    {64, "Guild Tribute Master"},
    {66, "Guild Banker"},
    {67, "Norrath's Keepers Merchant"},
    {68, "Dark Reign Merchant"},
    {69, "Fellowship Master"},
    {70, "Alternate Currency Merchant"},
    {71, "Mercenary Liaison"},
};

constexpr std::uint32_t kGmClassFirst = 20; // 20-35: GM trainers for classes 1-16
constexpr std::uint32_t kGmClassLast = 35;

// The server's names (set_class_name_override): each class's owners in the order they last named it, the latest
// last. `any` spares a stock server the lock.
struct ClassNameOverride {
    std::uint64_t owner = 0;
    std::string name, short_name;
};
// A new class (register_extra_class): an owner's names for it and the stock class it is like.
struct ExtraClassEntry {
    std::uint64_t owner = 0;
    std::string name, short_name;
    std::uint32_t like = 0;
};
constexpr std::size_t kExtraClasses = kExtraClassLast - kExtraClassFirst + 1;
static_assert(kStockPlayerClasses == std::size(kClasses) && kExtraClassFirst == kStockPlayerClasses + 1 &&
              kExtraClassLast < kGmClassFirst && kExtraClassLast <= 32);

struct ClassNameOverrides {
    std::mutex mutex;
    std::array<std::vector<ClassNameOverride>, std::size(kClasses)> classes;
    std::array<std::vector<ExtraClassEntry>, kExtraClasses> extra;
    std::atomic<bool> any{false}, any_extra{false};
    std::atomic<std::uint64_t> revision{1};

    void changed() { // under the lock
        auto has = [](const auto& v) { return !v.empty(); };
        any.store(std::any_of(classes.begin(), classes.end(), has), std::memory_order_release);
        any_extra.store(std::any_of(extra.begin(), extra.end(), has), std::memory_order_release);
        revision.fetch_add(1, std::memory_order_acq_rel);
    }
};
ClassNameOverrides& overrides() {
    static ClassNameOverrides o;
    return o;
}

bool is_extra_id(std::uint32_t class_id) { return class_id >= kExtraClassFirst && class_id <= kExtraClassLast; }

// The latest owner's registration of new class `class_id` (17-19), or nullopt.
std::optional<ExtraClassEntry> extra_of(std::uint32_t class_id) {
    ClassNameOverrides& o = overrides();
    if (!o.any_extra.load(std::memory_order_acquire) || !is_extra_id(class_id)) return std::nullopt;
    std::lock_guard lock(o.mutex);
    const auto& owners = o.extra[class_id - kExtraClassFirst];
    if (owners.empty()) return std::nullopt;
    return owners.back();
}

// The latest owner's names for player class `class_id` (1-16, or a registered new class 17-19), either of which may
// be empty.
std::optional<std::pair<std::string, std::string>> override_of(std::uint32_t class_id) {
    if (is_extra_id(class_id)) {
        auto e = extra_of(class_id);
        if (!e) return std::nullopt;
        return std::pair{std::move(e->name), std::move(e->short_name)};
    }
    ClassNameOverrides& o = overrides();
    if (!o.any.load(std::memory_order_acquire) || class_id < 1 || class_id > std::size(kClasses)) return std::nullopt;
    std::lock_guard lock(o.mutex);
    const auto& owners = o.classes[class_id - 1];
    if (owners.empty()) return std::nullopt;
    return std::pair{owners.back().name, owners.back().short_name};
}

bool printable(std::string_view text) {
    return std::none_of(text.begin(), text.end(), [](char ch) {
        const auto b = static_cast<unsigned char>(ch);
        return b < 0x20 || b == 0x7f;
    });
}

} // namespace

std::string race_name(std::uint32_t race_id) {
    if (race_id >= 1 && race_id <= std::size(kRaces)) return std::string(kRaces[race_id - 1]);
    for (const auto& [id, name] : kSparseRaces)
        if (id == race_id) return std::string(name);
    // A new race's name from the extension that gives it (assets/actor_model_hooks.h), else the number.
    if (std::string extra = assets::extra_race_name(race_id); !extra.empty()) return extra;
    return "Race " + std::to_string(race_id);
}

bool is_playable_race(std::uint32_t race_id) {
    return (race_id >= 1 && race_id <= 12) || race_id == 128 || race_id == 130 || race_id == 330 || race_id == 522;
}

std::string stock_class_name(std::uint32_t class_id) {
    if (class_id >= 1 && class_id <= std::size(kClasses)) return std::string(kClasses[class_id - 1].name);
    if (class_id >= kGmClassFirst && class_id <= kGmClassLast)
        return std::string(kClasses[class_id - kGmClassFirst].name) + " Guildmaster";
    for (const auto& [id, name] : kNpcClasses)
        if (id == class_id) return std::string(name);
    return "Class " + std::to_string(class_id);
}

std::string stock_class_short_name(std::uint32_t class_id) {
    if (class_id >= 1 && class_id <= std::size(kClasses)) return std::string(kClasses[class_id - 1].abbrev);
    return stock_class_name(class_id);
}

std::string class_name(std::uint32_t class_id) {
    if (class_id >= kGmClassFirst && class_id <= kGmClassLast)
        return class_name(class_id - kGmClassFirst + 1) + " Guildmaster";
    if (auto o = override_of(class_id); o && !o->first.empty()) return std::move(o->first);
    return stock_class_name(class_id);
}

std::uint32_t chat_class_color(std::uint32_t class_id) {
    constexpr std::array<std::uint32_t, 16> palette{
        0xdba774, 0xe9d1a8, 0xbfa6fa, 0xc788b1, 0x9dca8b, 0xebba89, 0xe3d677, 0xc4a4f1,
        0xf3ac72, 0x85c8c2, 0xbf9bdb, 0xa1b4f5, 0xf3a49c, 0xe0a5ee, 0x87d8ad, 0xeb975b};
    class_id = rules_class(class_id); // a new class takes its stock class's colour
    return class_id > 0 && class_id <= palette.size() ? palette[class_id - 1] : 0;
}

std::string class_short_name(std::uint32_t class_id) {
    if (class_id >= 1 && class_id <= std::size(kClasses)) {
        if (auto o = override_of(class_id); o && !o->second.empty()) return std::move(o->second);
        return std::string(kClasses[class_id - 1].abbrev);
    }
    if (auto o = override_of(class_id); o && !o->second.empty()) return std::move(o->second); // a new class's
    return class_name(class_id);
}

bool register_extra_class(std::uint64_t owner, std::uint32_t class_id, std::string_view name,
                          std::string_view short_name, std::uint32_t like) {
    if (owner == 0 || !is_extra_id(class_id) || like > kStockPlayerClasses) return false;
    ClassNameOverrides& o = overrides();
    if (like == 0) { // take it back
        std::lock_guard lock(o.mutex);
        std::erase_if(o.extra[class_id - kExtraClassFirst],
                      [owner](const ExtraClassEntry& e) { return e.owner == owner; });
        o.changed();
        return true;
    }
    if (name.empty() || name.size() > kClassNameMax || short_name.size() > kClassShortNameMax || !printable(name) ||
        !printable(short_name))
        return false;
    std::lock_guard lock(o.mutex);
    auto& owners = o.extra[class_id - kExtraClassFirst];
    std::erase_if(owners, [owner](const ExtraClassEntry& e) { return e.owner == owner; });
    owners.push_back({owner, std::string(name), std::string(short_name), like});
    o.changed();
    return true;
}

std::uint32_t extra_class_like(std::uint32_t class_id) {
    auto e = extra_of(class_id);
    return e ? e->like : 0;
}

std::uint32_t rules_class(std::uint32_t class_id) {
    if (!is_extra_id(class_id)) return class_id;
    const std::uint32_t like = extra_class_like(class_id);
    return like ? like : class_id;
}

std::uint32_t rules_class_mask(std::uint32_t mask) {
    if (!overrides().any_extra.load(std::memory_order_acquire)) return mask;
    for (std::uint32_t c = kExtraClassFirst; c <= kExtraClassLast; ++c)
        if (mask & (1u << (c - 1)))
            if (std::uint32_t like = extra_class_like(c)) mask |= 1u << (like - 1);
    return mask;
}

bool is_player_class(std::uint32_t class_id) {
    return (class_id >= 1 && class_id <= kStockPlayerClasses) || extra_class_like(class_id) != 0;
}

bool set_class_name_override(std::uint64_t owner, std::uint32_t class_id, std::string_view name,
                             std::string_view short_name) {
    if (owner == 0 || class_id < 1 || class_id > std::size(kClasses) || name.size() > kClassNameMax ||
        short_name.size() > kClassShortNameMax || !printable(name) || !printable(short_name))
        return false;
    ClassNameOverrides& o = overrides();
    std::lock_guard lock(o.mutex);
    auto& owners = o.classes[class_id - 1];
    std::erase_if(owners, [owner](const ClassNameOverride& e) { return e.owner == owner; });
    if (!name.empty() || !short_name.empty()) owners.push_back({owner, std::string(name), std::string(short_name)});
    o.changed();
    return true;
}

void clear_class_name_overrides(std::uint64_t owner) {
    ClassNameOverrides& o = overrides();
    if (!o.any.load(std::memory_order_acquire) && !o.any_extra.load(std::memory_order_acquire)) return;
    std::lock_guard lock(o.mutex);
    bool erased = false;
    for (auto& owners : o.classes)
        erased |= std::erase_if(owners, [owner](const ClassNameOverride& e) { return e.owner == owner; }) > 0;
    for (auto& owners : o.extra)
        erased |= std::erase_if(owners, [owner](const ExtraClassEntry& e) { return e.owner == owner; }) > 0;
    if (erased) o.changed();
}

void clear_class_name_overrides() {
    ClassNameOverrides& o = overrides();
    if (!o.any.load(std::memory_order_acquire) && !o.any_extra.load(std::memory_order_acquire)) return;
    std::lock_guard lock(o.mutex);
    for (auto& owners : o.classes) owners.clear();
    for (auto& owners : o.extra) owners.clear();
    o.changed();
}

std::optional<std::string> class_name_override(std::uint32_t class_id, bool short_name) {
    auto o = override_of(class_id);
    if (!o) return std::nullopt;
    std::string& name = short_name ? o->second : o->first;
    if (name.empty()) return std::nullopt;
    return std::move(name);
}

std::uint64_t class_names_revision() { return overrides().revision.load(std::memory_order_acquire); }

std::string class_list_name(std::span<const std::uint32_t> class_ids, bool abbreviate) {
    std::string out;
    for (std::uint32_t id : class_ids) {
        if (id == 0) continue;
        if (!out.empty()) out += abbreviate ? "/" : " / ";
        out += abbreviate ? class_short_name(id) : class_name(id);
    }
    return out.empty() ? std::string("None") : out;
}

std::string class_mask_name(std::uint32_t mask) {
    std::string out;
    for (std::size_t c = 0; c < kExtraClassLast; ++c) {
        if (!((mask >> c) & 1u)) continue;
        if (c >= kStockPlayerClasses && !extra_class_like(static_cast<std::uint32_t>(c + 1))) continue; // unregistered
        const std::string short_name = class_short_name(static_cast<std::uint32_t>(c + 1));
        std::string_view a = short_name; // "WAR" -> "War"
        if (!out.empty()) out += '/';
        out += a.substr(0, 1);
        for (char ch : a.substr(1)) out += static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    }
    return out;
}

std::uint32_t language_eqstr(std::uint32_t lang) {
    // The language names' eqstr ids come in runs: languages first .. first + count - 1 say id .. id + count - 1.
    struct Run {
        std::uint32_t first, id, count;
    };
    static constexpr Run kRuns[] = {
        {0, 3114, 1},  {1, 3200, 9},  {13, 3209, 8}, {10, 3217, 1}, {21, 3218, 1},
        {11, 3219, 2}, {22, 3221, 3}, {25, 7658, 2},
    };
    for (const Run& run : kRuns)
        if (lang >= run.first && lang - run.first < run.count) return run.id + (lang - run.first);
    return 3115;
}

std::uint32_t deity_eqstr(std::uint32_t deity) {
    // CEverQuest::GetDeityDesc: deities 201..216 say eqstr 3251.. in this order; any other id 3250 (agnostic).
    static constexpr std::uint32_t kDeity[] = {0xcb3, 0xcbe, 0xcb5, 0xcb8, 0xcb4, 0xcb6, 0xcb7, 0xcb9,
                                               0xcbb, 0xcbc, 0xcc2, 0xcba, 0xcbd, 0xcbf, 0xcc0, 0xcc1};
    return deity >= 0xc9 && deity - 0xc9 < std::size(kDeity) ? kDeity[deity - 0xc9] : 0xcb2;
}

} // namespace hailstone::game
