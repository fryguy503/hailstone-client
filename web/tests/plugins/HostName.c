/* A second C plugin beside MQ2Example: each must have its own `host` (docs/web.md "Plugins"). */
#include <string.h>

#include "hailstone_plugin.h"

HAILSTONE_PLUGIN

static void hostname(void* user, const char* args) {
    char example[64];
    (void)user;
    (void)args;
    ParseMacroData("${Example.Twice[21]}", example, sizeof example);
    WriteChatf("[HostName] host is %s, Example says %s", host->name(host->host), example);
    host->log(host->host, 1, strcmp(host->name(host->host), "HostName") == 0 ? "its own host" : "another plugin's host");
}

HAILSTONE_EXPORT void InitializePlugin(void) { AddCommand("/hostname", hostname, 0); }
HAILSTONE_EXPORT void ShutdownPlugin(void) { RemoveCommand("/hostname"); }
