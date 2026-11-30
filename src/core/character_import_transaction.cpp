#include "core/character_import_transaction.h"

#include <algorithm>
#include <iterator>
#include <cstdint>
#include <limits>
#include <set>
#include <system_error>
#include <vector>

#include "core/atomic_file.h"
#include "core/byte_io.h"
#include "core/path_utf8.h"
#include "core/sha256.h"
#include "platform/durable_file.h"
#include "platform/read_only_directory.h"
#include "platform/shared_file.h"

namespace hailstone {
namespace {

namespace fs = std::filesystem;
using Directory = platform::ReadOnlyDirectory;
using Bytes = std::optional<std::string>;

constexpr std::size_t kMaxTargetBytes = 2 * 1024 * 1024;
constexpr std::size_t kMaxBackupBytes = 48 * 1024 * 1024;
constexpr std::size_t kMaxRevisionBytes = 48 * 1024 * 1024;
constexpr std::size_t kMaxTargets = 256;
constexpr std::size_t kMaxIdBytes = 256;
constexpr auto kAbsent = std::numeric_limits<std::uint32_t>::max();
constexpr std::string_view kBackupFormat = "Hailstone INI migration 1\n";
constexpr char kPendingFile[] = "migration-pending.hsbak";
constexpr char kLatestFile[] = "migration-latest.hsbak";
constexpr char kLockFile[] = "migration.lock";

bool safe_component(const fs::path& component) {
    const auto text = path_utf8(component);
    return !text.empty() && text != "." && text != ".." &&
           text.find_first_of("\\/:") == std::string::npos && text.find('\0') == std::string::npos;
}

bool absolute_path(const fs::path& path) {
    return path.is_absolute() && std::ranges::all_of(path.relative_path(), safe_component);
}

bool missing(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    return ec == std::errc::no_such_file_or_directory || (!ec && status.type() == fs::file_type::not_found);
}

// Pin each existing component without following links. A missing directory is distinct from an unsafe one.
bool open_directory(const fs::path& path, std::optional<Directory>& directory, bool create = false) {
    if (!absolute_path(path)) return false;
    auto current = path.root_path();
    directory = Directory::open(current, Directory::Sharing::Writes);
    if (!directory) return false;
    for (const auto& component : path.relative_path()) {
        current /= component;
        auto child = directory->child(component);
        if (!child) {
            if (!missing(current)) return false;
            if (!create) {
                directory.reset();
                return true;
            }
            std::error_code ec;
            fs::create_directory(current, ec);
            if (ec) return false;
            child = directory->child(component);
            if (!child) return false;
        }
        directory = std::move(child);
    }
    return true;
}

struct Snapshot {
    std::optional<Directory> parent;
    Bytes contents;
};

std::optional<Snapshot> snapshot(const fs::path& path, std::size_t limit, bool create_parent = false) {
    Snapshot result;
    if (!safe_component(path.filename()) || !open_directory(path.parent_path(), result.parent, create_parent))
        return std::nullopt;
    if (result.parent && !missing(path)) {
        result.contents = result.parent->read(path.filename(), limit);
        if (!result.contents) return std::nullopt;
    }
    return result;
}

std::string path_key(const fs::path& path) {
    auto key = generic_path_utf8(path);
#ifdef _WIN32
    for (auto& ch : key)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
#endif
    return key;
}

bool valid_id(std::string_view id) {
    return !id.empty() && id.size() <= kMaxIdBytes && id.find('\0') == std::string_view::npos;
}

bool unique_target(const fs::path& path, const fs::path& backup_dir, std::set<std::string>& paths) {
    if (!absolute_path(path)) return false;
    const auto key = path_key(path);
    const auto backup = path_key(backup_dir);
    return key != backup && !key.starts_with(backup + '/') && paths.insert(key).second;
}

bool matches_after(const Bytes& current, const std::optional<Sha256Digest>& digest) {
    return current.has_value() == digest.has_value() && (!digest || sha256(*current) == *digest);
}

void write_text(ByteWriter& out, std::string_view contents) {
    out.bytes(std::as_bytes(std::span(contents.data(), contents.size())));
}

std::string text_from(std::span<const std::byte> data) {
    return std::string(reinterpret_cast<const char*>(data.data()), data.size());
}

std::optional<std::string> backup_bytes(std::span<const CharacterImportChange> changes) {
    ByteWriter out;
    write_text(out, kBackupFormat);
    out.le(static_cast<std::uint32_t>(changes.size()));
    for (const auto& change : changes) {
        out.le(static_cast<std::uint32_t>(change.id.size()));
        write_text(out, change.id);
        out.le(change.before ? static_cast<std::uint32_t>(change.before->size()) : kAbsent);
        if (change.before) write_text(out, *change.before);
        out.le(static_cast<std::uint8_t>(change.after.has_value()));
        if (change.after) {
            const auto digest = sha256(*change.after);
            out.bytes(std::as_bytes(std::span(digest)));
        }
        if (out.size() > kMaxBackupBytes - Sha256Digest{}.size()) return std::nullopt;
    }
    const auto checksum = sha256(out.data());
    out.bytes(std::as_bytes(std::span(checksum)));
    return text_from(out.data());
}

struct BackupEntry {
    std::string id;
    Bytes before;
    std::optional<Sha256Digest> after;
};

std::optional<std::vector<BackupEntry>> parse_backup(std::string_view bytes) {
    const auto data = std::as_bytes(std::span(bytes.data(), bytes.size()));
    const auto digest_size = Sha256Digest{}.size();
    if (data.size() < kBackupFormat.size() + sizeof(std::uint32_t) + digest_size ||
        !bytes.starts_with(kBackupFormat)) return std::nullopt;
    const auto fields = data.first(data.size() - digest_size);
    const auto checksum = sha256(fields);
    if (!std::ranges::equal(data.last(digest_size), std::as_bytes(std::span(checksum)))) return std::nullopt;

    ByteReader in(fields);
    in.skip(kBackupFormat.size());
    const auto count = in.le<std::uint32_t>();
    if (count == 0 || count > kMaxTargets) return std::nullopt;
    std::set<std::string> ids;
    std::vector<BackupEntry> entries;
    try {
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto id_length = in.le<std::uint32_t>();
            if (id_length > kMaxIdBytes) return std::nullopt;
            auto id = text_from(in.bytes(id_length));
            if (!valid_id(id) || !ids.insert(id).second) return std::nullopt;
            BackupEntry entry{.id = std::move(id), .before = std::nullopt, .after = std::nullopt};
            const auto size = in.le<std::uint32_t>();
            if (size != kAbsent) {
                if (size > kMaxTargetBytes) return std::nullopt;
                entry.before = text_from(in.bytes(size));
            }
            const auto has_after = in.le<std::uint8_t>();
            if (has_after > 1) return std::nullopt;
            if (has_after) {
                auto digest = std::as_writable_bytes(std::span(entry.after.emplace()));
                std::ranges::copy(in.bytes(digest_size), digest.begin());
            }
            entries.push_back(std::move(entry));
        }
    } catch (const std::out_of_range&) {
        return std::nullopt;
    }
    if (!in.empty()) return std::nullopt;
    return entries;
}

bool write_change(const fs::path& path, const Bytes& expected, const Bytes& replacement) {
    const auto current = snapshot(path, kMaxTargetBytes, !expected && replacement.has_value());
    if (!current || current->contents != expected) return false;
    if (expected == replacement) return true;
    if (replacement) {
        if (!expected) return create_file_atomic(path, *replacement) == AtomicCreate::Created;
        return write_file_atomic(path, *replacement);
    }
    std::error_code ec;
    return fs::remove(path, ec);
}

std::size_t apply(std::span<const CharacterImportChange> changes) {
    std::size_t applied = 0;
    for (const auto& change : changes) {
        if (!write_change(change.path, change.before, change.after)) break;
        ++applied;
    }
    return applied;
}

bool rollback(std::span<const CharacterImportChange> changes) {
    bool restored = true;
    for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
        if (it->after != it->before && !write_change(it->path, it->after, it->before)) restored = false;
    }
    return restored;
}

