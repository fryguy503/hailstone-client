#pragma once

#include <filesystem>
#include <vector>

#include "app/addon_manager.h"

namespace hailstone::app {

// What remove_manual_addon did. Failed: nothing changed. Leftover: the add-on is gone, but some of its files could not
// be deleted and are left in addons/new/ (the next start empties that folder).
enum class ManualRemoval { Failed, Deleted, Leftover };

// Sets `keep` and `warning` on each manual add-on: `keep` says why it cannot be removed ("" it can), and `warning` is
// the Remove question's text (set only when `keep` is ""). Reads installed.txt and the updates' record once. `data`
// may be `install`.
void mark_manual_removal(std::vector<ManualAddon>& list, const std::filesystem::path& data,
                         const std::filesystem::path& install);

// Deletes the manual add-on for good: a rename into addons/new/.deleted-<n> (one rename, so nothing is half gone),
// then remove_all of that work folder only. The switch lines of the rows that had its path are cleared (set on) when
// no manual row of that kind and name is left. Never a copy: the player was asked first.
// With `work`, the last step is the caller's: Deleted sets it to the work folder, still to be deleted off the frame's
// thread (AddonManager::start_delete). What is not deleted goes at the next start.
ManualRemoval remove_manual_addon(const std::filesystem::path& data, const std::filesystem::path& install,
                                  const ManualAddon& addon, std::string* error,
                                  std::filesystem::path* work = nullptr);

} // namespace hailstone::app
