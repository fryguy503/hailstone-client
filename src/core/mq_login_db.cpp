#include "core/mq_login_db.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <system_error>
#include <utility>

#include <monocypher.h>
#include <sqlite3.h>

#include "core/path_utf8.h"
#include "core/wipe.h"

namespace hailstone {

namespace {

constexpr std::size_t kMaxRows = 32768;         // profiles read from a file, at most
constexpr std::size_t kMaxText = 16u << 20;     // their names and passwords together, bytes (one row can repeat in many)
constexpr std::uint32_t kMaxMemoryKiB = 65536;  // MacroQuest uses 16
constexpr std::uint32_t kMaxPasses = 16;        // MacroQuest uses 4
constexpr std::uint32_t kMaxLanes = 16;         // MacroQuest uses 1

struct CloseDb {
    void operator()(sqlite3* db) const { sqlite3_close(db); }
};
struct FinalizeStatement {
    void operator()(sqlite3_stmt* s) const { sqlite3_finalize(s); }
};
using Db = std::unique_ptr<sqlite3, CloseDb>;
using Statement = std::unique_ptr<sqlite3_stmt, FinalizeStatement>;

// SQLite's URI for the file, read as it is on the disk and nothing written beside it ("immutable").
std::string immutable_uri(const std::filesystem::path& path) {
    std::string p = path_utf8(path);
#ifdef _WIN32
    for (char& c : p)
        if (c == '\\') c = '/';
#endif
    if (!p.starts_with('/')) p.insert(p.begin(), '/'); // "C:/..." is "/C:/..." in a URI
    std::string out = "file://";
    for (const char c : p) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' ||
                           c == ':' || c == '-' || c == '_' || c == '.' || c == '~';
        if (plain) out += c;
        else out += std::format("%{:02X}", static_cast<unsigned>(static_cast<unsigned char>(c)));
    }
    return out + "?immutable=1";
}

// The column's bytes, a NUL among them too (an XORed password can hold one).
std::string text(sqlite3_stmt* s, int column) {
    const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(s, column));
    const int n = sqlite3_column_bytes(s, column);
    return p && n > 0 ? std::string(p, static_cast<std::size_t>(n)) : std::string();
}

Statement prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* s = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &s, nullptr);
    return Statement(s);
}

std::optional<std::vector<std::uint8_t>> base64_unpadded(std::string_view s) {
    std::vector<std::uint8_t> out;
    std::uint32_t bits = 0;
    int have = 0;
    for (const char c : s) {
        std::uint32_t v = 0;
        if (c >= 'A' && c <= 'Z') v = static_cast<std::uint32_t>(c - 'A');
        else if (c >= 'a' && c <= 'z') v = static_cast<std::uint32_t>(c - 'a') + 26;
        else if (c >= '0' && c <= '9') v = static_cast<std::uint32_t>(c - '0') + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else return std::nullopt;
        bits = ((bits << 6) | v) & 0xFFFFu;
        have += 6;
        if (have >= 8) {
            have -= 8;
            out.push_back(static_cast<std::uint8_t>((bits >> have) & 0xFFu));
        }
    }
    return out;
}

// "<name><number>" at the front of `s`, taken off it.
std::optional<std::uint32_t> take_number(std::string_view& s, std::string_view name) {
    if (!s.starts_with(name)) return std::nullopt;
    s.remove_prefix(name.size());
    std::uint32_t v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc()) return std::nullopt;
    s.remove_prefix(static_cast<std::size_t>(ptr - s.data()));
    return v;
}

} // namespace

MqLoginDb::~MqLoginDb() { wipe_passwords(); }

MqLoginDb& MqLoginDb::operator=(MqLoginDb&& other) noexcept {
    if (this == &other) return *this;
    wipe_passwords();
    groups = std::move(other.groups);
    servers = std::move(other.servers);
    master_hash = std::move(other.master_hash);
    return *this;
}

void MqLoginDb::wipe_passwords() {
    for (auto& g : groups)
        for (auto& e : g.entries) core::wipe(e.password);
}