bool guards_match(std::span<const CharacterImportChange> changes) {
    return std::ranges::all_of(changes, [](const CharacterImportChange& change) {
        if (change.before != change.after) return true;
        const auto current = snapshot(change.path, kMaxTargetBytes);
        return current && current->contents == change.before;
    });
}

bool discard_pending(const fs::path& pending) {
    std::error_code ec;
    fs::remove(pending, ec);
    return !ec;
}

struct RestorePlan {
    std::vector<CharacterImportChange> changes;
    std::vector<std::string> ids;
    std::string record;
    bool interrupted = false;
};

std::optional<RestorePlan> restore_plan(const fs::path& backup_dir, const CharacterImportDestination& resolve,
                                       std::string& error) {
    auto record = snapshot(backup_dir / kPendingFile, kMaxBackupBytes);
    if (!record) {
        error = "Hailstone could not read the import recovery record.";
        return std::nullopt;
    }
    const bool interrupted = record->contents.has_value();
    if (!interrupted) record = snapshot(backup_dir / kLatestFile, kMaxBackupBytes);
    if (!record || !record->contents) {
        error = "There is no INI import backup.";
        return std::nullopt;
    }
    auto entries = parse_backup(*record->contents);
    if (!entries || !resolve) {
        error = "The INI import backup could not be read.";
        return std::nullopt;
    }
    RestorePlan plan{.changes = {}, .ids = {}, .record = std::move(*record->contents), .interrupted = interrupted};
    std::set<std::string> targets;
    std::size_t current_size = 0;
    for (auto& entry : *entries) {
        auto target = resolve(entry.id);
        if (!target || !unique_target(*target, backup_dir, targets)) {
            error = "The INI import backup has an invalid destination.";
            return std::nullopt;
        }
        auto current = snapshot(*target, kMaxTargetBytes);
        if (!current || (!(interrupted && current->contents == entry.before) &&
                         !matches_after(current->contents, entry.after))) {
            error = "The settings changed after import. The backup cannot replace those edits.";
            return std::nullopt;
        }
        if (current->contents) current_size += current->contents->size();
        if (current_size > kMaxRevisionBytes) {
            error = "The changed settings are too large to restore.";
            return std::nullopt;
        }
        if (current->contents != entry.before) plan.ids.push_back(entry.id);
        plan.changes.push_back({std::move(entry.id), std::move(*target), std::move(current->contents), std::move(entry.before)});
    }
    return plan;
}

} // namespace

