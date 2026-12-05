// require('lfs') in the MQ-style scripts (docs/plugins.md "Databases and files"): LuaFileSystem's API, written here
// over std::filesystem (no OS calls outside src/platform/), held to what script_file allows: reads in mq.configDir
// and the script folders, writes (mkdir, rmdir, touch) in mq.configDir only. What it cannot sandbox or has no
// portable meaning here (chdir, lock, unlock, lock_dir, link, setmode) answers nil and a message.

#include "mq/lua_script.h"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <limits>
#include <new>
#include <system_error>
#include <utility>

#include "core/file_time.h"
#include "core/path_utf8.h"
#include "plugin/lua_keep.h"

namespace hailstone::mq {

namespace {

constexpr const char* kModuleKey = "hailstone.lfs";
constexpr const char* kDirMeta = "hailstone.lfs.dir";
constexpr std::size_t kMaxDirEntries = 100000; // what one lfs.dir lists at most

// nil, the message (Script::scratch) and an errno-style number, as LuaFileSystem fails.
int push_fail(lua_State* L, int code) {
    const Script& s = Script::of(L);
    lua_pushnil(L);
    lua_pushlstring(L, s.scratch.data(), s.scratch.size());
    lua_pushinteger(L, code);
    return 3;
}

std::string outside(std::string_view given) { return "'" + std::string(given) + "' is outside the script's folders"; }

// What attributes reads: plain values, so they can live in the C function's frame across the pushes (the target of
// a link goes in Script::scratch).
struct Attr {
    fs::file_type type = fs::file_type::none;
    std::uintmax_t size = 0;
    std::time_t modification = 0;
    std::uintmax_t nlink = 1;
    char permissions[10] = "---------";
};

const char* mode_name(fs::file_type t) {
    switch (t) {
    case fs::file_type::regular: return "file";
    case fs::file_type::directory: return "directory";
    case fs::file_type::symlink: return "link";
    case fs::file_type::block: return "block device";
    case fs::file_type::character: return "char device";
    case fs::file_type::fifo: return "named pipe";
    case fs::file_type::socket: return "socket";
    default: return "other";
    }
}

// lfs.attributes(path [, name | table]) and lfs.symlinkattributes (`link`: the link itself, not what it leads to).
// std::filesystem has one time for a file: access and change are its modification time. dev, ino, uid, gid, rdev,
// blocks and blksize are 0.
int attributes(lua_State* L, bool link) {
    const char* given = luaL_checkstring(L, 1);
    Script& s = Script::of(L);
    Attr a;
    int code = 0;
    plugin::cxx_guard(L, [&] {
        s.scratch.clear();
        std::optional<fs::path> p;
        const fs::path name = fs::path(std::u8string(reinterpret_cast<const char8_t*>(given), std::strlen(given)));
        if (link && name.has_filename() && name.filename() != "." && name.filename() != "..") {
            // The folder is checked (links followed); the link itself is looked at where it is.
            const std::string parent = name.has_parent_path() ? path_utf8(name.parent_path()) : std::string(".");
            if (auto dir = script_file(s, parent, FileAccess::Read)) p = *dir / name.filename();
        } else {
            p = script_file(s, given, FileAccess::Read);
        }
        if (!p) {
            s.scratch = outside(given);
            code = EACCES;
            return;
        }
        std::error_code ec;
        const fs::file_status st = link ? fs::symlink_status(*p, ec) : fs::status(*p, ec);
        if (ec || !fs::exists(st)) {
            if (!ec) ec = std::make_error_code(std::errc::no_such_file_or_directory);
            s.scratch = "cannot obtain information from file '" + std::string(given) + "': " + ec.message();
            code = ec.value();
            return;
        }
        a.type = st.type();
        if (a.type == fs::file_type::regular) {
            const auto size = fs::file_size(*p, ec);
            if (!ec) a.size = size;
        }
        if (a.type != fs::file_type::symlink) {
            const auto t = fs::last_write_time(*p, ec);
            if (!ec) a.modification = file_time_to_time_t(t);
            const auto n = fs::hard_link_count(*p, ec);
            if (!ec) a.nlink = n;
        } else {
            const fs::path target = fs::read_symlink(*p, ec);
            if (!ec) s.scratch = path_utf8(target);
        }
        const fs::perms pm = st.permissions();
        constexpr fs::perms bits[9] = {fs::perms::owner_read,  fs::perms::owner_write,  fs::perms::owner_exec,
                                       fs::perms::group_read,  fs::perms::group_write,  fs::perms::group_exec,
                                       fs::perms::others_read, fs::perms::others_write, fs::perms::others_exec};
        for (int i = 0; i < 9; ++i)
            if ((pm & bits[i]) != fs::perms::none) a.permissions[i] = "rwx"[i % 3];
    });
    if (code != 0) return push_fail(L, code);
    if (lua_istable(L, 2)) lua_settop(L, 2);
    else lua_createtable(L, 0, 16);
    const int t = lua_gettop(L);
    auto set_int = [&](const char* k, lua_Integer v) {
        lua_pushinteger(L, v);
        lua_setfield(L, t, k);
    };
    lua_pushstring(L, mode_name(a.type));
    lua_setfield(L, t, "mode");
    constexpr auto kIntMax = static_cast<std::uintmax_t>(std::numeric_limits<lua_Integer>::max());
    set_int("size", static_cast<lua_Integer>(a.size < kIntMax ? a.size : kIntMax));
    set_int("modification", static_cast<lua_Integer>(a.modification));
    set_int("access", static_cast<lua_Integer>(a.modification));
    set_int("change", static_cast<lua_Integer>(a.modification));
    set_int("nlink", static_cast<lua_Integer>(a.nlink < kIntMax ? a.nlink : kIntMax));
    for (const char* k : {"dev", "ino", "uid", "gid", "rdev", "blocks", "blksize"}) set_int(k, 0);
    lua_pushlstring(L, a.permissions, 9);
    lua_setfield(L, t, "permissions");
    if (a.type == fs::file_type::symlink && link && !s.scratch.empty()) {
        lua_pushlstring(L, s.scratch.data(), s.scratch.size());
        lua_setfield(L, t, "target");
    }
    if (lua_type(L, 2) == LUA_TSTRING) {
        const char* want = lua_tostring(L, 2);
        if (lua_getfield(L, t, want) == LUA_TNIL) return luaL_error(L, "invalid attribute name '%s'", want);
        return 1;
    }
    return 1;
}

int l_attributes(lua_State* L) { return attributes(L, false); }
int l_symlinkattributes(lua_State* L) { return attributes(L, true); }

// A directory's names, read when lfs.dir is called: ".", "..", then its entries, as LuaFileSystem lists them.
struct DirObj {
    std::vector<std::string> names;
    std::size_t next = 0;
    bool closed = false;
};

DirObj& check_dir(lua_State* L, int idx) { return *static_cast<DirObj*>(luaL_checkudata(L, idx, kDirMeta)); }

int dir_gc(lua_State* L) {
    static_cast<DirObj*>(lua_touserdata(L, 1))->~DirObj();
    return 0;
}

int dir_close(lua_State* L) {
    DirObj& d = check_dir(L, 1);
    d.closed = true;
    std::vector<std::string>().swap(d.names);
    return 0;
}

int dir_next(lua_State* L) {
    DirObj& d = check_dir(L, 1);
    if (d.closed) return luaL_argerror(L, 1, "closed directory");
    if (d.next >= d.names.size()) {
        d.closed = true;
        std::vector<std::string>().swap(d.names);
        return 0;
    }
    const std::string& name = d.names[d.next++];
    lua_pushlstring(L, name.data(), name.size()); // (the vector is the userdata's: a raise here leaks nothing)
    return 1;
}

int dir_iter(lua_State* L) {
    lua_settop(L, 0);
    lua_pushvalue(L, lua_upvalueindex(1));
    return dir_next(L);
}

// lfs.dir(path): the iterator, the directory object, nil and the object again (closed when a generic for leaves).
int l_dir(lua_State* L) {
    const char* given = luaL_checkstring(L, 1);
    Script& s = Script::of(L);
    void* mem = lua_newuserdatauv(L, sizeof(DirObj), 0);
    DirObj* d = new (mem) DirObj();
    luaL_setmetatable(L, kDirMeta);
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        const auto p = script_file(s, given, FileAccess::Read);
        if (!p) {
            s.scratch = "cannot open " + std::string(given) + ": outside the script's folders";
            return;
        }
        std::error_code ec;
        fs::directory_iterator it(*p, ec);
        if (ec) {
            s.scratch = "cannot open " + std::string(given) + ": " + ec.message();
            return;
        }
        d->names = {".", ".."};
        for (fs::directory_iterator end; it != end && d->names.size() < kMaxDirEntries; it.increment(ec)) {
            d->names.push_back(path_utf8(it->path().filename()));
            if (ec) break;
        }
        ok = true;
    });
    if (!ok) {
        lua_pushlstring(L, s.scratch.data(), s.scratch.size());
        return lua_error(L);
    }
    lua_pushvalue(L, -1);
    lua_pushcclosure(L, dir_iter, 1);
    lua_insert(L, -2);
    lua_pushnil(L);
    lua_pushvalue(L, -2);
    return 4;
}

