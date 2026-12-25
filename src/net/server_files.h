#pragma once

// Keeps a server profile's folder in step with the server's client_files/ (net/server_files_packets.h,
// docs/layout.md "Server files"). The server's client_files/ holds its hailstone.cfg (plugin/policy.h), the files it
// produces (spells_us.txt, Resources/SkillCaps.txt ...), and assets/, plugins/ and scripts/; they land in
// servers/<profile>/ as hailstone.cfg, assets/ (client_files/assets/ and every other file), plugins/ and scripts/
// (server_file_destination). At the first zone-in of a login the connection holds the zone-in (it neither asks for
// the zone's spawns nor loads the zone) while this:
//   1. asks the zone for the server's list of files (path, size, SHA-256);
//   2. compares it with the profile's folder: a file is current when its size and hash match. What this put there
//      is recorded in servers/<profile>/server_files.txt with its modification time, so its files are not hashed
//      again while unchanged. A file of assets/ the asset folder already has, the same size and hash, is not
//      downloaded: it is read from there as the server's (set_asset_folder; recorded in
//      servers/<profile>/asset_folder_files.txt, asset_folder_links). Files are hashed on the file thread
//      (core/file_writer.h), never on the frame;
//   3. downloads the others, a piece at a time with several pieces asked ahead, into servers/<profile>/.download/,
//      and checks each one's hash. A file already there and complete (an earlier, broken-off download) is kept;
//   4. once all have come, moves them into place and deletes the files it put there earlier that the server no
//      longer lists. Files the player added by hand that the server does not list stay.
// Nothing changes until every file has come, so a failed or broken-off download leaves the old files.
// A server without Hailstone's script does not answer, and after kListTimeout the zone-in goes on as it was (after
// kKnownListTimeout for a server that sent its files before: its zone may be hashing new files). The connection ends
// the wait sooner when the zone's other answers show there is no script (GameConnection::probe_server_script).
// Paths are checked (core rules in is_safe_server_file_path); programs are refused, except Lua in scripts/ and in a
// plugin's ui/, and this platform's libraries in plugins/.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/game_dir.h"
#include "core/sha256.h"
#include "net/packet.h"
#include "net/server_files_packets.h"
#include "plugin/policy.h"

namespace hailstone::core {
class FileWriter;
}

namespace hailstone::net {

// A path the server may send: relative, '/' separators, no empty, "." or ".." parts, no part starting with '.', no
// ':' or '\\' or control characters, and not a program or script (.exe, .dll, .so, .lua ...): data only.
bool is_safe_server_file_path(std::string_view path);
// The same rules on a path's shape alone, whatever kind of file it is (an add-on tool's package, docs/addons.md).
bool is_safe_file_path_shape(std::string_view path);

// This build's plugin platform folder ("linux-x64", "windows-x64", "macos-arm64", "web-wasm32" ...).
std::string_view plugin_platform();

// Where a file the server lists goes in servers/<profile>/, or nullopt when this client does not take it:
//   hailstone.cfg                  -> hailstone.cfg
//   scripts/<path>                 -> scripts/<path>: Lua and data, no other programs
//   plugins/[<platform>/]<path>    -> plugins/<path>: this platform's libraries (.so, .dll, .dylib or, in a browser, .wasm), data, and
//                                     Lua in a plugin's ui/ (plugins/<name>/ui/...), no other programs. A platform folder (plugin_platform()) not this build's, or
//                                     another platform's library, is skipped (`other_platform` set), not refused.
//   assets/<path>, any other path  -> assets/<path>: data only.
std::optional<std::string> server_file_destination(std::string_view path, bool* other_platform = nullptr,
                                                   std::string_view platform = plugin_platform());

// With [assets] player = off in the server's hailstone.cfg (plugin/policy.h): the files of servers/<profile>/assets/
// that count, as GameDir names (normalized, relative to assets/), the server's own. nullopt: every file counts (no
// hailstone.cfg, or it allows the player's). Textures always count (asset_counts).
// `rules`, when given, decide [assets] player in place of the folder's hailstone.cfg (a Hailstorm server's policy
// from the content feed, GameConnection::server_policy_fed()).
std::optional<std::set<std::string>> server_asset_only(const std::filesystem::path& profile_dir,
                                                       const plugin::Rules* rules = nullptr);

// The server's rules as its last login left them in `profile_dir` (its hailstone.cfg and the files recorded with
// their hashes), marked provisional (plugin/policy.h): what may run before this login's zone-in has checked the
// server's files. No rules when the folder has none (a server never visited, or without Hailstone's script).
plugin::Rules cached_server_rules(const std::filesystem::path& profile_dir);
// Whether a file of the server's assets/ counts under server_asset_only's set: one of them, or a texture (.dds, .bmp,
// .tga, .png, .jpg), which changes no play.
bool asset_counts(const std::set<std::string>& only, std::string_view normalized);

// The server's files of assets/ that the asset folder holds (ServerFileSync::set_asset_folder), for
// GameDir::set_overlay_links: each one's GameDir name and its file in the asset folder. Only those whose file still
// has the size and modification time it had when it was hashed.
std::vector<GameDir::OverlayLink> asset_folder_links(const std::filesystem::path& profile_dir);

// What a server may make this write (Hailstone's bounds; hailstone.ini's assets.server_files_max_file_mb and
// assets.server_files_max_total_mb, docs/layout.md "Server files"). A file larger than max_file is refused (not
// downloaded, like an unsafe name); when what is to come adds up to more than max_total the sync fails before
// anything is written. The defaults are far above the largest server measured (1.1 GB in all).
struct ServerFileLimits {
    std::uint64_t max_file = std::uint64_t{2} << 30;   // 2 GiB
    std::uint64_t max_total = std::uint64_t{16} << 30; // 16 GiB
};

class ServerFileSync {
public:
    using Clock = std::chrono::steady_clock;
    using Send = std::function<void(AppPacket)>;
    // Verifying: the list came, and the files already on disk that may be the server's (in the profile's folder or
    // the asset folder, or left complete in .download/) and that neither the record nor the hash cache vouches for
    // are being hashed on the file thread's reader, so the loading screen keeps drawing.
    enum class State { Idle, Listing, Verifying, Downloading, Done, NoAnswer, Failed };