MqLoginRead read_mq_login_db(const std::filesystem::path& path) {
    MqLoginRead out;
    std::error_code ec;
    const std::filesystem::path file = std::filesystem::absolute(path, ec);
    if (ec || !std::filesystem::is_regular_file(file, ec)) {
        out.error = "There is no such file: " + path_utf8(path);
        return out;
    }
    // MacroQuest keeps the database in WAL mode: while it runs, its latest changes can be in login.db-wal alone, which
    // only an ordinary open reads. Without that file everything is in login.db, and it is read without SQLite's
    // locks and side files (they fail in a read-only folder and on some network shares).
    std::filesystem::path wal = file;
    wal += "-wal";
    const auto wal_bytes = std::filesystem::file_size(wal, ec);
    const bool live = !ec && wal_bytes > 0;
    const std::string name = live ? path_utf8(file) : immutable_uri(file);
    sqlite3* raw = nullptr;
    const int opened = sqlite3_open_v2(name.c_str(), &raw, SQLITE_OPEN_READONLY | (live ? 0 : SQLITE_OPEN_URI), nullptr);
    const Db db(raw);
    const auto unreadable = [&] {
        const int code = db ? sqlite3_errcode(db.get()) & 0xFF : SQLITE_NOMEM;
        out.db = {};
        if (code == SQLITE_NOTADB) out.error = "That file is not a MacroQuest login.db.";
        else if (live) out.error = "login.db could not be read while MacroQuest uses it. Close MacroQuest and try again.";
        else out.error = std::string("login.db could not be read: ") + (db ? sqlite3_errmsg(db.get()) : "out of memory");
    };
    if (opened != SQLITE_OK) {
        unreadable();
        return out;
    }
    // Someone else's file: nothing in its schema may run code, and no value is larger than a name or password needs.
    sqlite3_db_config(db.get(), SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
    sqlite3_db_config(db.get(), SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
    sqlite3_limit(db.get(), SQLITE_LIMIT_LENGTH, 1 << 20);
    sqlite3_busy_timeout(db.get(), 2000);

    const Statement tables = prepare(db.get(), "SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name IN "
                                               "('settings', 'accounts', 'characters', 'profile_groups', 'profiles', "
                                               "'servers')");
    if (!tables || sqlite3_step(tables.get()) != SQLITE_ROW) {
        unreadable();
        return out;
    }
    if (sqlite3_column_int(tables.get(), 0) != 6) {
        out.error = "That file is not a MacroQuest login.db.";
        return out;
    }

    const Statement master = prepare(db.get(), "SELECT value FROM settings WHERE key = 'master_pass'");
    const Statement servers = prepare(db.get(), "SELECT short_name, long_name FROM servers WHERE short_name IS NOT NULL "
                                                "AND long_name IS NOT NULL ORDER BY last_seen DESC, id LIMIT 1024");
    const Statement rows = prepare(db.get(), R"(
        SELECT g.id, g.name, a.account, a.password, c.server, c.character, p.will_load
        FROM profile_groups g
        JOIN profiles p ON p.group_id = g.id
        JOIN characters c ON c.id = p.character_id
        JOIN accounts a ON a.id = c.account_id
        ORDER BY g.sort_order, g.id, p.sort_order, p.id)");
    if (!master || !servers || !rows) {
        if ((sqlite3_errcode(db.get()) & 0xFF) == SQLITE_ERROR) // a table or column it does not have
            out.error = "This login.db is from another version of MacroQuest. Start a current MacroQuest once, which "
                        "updates the file, and try again.";
        else unreadable();
        return out;
    }

    int step = sqlite3_step(master.get());
    if (step == SQLITE_ROW) out.db.master_hash = text(master.get(), 0);
    if (step != SQLITE_ROW && step != SQLITE_DONE) {
        unreadable();
        return out;
    }
    while ((step = sqlite3_step(servers.get())) == SQLITE_ROW)
        out.db.servers.emplace_back(text(servers.get(), 0), text(servers.get(), 1));
    if (step != SQLITE_DONE) {
        unreadable();
        return out;
    }
    std::optional<sqlite3_int64> group;
    std::size_t count = 0, bytes = 0;
    while ((step = sqlite3_step(rows.get())) == SQLITE_ROW) {
        for (int c = 1; c <= 5; ++c) bytes += static_cast<std::size_t>(std::max(0, sqlite3_column_bytes(rows.get(), c)));
        if (++count > kMaxRows || bytes > kMaxText) {
            out.db = {};
            out.error = "That login.db holds more characters than can be imported.";
            return out;
        }
        const sqlite3_int64 id = sqlite3_column_int64(rows.get(), 0);
        if (group != id) {
            group = id;
            out.db.groups.push_back({text(rows.get(), 1), {}});
        }
        out.db.groups.back().entries.push_back({text(rows.get(), 2), text(rows.get(), 3), text(rows.get(), 4),
                                                text(rows.get(), 5), sqlite3_column_int(rows.get(), 6) != 0});
    }
    if (step != SQLITE_DONE) {
        unreadable();
        return out;
    }
    if (out.db.groups.empty()) out.error = "That login.db has no profile groups to import.";
    return out;
}

bool check_mq_master_password(std::string_view hash, std::string_view password) {
    std::string_view s = hash;
    // (MacroQuest binds argon2's buffer with its length, which counts the closing NUL)
    while (!s.empty() && s.back() == '\0') s.remove_suffix(1);
    constexpr std::string_view kPrefix = "$argon2id$v=19$";
    if (!s.starts_with(kPrefix) || password.size() > 1024) return false;
    s.remove_prefix(kPrefix.size());
    const auto memory = take_number(s, "m=");
    const auto passes = take_number(s, ",t=");
    const auto lanes = take_number(s, ",p=");
    if (!memory || !passes || !lanes || !s.starts_with('$')) return false;
    if (*lanes < 1 || *lanes > kMaxLanes || *passes < 1 || *passes > kMaxPasses || *memory < 8 * *lanes ||
        *memory > kMaxMemoryKiB)
        return false;
    s.remove_prefix(1);
    const auto split = s.find('$');
    if (split == std::string_view::npos) return false;
    const auto salt = base64_unpadded(s.substr(0, split));
    const auto want = base64_unpadded(s.substr(split + 1));
    if (!salt || !want || salt->size() < 8 || salt->size() > 1024 || want->size() < 4 || want->size() > 1024) return false;

    std::vector<std::uint64_t> work(static_cast<std::size_t>(*memory) * 1024 / sizeof(std::uint64_t));
    std::vector<std::uint8_t> got(want->size());
    const crypto_argon2_config config{CRYPTO_ARGON2_ID, *memory, *passes, *lanes};
    const crypto_argon2_inputs inputs{reinterpret_cast<const std::uint8_t*>(password.data()), salt->data(),
                                      static_cast<std::uint32_t>(password.size()),
                                      static_cast<std::uint32_t>(salt->size())};
    crypto_argon2(got.data(), static_cast<std::uint32_t>(got.size()), work.data(), config, inputs,
                  crypto_argon2_no_extras);
    std::uint8_t different = 0;
    for (std::size_t i = 0; i < got.size(); ++i) different = static_cast<std::uint8_t>(different | (got[i] ^ (*want)[i]));
    return different == 0;
}

std::string mq_account_password(std::string_view stored, std::string_view master) {
    // "invalid" is what MacroQuest's own update of an old file writes for an account that had no password.
    if (stored.empty() || stored == "invalid") return {};
    std::string out(stored);
    // Its XorEncryptDecrypt: the key from its second character on, round and round.
    if (!master.empty())
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = static_cast<char>(static_cast<unsigned char>(out[i]) ^
                                       static_cast<unsigned char>(master[(i + 1) % master.size()]));
    // Stored under an earlier master password, it comes out as noise: no password rather than a wrong one.
    for (const char c : out)
        if (static_cast<unsigned char>(c) < 32 || c == 127) {
            core::wipe(out);
            return {};
        }
    return out;
}

} // namespace hailstone
