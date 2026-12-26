// Removing a hand-placed script, plugin or upscaler (docs/addons.md "Remove"): what is deleted, what is refused, the
// switch lines, links, and what stays when a step fails. Nothing is copied or kept: the file is deleted for good.

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

#include "addon_test_util.h"
#include "app/addon_install.h"
#include "app/addon_manual_remove.h"
#include "core/addon_switch.h"
#include "core/path_utf8.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::app;
using namespace hailstone::addon_test;

namespace fs = std::filesystem;

namespace {

// The manual add-ons as the screen lists them (the data folder, then the install's), each marked.
std::vector<ManualAddon> listed(const fs::path& data, const fs::path& install) {
    auto rows = manual_addons({data, install}, read_installed_addons(data));
    mark_manual_removal(rows, data, install);
    return rows;
}

std::optional<ManualAddon> row(const std::vector<ManualAddon>& rows, AddonKind kind, const std::string& name) {
    for (const auto& m : rows)
        if (m.kind == kind && m.name == name) return m;
    return std::nullopt;
}

bool present(const fs::path& p) {
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec));
}

// Read-only folders are only enforced for a user other than root, on a POSIX system.
bool can_make_read_only() {
#if defined(__unix__) || defined(__APPLE__)
    return getuid() != 0;
#else
    return false;
#endif
}

// Symbolic links (not on every Windows account): false when this one cannot be made.
bool make_link(const fs::path& target, const fs::path& link) {
    std::error_code ec;
    if (fs::is_directory(target)) fs::create_directory_symlink(target, link, ec);
    else fs::create_symlink(target, link, ec);
    return !ec && fs::is_symlink(fs::symlink_status(link, ec));
}

} // namespace

TEST_CASE("addon_manual_remove: a hand-placed script, folder, plugin and upscaler are deleted for good") {
    test::ScratchDir dir("addon_manual_remove_deleted");
    const fs::path data = dir.path();
    const std::string ext = lib_ext();
    put_file(data / "scripts/lua/hand.lua", "x");
    put_file(data / "scripts/lua/stay.lua", "x");
    put_file(data / "scripts/lua/folder/init.lua", "x");
    put_file(data / "scripts/lua/folder/data/a.txt", "x");
    std::vector<std::pair<AddonKind, std::string>> targets{{AddonKind::Script, "hand"}, {AddonKind::Script, "folder"}};
    if (!ext.empty()) {
        put_file(data / "plugins/Dev" / ("Dev" + ext), library_for(this_platform()));
        put_file(data / "plugins/Dev/Dev.ini", "x");
        put_file(data / "plugins" / ("One" + ext), library_for(this_platform()));
        put_file(data / "upscalers/up" / ("up" + ext), library_for(this_platform()));
        targets.emplace_back(AddonKind::Plugin, "Dev");
        targets.emplace_back(AddonKind::Plugin, "One");
        targets.emplace_back(AddonKind::Upscaler, "up");
    } else {
        MESSAGE("plugin and upscaler parts skipped: no plugin library on this platform");
    }
    for (const auto& [kind, name] : targets) {
        const auto rows = listed(data, data);
        const auto m = row(rows, kind, name);
        REQUIRE(m.has_value());
        std::string why;
        CHECK(remove_manual_addon(data, data, *m, &why) == ManualRemoval::Deleted);
        CHECK_FALSE(present(m->path));
        CHECK(why.empty());
    }
    CHECK(read_file(data / "scripts/lua/stay.lua") == "x");
    CHECK(fs::is_directory(data / "scripts/lua"));
    CHECK(fs::is_directory(data / "addons/new"));
    CHECK(fs::is_empty(data / "addons/new"));
}

TEST_CASE("addon_manual_remove: the Remove question says what goes, for a file, a folder and a link") {
    test::ScratchDir dir("addon_manual_remove_warning");
    const fs::path data = dir.path();
    put_file(data / "scripts/lua/hand.lua", "x");
    put_file(data / "scripts/lua/folder/init.lua", "x");
    const auto rows = listed(data, data);
    const auto file = row(rows, AddonKind::Script, "hand");
    const auto folder = row(rows, AddonKind::Script, "folder");
    REQUIRE(file.has_value());
    REQUIRE(folder.has_value());
    CHECK(file->warning == path_utf8(file->path) + " is deleted for good. This cannot be undone.");
    CHECK(folder->warning == "The folder " + path_utf8(folder->path) +
                                 " is deleted for good, with everything in it, also files you or the script saved there. "
                                 "This cannot be undone.");
    put_file(data / "outside/x.lua", "x");
    if (make_link(data / "outside/x.lua", data / "scripts/lua/link.lua")) {
        const auto linked = row(listed(data, data), AddonKind::Script, "link");
        REQUIRE(linked.has_value());
        CHECK(linked->warning == "Only the link " + path_utf8(linked->path) +
                                     " is deleted, not what it points to. This cannot be undone.");
    } else {
        MESSAGE("link part skipped: the link cannot be made here");
    }
}

