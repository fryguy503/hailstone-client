#include "app/addon_manual_remove.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <system_error>

#include "app/addon_install.h"
#include "app/update_install.h"
#include "core/ascii_case.h"
#include "core/binary_header.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/update_manifest.h"
#include "platform/durable_file.h"

namespace hailstone::app {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = ascii_lower(c);
    return s;
}

// Whether `inner` is `outer` or lies below it (lexically, ASCII case ignored).
bool within(const fs::path& inner, const fs::path& outer) {
    std::string a = lower(generic_path_utf8(inner.lexically_normal()));
    std::string b = lower(generic_path_utf8(outer.lexically_normal()));
    while (b.size() > 1 && b.back() == '/') b.pop_back();
    return a == b || a.starts_with(b + "/");
}

// A symbolic link, or on Windows a junction: anything at the path that is neither a plain file nor a folder. Such an
// entry is removed as itself; what it leads to is never touched.
bool is_link(const fs::path& p) {
    std::error_code ec;
    const auto s = fs::symlink_status(p, ec);
    if (s.type() == fs::file_type::not_found || s.type() == fs::file_type::none) return false;
    return !fs::is_regular_file(s) && !fs::is_directory(s);
}

bool same_folder(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(a, b, ec); // false on error
}

const char* const kComesWithHailstone = "It comes with Hailstone, so it cannot be removed.";

// Why the manual add-on cannot be removed ("" it can). The first rule that applies gives the text.
std::string keep_reason(const ManualAddon& m, const fs::path& data, const fs::path& install, bool portable,
                        const AddonRegistry& registry, const InstalledUpdate& update) {
    const fs::path parent = addon_folder(data, m.kind, "x").parent_path();
    const fs::path own_parent = addon_folder(install, m.kind, "x").parent_path();
    if (m.path.lexically_normal().parent_path() != parent.lexically_normal() ||
        (!portable && same_folder(parent, own_parent)))
        return "It is in Hailstone's own folder, so it cannot be removed here.";
    const bool linked = is_link(parent) || is_link(addons_dir(data)) || is_link(addons_dir(data) / "new") ||
                        (m.kind == AddonKind::Script && is_link(data / "scripts"));
    if (linked) return "Its folder is a link to another place, so it cannot be removed here.";
    for (const fs::path& leaf : {m.path.filename(), fs::path(m.name)}) {
        const std::string text = path_utf8(leaf);
        if (text.empty() || text == "." || text == "..")
            return "It has no usable name, so it cannot be removed here.";
    }
    if (!registry.writable()) return "The list of installed add-ons cannot be read, so nothing is removed.";
    for (const auto& rec : registry.addons)
        if (within(addon_folder(data, rec), m.path))
            return rec.name + " is installed in this folder: remove " + rec.name + " first.";
    if (portable) {
        const std::string lib = std::string(plugin_extension(update_platform()));
        if (within(m.path, data / "plugins" / ("MQ2Example" + lib)) || within(m.path, data / "upscalers" / "example"))
            return kComesWithHailstone;
        for (const auto& [component, files] : update.files)
            for (const auto& f : files)
                if (within(data / f, m.path)) return kComesWithHailstone;
    }
    return {};
}

// The Remove question's text: what goes, by what the path is (a link goes without its target).
std::string warning_for(const ManualAddon& m, const std::vector<ManualAddon>& list) {
    std::error_code ec;
    const auto status = fs::symlink_status(m.path, ec);
    const std::string where = path_utf8(m.path);
    std::string text;
    if (is_link(m.path)) {
        text = "Only the link " + where + " is deleted, not what it points to. This cannot be undone.";
    } else if (fs::is_directory(status)) {
        text = "The folder " + where + " is deleted for good, with everything in it, also files you or the " +
               std::string(addon_kind_word(m.kind)) + " saved there. This cannot be undone.";
    } else {
        text = where + " is deleted for good. This cannot be undone.";
    }
    for (const auto& other : list)
        if (&other != &m && other.path == m.path) text += " " + other.name + " is in it too.";
    return text;
}

} // namespace

void mark_manual_removal(std::vector<ManualAddon>& list, const fs::path& data, const fs::path& install) {
    const AddonRegistry registry = read_addon_registry(data);
    const InstalledUpdate update = read_installed_update(install);
    const bool portable = same_folder(data, install);
    for (auto& m : list) m.keep = keep_reason(m, data, install, portable, registry, update);
    for (auto& m : list) m.warning = m.keep.empty() ? warning_for(m, list) : std::string{};
}

ManualRemoval remove_manual_addon(const fs::path& data, const fs::path& install, const ManualAddon& addon,
                                  std::string* error, fs::path* work_left) {
    auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        return ManualRemoval::Failed;
    };
    const auto lock = lock_addons(data);
    if (!lock) return fail("another Hailstone is installing or removing add-ons in this folder: try again in a moment");
    const auto installed = read_installed_addons(data);
    // Checked again now, on the folder as it is: the row on screen may be stale.
    std::vector<ManualAddon> now = manual_addons({data}, installed);
    mark_manual_removal(now, data, install);
    const ManualAddon* found = nullptr;
    for (const auto& m : now)
        if (m.kind == addon.kind && m.name == addon.name && m.path == addon.path) found = &m;
    if (!found) return fail("it is not there any more");
    if (!found->keep.empty()) return fail(found->keep);
    const fs::path path = found->path;
    // The rows that had this path (two libraries in one folder): their switch lines go with it.
    std::vector<std::pair<AddonKind, std::string>> same;
    for (const auto& m : now)
        if (m.path == path) same.emplace_back(m.kind, m.name);
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || status.type() == fs::file_type::not_found || status.type() == fs::file_type::none)
        return fail("it is not there any more");

    // The work folder: nothing loads from addons/new/, and the start empties it (a leftover after a crash too).
    const fs::path trash = addons_dir(data) / "new";
    fs::path work;
    std::int64_t n = std::chrono::system_clock::now().time_since_epoch().count();
    do {
        work = trash / (".deleted-" + std::to_string(n++));
    } while (fs::exists(fs::symlink_status(work, ec)));
    fs::create_directories(trash, ec);
    if (ec) return fail("cannot delete it: " + ec.message());
    platform::replace_file_synced(path, work, ec); // one rename: a link is moved itself, not followed
    if (ec) return fail("cannot delete it: " + ec.message());

    // Its switch lines go, unless another manual row of that kind and name is still there.
    const auto after = manual_addons({data, install}, installed);
    const AddonSwitches switches = addon_switches(data, {});
    for (const auto& [kind, name] : same) {
        if (!switches.off(kind, name)) continue;
        const bool left = std::any_of(after.begin(), after.end(), [&](const ManualAddon& m) {
            return m.kind == kind && iequals(m.name, name);
        });
        if (!left && !set_manual_addon_enabled(data, kind, name, true))
            log::warn("Add-ons: the switch of {} could not be cleared", name);
    }

    if (work_left) {
        *work_left = work;
        log::info("Add-ons: took {} out", path_utf8(path));
        return ManualRemoval::Deleted;
    }
    std::error_code rm;
    fs::remove_all(work, rm); // the work folder only; it does not follow links inside
    if (rm) {
        log::warn("Add-ons: {} is deleted, but {} is left: {}", path_utf8(path), path_utf8(work), rm.message());
        if (error) *error = rm.message();
        return ManualRemoval::Leftover;
    }
    log::info("Add-ons: deleted {}", path_utf8(path));
    return ManualRemoval::Deleted;
}

} // namespace hailstone::app
