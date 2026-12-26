// The store's kept manifests as text (app/addon_catalog_cache.h): raw manifests survive a round trip, the limits
// hold at their exact edges, and malformed input ignores the whole cache.

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "app/addon_catalog_cache.h"

using namespace hailstone::app;

namespace {

AddonCatalogRecord record(const std::string& source, const std::string& manifest) {
    return AddonCatalogRecord{source, manifest};
}

// A valid cache text of exactly `size` bytes (the record lines and manifests sized to fit).
std::string cache_text_of_size(std::size_t size) {
    std::string out = std::string(kAddonCatalogHeader) + "\nfetched 1\n";
    if (out.size() > size) return {};
    const std::string big(kAddonCatalogMaxManifestBytes, 'a');
    std::size_t n = 0;
    while (true) {
        const std::string line = "manifest o/r" + std::to_string(n) + " " + std::to_string(big.size()) + "\n";
        const std::size_t record_size = line.size() + big.size() + 1;
        if (out.size() + record_size > size) break;
        out += line;
        out += big;
        out += '\n';
        ++n;
    }
    const std::size_t remaining = size - out.size();
    if (remaining == 0) return out;
    for (std::size_t len = 0; len <= kAddonCatalogMaxManifestBytes; ++len) {
        const std::string line = "manifest z " + std::to_string(len) + "\n";
        if (line.size() + len + 1 == remaining) {
            out += line;
            out += std::string(len, 'b');
            out += '\n';
            return out;
        }
    }
    return {};
}

} // namespace

TEST_CASE("addon_catalog_cache: round trip of zero, one and three manifests") {
    for (const std::vector<AddonCatalogRecord>& records :
         std::vector<std::vector<AddonCatalogRecord>>{{}, {record("owner/one", "hailstone-addon 1\nname one\n")},
                                                       {record("owner/one", "hailstone-addon 1\nname one\n"),
                                                        record("owner/two@v1",
                                                               "hailstone-addon 1\nname two\nline\nline\n"),
                                                        record("owner/three#dev", "hailstone-addon 1\nname three\n")}}) {
        const AddonCatalogCache before{1234567890, records};
        const std::string text = format_addon_catalog(before);
        REQUIRE_FALSE(text.empty());
        std::string why;
        const auto after = parse_addon_catalog(text, &why);
        REQUIRE_MESSAGE(after, why);
        CHECK(after->fetched == before.fetched);
        REQUIRE(after->records.size() == records.size());
        for (std::size_t i = 0; i < records.size(); ++i) {
            CHECK(after->records[i].source == records[i].source);
            CHECK(after->records[i].manifest == records[i].manifest);
        }
    }
}

TEST_CASE("addon_catalog_cache: a manifest holding a record line round trips") {
    const std::string raw = "hailstone-addon 1\nmanifest x 5\nname tricky\n";
    const AddonCatalogCache cache{42, {record("owner/tricky", raw)}};
    const auto parsed = parse_addon_catalog(format_addon_catalog(cache));
    REQUIRE(parsed);
    REQUIRE(parsed->records.size() == 1);
    CHECK(parsed->records[0].manifest == raw);
    CHECK(parsed->fetched == 42);
}

TEST_CASE("addon_catalog_cache: the manifest size limit, 65536 bytes passes and 65537 does not") {
    const AddonCatalogCache at_limit{1, {record("owner/a", std::string(kAddonCatalogMaxManifestBytes, 'a'))}};
    const auto parsed = parse_addon_catalog(format_addon_catalog(at_limit));
    REQUIRE(parsed);
    REQUIRE(parsed->records.size() == 1);
    CHECK(parsed->records[0].manifest.size() == 65536);
    const AddonCatalogCache over{1, {record("owner/a", std::string(kAddonCatalogMaxManifestBytes + 1, 'a'))}};
    CHECK(format_addon_catalog(over).empty());
    // The parser refuses a hand-made record of 65537 bytes (not merely an empty text from the formatter).
    const std::string over_text = "hailstone-addon-catalog 1\nfetched 1\nmanifest owner/a 65537\n" +
                                  std::string(kAddonCatalogMaxManifestBytes + 1, 'a') + "\n";
    CHECK_FALSE(parse_addon_catalog(over_text));
}

