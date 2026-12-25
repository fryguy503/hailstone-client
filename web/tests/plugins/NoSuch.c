/* A plugin that needs a function nobody has: the client refuses it and runs on (docs/web.md "Plugins"). */
#include "hailstone_plugin.h"

HAILSTONE_PLUGIN

void no_such_function(void);
HAILSTONE_EXPORT void InitializePlugin(void) { no_such_function(); }
