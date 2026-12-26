#include "app/addon_catalog_cache.h"

#include <limits>

namespace hailstone::app {

namespace {

bool read_number(std::string_view text, std::size_t* value) {
    if (text.empty()) return false;
    std::size_t n = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        const std::size_t digit = static_cast<std::size_t>(c - '0');
        if (n > (std::numeric_limits<std::size_t>::max() - digit) / 10) return false;
        n = n * 10 + digit;
    }
    *value = n;
    return true;
}

} // namespace

std::string format_addon_catalog(const AddonCatalogCache& cache) {
    if (cache.records.size() > kAddonCatalogMaxRecords) return {};
    std::string out(kAddonCatalogHeader);
    out += '\n';
    if (cache.fetched && *cache.fetched >= 0) out += "fetched " + std::to_string(*cache.fetched) + "\n";
    for (const AddonCatalogRecord& r : cache.records) {
        if (r.manifest.size() > kAddonCatalogMaxManifestBytes) return {};
        if (r.source.empty()) return {};
        for (const char c : r.source) {
            if (c <= ' ' || c == 0x7f) return {};
        }
        out += "manifest " + r.source + " " + std::to_string(r.manifest.size()) + "\n";
        out += r.manifest;
        out += '\n';
        if (out.size() > kAddonCatalogMaxFileBytes) return {};
    }
    return out;
}

std::optional<AddonCatalogCache> parse_addon_catalog(std::string_view text, std::string* error) {
    auto fail = [&](std::string why) -> std::optional<AddonCatalogCache> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    if (text.empty()) return fail("empty");
    if (text.size() > kAddonCatalogMaxFileBytes) return fail("larger than the file limit");
    const std::string header = std::string(kAddonCatalogHeader) + "\n";
    if (!text.starts_with(header)) return fail("bad header");
    std::size_t pos = header.size();
    AddonCatalogCache cache;
    if (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view line = nl == std::string_view::npos ? text.substr(pos) : text.substr(pos, nl - pos);
        if (line == "fetched" || line.starts_with("fetched ")) {
            if (nl == std::string_view::npos) return fail("cut-off fetched line");
            pos = nl + 1;
            std::size_t seconds = 0;
            constexpr std::string_view kFetchedPrefix = "fetched ";
            const std::string_view value =
                line.starts_with(kFetchedPrefix) ? line.substr(kFetchedPrefix.size()) : std::string_view{};
            if (read_number(value, &seconds) &&
                seconds <= static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()))
                cache.fetched = static_cast<std::int64_t>(seconds);
        }
    }
    while (pos < text.size()) {
        if (cache.records.size() >= kAddonCatalogMaxRecords) return fail("too many records");
        const std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) return fail("cut-off record line");
        const std::string_view line = text.substr(pos, nl - pos);
        pos = nl + 1;
        const std::string_view prefix = "manifest ";
        if (!line.starts_with(prefix)) return fail("bad record line");
        const std::string_view rest = line.substr(prefix.size());
        const std::size_t space = rest.find(' ');
        if (space == std::string_view::npos || space == 0) return fail("bad record line");
        const std::string_view source = rest.substr(0, space);
        std::size_t length = 0;
        if (!read_number(rest.substr(space + 1), &length)) return fail("bad manifest length");
        if (length > kAddonCatalogMaxManifestBytes) return fail("manifest larger than the limit");
        const std::size_t remaining = text.size() - pos;
        if (length >= remaining || text[pos + length] != '\n') return fail("cut-off manifest");
        cache.records.push_back({std::string(source), std::string(text.substr(pos, length))});
        pos += length + 1;
    }
    if (error) error->clear();
    return cache;
}

} // namespace hailstone::app
