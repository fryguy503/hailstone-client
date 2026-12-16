/* SPDX-License-Identifier: MIT (sdk/LICENSE) */
/* Built only against tests/plugins/sdk4, the five SDK headers at 15800684. The final slot in
 * that table must still register options, even if the drawing library is incompatible. */
#include "hailstone_plugin.h"

HAILSTONE_PLUGIN

_Static_assert(sizeof(void*) != 8 || sizeof(PluginHostApi) == 1136, "ABI 4 host prefix");
_Static_assert(sizeof(void*) != 8 || sizeof(HailstoneHooks) == 336, "ABI 4 hooks prefix");
_Static_assert(sizeof(void*) != 8 || sizeof(HailstoneWorldFrame) == 144, "ABI 4 world frame");
_Static_assert(sizeof(void*) != 8 || sizeof(HailstoneNameplateCommand) == 120, "nameplate commands");
_Static_assert(sizeof(void*) != 8 || sizeof(HailstoneNameplateModel) == 64, "nameplate model");

static int value;
static int get_value(void* user) { (void)user; return value; }
static void set_value(void* user, int n) { (void)user; value = n; }

/* Simulate a plugin built with a different layout. */
HAILSTONE_API int hailstone_plugin_imgui_compatible(uint32_t version, size_t io, size_t style,
                                                  size_t vertex, size_t index, size_t character) {
    (void)version; (void)io; (void)style; (void)vertex; (void)index; (void)character;
    return 0;
}

HAILSTONE_API void InitializePlugin(void) {
    int registered = HAILSTONE_HOST_HAS(host, add_option_in_section) &&
        host->add_option_in_section(host->host, "Frozen SDK", "value", "Value", 0, 10, get_value, set_value, 0);
    WriteChatf("[Sdk4] %s option %d context %d font %d", host->name(host->host), registered,
               host->imgui_context(host->host) != 0, host->ui_font(host->host, HAILSTONE_UI_FONT_EQ, 0) != 0);
}

HAILSTONE_API void OnUpdateImGui(void) { WriteChatf("[Sdk4] OnUpdateImGui called"); }
