// The content feed on the connection (net/content_feed.h, docs/protocol/content-feed.md): the login's decision, the
// cache, the transfers at the world login and in game, and the fed rows laid over the tables the game folder gave.
// An extension past RoF2. Nothing here runs, and neither feed opcode is sent, until a world's OP_HailstoneHandshake
// carried kCapContentFeed (or, for the AA table's reset alone, kCapLiveTables); a stock EQEmu world sends no handshake
// at all. The server policy (kCapPolicy, Hailstorm's change C1) is decided here with them, and its domain-6 row is
// read from the store by update_server_rules.

#include "net/game_connection.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <utility>

#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/process_serial.h"
#include "core/ui_revision.h"
#include "net/content_feed.h"
#include "net/content_feed_packets.h"
#include "net/handshake_packets.h"

namespace hailstone::net {

namespace {
constexpr const char* kCacheFile = "feed.bin";
} // namespace

// The feed's timers run on the sessions' clock (SessionOptions::clock; tests hold it), as their own do.
ContentFeed::Clock::time_point GameConnection::content_now() const {
    return options_.session.clock ? options_.session.clock() : ContentFeed::Clock::now();
}

void GameConnection::reset_content_feed() {
    content_sync_.cancel();
    content_stream_ = ContentStream::None;
    content_notice_.reset();
    content_entry_held_ = false;
    content_feed_ = false;
    content_feed_decided_ = false;
    live_tables_ = false;
    server_policy_ = false;
    rules_policy_ = {};
    content_confirmed_ = false;
    // A reset's refill the session did not see through: the table may be partial, so the next login's zone-in
    // asks for it whole (request_aa_data asks only for an empty table).
    if (std::exchange(aa_table_refill_, false)) alt_adv_.table.clear();
    if (content_applied_) {
        // The server's rows go with its session; the caller has put the file's spell table back.
        revert_content_stores();
        content_applied_ = false;
        ++content_revision_;
    }
    forget_content_file_tables();
    content_store_.clear();
    content_cache_head_.reset();
}

void GameConnection::peek_content_cache() {
    content_cache_head_.reset();
    if (options_.content_cache_dir.empty()) return;
    // The header alone: the hello says the version, and the rows (tens of megabytes from a full database) are read
    // only once a world offers the feed for this set. A stock world never makes the client read them.
    const auto path = options_.content_cache_dir / kCacheFile;
    const auto head = read_file_head(path, kContentCacheHeaderSize);
    if (!head) return;
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (!ec) content_cache_head_ = ContentStore::peek(*head, size);
}

void GameConnection::load_content_cache() {
    if (options_.content_cache_dir.empty()) return;
    const auto path = options_.content_cache_dir / kCacheFile;
    const auto bytes = read_text_file(path);
    if (!bytes) return;
    auto store = ContentStore::decode(*bytes);
    if (!store) {
        // Cut short, damaged or another format's: no cache, and the next transfer brings a whole copy.
        log::warn("content feed: the cache {} cannot be read; ignored", path_utf8(path));
        return;
    }
    content_store_ = std::move(*store);
}

void GameConnection::save_content_cache() {
    if (options_.content_cache_dir.empty()) return;
    const auto path = options_.content_cache_dir / kCacheFile;
    // The rows are copied out here; their checksum and the atomic write are the file thread's. Several clients of
    // a box set share the folder: each write is a whole file, and the last one wins.
    core::file_writer().post(path, [path, bytes = content_store_.encode(false)]() mutable {
        ContentStore::seal(bytes);
        write_file_atomic(path, bytes);
    });
}

void GameConnection::begin_content_feed(const ServerHello& hello) {
    const bool offered = (hello.caps & kCapContentFeed) != 0;
    // The live tables (kCapLiveTables) are decided as the feed is: at the login's first handshake, and a later one
    // without the bit turns them off for the rest of the session.
    const bool live_tables = (hello.caps & kCapLiveTables) != 0;
    if (!content_feed_decided_) live_tables_ = live_tables;
    else if (!live_tables) live_tables_ = false;
    // The server policy (kCapPolicy) the same way. Without it (a stock world, an older Hailstorm, a world with the feed
    // turned off) the policy is the hailstone.cfg among the server's files and the status is asked for, as always.
    const bool policy = (hello.caps & kCapPolicy) != 0;
    if (!content_feed_decided_) server_policy_ = policy;
    else if (!policy && server_policy_) {
        // A world without the bit mid-session (restarted with the feed off, or an older build): its zones neither push
        // OP_HailstoneSession nor feed the policy. The rules go back to the server's files now; the status is then a
        // stock server's: the zone address drops it, as at every stock zone change, and the zone-in asks for it.
        log::warn("server rules: the world no longer offers the server policy; back to the server's files");
        server_policy_ = false;
        refresh_fed_policy();
    }
    if (!content_feed_decided_) {
        content_feed_decided_ = true;
        content_feed_ = offered;
        const auto head = std::exchange(content_cache_head_, std::nullopt);
        if (!offered) {
            // A server without the feed: the files alone, and the cache (another time's) stays on disk unread.
            content_store_.clear();
            return;
        }
        // The cache's rows, now that they are wanted. One of another content set (the database was replaced), or
        // with a server that did not name its set, is no cache and is not read at all.
        if (head && hello.content_set_id != 0 && head->first == hello.content_set_id) load_content_cache();
        else if (head) log::info("content feed: the cache is of another content set ({:#018x}); not read", head->first);
    } else if (content_feed_ && !offered) {
        // The server stopped offering it during the session. What was applied stays for the session; nothing more
        // is asked for.
        log::warn("content feed: the world no longer offers it; keeping version {}", content_version());
        content_feed_ = false;
        content_sync_.cancel();
        finish_content_sync();
        return;
    }
    if (!content_feed_) return;
    // A zone change's pass through world: the zone it leads to says the version when the character is in.
    if (zoning_) return;
    log::info("content feed: the server has set {:#018x} at version {}; the cache has {:#018x} at {}", hello.content_set_id,
              hello.content_version, content_store_.set(), content_store_.version());
    // A cache of another content set (the database was replaced), or a server that did not name its set, is no
    // cache. One of this set is laid over the tables now, and only what changed since is asked for.
    if (!content_store_.empty() && (hello.content_set_id == 0 || content_store_.set() != hello.content_set_id)) {
        discard_content();
    } else if (!content_store_.empty() && !content_applied_) {
        content_applied_ = true;
        apply_content_all();
    }
    content_notice_.reset();
    if (hello.content_set_id != 0 && content_store_.set() == hello.content_set_id &&
        content_store_.version() == hello.content_version) {
        content_confirmed_ = true; // the cache is the server's version
        refresh_fed_policy();
        return;
    }
    start_content_sync(ContentStream::World);
}

void GameConnection::start_content_sync(ContentStream stream) {
    content_stream_ = stream;
    auto send = stream == ContentStream::World ? ContentFeed::Send([this](AppPacket p) { send_world(p); })
                                               : ContentFeed::Send([this](AppPacket p) { send_zone(p); });
    content_sync_.start(std::move(send), content_store_.set(), content_store_.version(), content_now());
}

void GameConnection::handle_content(const AppPacket& p, ContentStream stream) {
    const auto packet = decode_content(p);
    if (!packet) {
        log::warn("content feed: a bad OP_HailstoneContent ({} bytes) ignored", p.data.size());
        return;
    }
    const ContentHeader& h = packet->header;
    if (h.kind == ContentKind::Reset) {
        handle_content_reset(*packet);
        return;
    }
    // Only the reset comes from a world that offered the live tables without the feed.
    if (!content_feed_) return;
    if (h.kind == ContentKind::Notice) {
        // "The content is now `set` at `to`": at each zone-in, and whenever a change is applied on the server.
        if (h.set == content_store_.set() && h.to == content_store_.version() && !content_sync_.active()) {
            if (!std::exchange(content_confirmed_, true)) refresh_fed_policy();
            return;
        }
        content_notice_ = std::pair{h.set, h.to};
        if (content_sync_.active()) return; // looked at again when the transfer under way ends
        content_notice_.reset();
        log::info("content feed: the server is at version {}; this client has {}", h.to, content_store_.version());
        if (h.set != content_store_.set() && !content_store_.empty()) discard_content();
        start_content_sync(stream);
        return;
    }
    if (!content_sync_.active() || stream != content_stream_) return;
    content_sync_.handle(*packet, content_now());
    settle_content_sync();
}

// The live tables' reset (kind 5, content-registry.md 10): the server disabled an ability or changed which classes
// see it, and sends its whole AA table again after this. RoF2 only adds to the table and replaces a known rank id
// (AltAdvState::add), so a rank the server no longer has would stay in the AA window until the next login. The owned
// list, points and timers are not the table's and stay.
void GameConnection::handle_content_reset(const ContentPacket& packet) {
    if (!live_tables_) return;
    if (packet.tables & kContentResetAaTable) {
        log::info("content feed: the server resets the AA table ({} ranks) at version {}; it sends it again",
                  alt_adv_.table.size(), packet.header.to);
        alt_adv_.table.clear();
        aa_table_refill_ = true; // the next zone-in asks for the whole table, in case this refill is cut short
        invalidate_character();
        core::ui_revision::bump_game();
    }
}

void GameConnection::update_content_feed() {
    if (!content_sync_.active()) return;
    // The transfer's stream went (a zone change, a lost link): it is dropped, and the next zone's notice starts one.
    const bool gone = content_stream_ == ContentStream::World
                          ? !world_session_ || world_session_->state() == SessionState::Disconnected
                          : !zone_session_ || zone_session_->state() == SessionState::Disconnected;
    if (gone) {
        log::info("content feed: the transfer's connection closed; staying at version {}", content_store_.version());
        content_sync_.cancel();
        finish_content_sync();
        return;
    }
    content_sync_.update(content_now());
    settle_content_sync();
    if (content_entry_held_ && state_ == ConnectionState::EnteringWorld) {
        const std::string detail = content_sync_.status();
        status_ = detail.empty() ? std::string("Updating game data") : "Updating game data: " + detail;
    }
}

void GameConnection::settle_content_sync() {
    // The server said the set this client named is not its own: its rows are not that server's content.
    if (content_sync_.take_set_changed()) discard_content();
    switch (content_sync_.state()) {
    case ContentFeed::State::Ready:
        content_confirmed_ = true;
        if (auto body = content_sync_.take_body()) apply_content_body(*body);
        break;
    case ContentFeed::State::Current:
        log::info("content feed: up to date at version {}", content_sync_.current_version());
        content_confirmed_ = true;
        break;
    case ContentFeed::State::Failed:
        // Not a reason to keep the player out: the game goes on with what the cache and the files have.
        log::warn("content feed: {}; continuing with version {}", content_sync_.error(), content_store_.version());
        break;
    default:
        return;
    }
    content_sync_.cancel();
    // Confirmed, or the transfer failed after the set changed (discard_content): what the rules were made from may
    // no longer be the store's.
    refresh_fed_policy();
    finish_content_sync();
}

void GameConnection::finish_content_sync() {
    const ContentStream stream = std::exchange(content_stream_, ContentStream::None);
    if (std::exchange(content_entry_held_, false) && state_ == ConnectionState::EnteringWorld && world_entry_request_ &&
        !zone_reentry_) {
        status_ = "Entering the world as " + world_entry_request_->name;
        send_world(encode(*world_entry_request_));
        hand_over(world_session_.get());
    }
    // A notice that came meanwhile names a version the transfer did not reach: one more, on the same stream.
    const auto notice = std::exchange(content_notice_, std::nullopt);
    if (!content_feed_ || !notice || stream == ContentStream::None ||
        (notice->first == content_store_.set() && notice->second == content_store_.version()))
        return;
    const bool open = stream == ContentStream::World
                          ? world_session_ && world_session_->state() == SessionState::Connected
                          : zone_session_ && zone_session_->state() == SessionState::Connected;
    if (!open) return;
    if (notice->first != content_store_.set() && !content_store_.empty()) discard_content();
    start_content_sync(stream);
}

void GameConnection::discard_content() {
    log::info("content feed: the cache is of another content set ({:#018x}); dropped", content_store_.set());
    content_store_.clear();
    content_confirmed_ = false;
    if (!content_applied_) return;
    content_applied_ = false;
    revert_content_stores();
    spell_table_ = [&] {
        // The file's table, with the definitions a server pushed by packet (OP_SpellDefinitions) still on it.
        auto table = std::make_shared<game::SpellTable>(*file_spell_table_);
        table->copy_definitions_from(*spell_table_);
        return table;
    }();
    ++content_revision_;
    invalidate_character();
    core::ui_revision::bump_game();
}

void GameConnection::revert_content_stores() {
    if (own_strings_) own_strings_->clear_db_overrides();
    revert_content_tables();
    clear_content_zone_names();
    // Back to the file's categories: the window sees the serial move and reads campsitecategories.txt again.
    if (!content_kit_categories_.empty()) {
        content_kit_categories_.clear();
        kit_categories_serial_ = core::next_process_serial();
    }
}

void GameConnection::apply_content_body(const ContentBody& body) {
    const bool whole = body.from == 0;
    content_store_.apply(body);
    content_applied_ = true;
    if (whole) {
        // A copy from version 0 replaces every row: back to the files, then all of it.
        apply_content_all();
    } else {
        // Spells are staged on a copy and swapped in as one table; the other stores change in place. The records
        // come sorted by domain, so the strings a spell refers to are in place before it.
        std::shared_ptr<game::SpellTable> staged;
        std::size_t skipped = 0;
        for (const auto& rec : body.records) {
            if (rec.domain == static_cast<std::uint8_t>(ContentDomain::Spells) && !staged)
                staged = std::make_shared<game::SpellTable>(*spell_table_);
            if (!apply_content_row(rec.domain, rec.op, rec.key, rec.payload, staged.get())) ++skipped;
        }
        if (staged) {
            staged->finish_feed_rows();
            spell_table_ = std::move(staged);
        }
        if (skipped) log::warn("content feed: {} rows of version {} could not be read; skipped", skipped, body.to);
        ++content_revision_;
        invalidate_character();
        core::ui_revision::bump_game();
    }
    log::info("content feed: version {} applied ({} rows changed, {} held)", body.to, body.records.size(),
              content_store_.rows().size());
    save_content_cache();
    refresh_fed_policy();
}

void GameConnection::apply_content_all() {
    revert_content_stores();
    auto staged = std::make_shared<game::SpellTable>(*file_spell_table_);
    staged->copy_definitions_from(*spell_table_);
    std::size_t skipped = 0;
    for (const auto& [key, payload] : content_store_.rows())
        if (!apply_content_row(key.first, kContentUpsert, key.second, payload, staged.get())) ++skipped;
    staged->finish_feed_rows();
    spell_table_ = std::move(staged);
    if (skipped) log::warn("content feed: {} rows of version {} could not be read; skipped", skipped, content_store_.version());
    ++content_revision_;
    invalidate_character();
    core::ui_revision::bump_game();
}

bool GameConnection::apply_content_row(std::uint8_t domain, std::uint8_t op, std::string_view key,
                                       std::string_view payload, game::SpellTable* spells) {
    const bool erase = op == kContentDelete;
    switch (static_cast<ContentDomain>(domain)) {
    case ContentDomain::Strings: {
        const auto id = content_key_pair(key); // <type>:<id>
        if (!id) return false;
        if (erase) {
            if (own_strings_) own_strings_->erase_db(id->second, id->first); // (none held: nothing of the server's)
        } else {
            writable_strings().set_db(id->second, id->first, std::string(payload));
        }
        return true;
    }
    case ContentDomain::Spells: {
        const auto id = content_key_id(key);
        if (!id || *id == 0 || !spells) return false;
        if (!erase) return spells->set_feed_line(*id, payload);
        spells->remove_feed_row(*id, *file_spell_table_); // back to spells_us.txt's row, or the Unknown Spell
        return true;
    }
    case ContentDomain::BaseData: return apply_content_base_data(erase, key, payload);
    case ContentDomain::SkillCaps: return apply_content_skill_caps(erase, key, payload);
    case ContentDomain::Zones: return apply_content_zone(erase, key, payload);
    case ContentDomain::Policy: return true; // read from the store by update_server_rules (fed_policy)
    case ContentDomain::KitCategories: return apply_content_kit_category(erase, key, payload);
    }
    return true; // a domain a later server added: carried in the cache, applied by a client that knows it
}

// The client policy the store holds, with kCapPolicy (hailstone-native.md, C1): the domain-6 row of key "1", the
// server's hs_client_policy in hailstone.cfg's form. The store cannot tell a deleted row from one it never received
// (a cache written before the server fed domain 6 has the same set and no row), so a store without the row is a
// server that sets no policy (it deletes the row when the policy is empty, as one without a hailstone.cfg) only once
// this login's server has confirmed the store's version (content_confirmed_: a transfer applied or found it current).
// Until then (the first transfer failed, with or without a cache) the server's files decide, as for a client without
// the bit, rather than holding the player out (the feed's own rule).
GameConnection::FedPolicy GameConnection::fed_policy() const {
    FedPolicy p;
    if (!server_policy_) return p;
    const auto row = content_store_.rows().find({static_cast<std::uint8_t>(ContentDomain::Policy), std::string(kContentPolicyKey)});
    if (row != content_store_.rows().end()) p.text = row->second;
    else if (!content_confirmed_) return p;
    p.fed = true;
    return p;
}

// A change applied live: the rules are made again from the new policy, and server_rules_serial() moves, so the running
// scripts and plugins, the map and the options follow without a zone change. Before the zone-in has made the rules
// (provisional, or none), the zone-in reads the store itself.
void GameConnection::refresh_fed_policy() {
    // Also without kCapPolicy: rules made from a fed policy go back to the files when a later world lacks the bit.
    if (!server_rules_ || server_rules_->provisional || fed_policy() == rules_policy_) return;
    log::info("server rules: the server's policy changed (content version {})", content_version());
    update_server_rules();
}

// A Fellowship kit category (hailstone-native.md, C2): key the id, 1 to 31 (the request's mask bit), payload the
// label. The rule is the server's (fellowship_kits.cpp ValidateCategory): a label of 1 to 64 bytes with no NUL or
// line end. A row outside it is skipped (and counted), leaving the label it had; one the server took is never
// dropped, so the window's categories are the server's. Its other control characters (a tab pasted from a
// spreadsheet) are shown as spaces. The window reads them by id in place of campsitecategories.txt.
bool GameConnection::apply_content_kit_category(bool erase, std::string_view key, std::string_view payload) {
    const auto id = content_key_id(key);
    if (!id || *id == 0 || *id > 31) return false;
    if (erase) {
        if (content_kit_categories_.erase(*id)) kit_categories_serial_ = core::next_process_serial();
        return true;
    }
    if (payload.empty() || payload.size() > kContentMaxKitCategoryLabel ||
        payload.find_first_of(std::string_view("\r\n\0", 3)) != std::string_view::npos)
        return false;
    std::string shown(payload);
    std::replace_if(shown.begin(), shown.end(), [](unsigned char c) { return c < 32 || c == 127; }, ' ');
    auto& label = content_kit_categories_[*id];
    if (label != shown) {
        label = std::move(shown);
        kit_categories_serial_ = core::next_process_serial();
    }
    return true;
}

} // namespace hailstone::net
