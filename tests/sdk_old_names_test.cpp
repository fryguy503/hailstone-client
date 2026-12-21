#include <doctest/doctest.h>

#include "platform/shared_library.h"

TEST_CASE("plugin SDK: the current macros export only Hailstone entry points") {
    hailstone::platform::SharedLibrary plugin(HAILSTONE_EXTEND_PLUGIN);
    REQUIRE_MESSAGE(plugin.loaded(), plugin.error());
    CHECK(plugin.symbol("hailstone_plugin_abi") != nullptr);
    CHECK(plugin.symbol("hailstone_plugin_set_host") != nullptr);
    CHECK(plugin.symbol("hailstone_plugin_hooks") != nullptr);
    CHECK(plugin.symbol("nmsc_plugin_abi") == nullptr);
    CHECK(plugin.symbol("nmsc_plugin_set_host") == nullptr);
    CHECK(plugin.symbol("nmsc_plugin_hooks") == nullptr);
}