TEST_CASE("addon_manual_remove: two libraries in one folder go together, and both switch lines are cleared") {
    const std::string ext = lib_ext();
    if (ext.empty()) {
        MESSAGE("skipped: no plugin library on this platform");
        return;
    }
    test::ScratchDir dir("addon_manual_remove_two");
    const fs::path data = dir.path();
    put_file(data / "plugins/Two" / ("A" + ext), library_for(this_platform()));
    put_file(data / "plugins/Two" / ("B" + ext), library_for(this_platform()));
    REQUIRE(set_manual_addon_enabled(data, AddonKind::Plugin, "A", false));
    REQUIRE(set_manual_addon_enabled(data, AddonKind::Plugin, "B", false));
    const auto a = row(listed(data, data), AddonKind::Plugin, "A");
    REQUIRE(a.has_value());
    CHECK(a->warning.find(" B is in it too.") != std::string::npos);
    std::string why;
    CHECK(remove_manual_addon(data, data, *a, &why) == ManualRemoval::Deleted);
    CHECK_FALSE(present(data / "plugins/Two"));
    const AddonSwitches after = addon_switches(data, {});
    CHECK_FALSE(after.off(AddonKind::Plugin, "A"));
    CHECK_FALSE(after.off(AddonKind::Plugin, "B"));
}

TEST_CASE("addon_manual_remove: a switch line stays while another manual add-on of the name is there") {
    test::ScratchDir dir("addon_manual_remove_switch");
    const fs::path data = dir.path();
    put_file(data / "scripts/lua/hand.lua", "x");
    put_file(data / "scripts/lua/other.lua", "x");
    REQUIRE(set_manual_addon_enabled(data, AddonKind::Script, "hand", false));
    REQUIRE(set_manual_addon_enabled(data, AddonKind::Script, "other", false));
    const auto hand = row(listed(data, data), AddonKind::Script, "hand");
    REQUIRE(hand.has_value());
    REQUIRE(remove_manual_addon(data, data, *hand, nullptr) == ManualRemoval::Deleted);
    CHECK_FALSE(addon_switches(data, {}).off(AddonKind::Script, "hand"));
    CHECK(addon_switches(data, {}).off(AddonKind::Script, "other"));

    // A folder foo and a file foo.lua share the name: the switch line stays until the second one goes too.
    put_file(data / "scripts/lua/foo/init.lua", "x");
    put_file(data / "scripts/lua/foo.lua", "x");
    REQUIRE(set_manual_addon_enabled(data, AddonKind::Script, "foo", false));
    const auto folder = row(listed(data, data), AddonKind::Script, "foo");
    REQUIRE(folder.has_value());
    REQUIRE(remove_manual_addon(data, data, *folder, nullptr) == ManualRemoval::Deleted);
    CHECK(addon_switches(data, {}).off(AddonKind::Script, "foo"));
    const auto file = row(listed(data, data), AddonKind::Script, "foo");
    REQUIRE(file.has_value());
    REQUIRE(remove_manual_addon(data, data, *file, nullptr) == ManualRemoval::Deleted);
    CHECK_FALSE(addon_switches(data, {}).off(AddonKind::Script, "foo"));
}

