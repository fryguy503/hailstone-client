#pragma once

// The name of the file the Metal module keeps its compiled pipelines in between runs (pipeline_store.h), next to the
// Vulkan pipeline cache. A pipeline compiled for one GPU, system or set of shaders is of no use to another, so each of
// them is in the name, and the files of the others can go.

#include <cstdint>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::render::metal {

inline constexpr std::string_view kArchivePrefix = "metal-", kArchiveSuffix = ".pipelines";

inline std::string archive_name(std::string_view gpu, std::string_view system, std::span<const std::uint64_t> library) {
    std::uint64_t hash = 14695981039346656037ull; // FNV-1a
    const auto add = [&hash](std::uint8_t byte) { hash = (hash ^ byte) * 1099511628211ull; };
    for (const std::string_view text : {gpu, system}) {
        for (const char c : text) add(static_cast<std::uint8_t>(c));
        add(0); // so that no two pairs run together to the same text
    }
    for (const std::uint64_t shader : library)
        for (unsigned shift = 0; shift < 64; shift += 8) add(static_cast<std::uint8_t>(shader >> shift));
    return std::format("{}{:016x}{}", kArchivePrefix, hash, kArchiveSuffix);
}

// The archives in `folder` that are not `keep`: another GPU's, system's or version's, and what a save cut short left.
inline std::vector<std::filesystem::path> other_archives(const std::filesystem::path& folder, std::string_view keep) {
    std::vector<std::filesystem::path> others;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::u8string text = it->path().filename().u8string();
        const std::string name(text.begin(), text.end());
        const bool archive = name.starts_with(kArchivePrefix) && name.find(kArchiveSuffix) != std::string::npos;
        if (archive && name != keep) others.push_back(it->path());
    }
    return others;
}

} // namespace hailstone::render::metal
