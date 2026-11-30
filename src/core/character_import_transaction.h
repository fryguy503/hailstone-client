#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone {

struct CharacterImportChange {
    std::string id;
    std::filesystem::path path;
    // Equal snapshots guard a dependency without writing it, even when both snapshots are absent.
    std::optional<std::string> before;
    std::optional<std::string> after;
};

// Backup records contain logical IDs, never destination paths. The caller supplies the same trusted allowlist
// for restore that it uses for import. All paths must be absolute and refer to the Hailstone profile.
using CharacterImportDestination = std::function<std::optional<std::filesystem::path>(std::string_view)>;

// An absent file is a successful read with no value. An empty file has a value.
bool read_character_import_target(const std::filesystem::path& path, std::optional<std::string>& contents,
                                  std::string& error);
bool commit_character_import(const std::filesystem::path& backup_dir,
                             std::span<const CharacterImportChange> changes, std::string& error);
bool character_import_has_history(const std::filesystem::path& backup_dir);
bool has_character_import_backup(const std::filesystem::path& backup_dir,
                                 const CharacterImportDestination& resolve);
bool restore_character_import(const std::filesystem::path& backup_dir,
                              const CharacterImportDestination& resolve, std::string& error,
                              std::vector<std::string>* restored_ids = nullptr);

} // namespace hailstone