// Whether a write may happen now (not in a dry run, not while the script stops), else the message in scratch.
bool may_write(Script& s, const char* what) {
    if (s.dry) s.scratch = std::string(what) + " does nothing in a dry run";
    else if (s.closing) s.scratch = std::string(what) + ": the script is stopping";
    else return true;
    return false;
}

// lfs.mkdir(path): one folder, in mq.configDir.
int l_mkdir(lua_State* L) {
    const char* given = luaL_checkstring(L, 1);
    Script& s = Script::of(L);
    int code = 0;
    plugin::cxx_guard(L, [&] {
        if (!may_write(s, "lfs.mkdir")) {
            code = EACCES;
            return;
        }
        const auto p = script_file(s, given, FileAccess::Write);
        if (!p) {
            s.scratch = outside(given);
            code = EACCES;
            return;
        }
        std::error_code ec;
        if (!fs::create_directory(*p, ec) && !ec) ec = std::make_error_code(std::errc::file_exists);
        if (ec) {
            s.scratch = ec.message();
            code = ec.value();
            return;
        }
        s.host->config_usage.clear();
    });
    if (code != 0) return push_fail(L, code);
    lua_pushboolean(L, 1);
    return 1;
}

// lfs.rmdir(path): an empty folder, in mq.configDir.
int l_rmdir(lua_State* L) {
    const char* given = luaL_checkstring(L, 1);
    Script& s = Script::of(L);
    int code = 0;
    plugin::cxx_guard(L, [&] {
        if (!may_write(s, "lfs.rmdir")) {
            code = EACCES;
            return;
        }
        const auto p = script_file(s, given, FileAccess::Write);
        if (!p) {
            s.scratch = outside(given);
            code = EACCES;
            return;
        }
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(*p, ec))) {
            if (!ec) ec = std::make_error_code(std::errc::not_a_directory);
        } else if (!fs::is_empty(*p, ec)) {
            if (!ec) ec = std::make_error_code(std::errc::directory_not_empty);
        } else {
            fs::remove(*p, ec);
        }
        if (ec) {
            s.scratch = ec.message();
            code = ec.value();
            return;
        }
        s.host->config_usage.clear();
    });
    if (code != 0) return push_fail(L, code);
    lua_pushboolean(L, 1);
    return 1;
}

