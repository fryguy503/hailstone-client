#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace hailstone {

inline constexpr std::size_t kCharacterImportMaxBytes = 512 * 1024;

enum class CharacterImportFileKind { Settings, Layout, Trader, Barter, HotbarSet, Shared, Defaults };

struct CharacterImportFile {
    CharacterImportFileKind kind;
    std::string name;
    bool operator==(const CharacterImportFile&) const = default;
};

struct CharacterImportInput {
    CharacterImportFile file;
    std::string bytes;
    bool operator==(const CharacterImportInput&) const = default;
};

struct CharacterImportSource {
    std::string character;
    std::string world;
    std::vector<CharacterImportFile> files;
};

struct CharacterImportInventory {
    std::vector<CharacterImportSource> sources;
    std::string error;
};

// Read only the physical game data folder. The file names are relative to that folder and preserve their case.
CharacterImportInventory discover_character_import_sources(const std::filesystem::path& root);

// Recheck each selected file name and read bounded snapshots for review and apply.
std::optional<std::vector<CharacterImportInput>> read_character_import_source(
    const std::filesystem::path& root, const CharacterImportSource& source, std::string& error);

} // namespace hailstone
