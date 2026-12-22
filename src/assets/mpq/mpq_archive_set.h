#pragma once

// A folder of MPQ archives (assets/mpq/mpq.h, docs/formats/mpq.md), read-only, searched in one order so that a name
// gives one file: the archive folder the player points Hailstone at (the texture pack's m2/assets.txt;
// docs/m2-models.md), a game's data folder or one of archives made with an MPQ tool. Hailstone never writes there.
// The search order is the reference client's (OpenArchives @0x405dd0, PatchFiles::PatchFiles @0x405ab0;
// docs/formats/mpq.md "Archive order"), first searched first:
//   - the patches: patch-*.MPQ and <locale>/patch-<locale>-*.MPQ, by path in reverse case-insensitive order
//     (patch-3 before patch-2, the folder's before the locale's), then patch.MPQ, then <locale>/patch-<locale>.MPQ;
//   - the base archives the client opens, in its table's order (mpq_archive_set.cpp kBaseArchives);
//   - then, not the client's (it opens no others), any other .MPQ of the folder or the locale's, by name: an archive
//     of one's own models needs no particular name.
// A delete marker hides a file from the archives searched after it.
// After the archives, a CASC install when one is given (platform/casc_storage.h, docs/m2-models.md "A CASC install"):
// a name no archive has (nor hides) is read from it, by number for a name file_id_name made or whose file name is a
// number, else by the hash of its name the install keeps for older files. The archives come first, so a pack's own or
// patched files still win.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/mpq/mpq.h"
#include "platform/casc_storage.h"

namespace hailstone::assets {

// The folder whose archives are searched: a child of `folder` named Data (any case) when it has one, else `folder`
// itself. nullopt when `folder` is not a folder.
std::optional<std::filesystem::path> mpq_data_folder(const std::filesystem::path& folder);

// The locale folders of `data` (enUS, deDE ...: four letters, holding locale-<name>.MPQ in any case), sorted.
std::vector<std::string> mpq_locales(const std::filesystem::path& data);

// The archive files `data` holds, in search order, first searched first; `locale` empty: none of a locale's.
std::vector<std::filesystem::path> mpq_search_order(const std::filesystem::path& data, std::string_view locale);

// A CASC install searched after the archives: its folder (empty: none) and which of its products (empty: the first).
struct CascFolder {
    std::filesystem::path folder;
    std::string product;
    bool operator==(const CascFolder&) const = default;
};

class MpqArchiveSet {
public:
    struct Archive {
        std::string name; // relative to the data folder, '/' between folders, as on disk: "enUS/patch-enUS-2.MPQ"
        MpqArchive mpq;
    };

    // Opens the archives of `folder` (mpq_data_folder). `locale` empty: enUS when there is one, else the first of
    // mpq_locales, else none. Throws std::runtime_error when `folder` is not a folder or no archive in it opens; one
    // that does not open is logged and left out. With `casc`, its install too (the same locale, enUS when none):
    // `folder` may then be empty (the install alone). An install that does not open is logged and left out, and
    // throws when there are no archives either.
    static std::shared_ptr<const MpqArchiveSet> open(const std::filesystem::path& folder, std::string_view locale = {},
                                                     const CascFolder& casc = {});

    // The file `name` (folders between '\\' or '/', any case) from the first archive in search order that has it;
    // nullopt when none does, or the first that knows it holds a delete marker. Throws MpqError when that archive's
    // copy is damaged or stored in a way not supported, std::runtime_error when the CASC install's is (or is
    // encrypted with a key not known). Safe from several threads at once.
    // A file named by number (assets/file_ids.h, "fileid\\775194.blp"), or another name whose file name is a number
    // ("retail\\ethereal\\5926159.m2"), that no archive has by that name (nor hides with a delete marker) is the one
    // numbered_name gives. Such a name of another kind of file would take that file all the same: the numbered files
    // carry no kind of their own (775194.bin).
    std::optional<std::vector<std::byte>> read(std::string_view name) const;
    // As read(), but from the CASC install a block encrypted with a key not known reads as zeros (a DB2 table's
    // encrypted sections, which its reader leaves out) instead of refusing the file.
    std::optional<std::vector<std::byte>> read_table(std::string_view name) const;
    // The archive read() takes `name` from, or null (none, or the CASC install: in_casc).
    const Archive* source(std::string_view name) const;
    // Whether read() takes `name` from the CASC install.
    bool in_casc(std::string_view name) const;
    // Whether a file numbered `id` is held: listed under that number (numbered_name) or in the CASC install.
    bool has_numbered(std::uint32_t id) const;
    // A name the archives' listfiles give whose file name before its extension is `id` ("Any\\Folder\\775194.bin"),
    // or nullopt. Several: the first in listed_names' order. The listfiles are read once, the first time it is asked.
    std::optional<std::string> numbered_name(std::uint32_t id) const;
    // Every name the archives' own listfiles give, once each, sorted (case kept as the first archive has it).
    std::vector<std::string> listed_names() const;

    const std::vector<Archive>& archives() const { return archives_; } // in search order
    const std::filesystem::path& data_folder() const { return data_; }
    const std::string& locale() const { return locale_; }
    const platform::CascStorage* casc() const { return casc_.get(); } // null: none

private:
    struct Numbered;
    // open()'s archives of `folder` into this set (data_, locale_, archives_).
    void open_archives(const std::filesystem::path& folder, std::string_view locale);
    // The archive holding the file numbered_name gives for `name`'s number (put in `real`), or null.
    const Archive* numbered_holder(std::string_view name, std::string& real) const;
    std::filesystem::path data_;
    std::string locale_;
    std::vector<Archive> archives_;
    std::shared_ptr<Numbered> numbered_; // made by open()
    std::shared_ptr<const platform::CascStorage> casc_;
};

// The process's archive folder, its locale (empty: as open() picks) and CASC install: the texture pack's
// m2/assets.txt, set when the pack changes (assets/m2/m2_models.h pack_archives). Setting it opens nothing:
// mpq_archives() opens the archives the first time something asks, on that thread, and keeps them until the setting
// changes; the setting before stays open too, so going back to it opens nothing again. Null when neither a folder
// nor an install is set, or they do not open (logged once per setting).
void set_mpq_folder(const std::filesystem::path& folder, std::string_view locale = {}, const CascFolder& casc = {});
std::shared_ptr<const MpqArchiveSet> mpq_archives();
// No setting, and neither setting's archives kept (a test's, before its folder goes: they stay mapped while kept).
void close_mpq_archives();

} // namespace hailstone::assets