    static constexpr std::chrono::seconds kListTimeout{5};
    static constexpr std::chrono::seconds kKnownListTimeout{30};
    static constexpr std::chrono::seconds kChunkTimeout{30};
    // A piece that does not come is asked for again: at once when one asked after it comes (the server answers in
    // order, so it skipped this one: an older Hailstone script dropped requests over its limit), or when nothing has
    // come for kChunkRetry. At most kChunkRetries times: a piece skipped once more then fails the sync, while a
    // silence past the last request waits for kChunkTimeout.
    static constexpr std::chrono::seconds kChunkRetry{3};
    static constexpr int kChunkRetries = 5;
    // Pieces asked ahead. Measured on one machine (2026-10-26): 16 gave 8 MB/s, 32 16 MB/s, 64 23 MB/s, but 64 (2 MB
    // in one burst) overflowed a 128 KiB socket buffer and stalled on EQEmu's backed-off resends, and Linux caps
    // the buffer platform/udp_socket.cpp asks for at net.core.rmem_max (often ~200 KiB).
    static constexpr int kWindow = 32;
    // The asset folder's file hashes kept in the hash cache (set_hash_cache): far more than a server lists.
    static constexpr std::size_t kHashCacheMax = 131072;

    using Limits = ServerFileLimits;
    enum class Scope { All, ConfigOnly };
    // ConfigOnly takes hailstone.cfg alone, so it is bounded far below Limits: a login that saves nothing of the
    // server's must not let it write a large file.
    static constexpr std::uint64_t kConfigOnlyMaxBytes = std::uint64_t{1} << 20;

    // ConfigOnly uses a separate folder so a transient login leaves the full download's files and record alone.
    ServerFileSync(std::filesystem::path profile_dir, Send send, Limits limits = {}, Scope scope = Scope::All);
    ~ServerFileSync();

    // The file the asset folder gives for a GameDir name (GameDir::find_below_overlay). With it, a listed file of
    // assets/ that the asset folder has with the same size and SHA-256 is neither downloaded nor kept in the
    // profile's folder (a copy there is deleted); asset_folder_links names it. Not for the loading screen's pictures
    // (loadingbackgrounds/), which are read from the profile's folder itself.
    // A copy in the profile's folder from an earlier download that the asset folder has too is deleted the same way,
    // so the space it took comes back.
    using AssetFolderFile = std::function<std::optional<std::filesystem::path>(std::string_view name)>;
    void set_asset_folder(AssetFolderFile find) { asset_folder_ = std::move(find); }
    // A file of hashes of the asset folder's files (path, size, modification time, SHA-256), shared by every server
    // profile (platform::cache_dir()), so a file the asset folder has is hashed once whichever server lists it, and
    // one that differs from a server's is not hashed again at each login. Written on the file thread. Empty: kept
    // for this sync alone.
    void set_hash_cache(std::filesystem::path file) { hash_cache_file_ = std::move(file); }
    // The file thread that hashes (default core::file_writer()). Tests give a running one of their own: the shared
    // one is stopped there, and runs its jobs on the caller's thread.
    void set_file_writer(core::FileWriter* writer) { writer_ = writer; }

