// require('lsqlite3') in the MQ-style scripts (docs/plugins.md "Databases and files"): the vendored lsqlite3
// (third_party/lsqlite3, changed for the sandbox) over SQLite, with this file as its host (lsqlite3_host.h). A script
// opens databases in its own mq.configDir (or in memory); each connection is held to the script's runaway limit, a
// size and a count, and cannot attach another file, load an extension or move SQLite's folders.

#include "mq/lua_script.h"

#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <system_error>

#include <lsqlite3_host.h>
#include <sqlite3.h>

#include "core/ascii_case.h"
#include "core/path_utf8.h"
#include "plugin/lua_keep.h"

namespace hailstone::mq {

namespace {

constexpr const char* kModuleKey = "hailstone.lsqlite3";
constexpr int kMaxDatabases = 32;    // one script's connections open at once
constexpr int kDefaultBusyMs = 20;   // how long a locked database is waited for, unless the script asks (WAL
                                     // makes it rare); about a frame
constexpr int kMaxBusyMs = 500;      // db:busy_timeout's most: SQLite waits with the client's frame stopped
constexpr int kProgressOps = 1000;   // SQLite instructions between two runaway checks
// One database's most (PRAGMA max_page_count): room for a script that keeps a log or a large table.
constexpr sqlite3_int64 kMaxDatabaseBytes = sqlite3_int64{256} << 20;
// What SQLite may allocate in all (sqlite3_hard_heap_limit64): one limit for every script together, which is all
// SQLite offers, so above one script's Lua heap limit.
constexpr sqlite3_int64 kHeapLimit = sqlite3_int64{500} << 20;

bool iequals_ascii(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b)
        if (ascii_lower(*a) != ascii_lower(*b)) return false;
    return *a == *b;
}

// Refuses what reaches past the script's folder or its limits: ATTACH of a file (VACUUM INTO attaches its file too;
// a plain VACUUM attaches '', which stays allowed, as does ':memory:'), and setting the pragmas that hold the size
// (max_page_count, page_size) or set a folder for the whole process (left out of the build too).
int authorize(void*, int action, const char* a, const char* b, const char*, const char*) {
    switch (action) {
    case SQLITE_ATTACH:
        return a && (a[0] == '\0' || std::strcmp(a, ":memory:") == 0) ? SQLITE_OK : SQLITE_DENY;
    case SQLITE_PRAGMA:
        if (!a) return SQLITE_OK;
        if (iequals_ascii(a, "temp_store_directory") || iequals_ascii(a, "data_store_directory")) return SQLITE_DENY;
        if (b && (iequals_ascii(a, "max_page_count") || iequals_ascii(a, "page_size"))) return SQLITE_DENY;
        return SQLITE_OK;
    default:
        return SQLITE_OK;
    }
}

// Every kProgressOps instructions of a statement: interrupts it (SQLITE_INTERRUPT) once the script has run past its
// runaway limit, and marks the script as the instruction hooks do (Script::runaway), so the hook stops it as soon as
// its Lua runs again. SQLite unwinds itself; no Lua error is raised in here.
int progress(void* ud) noexcept {
    Script& s = *static_cast<Script*>(ud);
    if (s.runaway) return 1;
    const auto ran = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - s.slice_start).count();
    if (ran < s.runaway_ms) return 0;
    s.runaway = true;
    try {
        s.runaway_why = std::format("ran longer than {} ms (in a database query)", s.runaway_ms);
    } catch (const std::exception&) {
        s.runaway_why = "ran too long";
    }
    return 1;
}

// The file to open (hailstone_lsqlite_host.resolve). ':memory:' and '' (SQLite's private temporary database, here
// in memory too) need no folder. A file must be in mq.configDir: to read only with SQLITE_OPEN_READONLY, else to
// write; nothing in a dry run or while the script stops. The flags kept: read only, or read-write with create.
int resolve(lua_State* L, const char* given, int* flags) {
    Script& s = Script::of(L);
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        const std::string_view name(given);
        const bool read_only = (*flags & SQLITE_OPEN_READONLY) != 0;
        *flags = read_only ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | (*flags & SQLITE_OPEN_CREATE);
        if (name.empty() || name == ":memory:") {
            s.scratch = ":memory:";
            *flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
            ok = true;
            return;
        }
        if (s.closing) {
            s.scratch = "sqlite3.open: the script is stopping";
            return;
        }
        if (s.dry) {
            s.scratch = "sqlite3.open does nothing in a dry run";
            return;
        }
        *flags |= SQLITE_OPEN_NOFOLLOW;
        const auto p = script_file(s, name, read_only ? FileAccess::Read : FileAccess::Write);
        if (!p) {
            s.scratch = "'" + std::string(name) + "' is outside the script's folders (mq.configDir)";
            return;
        }
        if (!read_only) {
            // The script's own config folder may not be made yet (a script with fewer than every capability).
            std::error_code ec;
            fs::create_directories(p->parent_path(), ec);
        }
        s.scratch = path_utf8(*p);
        ok = true;
    });
    lua_pushlstring(L, s.scratch.data(), s.scratch.size());
    return ok ? 1 : 0;
}