// lfs.touch(path [, atime [, mtime]]): a file's or folder's modification time (mtime, else atime, else now), in
// mq.configDir. As LuaFileSystem, it makes no file. std::filesystem has no access time to set.
int l_touch(lua_State* L) {
    const char* given = luaL_checkstring(L, 1);
    const bool has_atime = !lua_isnoneornil(L, 2), has_mtime = !lua_isnoneornil(L, 3);
    // Seconds since 1970, held to a range every time_t and file clock can take.
    auto seconds = [L](int idx) {
        const lua_Number v = luaL_checknumber(L, idx);
        luaL_argcheck(L, v == v, idx, "not a number"); // NaN passes both range tests below
        return static_cast<std::time_t>(v < 0 ? 0 : v > 4e9 ? 4e9 : v);
    };
    const std::time_t atime = has_atime ? seconds(2) : 0;
    const std::time_t mtime = has_mtime ? seconds(3) : atime;
    Script& s = Script::of(L);
    int code = 0;
    plugin::cxx_guard(L, [&] {
        if (!may_write(s, "lfs.touch")) {
            code = EACCES;
            return;
        }
        const auto p = script_file(s, given, FileAccess::Write);
        if (!p) {
            s.scratch = outside(given);
            code = EACCES;
            return;
        }
        const auto when = has_atime || has_mtime
                              ? std::chrono::system_clock::from_time_t(mtime)
                              : std::chrono::system_clock::now();
        std::error_code ec;
        if (!fs::exists(*p, ec)) {
            if (!ec) ec = std::make_error_code(std::errc::no_such_file_or_directory);
        } else {
            fs::last_write_time(*p, system_to_file_time(when), ec);
        }
        if (ec) {
            s.scratch = ec.message();
            code = ec.value();
        }
    });
    if (code != 0) return push_fail(L, code);
    lua_pushboolean(L, 1);
    return 1;
}