TEST_CASE("addon_manual_remove: refused add-ons stay where they are") {
    test::ScratchDir dir("addon_manual_remove_refused");
    const fs::path data = dir.path();
    const fs::path other = dir.path() / "other";
    const std::string ext = lib_ext();
    put_file(other / "scripts/lua/theirs.lua", "x"); // only the install folder has it

    // An installed hosted add-on lives in the plugin's folder: that plugin cannot be removed.
    InstalledAddon e3;
    e3.name = "e3";
    e3.kind = AddonKind::Hosted;
    e3.host = "Dev";
    e3.slot = "apps";
    e3.version = "1.0.0";
    e3.source = "test-source";
    REQUIRE(write_installed_addons(data, {e3}));
    if (!ext.empty()) {
        put_file(data / "plugins/Dev" / ("Dev" + ext), library_for(this_platform()));
        const auto dev = row(listed(data, data), AddonKind::Plugin, "Dev");
        REQUIRE(dev.has_value());
        CHECK(dev->keep.find("e3") != std::string::npos);
        CHECK(dev->warning.empty());
        CHECK(remove_manual_addon(data, data, *dev, nullptr) == ManualRemoval::Failed);
        CHECK(present(data / "plugins/Dev" / ("Dev" + ext)));
    }

    // A row from the install folder (not this player's data folder) is not removed here.
    const auto theirs = row(listed(data, other), AddonKind::Script, "theirs");
    REQUIRE(theirs.has_value());
    CHECK_FALSE(theirs->keep.empty());
    CHECK(remove_manual_addon(data, other, *theirs, nullptr) == ManualRemoval::Failed);
    CHECK(present(other / "scripts/lua/theirs.lua"));

    // A path changed by hand, or a file already gone: nothing is there to remove.
    put_file(data / "scripts/lua/hand.lua", "x");
    put_file(data / "elsewhere.lua", "x");
    auto moved = row(listed(data, data), AddonKind::Script, "hand");
    REQUIRE(moved.has_value());
    moved->path = data / "elsewhere.lua";
    std::string why;
    CHECK(remove_manual_addon(data, data, *moved, &why) == ManualRemoval::Failed);
    CHECK(why == "it is not there any more");
    CHECK(present(data / "elsewhere.lua"));
    const auto gone = row(listed(data, data), AddonKind::Script, "hand");
    REQUIRE(gone.has_value());
    fs::remove(gone->path);
    CHECK(remove_manual_addon(data, data, *gone, &why) == ManualRemoval::Failed);
    CHECK(why == "it is not there any more");

    if (!ext.empty()) {
        // Lines that come with Hailstone: refused when it is one folder (portable); the same names from another folder go.
        put_file(data / "plugins" / ("MQ2Example" + ext), library_for(this_platform()));
        put_file(data / "upscalers/example" / ("example" + ext), library_for(this_platform()));
        const auto portable = listed(data, data);
        const auto example = row(portable, AddonKind::Plugin, "MQ2Example");
        const auto upscaler = row(portable, AddonKind::Upscaler, "example");
        REQUIRE(example.has_value());
        REQUIRE(upscaler.has_value());
        CHECK(example->keep.find("It comes with Hailstone") != std::string::npos);
        CHECK(upscaler->keep.find("It comes with Hailstone") != std::string::npos);
        CHECK(remove_manual_addon(data, data, *example, nullptr) == ManualRemoval::Failed);
        CHECK(present(data / "plugins" / ("MQ2Example" + ext)));
        const auto apart = row(listed(data, other), AddonKind::Plugin, "MQ2Example");
        REQUIRE(apart.has_value());
        CHECK(apart->keep.empty());

        // A file of the update record is the release's own: refused.
        put_file(data / "plugins/Old" / ("Old" + ext), library_for(this_platform()));
        put_file(data / "update/installed.txt", "file core plugins/Old/Old" + ext + "\n");
        const auto old = row(listed(data, data), AddonKind::Plugin, "Old");
        REQUIRE(old.has_value());
        CHECK(old->keep.find("It comes with Hailstone") != std::string::npos);
        CHECK(remove_manual_addon(data, data, *old, nullptr) == ManualRemoval::Failed);
        CHECK(present(data / "plugins/Old" / ("Old" + ext)));
    }
}

TEST_CASE("addon_manual_remove: a link is removed itself, and what it points to stays") {
    test::ScratchDir dir("addon_manual_remove_links");
    const fs::path data = dir.path();
    const fs::path outside = dir.path() / "outside";
    put_file(outside / "x.lua", "x");
    put_file(outside / "dir/init.lua", "x");
    put_file(outside / "dir2/init.lua", "x");
    fs::create_directories(data / "scripts/lua");
    if (!make_link(outside / "x.lua", data / "scripts/lua/link.lua") ||
        !make_link(outside / "dir", data / "scripts/lua/linkdir")) {
        MESSAGE("link parts skipped: links cannot be made here");
        return;
    }
    put_file(data / "scripts/lua/real/init.lua", "x");
    REQUIRE(make_link(outside / "dir2", data / "scripts/lua/real/sub"));
    REQUIRE(make_link(outside / "x.lua", data / "scripts/lua/real/f.lua"));

    for (const char* name : {"link", "linkdir", "real"}) {
        const auto m = row(listed(data, data), AddonKind::Script, name);
        REQUIRE(m.has_value());
        CHECK(remove_manual_addon(data, data, *m, nullptr) == ManualRemoval::Deleted);
        CHECK_FALSE(present(m->path));
    }
    CHECK(read_file(outside / "x.lua") == "x");
    CHECK(present(outside / "dir/init.lua"));
    CHECK(present(outside / "dir2/init.lua"));

    // A scripts/lua that is itself a link: refused, and the folder it points to stays.
    test::ScratchDir other("addon_manual_remove_links_folder");
    const fs::path data2 = other.path();
    put_file(data2 / "scripts/elsewhere/hand.lua", "x");
    fs::remove_all(data2 / "scripts/lua");
    if (make_link(data2 / "scripts/elsewhere", data2 / "scripts/lua")) {
        const auto hand = row(listed(data2, data2), AddonKind::Script, "hand");
        REQUIRE(hand.has_value());
        CHECK(hand->keep.find("is a link to another place") != std::string::npos);
        CHECK(remove_manual_addon(data2, data2, *hand, nullptr) == ManualRemoval::Failed);
        CHECK(read_file(data2 / "scripts/elsewhere/hand.lua") == "x");
    } else {
        MESSAGE("link part skipped: links cannot be made here");
    }
}

