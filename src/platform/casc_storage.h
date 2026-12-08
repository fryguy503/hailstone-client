#pragma once

// A local CASC game install, the storage of the newer clients (a folder holding .build.info and Data/data/*.idx), read
// through CascLib (MIT, cmake/Dependencies.cmake): one more source of files for the texture pack's archive folder,
// searched after its MPQ archives (assets/mpq/mpq_archive_set.h, docs/m2-models.md "A CASC install"). Read-only, and
// local only: a storage is never opened online, so nothing is downloaded and nothing is written into the install.
//
// CascLib's header brings <windows.h> on Windows, so only casc_storage.cpp includes it; callers see bytes.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::platform {

class CascStorage {
public:
    // The largest file read (1 GiB). The newer clients' models and textures are far smaller; a larger size is a
    // damaged index, not a file.
    static constexpr std::uint64_t kMaxFileSize = 1ull << 30;

    ~CascStorage();
    CascStorage(const CascStorage&) = delete;
    CascStorage& operator=(const CascStorage&) = delete;

    // Opens the install at `folder` (the one holding .build.info, or a folder inside it). `product`: which of an
    // install's products ("wow", "wow_classic" ...), empty for the one .build.info lists first. `locale`: the files of
    // which language (enUS ...), empty for enUS. Throws std::runtime_error saying why when it does not open.
    static std::unique_ptr<CascStorage> open(const std::filesystem::path& folder, std::string_view product = {},
                                             std::string_view locale = {});

    // The file numbered `id` (its FileDataID), or nullopt when the install has none. Throws std::runtime_error when it
    // has one that cannot be read: damaged, past kMaxFileSize, or encrypted with a key CascLib does not know. Safe from
    // several threads at once (one read at a time).
    std::optional<std::vector<std::byte>> read(std::uint32_t id) const;
    // As read(id), but a block encrypted with a key not known reads as zeros instead of refusing the file: for a data
    // table (DB2), whose encrypted sections its reader leaves out.
    std::optional<std::vector<std::byte>> read_zero_filling(std::uint32_t id) const;
    // The file named `name` ('\\' or '/' between folders, any case), found by the hash of its name the install keeps
    // for older files; nullopt when it keeps none for that name. Throws as read().
    std::optional<std::vector<std::byte>> read_named(std::string_view name) const;
    // Whether the install has a file numbered `id`, without reading it.
    bool has(std::uint32_t id) const;

    const std::filesystem::path& folder() const { return folder_; }
    const std::string& product() const { return product_; } // as asked; empty: .build.info's first

private:
    CascStorage() = default;
    std::optional<std::vector<std::byte>> read_open(const void* what, unsigned flags, const std::string& label) const;

    void* handle_ = nullptr; // CascLib's storage handle
    std::filesystem::path folder_;
    std::string product_;
    mutable std::mutex mutex_;
};

// The CascLib locale flag of a locale name (enUS, deDE ..., any case), or nullopt for a name it has none for.
std::optional<std::uint32_t> casc_locale_flag(std::string_view locale);

} // namespace hailstone::platform