bool read_character_import_target(const fs::path& path, Bytes& contents, std::string& error) {
    error.clear();
    auto read = snapshot(path, kMaxTargetBytes);
    if (!read) {
        error = "Hailstone could not read import destination " + path_utf8(path.filename()) + '.';
        return false;
    }
    contents = std::move(read->contents);
    return true;
}

bool commit_character_import(const fs::path& backup_dir, std::span<const CharacterImportChange> changes,
                             std::string& error) {
    error.clear();
    std::set<std::string> ids, paths;
    std::vector<CharacterImportChange> edits;
    std::size_t original_size = 0;
    std::size_t imported_size = 0;
    bool has_writes = false;
    for (const auto& change : changes) {
        if (edits.size() == kMaxTargets || !valid_id(change.id) || !ids.insert(change.id).second ||
            !unique_target(change.path, backup_dir, paths) ||
            (change.before && change.before->size() > kMaxTargetBytes) ||
            (change.after && change.after->size() > kMaxTargetBytes)) {
            error = "An import destination is invalid, duplicated or too large.";
            return false;
        }
        if (change.before) original_size += change.before->size();
        if (change.after) imported_size += change.after->size();
        if (original_size > kMaxBackupBytes || imported_size > kMaxRevisionBytes) {
            error = "The import settings are too large.";
            return false;
        }
        if (change.before != change.after) has_writes = true;
        edits.push_back(change);
    }
    if (edits.empty()) return true;

    std::optional<Directory> backup_handle;
    if (!open_directory(backup_dir, backup_handle, true)) {
        error = "Hailstone could not open the import backup folder.";
        return false;
    }
    const auto lock = platform::ScopedFileLock::try_acquire(backup_dir / kLockFile, platform::FileLockMode::Exclusive,
                                                            platform::LockFolder::Ordinary);
    if (!lock) {
        error = "The import backup folder is busy or is unavailable.";
        return false;
    }
    const auto latest = backup_dir / kLatestFile;
    const auto pending = backup_dir / kPendingFile;
    if (!missing(pending)) {
        error = "An import was interrupted. Restore its backup before importing again.";
        return false;
    }
    if (!missing(latest) && !backup_handle->read(latest.filename(), kMaxBackupBytes)) {
        error = "Hailstone could not read the previous import backup.";
        return false;
    }
    for (const auto& change : edits) {
        const auto current = snapshot(change.path, kMaxTargetBytes);
        if (!current || current->contents != change.before) {
            error = "The destination changed after preview. Review the import again.";
            return false;
        }
    }
    if (!has_writes) return true;
    // The record keeps only the files written. A guard (before == after) is checked here and again after the writes,
    // but not kept: a later change to a file the import did not write (the window layout saving itself) must not
    // stop Restore of the ones it did.
    std::vector<CharacterImportChange> written;
    std::ranges::copy_if(edits, std::back_inserter(written),
                         [](const CharacterImportChange& change) { return change.before != change.after; });
    const auto record = backup_bytes(written);
    if (!record || create_file_atomic(pending, *record) != AtomicCreate::Created) {
        error = "Hailstone could not save the import backup.";
        return false;
    }

    const auto applied = apply(edits);
    std::error_code ec;
    if (applied == edits.size() && guards_match(edits) && platform::replace_file_synced(pending, latest, ec)) return true;
    if (rollback(std::span(edits).first(applied)) && discard_pending(pending))
        error = "Hailstone could not save all import changes. The original settings were retained.";
    else
        error = "Hailstone could not finish the import. Use Restore backup to recover it.";
    return false;
}

