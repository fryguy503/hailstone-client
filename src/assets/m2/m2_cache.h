#pragma once

// A texture pack's cache (m2cache, tools/m2cache.cpp; docs/m2-models.md "A pack's cache"): one MPQ holding only what
// the pack's override files use, read from its archive folder and CASC install, so the pack stands on the cache alone.
// For the pack author's own use: the files are the game's.
//
// What is kept: each model the pack names (its race, item and spell blocks, the looks their table rows give, its
// placements and .m2ref files) with the files it reads (its skins, textures, .anim files, shared skeletons, particle
// models), each under the name the client asks for it by; the textures and sounds the looks name; and the tables
// those rows come from, made anew in the reference client's DBC layout with only the rows used and only the fields
// the client reads (CreatureDisplayInfo, CreatureModelData, CreatureSoundData, Item, ItemDisplayInfo, ItemVisuals,
// ItemVisualEffects, Spell, SpellVisual, SpellVisualKit, SpellVisualEffectName, SpellVisualKitModelAttach,
// SoundEntries), whether the
// rows were DBC or DB2 ones (assets/dbc/db2_defs.h); AnimationData whole, as the archive folder has it. The cache's
// tables read back as the same looks. The pack's own override files stay in the pack and are not changed.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "assets/m2/m2_creatures.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/m2_spells.h"
#include "assets/mpq/mpq_writer.h"

namespace hailstone::assets {

class MpqArchiveSet;

class M2Cache {
public:
    // The source: the archives (and install) files are read from, and the tables the rows come from.
    M2Cache(const MpqArchiveSet& archives, const CreatureDbcTables& creatures, const ItemDbcTables& items,
            const SpellDbcTables& spells)
        : archives_(archives), creatures_(creatures), items_(items), spells_(spells) {}

    // eq_race_model_overrides.txt's blocks: each row they name (creaturedisplay, texture<n>), its model and skins,
    // with a block's `sounds = creature` its creature sounds (CreatureSoundData), and the blocks' own skins and
    // sound files.
    void add_races(const std::vector<EqRaceModelOverride>& blocks);
    // eq_item_model_overrides.txt's blocks: each Item row they name (itemdbc) with its look, item_visuals.txt's look
    // for it when the pack gives one, and the blocks' own models, textures and glows.
    void add_items(const std::vector<EqItemModelOverride>& blocks, const std::vector<ItemDbcBlock>& item_visuals);
    // eqspell_overrides.txt's blocks: each look and Spell row they name (spell_visual, spelldbc, a stage's own),
    // spell_visuals.txt's look for one when the pack gives it, the blocks' look keys and stages' own models.
    void add_spells(const SpellOverrides& blocks, const std::map<std::int32_t, SpellVisualLook>& spell_visuals);
    // A model by name, with what it reads (placements.txt, an .m2ref's model); `why` names what wants it.
    void add_model(const std::string& name, const std::string& why);
    // A file by name as it is (a texture, a sound).
    void add_file(const std::string& name, const std::string& why);
    // The pack's m2/ folder: a file the archives lack that is there by its name is the pack's own, not a problem.
    void set_loose_folder(const std::filesystem::path& folder);

    // The files, then the tables made from the rows used, ready for write_mpq.
    std::vector<MpqFileToWrite> files() const;
    // Each file wanted and not found, or found and not readable: "<name>: <why> (<what wanted it>)".
    const std::vector<std::string>& problems() const { return problems_; }
    std::size_t models() const { return models_; }
    std::size_t creature_rows() const { return displays_.size(); }
    std::size_t item_rows() const { return item_rows_.size(); }
    std::size_t spell_looks() const { return visuals_.size(); }

private:
    // Stores `bytes` under `name` (the first given wins), and the model's files with it. `stored` is the name it is
    // kept under, when not its own: its skins and .anim files named after it are kept under names made the same way.
    void model(const std::string& name, const std::string& why, const std::string& stored = {});
    // Stores the file (true) or names why not in problems() (with `report`).
    bool file(const std::string& name, const std::string& why, const std::string& stored = {}, bool report = true);
    void look_files(const SpellVisualLook& look, const std::string& why);
    void item_look_files(const ItemLook& look, const std::string& why);

    const MpqArchiveSet& archives_;
    const CreatureDbcTables& creatures_;
    const ItemDbcTables& items_;
    const SpellDbcTables& spells_;
    std::filesystem::path loose_;
    std::map<std::string, std::vector<std::byte>> files_; // by upper-case name
    std::map<std::string, std::string> names_;            // upper-case name -> as given
    std::set<std::string> tried_;                         // upper-case names looked for
    std::vector<std::string> problems_;
    std::size_t models_ = 0;
    std::map<std::int32_t, CreatureLook> displays_;  // the creature rows used
    std::map<std::int32_t, CreatureSounds> creature_sounds_; // the CreatureSoundData rows used
    std::map<std::int32_t, ItemDbcEntry> item_rows_; // the Item rows used
    std::map<std::int32_t, SpellVisualLook> visuals_; // the SpellVisual rows used
    std::map<std::int32_t, std::int32_t> spell_rows_; // the Spell rows used -> their look
    std::map<std::int32_t, std::string> spell_names_;
};

} // namespace hailstone::assets