    void start(Clock::time_point now);
    void handle(const ServerFilesReply& reply, Clock::time_point now);
    void update(Clock::time_point now);
    // Whether the wait for the list may end before its time: nothing of a list has come, and this server never sent
    // files before.
    bool may_end_early() const;
    // Ends the wait with NoAnswer: at its time, or sooner because the zone runs no script that would answer (then only
    // while may_end_early()).
    void end_unanswered();
    // A reply after NoAnswer. A list with files in it is remembered with a record of no files, so the next login
    // waits kKnownListTimeout for it. Nothing else changes: the zone-in has gone on.
    void note_late(const ServerFilesReply& reply);

    State state() const { return state_; }
    // Done, NoAnswer or Failed: the zone-in may go on.
    bool finished() const { return state_ == State::Done || state_ == State::NoAnswer || state_ == State::Failed; }
    // Files in assets/ were added, replaced or deleted.
    bool changed() const { return changed_; }
    // The server's files now in the profile's folder, by their place there ("hailstone.cfg", "scripts/x.lua") and
    // hash: what it sent when Done, what an earlier login left when Failed.
    struct Installed {
        std::string path;
        Sha256Digest sha256{};
    };
    std::vector<Installed> installed();
    const std::string& error() const { return error_; }
    // For the loading screen: what it is doing, and 0..1 (< 0 while it lists).
    std::string status() const;
    float progress() const;
    // Pieces are being downloaded (otherwise it lists or checks the files on disk).
    bool downloading() const { return state_ == State::Downloading; }
    // Hashing on the file thread is under way. wait_for_disk waits up to `timeout` for it to bring a result: for
    // tests, which drive the sync without frames. True when one came or none is under way.
    bool hashing() const;
    bool wait_for_disk(std::chrono::milliseconds timeout);
    // The bytes of files on disk hashed to plan this sync (the profile's, the asset folder's, a broken-off download's).
    std::uint64_t bytes_hashed() const { return bytes_hashed_; }
    std::size_t files_needed() const { return needed_.size(); }
    // Listed files the asset folder holds (set_asset_folder), as planned.
    std::size_t files_in_asset_folder() const { return new_links_.size(); }
    std::uint64_t bytes_needed() const { return bytes_total_; }
private:
    class Hasher;
    struct Incoming {
        std::ofstream out;
        std::uint32_t received = 0;
        std::uint32_t next = 0; // the offset the next piece should have, to hash as they come
        bool in_order = true;
        Sha256 hash;
        // Per kServerFilesChunkMax piece: the number of its request in asks_ while asked for and not yet come, else
        // 0. A piece that comes unasked or twice is ignored, so it neither counts twice toward `received` nor takes
        // outstanding_ below what is in flight.
        std::vector<std::uint64_t> pending;
    };

    std::filesystem::path staging_dir() const { return dir_ / ".download"; }
    // What is in the folders the server's files go to, by lower-cased place in the profile's folder.
    std::unordered_map<std::string, std::filesystem::path> present_files() const;
    std::filesystem::path record_file() const { return dir_ / "server_files.txt"; }
    void fail(std::string message);
    void plan(Clock::time_point now);
    // Takes the hashes that came for what plan() left to check; once all have, decides each file. True then.
    bool verify();
    void finish_plan(Clock::time_point now);
    void ask_more();
    void ask(std::uint32_t index, std::uint32_t offset, std::uint32_t length, int tries);
    void ask_again(std::uint64_t number);
    void received_file(std::uint32_t index);
    // A downloaded file's hash against the list's: ready, or the sync fails.
    void checked_file(std::uint32_t index, const std::optional<Sha256Digest>& got);
    // Takes the hashes of the files rehash_ sent to the file thread.
    void rehash();
    void commit();
    void load_hash_cache();
    void save_hash_cache() const;
    void load_record();
    std::string record_text() const;
    void save_record() const;
    std::filesystem::path links_file() const { return dir_ / "asset_folder_files.txt"; }
    void save_links() const;