// lfs.currentdir(): the script's folder (mq.luaDir). The client's own working folder means nothing to a script, and
// nothing outside its folders could be read from it.
int l_currentdir(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, "hailstone.mq");
    lua_getfield(L, -1, "luaDir");
    return 1;
}

int l_unsupported(lua_State* L) {
    lua_pushnil(L);
    lua_pushfstring(L, "lfs.%s is not available in Hailstone", lua_tostring(L, lua_upvalueindex(1)));
    lua_pushinteger(L, ENOSYS);
    return 3;
}

} // namespace

void push_lfs_module(lua_State* L) {
    if (lua_getfield(L, LUA_REGISTRYINDEX, kModuleKey) == LUA_TTABLE) return;
    lua_pop(L, 1);
    luaL_newmetatable(L, kDirMeta);
    lua_pushcfunction(L, dir_gc);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, dir_close);
    lua_setfield(L, -2, "__close");
    lua_createtable(L, 0, 2);
    lua_pushcfunction(L, dir_next);
    lua_setfield(L, -2, "next");
    lua_pushcfunction(L, dir_close);
    lua_setfield(L, -2, "close");
    lua_setfield(L, -2, "__index");
    // Locked: a script that reached the metatable could swap a finalizer in (l_setmetatable's reason).
    lua_pushliteral(L, "lfs directory");
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);

    lua_createtable(L, 0, 16);
    for (auto [n, fn] : std::initializer_list<std::pair<const char*, lua_CFunction>>{
             {"attributes", l_attributes}, {"symlinkattributes", l_symlinkattributes}, {"dir", l_dir},
             {"mkdir", l_mkdir}, {"rmdir", l_rmdir}, {"touch", l_touch}, {"currentdir", l_currentdir}}) {
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, n);
    }
    for (const char* n : {"chdir", "lock", "unlock", "lock_dir", "link", "setmode"}) {
        lua_pushstring(L, n);
        lua_pushcclosure(L, l_unsupported, 1);
        lua_setfield(L, -2, n);
    }
    lua_pushliteral(L, "LuaFileSystem 1.8.0 (Hailstone)");
    lua_setfield(L, -2, "_VERSION");
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kModuleKey);
}

} // namespace hailstone::mq