// One integer a pragma reads, or `fallback`.
sqlite3_int64 pragma_int(sqlite3* db, const char* sql, sqlite3_int64 fallback) {
    sqlite3_stmt* st = nullptr;
    sqlite3_int64 v = fallback;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return v;
}

// Whether the text a pragma answers is `want` (ASCII case ignored). No C++ objects: this runs inside a Lua C function.
bool pragma_is(sqlite3* db, const char* sql, const char* want) {
    sqlite3_stmt* st = nullptr;
    bool is = false;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW) {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
        is = text && iequals_ascii(text, want);
    }
    sqlite3_finalize(st);
    return is;
}

int opened(lua_State* L, sqlite3* db) {
    Script& s = Script::of(L);
    if (s.databases >= kMaxDatabases) return SQLITE_FULL;
    sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
    sqlite3_db_config(db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
    // The size limit in pages of the file's own page size (a new database's is the default until it is written).
    const sqlite3_int64 page = pragma_int(db, "PRAGMA page_size", 4096);
    char sql[64];
    std::snprintf(sql, sizeof sql, "PRAGMA max_page_count = %lld",
                  static_cast<long long>(kMaxDatabaseBytes / (page > 0 ? page : 4096)));
    if (const int rc = sqlite3_exec(db, sql, nullptr, nullptr, nullptr); rc != SQLITE_OK) return rc;
    sqlite3_busy_timeout(db, kDefaultBusyMs);
    // A file opened to write goes to WAL, to keep the frame from waiting on the disk: a commit appends to the log, and
    // synchronous=NORMAL syncs only at checkpoints (a power cut can lose the last commits, never the file). Readers and
    // a writer (another box's client) no longer block each other either. NORMAL only once the file is in WAL: in the
    // rollback journal it could leave the file corrupt after a power cut. Not for memory or read-only opens, nor when
    // the switch fails (another connection holds the file); the script can change either pragma after.
    const char* file = sqlite3_db_filename(db, "main");
    if (file && file[0] != '\0' && sqlite3_db_readonly(db, "main") == 0 &&
        pragma_is(db, "PRAGMA journal_mode = WAL", "wal"))
        sqlite3_exec(db, "PRAGMA synchronous = NORMAL", nullptr, nullptr, nullptr);
    sqlite3_progress_handler(db, kProgressOps, progress, &s);
    sqlite3_set_authorizer(db, authorize, nullptr);
    ++s.databases;
    s.host->config_usage.clear(); // mq.pickle's counts walk the folder again
    return SQLITE_OK;
}

void closed(lua_State* L) {
    Script& s = Script::of(L);
    if (s.databases > 0) --s.databases;
    s.host->config_usage.clear();
}

const hailstone_lsqlite_host kHost{resolve, opened, closed, kMaxBusyMs};

} // namespace

void push_lsqlite3_module(lua_State* L) {
    if (lua_getfield(L, LUA_REGISTRYINDEX, kModuleKey) == LUA_TTABLE) return;
    lua_pop(L, 1);
    static std::once_flag once;
    std::call_once(once, [] {
        sqlite3_initialize();
        sqlite3_hard_heap_limit64(kHeapLimit);
    });
    lua_pushlightuserdata(L, const_cast<hailstone_lsqlite_host*>(&kHost));
    lua_setfield(L, LUA_REGISTRYINDEX, HAILSTONE_LSQLITE_HOST_KEY);
    lua_pushcfunction(L, luaopen_lsqlite3);
    lua_call(L, 0, 1);
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kModuleKey);
}

} // namespace hailstone::mq
