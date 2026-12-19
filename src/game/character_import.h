#pragma once

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/character_import_source.h"

namespace hailstone {
class Config;
class IniFile;
}

namespace hailstone::game {

// Only a new profile inherits bindings and portable options. Upgrades keep existing and reset bindings.
void seed_portable_options(const IniFile& source, Config& config);

// Paths are relative to the active character. nullopt represents a file that does not exist.
using CharacterImportFiles = std::map<std::filesystem::path, std::optional<std::string>>;

enum class CharacterImportDisposition { Add, Replace, Preserve, Match };

struct CharacterImportEdit {
    std::filesystem::path destination;
    std::string section;
    std::string key;
    std::optional<std::string> value;
    bool whole_file = false;
};

struct CharacterImportRow {
    std::string group; // Source filename.
    std::string label;
    std::string incoming;
    std::string current;
    CharacterImportDisposition disposition = CharacterImportDisposition::Add;
    std::vector<CharacterImportEdit> edits;
};

struct CharacterImportPlan {
    std::vector<CharacterImportRow> rows;
    std::string error;
};

bool valid_character_import_destination(const std::filesystem::path& path);
std::vector<std::filesystem::path> character_import_destinations(std::span<const CharacterImportInput> sources);
CharacterImportPlan plan_character_import(std::span<const CharacterImportInput> sources,
                                          const CharacterImportFiles& current);

// Returns only the files changed by the chosen rows. Replacing any existing value requires authorization.
std::optional<CharacterImportFiles> select_character_import(const CharacterImportPlan& plan,
    const CharacterImportFiles& current, std::span<const std::size_t> selected, bool authorize_replace, std::string& error);

} // namespace hailstone::game