    std::filesystem::path dir_;
    Send send_;
    Limits limits_;
    Scope scope_;
    AssetFolderFile asset_folder_;
    core::FileWriter* writer_ = nullptr;
    State state_ = State::Idle;
    bool changed_ = false;
    std::string error_;
    Clock::time_point last_reply_{};
    Clock::duration list_timeout_ = kListTimeout;
    Clock::time_point download_started_{};
    int restarts_ = 0;

    // The server's list as it comes.
    std::uint32_t list_id_ = 0;
    std::uint32_t total_ = 0;
    std::vector<ServerFileEntry> list_;
    std::vector<std::string> dest_; // by index into list_: its place in the profile's folder (server_file_destination)

    // What this put in the profile's folder (lower-cased place -> size and hash).
    struct Recorded {
        std::string path;
        std::uint32_t size = 0;
        Sha256Digest sha256{};
        std::int64_t time = 0; // the file's modification time when recorded; 0: unknown (an older record)
    };
    std::map<std::string, Recorded> record_;
    // The listed files read from the asset folder (lower-cased place -> its file there, size, hash and time): as the
    // last sync left them (links_), and as this one finds them (new_links_), which commit() makes links_.
    struct Linked {
        std::string path;
        std::filesystem::path source;
        std::uint32_t size = 0;
        Sha256Digest sha256{};
        std::int64_t time = 0;
    };
    std::map<std::string, Linked> links_, new_links_;
    bool links_loaded_ = false;

    std::vector<std::uint32_t> needed_;  // indexes into list_, in order
    std::vector<std::uint32_t> ready_;   // in staging_dir(), checked
    std::vector<bool> staged_;           // by index into list_: in ready_
    std::vector<std::string> remove_;    // lower-cased paths in record_ the server no longer lists
    // plan()'s files whose hash decides them: the copy in the profile's folder (when its size matches but the record
    // does not vouch for it), the asset folder's (when its size matches and the hash cache does not know it), the one
    // in .download/ (when its size matches). All are hashed at once; verify() then takes the first that matches, in
    // that order.
    struct Check {
        std::uint32_t index = 0;
        std::string key;               // lower-cased place
        std::filesystem::path present; // empty: none to hash
        std::int64_t present_time = 0;
        bool vouched = false;          // the present copy is the server's (the record): the asset folder's only frees it
        std::filesystem::path base;    // the asset folder's; empty: none
        std::int64_t base_time = 0;
        std::optional<Sha256Digest> base_hash; // known from the hash cache
        std::filesystem::path staged;  // empty: none to hash
    };
    std::vector<Check> checks_;
    std::unique_ptr<Hasher> hasher_;
    std::map<std::filesystem::path, std::optional<Sha256Digest>> hashed_; // what the hasher sent back
    // Files whose pieces all came but out of order (one asked for again): hashed from .download/ on the file thread.
    std::map<std::filesystem::path, std::uint32_t> rehash_;
    // The hash cache (set_hash_cache): by the asset folder file's path as UTF-8.
    struct Hashed {
        std::uint64_t size = 0;
        std::int64_t time = 0;
        Sha256Digest sha256{};
    };
    std::filesystem::path hash_cache_file_;
    std::unordered_map<std::string, Hashed> hash_cache_;
    bool hash_cache_loaded_ = false, hash_cache_dirty_ = false;
    std::unordered_map<std::string, bool> listed_; // plan(): the places the list names
    std::size_t refused_ = 0, skipped_ = 0;
    std::uint64_t bytes_hashed_ = 0;
    std::size_t next_file_ = 0;          // into needed_: the file pieces are asked from
    std::uint32_t next_offset_ = 0;
    int outstanding_ = 0;
    // The pieces asked for and not yet come, by the order they were asked in.
    struct Ask {
        std::uint32_t index = 0, offset = 0, length = 0;
        int tries = 1;
    };
    std::map<std::uint64_t, Ask> asks_;
    std::uint64_t ask_number_ = 0;
    Clock::time_point last_piece_{}; // a piece came, or the silent ones were asked for again
    std::unordered_map<std::uint32_t, std::unique_ptr<Incoming>> incoming_;
    std::uint64_t bytes_total_ = 0, bytes_done_ = 0;
    std::string current_;
    // Download speed: bytes over the last second, smoothed.
    Clock::time_point rate_since_{};
    std::uint64_t rate_bytes_ = 0;
    double rate_ = 0;
};

} // namespace hailstone::net
