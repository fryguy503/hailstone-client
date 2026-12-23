// SPDX-License-Identifier: GPL-2.0-only
// The CPython audit hook checks common file and process operations for trusted
// scripts in the shared interpreter. It cannot safely isolate untrusted code.
#ifndef HSPYTHON_SANDBOX_H
#define HSPYTHON_SANDBOX_H

#include "PythonCommon.h"

namespace pyhost {

// Limits, matching Lua's config folder quotas (src/mq/lua_script.h).
inline constexpr std::size_t kMaxConfigFileBytes = 8u << 20;
inline constexpr std::size_t kMaxConfigFiles = 1000;
inline constexpr std::uintmax_t kMaxConfigBytes = 64u << 20;

// True when `name` is a bare script name (no path separators, drive, traversal or
// Windows device name): /python run only accepts names inside scripts/python/.
bool IsValidScriptName(std::string_view name);

// The script's own config folder name under scripts/config/ (lower-cased script stem).
std::string ScriptFolderName(std::string_view name);

// Resolves s->path's script stem into s->config_dir, creates it, and makes sure the
// interpreter's module folder is on sys.path. Returns false if the folder can't exist.
bool PrepareScript(Script* s);

// Installs the audit hook and path wrappers. Must be called with the GIL held, after
// Py_Initialize; `scripts_dir` is scripts/python/, `modules_dir` is scripts/python_modules/.
bool SandboxInstall(const std::string& scripts_dir, const std::string& modules_dir);

const std::string& ScriptsDirPath();
const std::string& ModulesDirPath();

} // namespace pyhost

#endif /* HSPYTHON_SANDBOX_H */
