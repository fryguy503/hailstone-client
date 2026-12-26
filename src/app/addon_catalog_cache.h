#pragma once

// The store's kept manifests (addons/catalog.txt, app/addon_manager.h): pure text <-> records, so the signature of
// every manifest is checked again at each read. Text:
//
//   hailstone-addon-catalog 1
//   fetched <unix seconds>
//   manifest <source> <bytes>
//   <exactly that many bytes of the raw manifest, then a line break>
//
// The fetched line is the time the last full fetch ended (floor); a missing or bad line is nullopt (old), and the
// manifests are still used. A bad header, count, length or a cut-off file ignores the whole cache.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::app {

inline constexpr std::string_view kAddonCatalogHeader = "hailstone-addon-catalog 1";
inline constexpr std::size_t kAddonCatalogMaxManifestBytes = 64 * 1024; // what the manager fetches
inline constexpr std::size_t kAddonCatalogMaxRecords = 4096;            // as the index
inline constexpr std::size_t kAddonCatalogMaxFileBytes = 8 * 1024 * 1024;

struct AddonCatalogRecord {
    std::string source;   // addon_source_text: owner/repo, owner/repo@tag or owner/repo#branch
    std::string manifest; // raw manifest text
};

struct AddonCatalogCache {
    std::optional<std::int64_t> fetched; // unix seconds; nullopt when missing or bad
    std::vector<AddonCatalogRecord> records;
};

// The text for `cache`; "" when a limit is exceeded or a source cannot be written on one line.
std::string format_addon_catalog(const AddonCatalogCache& cache);
// The cache in `text`; nullopt with *error why not (empty, bad header, over a limit, bad record, cut off).
std::optional<AddonCatalogCache> parse_addon_catalog(std::string_view text, std::string* error = nullptr);

} // namespace hailstone::app
