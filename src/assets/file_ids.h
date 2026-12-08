#pragma once

// Files named by number (docs/formats/m2.md "Chunked"). A chunked M2 names its skins, textures, .anim files and
// skeleton by a number, not by a name. Hailstone gives such a file the name fileid\<number>.<extension>
// ("fileid\775194.blp"), so that everything that looks files up by name finds it: an archive folder serves it from the
// file its listfiles give as <number> with any extension, in any folder (MpqArchiveSet::read); a folder of loose files
// from a file named <number>.<extension>.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace hailstone::assets {

inline std::string file_id_name(std::uint32_t id, std::string_view extension) {
    return "fileid\\" + std::to_string(id) + "." + std::string(extension);
}

// The number a file's name is, before its extension ("775194.bin", "Some\\Folder\\775194.blp" -> 775194), or nullopt
// when that part is not all digits (or is past 32 bits).
inline std::optional<std::uint32_t> file_name_number(std::string_view name) {
    if (const auto slash = name.find_last_of("\\/"); slash != std::string_view::npos) name.remove_prefix(slash + 1);
    if (const auto dot = name.find('.'); dot != std::string_view::npos) name = name.substr(0, dot);
    if (name.empty() || name.size() > 10) return std::nullopt;
    std::uint64_t n = 0;
    for (const char c : name) {
        if (c < '0' || c > '9') return std::nullopt;
        n = n * 10 + static_cast<std::uint64_t>(c - '0');
    }
    if (n > 0xffffffffu) return std::nullopt;
    return static_cast<std::uint32_t>(n);
}

// The number of a name file_id_name made (the folder in any case, '\\' or '/'), or nullopt for any other name.
inline std::optional<std::uint32_t> file_id_of(std::string_view name) {
    constexpr std::string_view kFolder = "fileid";
    if (name.size() <= kFolder.size() + 1) return std::nullopt;
    for (std::size_t i = 0; i < kFolder.size(); ++i) {
        const char c = name[i];
        if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != kFolder[i]) return std::nullopt;
    }
    if (name[kFolder.size()] != '\\' && name[kFolder.size()] != '/') return std::nullopt;
    const std::string_view rest = name.substr(kFolder.size() + 1);
    if (rest.find_first_of("\\/") != std::string_view::npos) return std::nullopt;
    return file_name_number(rest);
}

// A line of a listfile of numbers and names, as one kept apart from the archives gives them
// ("4036659;creature/centaur2_male/centaur2_male_body_1.blp"): its number and its name, or nullopt for a line of
// another kind (a blank one, a header). A '\r' at the end is not part of the name.
inline std::optional<std::pair<std::uint32_t, std::string_view>> listfile_entry(std::string_view line) {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    const auto semi = line.find(';');
    if (semi == std::string_view::npos || semi + 1 >= line.size()) return std::nullopt;
    const std::string_view number = line.substr(0, semi);
    if (number.find_first_of("\\/.") != std::string_view::npos) return std::nullopt;
    const auto id = file_name_number(number);
    if (!id) return std::nullopt;
    return std::pair{*id, line.substr(semi + 1)};
}

// The folder of a name, lower case with '\\' between folders ("Creature/Foo/Foo.m2" -> "creature\\foo"), so that
// names written either way compare; empty when the name has no folder.
inline std::string name_folder(std::string_view name) {
    const auto slash = name.find_last_of("\\/");
    if (slash == std::string_view::npos) return {};
    std::string out(name.substr(0, slash));
    for (char& c : out) {
        if (c == '/') c = '\\';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

} // namespace hailstone::assets