bool character_import_has_history(const fs::path& backup_dir) {
    std::optional<Directory> directory;
    if (!open_directory(backup_dir, directory)) return true;
    return directory && (!missing(backup_dir / kPendingFile) || !missing(backup_dir / kLatestFile));
}

bool has_character_import_backup(const fs::path& backup_dir, const CharacterImportDestination& resolve) {
    std::string error;
    return restore_plan(backup_dir, resolve, error).has_value();
}

bool restore_character_import(const fs::path& backup_dir, const CharacterImportDestination& resolve,
                              std::string& error, std::vector<std::string>* restored_ids) {
    error.clear();
    if (restored_ids) restored_ids->clear();
    std::optional<Directory> backup_handle;
    if (!open_directory(backup_dir, backup_handle) || !backup_handle) {
        error = "There is no accessible INI import backup.";
        return false;
    }
    const auto lock = platform::ScopedFileLock::try_acquire(backup_dir / kLockFile, platform::FileLockMode::Exclusive,
                                                            platform::LockFolder::Ordinary);
    if (!lock) {
        error = "The import backup folder is busy or is unavailable.";
        return false;
    }
    auto plan = restore_plan(backup_dir, resolve, error);
    if (!plan) return false;
    const auto pending = backup_dir / kPendingFile;
    if (!plan->interrupted && create_file_atomic(pending, plan->record) != AtomicCreate::Created) {
        error = "Hailstone could not prepare the restore.";
        return false;
    }
    const auto applied = apply(plan->changes);
    if (applied == plan->changes.size() && guards_match(plan->changes)) {
        if (discard_pending(pending)) {
            if (restored_ids) *restored_ids = std::move(plan->ids);
            return true;
        }
        error = "Hailstone restored the settings but could not clear the recovery record. Try restoring again.";
        return false;
    }
    const bool recovered = rollback(std::span(plan->changes).first(applied));
    if (recovered && !plan->interrupted && discard_pending(pending))
        error = "Hailstone could not finish the restore. The settings were retained.";
    else
        error = "Hailstone could not finish the restore. The recovery record is still available.";
    return false;
}

} // namespace hailstone