TEST_CASE("addon_catalog_cache: the record limit, 4096 records pass and 4097 do not") {
    std::vector<AddonCatalogRecord> records;
    for (std::size_t i = 0; i < kAddonCatalogMaxRecords; ++i)
        records.push_back(record("owner/a" + std::to_string(i), "m"));
    const auto parsed = parse_addon_catalog(format_addon_catalog(AddonCatalogCache{1, records}));
    REQUIRE(parsed);
    CHECK(parsed->records.size() == 4096);
    records.push_back(record("owner/a4096", "m"));
    CHECK(format_addon_catalog(AddonCatalogCache{1, records}).empty());
    // The parser refuses a hand-made 4097-record text.
    std::string over_text = "hailstone-addon-catalog 1\nfetched 1\n";
    for (std::size_t i = 0; i < kAddonCatalogMaxRecords + 1; ++i)
        over_text += "manifest owner/a" + std::to_string(i) + " 1\nm\n";
    CHECK_FALSE(parse_addon_catalog(over_text));
}

TEST_CASE("addon_catalog_cache: the file size limit holds for the parser and the formatter") {
    const std::string exact = cache_text_of_size(kAddonCatalogMaxFileBytes);
    REQUIRE(exact.size() == kAddonCatalogMaxFileBytes);
    const auto parsed = parse_addon_catalog(exact);
    REQUIRE(parsed);
    CHECK(format_addon_catalog(*parsed).size() == kAddonCatalogMaxFileBytes);
    const std::string over_text = cache_text_of_size(kAddonCatalogMaxFileBytes + 1);
    REQUIRE(over_text.size() == kAddonCatalogMaxFileBytes + 1);
    CHECK_FALSE(parse_addon_catalog(over_text));
    AddonCatalogCache over = *parsed;
    REQUIRE_FALSE(over.records.empty());
    over.records.back().manifest.push_back('b');
    CHECK(format_addon_catalog(over).empty());
}

TEST_CASE("addon_catalog_cache: bad header, length or cut-off file ignores the whole cache") {
    const std::string good = format_addon_catalog(AddonCatalogCache{10, {record("owner/a", "name a\n")}});
    REQUIRE_FALSE(good.empty());
    CHECK_FALSE(parse_addon_catalog(""));
    CHECK_FALSE(parse_addon_catalog("hailstone-addon-catalog 2\nmanifest x 1\na\n"));
    CHECK_FALSE(parse_addon_catalog("something-else 1\n"));
    // A length past the end.
    CHECK_FALSE(parse_addon_catalog("hailstone-addon-catalog 1\nmanifest owner/a 5\nabc\n"));
    // A negative or non-number length.
    CHECK_FALSE(parse_addon_catalog("hailstone-addon-catalog 1\nmanifest owner/a -1\n\n"));
    CHECK_FALSE(parse_addon_catalog("hailstone-addon-catalog 1\nmanifest owner/a five\n\n"));
    // Cut off in the header, the record line, the manifest and its trailing line break.
    CHECK_FALSE(parse_addon_catalog(good.substr(0, 10)));
    CHECK_FALSE(parse_addon_catalog(good.substr(0, good.find("manifest ") + 12)));
    CHECK_FALSE(parse_addon_catalog(good.substr(0, good.find("name a"))));
    CHECK_FALSE(parse_addon_catalog(good.substr(0, good.size() - 1)));
}

TEST_CASE("addon_catalog_cache: a missing or bad fetched line counts as old, the manifests stay") {
    const std::string records = "manifest owner/a 7\nname a\n\n";
    for (const std::string& text : std::vector<std::string>{
             "hailstone-addon-catalog 1\n" + records,
             "hailstone-addon-catalog 1\nfetched\n" + records,
             "hailstone-addon-catalog 1\nfetched x\n" + records,
             "hailstone-addon-catalog 1\nfetched -5\n" + records,
         }) {
        const auto parsed = parse_addon_catalog(text);
        REQUIRE(parsed);
        CHECK_FALSE(parsed->fetched);
        REQUIRE(parsed->records.size() == 1);
        CHECK(parsed->records[0].source == "owner/a");
        CHECK(parsed->records[0].manifest == "name a\n");
    }
}
