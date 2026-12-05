/* Hailstone: what the vendored lsqlite3 (lsqlite3.c) asks of the program that loads it. The host puts a pointer to
** one of these, which lives as long as the Lua state, in the registry under HAILSTONE_LSQLITE_HOST_KEY (a light
** userdata) before it calls luaopen_lsqlite3. In the client it is src/mq/lua_mq_sqlite.cpp's (docs/plugins.md
** "Databases and files").
*/
#ifndef HAILSTONE_LSQLITE3_HOST_H
#define HAILSTONE_LSQLITE3_HOST_H

#include "lua.h"
#include "sqlite3.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HAILSTONE_LSQLITE_HOST_KEY "hailstone.lsqlite3.host"

typedef struct hailstone_lsqlite_host {
    /* The file sqlite3.open(given, flags) may open: pushes the name to open and returns 1, or pushes why not and
    ** returns 0. May change *flags (it keeps only those it allows). Raises no Lua error but out of memory. */
    int (*resolve)(lua_State *L, const char *given, int *flags);
    /* A connection was opened: gives it the host's limits and counts it. SQLITE_OK, or the error code it is refused
    ** with (SQLITE_FULL: the script has too many open). Raises no Lua error. */
    int (*opened)(lua_State *L, sqlite3 *db);
    /* A connection opened was closed (or collected). Raises no Lua error. */
    void (*closed)(lua_State *L);
    /* db:busy_timeout's most, in milliseconds. */
    int max_busy_ms;
} hailstone_lsqlite_host;

int luaopen_lsqlite3(lua_State *L);

#ifdef __cplusplus
}
#endif

#endif