TEST_CASE("addon_manual_remove: when addons/new cannot be made, nothing changes") {
    test::ScratchDir dir("addon_manual_remove_failed");
    const fs::path data = dir.path();
    put_file(data / "scripts/lua/hand.lua", "x");
    put_file(data / "addons/new", "a file, not a folder");
    REQUIRE(set_manual_addon_enabled(data, AddonKind::Script, "hand", false));
    const auto hand = row(listed(data, data), AddonKind::Script, "hand");
    REQUIRE(hand.has_value());
    std::string why;
    CHECK(remove_manual_addon(data, data, *hand, &why) == ManualRemoval::Failed);
    CHECK(why.find("cannot delete it") == 0);
    CHECK(read_file(data / "scripts/lua/hand.lua") == "x");
    CHECK(addon_switches(data, {}).off(AddonKind::Script, "hand"));
}

TEST_CASE("addon_manual_remove: a read-only script folder refuses the removal, nothing changes") {
    if (!can_make_read_only()) {
        MESSAGE("skipped: read-only folders are not enforced here (not POSIX, or root)");
        return;
    }
    test::ScratchDir dir("addon_manual_remove_readonly");
    const fs::path data = dir.path();
    put_file(data / "scripts/lua/hand.lua", "x");
    const fs::path lua = data / "scripts/lua";
    const auto hand = row(listed(data, data), AddonKind::Script, "hand");
    REQUIRE(hand.has_value());
    fs::permissions(lua, fs::perms::owner_read | fs::perms::owner_exec, fs::perm_options::replace);
    std::string why;
    const ManualRemoval result = remove_manual_addon(data, data, *hand, &why);
    fs::permissions(lua, fs::perms::owner_all, fs::perm_options::replace);
    CHECK(result == ManualRemoval::Failed);
    CHECK(read_file(lua / "hand.lua") == "x");
}

TEST_CASE("addon_manual_remove: a file that cannot be removed inside the work folder is left, and the start empties it") {
    if (!can_make_read_only()) {
        MESSAGE("skipped: read-only folders are not enforced here (not POSIX, or root)");
        return;
    }
    test::ScratchDir dir("addon_manual_remove_leftover");
    const fs::path data = dir.path();
    put_file(data / "scripts/lua/folder/init.lua", "x");
    put_file(data / "scripts/lua/folder/sub/f.txt", "x");
    const fs::path sub = data / "scripts/lua/folder/sub";
    fs::permissions(sub, fs::perms::owner_read | fs::perms::owner_exec, fs::perm_options::replace);
    const auto folder = row(listed(data, data), AddonKind::Script, "folder");
    REQUIRE(folder.has_value());
    const ManualRemoval result = remove_manual_addon(data, data, *folder, nullptr);
    // The folder was moved whole into addons/new/.deleted-<n>, so its sub is there now.
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(data / "addons/new", ec))
        fs::permissions(e.path() / "sub", fs::perms::owner_all, fs::perm_options::replace, ec);
    CHECK(result == ManualRemoval::Leftover);
    CHECK_FALSE(present(data / "scripts/lua/folder"));
    addons_at_start(data);
    CHECK_FALSE(present(data / "addons/new"));
}

TEST_CASE("addon_manual_remove: with a work folder asked for, the add-on is taken out and its files are the caller's") {
    test::ScratchDir dir("addon_manual_remove_work");
    const fs::path data = dir.path();
    put_file(data / "scripts/lua/folder/init.lua", "x");
    const auto folder = row(listed(data, data), AddonKind::Script, "folder");
    REQUIRE(folder.has_value());
    fs::path work;
    REQUIRE(remove_manual_addon(data, data, *folder, nullptr, &work) == ManualRemoval::Deleted);
    CHECK_FALSE(present(data / "scripts/lua/folder"));
    CHECK(work.parent_path() == data / "addons/new");
    CHECK(read_file(work / "init.lua") == "x");
}
