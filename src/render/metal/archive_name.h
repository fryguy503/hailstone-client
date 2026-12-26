#pragma once

// The names of the files the Metal module keeps its compiled pipelines in between runs (pipeline_store.h), next to the
// Vulkan pipeline cache. A pipeline compiled for one GPU, system or set of shaders is of no use to another, so each of
// them is in the name, and the files of the others can go. A run writes the pipelines the files do not hold yet into
// one more, its own: metal-<key>-1.pipelines, -2 and so on.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hailstone::render::metal {

inline constexpr std::string_view kArchivePrefix = "metal-", kArchiveSuffix = ".pipelines";
// With this many files the next run starts again with none.
inline constexpr int kMaxArchives = 32;

// What the names of all of one key's files begin with.
inline std::string archive_name(std::string_view gpu, std::string_view system, std::span<const std::uint64_t> library) {
    std::uint64_t hash = 14695981039346656037ull; // FNV-1a
    const auto add = [&hash](std::uint8_t byte) { hash = (hash ^ byte) * 1099511628211ull; };
    for (const std::string_view text : {gpu, system}) {
        for (const char c : text) add(static_cast<std::uint8_t>(c));
        add(0); // so that no two pairs run together to the same text
    }
    for (const std::uint64_t shader : library)
        for (unsigned shift = 0; shift < 64; shift += 8) add(static_cast<std::uint8_t>(shader >> shift));
    return std::format("{}{:016x}-", kArchivePrefix, hash);
}

inline std::string archive_part(std::string_view name, int number) {
    return std::format("{}{}{}", name, number, kArchiveSuffix);
}

// The numbers of the files of `name` in `folder`, in order.
inline std::vector<int> archive_parts(const std::filesystem::path& folder, std::string_view name) {
    std::vector<int> parts;
    std::error_code ec;
    for (int i = 1; i <= kMaxArchives; ++i)
        if (std::filesystem::exists(folder / archive_part(name, i), ec)) parts.push_back(i);
    return parts;
}

// The archives in `folder` that are not of `keep`: another GPU's, system's or version's, and what a save cut short left.
inline std::vector<std::filesystem::path> other_archives(const std::filesystem::path& folder, std::string_view keep) {
    std::vector<std::filesystem::path> others;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::u8string text = it->path().filename().u8string();
        const std::string name(text.begin(), text.end());
        const bool archive = name.starts_with(kArchivePrefix) && name.find(kArchiveSuffix) != std::string::npos;
        if (archive && !(name.starts_with(keep) && name.ends_with(kArchiveSuffix))) others.push_back(it->path());
    }
    return others;
}

// One pipeline Metal cannot write keeps the whole file from being written, and the error does not say which. Those of
// `items` that can be: `writes` tries some of them together, and where it fails each half is tried. Gives up after
// `tries`, with what it has by then: where every try fails the fault is not in the pipelines (a full disk).
template <class T, class Writes>
std::vector<T> writable(const std::vector<T>& items, Writes writes, int tries = 64) {
    std::vector<T> good;
    std::vector<std::vector<T>> left;
    if (!items.empty()) left.push_back(items);
    while (!left.empty() && tries-- > 0) {
        const std::vector<T> some = std::move(left.back());
        left.pop_back();
        if (writes(some)) {
            good.insert(good.end(), some.begin(), some.end());
        } else if (some.size() > 1) {
            const auto half = some.begin() + static_cast<std::ptrdiff_t>(some.size() / 2);
            left.emplace_back(half, some.end());
            left.emplace_back(some.begin(), half); // the first half next
        }
    }
    return good;
}

} // namespace hailstone::render::metal
