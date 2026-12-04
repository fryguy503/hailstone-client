#pragma once

// Extensions (docs/extensions.md): optional parts of the engine kept in files of their own, each built in by a
// cmake/extensions/<name>.cmake, so that a build's or a fork's addition touches nothing shared but the hooks it
// registers (a texture decoder, a model loader, a zone hook: core/hook_list.h). The table of them is generated
// (cmake/Extensions.cmake writes generated/extensions.cpp); with none built in, these do nothing.
//
// An extension named <name> defines, in namespace hailstone::extensions:
//   void <name>_start();                    registers its hooks; called once, before the first configure
//   void <name>_configure(const Config&);   takes its settings; called at start and whenever they change

#include <span>
#include <string_view>

namespace hailstone {
class Config;
}

namespace hailstone::extensions {

// The extensions built in, by name, in the order they start (their .cmake files' names).
std::span<const std::string_view> names();

// Starts each extension the first time, then hands each the settings. The client calls it with every settings change
// (ClientApp::apply_settings), the viewers once at start. Main thread only.
void configure(const Config& config);

} // namespace hailstone::extensions
