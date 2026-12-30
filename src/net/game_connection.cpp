#include "net/game_connection.h"

#include "net/box_stream.h"
#include "net/notice_packets.h"
#include "net/player_packets.h"
#include "net/select_message_packets.h"
#include "net/ping_transport.h"
#include "net/session_packets.h"
#include "net/settings_packets.h"
#include "net/spell_packets.h"

#include <algorithm>
#include <fstream>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <random>
#include <thread>
#include <utility>

#include "core/ascii_case.h"
#include "core/build_info.h"
#include "core/ui_revision.h"
#include "core/game_dir.h"
#include "core/byte_io.h"
#include "core/ini_file.h"
#include "core/server_profile.h"
#include "core/zone_name.h"
#include "core/log.h"
#include "core/process_serial.h"
#include "core/profile.h"
#include "game/appearance.h"
#include "game/appearance_data.h"
#include "game/eye_control.h"
#include "game/boats.h"
#include "game/race_models.h"
#include "game/combat.h"
#include "game/sound_rules.h"
#include "game/spawn_heights.h"
#include "game/coords.h"
#include "game/mq_colors.h"
#include "game/zone_names.h"
#include "game/mechanics/tables.h"
#include "game/mechanics/vehicle.h"
#include "net/chat_server.h"
#include "net/ability_packets.h"
#include "plugin/hooks.h"
#include "net/opcodes.h"
#include "net/packet_io.h"
#include "game/attack_check.h"

namespace hailstone::net {

namespace {

using Clock = std::chrono::steady_clock;

// HandleWorldMessage's attack lock messages.
constexpr std::uint16_t kOpAttackLock = 0x57da;
constexpr std::uint16_t kOpAttackUnlock = 0x4d09;

// The original client sends its position at most every 280 ms while it can
// move (CEverQuest::DoMainLoop @0x53e0c1).
constexpr auto kPositionInterval = std::chrono::milliseconds(280);
// Enhancement (not in RoF2): the original sends OP_ClientUpdate only while the position is dirty (DoMainLoop
// @0x53e0c1), so a player who stands still sends nothing. EQEmu's auto idle / AFK (Client::CheckAutoIdleAFK) runs
// only on an OP_ClientUpdate at an unchanged position, so Hailstone repeats it at the original's own resend interval
// for a controlled spawn whose position has not changed (1300 ms, @0x53e410). The zone does not relay an unchanged
// update to other players.
constexpr auto kStationaryPositionInterval = std::chrono::milliseconds(1300);
// RequestZoneChangeStatus @0x5203c0 waits up to 180 s for the answer to one OP_ZoneChange (@0x52050e).
// RequestZoneChangeStatusBlocking @0x52cee0 sends it again 500 ms after a "not ready" answer (-1) while
// MoveToZone's limit, 7 s from the first request (@0x541806), lasts.
constexpr auto kZoneChangeAnswerWait = std::chrono::seconds(180);
constexpr auto kZoneChangeRetryLimit = std::chrono::milliseconds(7000);
constexpr auto kZoneChangeRetryDelay = std::chrono::milliseconds(500);
constexpr std::int64_t kPendingZoneAssignmentMs = 10000;
// Hailstone's limit on waiting for an admission step. A live transport can keep sending keepalives indefinitely.
constexpr std::int64_t kAdmissionWaitMs = 180000;
constexpr std::int64_t kAccountSessionKickMs = 30000;
constexpr std::int64_t kPlayerIdleMs = 900000;
// The hand-offs (docs/protocol/session.md): after OP_WorldComplete world has 30 s to
// drop the link (NetMgr_WaitForDisconnect @0x4caca3); after a zone change's OP_DeleteSpawn the zone has 120 s
// (WaitForWorldDisconnect @0x51a4d0); after a camp's OP_Logout 3 s (@0x45ecf3), then OP_DeleteSpawn and the 120 s.
constexpr auto kWorldDropWait = std::chrono::seconds(30);
constexpr auto kZoneDropWait = std::chrono::seconds(120);
constexpr auto kLogoutDropWait = std::chrono::seconds(3);

constexpr std::int32_t kSpaSummonToCorpse = 332; // SPA 0x14c: Handle_OP_RezzRequest's corpse-return question

// PlayerZoneClient::ChangePosition @0x5a0bc0 stops a spawn (StopMoving: SpeedRun +0x7c and the turn rate +0x8c 0)
// that sits, loots or lies down.
bool stops_motion(std::uint8_t state) {
    return state == kStandSitting || state == kStandLooting || state == kStandLying;
}

// The UI drains chat after a whole connection update. Allow a UCS burst and account for the extra
// presentation data and groups that can make a displayed line larger than its packet.
constexpr std::size_t kMaxQueuedChatEvents = 4096;
constexpr std::size_t kMaxQueuedChatBytes = 4u << 20;

std::size_t chat_event_bytes(const ChatEvent& event) {
    const auto& p = event.presentation;
    std::size_t bytes = sizeof(event) + event.text.size() + event.peer.size() + event.speech.body.size() +
                        p.channel_name.size() + p.speaker.size() + p.body.size() + p.mention.size();
    for (const auto& line : event.group) bytes += sizeof(line) + line.size();
    return bytes;
}

bool valid_chat_group_text(std::string_view text, std::size_t max_bytes) {
    if (text.empty() || text.size() > max_bytes) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto byte = static_cast<unsigned char>(text[i]);
        if ((byte < 0x20 && byte != '\t') || byte == 0x7f) return false;
        if (byte == 0xc2 && i + 1 < text.size()) {
            const auto next = static_cast<unsigned char>(text[i + 1]);
            if (next >= 0x80 && next <= 0x9f) return false; // UTF-8 U+0080 through U+009F
        }
    }
    return true;
}

} // namespace

const char* to_string(ConnectionState s) {
    switch (s) {
    case ConnectionState::Idle: return "idle";
    case ConnectionState::WorldConnecting: return "connecting to world";
    case ConnectionState::WorldAuth: return "authenticating with world";
    case ConnectionState::CharacterSelect: return "character select";
    case ConnectionState::Creating: return "creating character";
    case ConnectionState::EnteringWorld: return "entering world";
    case ConnectionState::ZoneConnecting: return "connecting to zone";
    case ConnectionState::ZoneEntering: return "entering zone";
    case ConnectionState::InZone: return "in zone";
    case ConnectionState::Zoning: return "zoning";
    case ConnectionState::Camping: return "camping";
    case ConnectionState::Disconnected: return "disconnected";
    }
    return "?";
}

GameConnection::GameConnection(const GameDir& game, ConnectionOptions options) : game_(game), options_(std::move(options)) {
    presenting_ = options_.presentation;
    if (options_.plugins) ext_chain_.add(options_.plugins);
    load_chat_filters();
    load_client_options();
    use_game_files(options_.files ? options_.files : GameFiles::load(game_));
}

namespace {

// SetSpawnHP @0x4bd0e0: cur * 100.0 / max on the x87 (truncated), so nothing wraps; the
// 64-bit integer quotient is the same for every int32 pair. A spawn still alive (cur >= 1) shows at least 1%; at or
// below 0 it keeps that value (here 0, the percentage being unsigned).
std::uint8_t spawn_hp_percent(std::int64_t cur, std::int64_t max) {
    std::int64_t pct = cur < 1 ? 0 : std::max<std::int64_t>(1, cur * 100 / max);
    return static_cast<std::uint8_t>(std::min<std::int64_t>(pct, 100));
}

} // namespace

void GameConnection::set_own_spawn_hp() {
    const OwnHp hp = own_hp();
    if (hp.max <= 0) return;
    if (auto it = world_.spawns.find(world_.player_id); it != world_.spawns.end())
        { it->second.hp_percent = spawn_hp_percent(hp.cur, hp.max); it->second.hp_known = true; }
}

void GameConnection::set_own_hp_items(std::int64_t cur, std::int64_t max) {
    if (own_hp_items_.cur == cur && own_hp_items_.max == max) return;
    own_hp_items_ = {cur, max};
    if (pstatus_.max_hp > 0) set_own_spawn_hp();
}

std::shared_ptr<const GameFiles> GameFiles::load(const GameDir& game) {
    auto f = std::make_shared<GameFiles>();
    f->strings.load(game);
    auto spells = std::make_shared<game::SpellTable>();
    if (!spells->load(game)) log::warn("spells_us.txt not found; spell names and rules are unavailable");
    f->spells = std::move(spells);
    // SkillCaps and BaseData: the training, the character's rules. (A connection loaded them on first use; they are
    // made here with the rest, as the connection did whenever SkillCaps.txt was there.)
    auto tables = std::make_shared<game::mechanics::GameTables>();
    if (!tables->load(game) && game.exists("Resources/SkillCaps.txt"))
        log::warn("training: SkillCaps / BaseData not found in the game directory");
    f->tables = std::move(tables);
    auto text = [&](std::string_view file) {
        auto bytes = game.read(file);
        return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()) : std::string();
    };
    f->npc_tint_count = game::ColorTable::parse(text("Resources/npct.ini")).values.size();
    // SetHeights' data: racedata.txt's default heights and moddat.ini's ROffsets (game/spawn_heights.h).
    const std::string racedata = text("racedata.txt");
    if (racedata.empty()) log::warn("racedata.txt not found; spawn heights use the defaults");
    f->heights =
        std::make_shared<const game::HeightTables>(game::parse_height_tables(racedata, text("Resources/moddat.ini")));
    f->property_sets = game::CharacterPropertySets::parse(text("Resources/CharacterPropertySets.txt"));
    // CDisplay's UseLuclinElementals (game/world_state.h luclin_elementals), read once as the display starts.
    const auto& ini = game.client_defaults();
    f->luclin_elementals = eqclient_ini_bool(ini.get("Defaults", "UseLuclinElementals"), true);
    return f;
}

void GameConnection::reload_game_files() {
    // With the content feed the files are read anew, so a row they no longer have does not stay under the server's
    // (its rows are laid over them again: use_game_files). Without it (a stock server) a reload reads over what is
    // held, as it always did: a server's string file of its own lines alone still shows the game folder's other lines
    // in the session it was fetched in. That copy is this connection's own (the shared files are only ever read).
    std::unique_ptr<game::EqStrings> held;
    if (!content_feed_) held = std::make_unique<game::EqStrings>(strings());
    use_game_files(GameFiles::load(game_));
    if (held) {
        held->load(game_);
        own_strings_ = std::move(held);
    }
}

void GameConnection::use_game_files(std::shared_ptr<const GameFiles> files) {
    files_ = std::move(files);
    own_strings_.reset(); // (the content feed's string rows were over the last files': laid again below)
    // The stat tables are read again in place: the object stays the connection's one (stat_tables(), which the stats
    // window's player holds), and the server's rows go over the new file rows below.
    content_file_tables_.reset();
    if (tables_) *tables_ = *files_->tables;
    invalidate_character();
    // A server's spell definitions live in a copy of the file's table, made again over the new one.
    if (spell_table_ && spell_table_ != file_spell_table_) {
        auto table = std::make_shared<game::SpellTable>(*files_->spells);
        table->copy_definitions_from(*spell_table_);
        file_spell_table_ = files_->spells;
        spell_table_ = std::move(table);
    } else {
        spell_table_ = file_spell_table_ = files_->spells;
    }
    ++content_revision_;
    // What the server fed is not the files': it is laid over the tables just read (net/game_connection_content.cpp).
    if (content_applied_) apply_content_all();
    if (spell_id_limit_ > game::kRof2StockMaxSpellId && !spell_data_ready())
        log::warn("Reloaded spells_us.txt does not support the current zone's spell ID limit {}", spell_id_limit_);
    world_.height_tables = files_->heights;
    world_.luclin_elementals = files_->luclin_elementals;
}

GameConnection::~GameConnection() {
    disconnect();
    close_chat_log(); // the file thread lets the log go once its lines are out (core/file_writer.h)
}

void GameConnection::select_zone_spell_limit() {
    spell_id_limit_ = game::kRof2StockMaxSpellId;
    const auto requested = server_ext().spell_id_limit(*this);
    if (!requested) return;
    if (requested <= game::kRof2StockMaxSpellId || !std::in_range<std::int32_t>(requested)) {
        log::warn("Unsupported server extension spell ID limit {}", requested);
        return;
    }
    if (!spell_table_->compatible_with_wire_limit(requested)) {
        log::warn("spells_us.txt cannot support the requested server extension spell ID limit {}", requested);
        return;
    }
    spell_id_limit_ = requested;
}

void GameConnection::fail(std::string message) {
    reset_server_movement();
    reset_staff_tools();
    clear_zone_environment();
    reset_neighborhood_polls();
    close_zone_instance_picker();
    close_pvp_leaderboard_detail();
    spell_requirements_.reset();
    reset_item_transactions();
    reset_inventory_reconcile();
    reset_commerce_compat();
    crystals_.reset();
    close_server_management();
    close_evolving_transfer();
    reset_fellowship();
    reset_achievements();
    reset_rewards();
    reset_resume();
    log::warn("connection: {}", message);
    capture_bank();
    call_off_zone();
    error_ = std::move(message);
    state_ = ConnectionState::Disconnected;
    spell_id_limit_ = game::kRof2StockMaxSpellId;
    respawn_.reset();
    clear_hover_rez();
    respawn_spawn_deadline_ms_.reset();
    respawn_placement_.reset();
    discard_questions([](const Confirmation& c) { return c.id == kConfirmRezz || c.id == kConfirmAccountSessionKick; });
    account_session_kick_.reset();
    pending_zone_assignment_.reset();
    world_entry_request_.reset();
    reset_tribute_donations();
    reset_tribute_bonuses();
    reset_guild_permissions(kTributeNone);
    world_drop_pending_ = false;
    zone_exit_ = ZoneExit::None;
    camp_token_ = 0;
    camp_disconnect_expected_ = false;
    large_dialog_.reset();
    if (zone_session_) zone_session_->disconnect();
    if (world_session_) world_session_->disconnect();
}

bool GameConnection::prepare_chat(ChatEvent& event, std::optional<std::string> display_text, bool filter,
                                  bool group_member, bool client_codes) {
    // MacroQuest's colour codes (game/mq_colors.h) are for the plugins' and scripts' own lines: from anyone else (a
    // server's message, a player's tell) a BEL is taken out, so their text cannot colour the chat. A hook below may
    // still put codes into a line it rewrites, as the plugin's own. The client's own coded lines (client_message) keep
    // theirs.
    event.from_code = !plugin::caller_name().empty();
    if (!event.from_code && !client_codes) {
        // Removing a code byte can shift a /who class span's offsets.
        if (std::erase(event.text, game::kMqColorCode) != 0) event.presentation.who_class.reset();
        if (display_text) std::erase(*display_text, game::kMqColorCode);
        std::erase(event.presentation.body, game::kMqColorCode);
    }
    if (filter && options_.hooks) { // OnIncomingChat, OnFilterChat (a server's client may drop lines in dsp_chat)
        // A deliberate difference from MQ, whose hook hangs off dsp_chat and sees a hit line as displayed: hooks get
        // the full sentence whatever the hit mode (docs/plugins.md), so a parser matches one form.
        plugin::ChatLine line{event.text, event.rgb, static_cast<int>(event.kind)};
        line.from_code = !plugin::caller_name().empty();
        line.origin_caps = plugin::caller_caps();
        if (options_.hooks->chat(line) == plugin::Flow::Drop) return false;
        // A hook's replacement is authoritative; a precomputed abbreviation no longer describes it.
        if (line.text != event.text) {
            display_text.reset();
            event.speech = {}; // The speaker's prior words do not describe the replacement.
            const int channel = event.presentation.channel;
            const int number = event.presentation.channel_number;
            auto name = std::move(event.presentation.channel_name);
            event.presentation = {};
            event.presentation.channel = channel;
            event.presentation.channel_number = number;
            event.presentation.channel_name = std::move(name);
        }
        event.text = std::move(line.text);
        event.rgb = line.color;
    }
    if (group_member && !valid_chat_group_text(event.text, kChatGroupMaxRowBytes)) return false;
    // Hit modes change presentation only: the chat log and incoming-chat parsers retain the complete sentence.
    // Hailstone: a plugin's or a script's own line (print, /echo, WriteChatf) stays out of the chat log, which holds
    // what the game said, as a log parser expects. Chat is not written to the client's own log (logs/):
    // other players' words have no place there, and the player's chat log (/log) is where it is kept.
    if (chat_logging() && !event.from_code) {
        if (event.text.find(game::kMqColorCode) == std::string::npos)
            write_chat_log(event.text); // dsp_chat's OutputTextToLog (Log on)
        else
            write_chat_log(game::strip_mq_colors(event.text)); // the log is plain text
    }
    if (display_text) event.text = std::move(*display_text);
    return true;
}

void GameConnection::enqueue_chat(ChatEvent event) {
    core::ui_revision::bump(core::ui_revision::Source::Chat); // the chat windows show it
    const auto bytes = chat_event_bytes(event);
    if (bytes > kMaxQueuedChatBytes) {
        ++skipped_chat_events_;
        return;
    }
    while (chat_.size() >= kMaxQueuedChatEvents || bytes > kMaxQueuedChatBytes - queued_chat_bytes_) {
        queued_chat_bytes_ -= chat_event_bytes(chat_.front());
        chat_.pop_front();
        ++skipped_chat_events_;
    }
    chat_.push_back(std::move(event));
    queued_chat_bytes_ += bytes;
}

void GameConnection::chat(ChatEvent::Kind kind, std::string text, std::uint32_t rgb, std::uint32_t color,
                          std::string peer, std::optional<std::string> display_text, bool filter, bool client_codes,
                          std::uint32_t string_id, ChatPresentation presentation, ChatEvent::Speech speech) {
    ChatEvent event{kind, std::move(text), rgb, color, std::move(peer), {}, false, string_id, false,
                    std::move(presentation), std::move(speech)};
    if (!prepare_chat(event, std::move(display_text), filter, false, client_codes)) return;
    enqueue_chat(std::move(event));
}

void GameConnection::echo_channel_chat(ChatEvent::Kind kind, std::string text, std::uint32_t color, int channel,
                                       std::string_view speaker, std::string_view speech_body, bool speech_uses_line) {
    ChatEvent event{kind, std::move(text), 0, color, {}, {}};
    event.presentation = chat_presentation(channel, character_, speaker, {}, world_.player());
    event.speech = make_chat_speech(world_.player(), kind, speech_body, speech_uses_line);
    if (!prepare_chat(event, std::nullopt, true)) return;
    // Hooks see the command's caller. The client writes the echo and routes it by its channel colour.
    event.from_code = false;
    enqueue_chat(std::move(event));
}

void GameConnection::show_chat_unfiltered(std::string text, std::uint32_t color) {
    ChatEvent event{ChatEvent::Kind::System, std::move(text), 0, color, {}, {}};
    event.unfiltered = true;
    if (!prepare_chat(event, std::nullopt, true)) return;
    enqueue_chat(std::move(event));
}

bool GameConnection::write_chat_group(std::string title, std::vector<std::string> messages) {
    if (!valid_chat_group_text(title, kChatGroupMaxTitleBytes) || messages.empty() || messages.size() > kChatGroupMaxRows)
        return false;
    if (std::any_of(messages.begin(), messages.end(), [](const auto& message) {
            return !valid_chat_group_text(message, kChatGroupMaxRowBytes);
        })) return false;

    ChatEvent group;
    group.text = std::move(title);
    group.from_code = !plugin::caller_name().empty();
    group.group.reserve(messages.size());
    std::vector<ChatEvent> colored;
    for (auto& message : messages) {
        ChatEvent row;
        row.text = std::move(message);
        if (!prepare_chat(row, std::nullopt, true, true)) continue;
        if (row.rgb) colored.push_back(std::move(row));
        else group.group.push_back(std::move(row.text));
    }
    // As with zoning notices, keep the hook's color on its own visible line.
    for (auto& row : colored) enqueue_chat(std::move(row));
    if (!group.group.empty()) enqueue_chat(std::move(group));
    return true;
}

void GameConnection::zone_client_message(std::string text, std::string subject, bool stop) {
    ChatEvent event{ChatEvent::Kind::System, std::move(text), 0, 0, {}, {}};
    if (!prepare_chat(event, std::nullopt, true)) return;
    // Preserve a chat hook's explicit colour on the individual line.
    if (zone_client_messages_ && event.rgb == 0) {
        zone_client_messages_->push_back({std::move(event.text), std::move(subject), stop});
        return;
    }
    enqueue_chat(std::move(event));
}

std::vector<GameConnection::ZoneClientMessage> GameConnection::take_zone_client_messages() {
    if (!zone_client_messages_) return {};
    auto notices = std::move(*zone_client_messages_);
    zone_client_messages_.reset();
    // A stop a later start of the same script or plugin cancels is routine churn. One with no start after it lasts.
    std::vector<ZoneClientMessage> messages;
    messages.reserve(notices.size());
    for (std::size_t i = 0; i < notices.size(); ++i) {
        bool lasting = notices[i].stop && !notices[i].subject.empty();
        for (std::size_t j = i + 1; lasting && j < notices.size(); ++j)
            if (!notices[j].stop && notices[j].subject == notices[i].subject) lasting = false;
        messages.push_back({std::move(notices[i].text), lasting});
    }
    return messages;
}

void GameConnection::start(const WorldTicket& ticket) {
    large_dialog_.reset();
    spell_table_ = file_spell_table_;
    ++content_revision_;
    reset_content_feed();
    reset_resume();
    regen_divisors_.reset();
    pstatus_.berserk = false;
    cancel_local_fling();
    reset_vehicle_session();
    vehicle_transfer_name_.clear();
    reset_staff_tools();
    reset_neighborhood_polls();
    close_zone_instance_picker();
    close_pvp_leaderboard_detail();
    spell_requirements_.reset();
    reset_item_transactions();
    reset_inventory_reconcile();
    reset_commerce_compat();
    crystals_.reset();
    service_endpoint_text_ = {};
    reset_identity_for_character();
    server_feature_rules_ = false;
    server_feature_mask_ = 0;
    clear_zone_environment();
    first_use_alerts_.clear();
    polls_.clear();
    eligible_poll_ids_.clear();
    reset_find_locations();
    zone_guide_.reset();
    ++zone_guide_revision_;
    server_window_requests_.clear();
    close_evolving_transfer();
    if (chat_server_) {
        ChatServerEvent event;
        event.kind = ChatServerEvent::Kind::Disconnected;
        handle_chat_server_event(event);
    }
    chat_server_.reset();
    reset_ping_relay();
    addon_ucs_ = {};
    addon_ucs_sends_ = {};
    chat_server_info_.reset();
    chat_server_refresh_requested_ = false;
    parcel_status_ = ParcelStatus::None;
    character_limit_.reset();
    reset_fellowship();
    reset_achievements();
    reset_rewards();
    reset_tribute_donations();
    reset_tribute_bonuses();
    reset_guild_permissions(kTributeNone);
    spell_id_limit_ = game::kRof2StockMaxSpellId;
    ticket_ = ticket;
    recent_teammates_.load({});
    camped_out_.reset();
    link_death_.reset();
    zone_client_messages_.reset();
    zoning_ = false;
    zone_reentry_ = false;
    peek_content_cache(); // its version goes in the world login's hello
    connect_world(false);
}

void GameConnection::connect_world(bool zoning) {
    clear_chat_copy();
    admission_wait_ = {};
    zoning_ = zoning;
    world_login_sent_ = false;
    pending_zone_assignment_.reset();
    world_entry_request_.reset();
    if (!zoning) call_off_zone();
    world_session_ = Session::create(options_.session);
    world_session_->connect(ticket_.world_host, ticket_.world_port);
    state_ = zoning ? ConnectionState::Zoning : ConnectionState::WorldConnecting;
    status_ = "Connecting to " + ticket_.server_name;
}

void GameConnection::update() {
    // The MQ TLOs' shared character (with_cached_character) is not used while the frame changes the state, and is
    // built again after it.
    struct UpdateScope {
        GameConnection& c;
        bool was;
        explicit UpdateScope(GameConnection& conn) : c(conn), was(conn.in_update_) {
            conn.in_update_ = true;
            c.invalidate_character();
        }
        ~UpdateScope() {
            c.in_update_ = was;
            c.invalidate_character();
            // With no one drawing it, what only drawing takes goes as it came (ConnectionOptions::presentation).
            if (!was && !c.presenting_) c.let_presentation_go();
            c.server_wait_.set(server_wait(c.state_));
        }
    } update_scope(*this);
    if (confirmation_ && confirmation_->expires_at != Clock::time_point{} &&
        Clock::now() >= confirmation_->expires_at)
        discard_questions([](const Confirmation& c) {
            return c.expires_at != Clock::time_point{} && Clock::now() >= c.expires_at;
        });
    if (world_session_) {
        world_session_->update();
        if (world_session_->state() == SessionState::Connected && !world_login_sent_ &&
            (state_ == ConnectionState::WorldConnecting || state_ == ConnectionState::Zoning)) {
            world_login_sent_ = true;
            LoginInfo info;
            info.account_id = std::to_string(ticket_.account_id);
            info.session_key = ticket_.session_key;
            info.zoning = zoning_;
            // The content version the cache holds for this server (the feed's rows once it runs); a world without the
            // feed, and a stock one, do not read it.
            info.hello = ClientHello{.content_version = content_cache_head_ ? content_cache_head_->second
                                                                            : content_store_.version(),
                                     .build = build_version()};
            server_hello_.reset();
            // Until this connection's handshake says otherwise (a stock world sends none); send_world takes the caps the
            // hello leaves with.
            hello_caps_ = 0;
            resume_granted_ = false;
            select_message_granted_ = false;
            select_message_pending_.reset();
            if (!login_info_fits(info)) {
                // EQEmu's login server sends a 10-character key; a longer one cannot be sent whole.
                const std::size_t room = info.account_id.size() < 62 ? 62 - info.account_id.size() : 0;
                fail(std::format("the login server's session key is too long for the world login ({} bytes, at most {})",
                                 info.session_key.size(), room));
            } else {
                send_world(encode(info));
                // World answers the login only once it has it (its hello, then OP_EnterWorld): at once, not after the
                // hold.
                hand_over(world_session_.get());
                if (state_ == ConnectionState::WorldConnecting) state_ = ConnectionState::WorldAuth;
                status_ = "Logging in to " + ticket_.server_name;
            }
            // Zoning keeps state_ == Zoning; the world's OP_EnterWorld reply moves it on.
        }
        // A failure ends the session's queue: a packet behind it must not move the connection on again (an
        // OP_ZoneServerInfo after a bad character list would start a zone connection).
        while (state_ != ConnectionState::Disconnected) {
            auto p = world_session_ ? world_session_->receive() : std::nullopt;
            if (!p) break;
            const core::profile::Zone timed(core::profile::connected() ? packet_mark(p->opcode) : nullptr);
            if (!options_.hooks || options_.hooks->packet(plugin::Stream::World, plugin::Direction::In, *p) == plugin::Flow::Continue)
                handle_world(*p);
            core::ui_revision::bump_game(); // (a plugin that took it may have acted on it)
        }
        if (world_session_ && world_session_->state() == SessionState::Disconnected) {
            bool expected = state_ == ConnectionState::ZoneConnecting || state_ == ConnectionState::ZoneEntering ||
                            state_ == ConnectionState::InZone || state_ == ConnectionState::Disconnected;
            if (!expected) {
                fail("lost the connection to the world server" +
                     (world_session_->error().empty() ? std::string() : ": " + world_session_->error()));
                // HandleWorldDisconnect(…, 1): to the front end. Not when it never connected (Net_ConnectToServer's
                // own failure).
                if (world_login_sent_) link_death_ = LinkDeath{};
            }
            world_session_.reset();
        }
    }
    if (world_drop_pending_) {
        if (!world_session_) {
            // "ZONING": Net_ConnectToServer with the address from OP_ZoneServerInfo.
            world_drop_pending_ = false;
            zone_session_ = Session::create(options_.session);
            leave_resume_zone_in(); // an offer, and a resync, are the zone-in's that sent them
            chat_server_refresh_requested_ = false;
            zone_session_->connect(zone_host_, zone_port_);
        } else if (Clock::now() >= world_drop_deadline_) {
            world_drop_pending_ = false;
            fail("World did not drop the connection");
        }
    }

    update_content_feed();
    if (zone_session_) {
        zone_session_->update();
        // A zone resume (CR3) whose old session hears the zone again ends before what it heard is handled.
        if (resume_.resuming())
            resume_old_heard_check(options_.session.clock ? options_.session.clock() : std::chrono::steady_clock::now());
        if (zone_session_->state() == SessionState::Connected && state_ == ConnectionState::ZoneConnecting) {
            // World identity is known now. Publish readiness before the outgoing packet hook runs.
            select_zone_spell_limit();
            ZoneEntryRequest entry;
            entry.name = character_;
            // GetZoneInfoFromNetwork @0x539480: the spell files' checksums (ClientSpellManager +0x2bf40/+0x2bf44).
            entry.spell_crc = spell_table_->file_crc();
            entry.spell_assoc_crc = spell_table_->assoc_file_crc();
            log::info("zone entry: spell file crc {:#010x}, assoc crc {:#010x}", entry.spell_crc, entry.spell_assoc_crc);
            send_zone(encode(entry));
            // The zone's whole zone-in burst comes only after this (docs/protocol/rof2-packets.md): now, not after the
            // hold.
            hand_over(zone_session_.get());
            state_ = ConnectionState::ZoneEntering;
            status_ = "Entering the zone";
            // The first zone-in of the login brings the server's client files first (net/server_files.h): the zone
            // knows the client once it has OP_ZoneEntry, and keeps it connecting while the files come.
            const bool access_only = options_.server_files_dir.empty();
            const auto& files_dir = access_only ? options_.server_access_dir : options_.server_files_dir;
            if (!files_dir.empty() && !server_files_) {
                server_files_ = std::make_unique<ServerFileSync>(
                    files_dir, [this](AppPacket p) { send_zone(std::move(p)); }, options_.server_files_limits,
                    access_only ? ServerFileSync::Scope::ConfigOnly : ServerFileSync::Scope::All);
                if (!access_only) {
                    server_files_->set_asset_folder(options_.server_files_asset_folder);
                    server_files_->set_hash_cache(options_.server_files_hash_cache);
                }
                zone_session_->set_no_hold(true); // the pieces asked and acknowledged without the 150 ms hold
                server_files_->start(ServerFileSync::Clock::now());
            }
        }
        if (server_files_ && !server_files_->finished()) {
            server_files_->update(ServerFileSync::Clock::now());
            if (server_files_->finished()) finish_server_files();
        }
        while (state_ != ConnectionState::Disconnected) { // as the world's: nothing is handled after a failure
            auto p = zone_session_ ? zone_session_->receive() : std::nullopt;
            if (!p) break;
            const core::profile::Zone timed(core::profile::connected() ? packet_mark(p->opcode) : nullptr);
            if (!options_.hooks || options_.hooks->packet(plugin::Stream::Zone, plugin::Direction::In, *p) == plugin::Flow::Continue)
                handle_zone(*p);
            // What the HUD shows may have changed (core/ui_revision.h): the areas this packet's handler changes, for
            // the packets a fight brings many times a second, checked against each handler; any other, every area.
            // OP_Animation sets the spawn's action alone; OP_MobHealth another's hit points; OP_HPUpdate the player's
            // or another's; OP_ManaUpdate and OP_EnduranceUpdate the player's points; OP_Emote, OP_SimpleMessage,
            // OP_FormattedMessage and OP_ChannelMessage a chat line, which bumps the chat itself (enqueue_chat; the
            // formatted message's faction tip and duel decline bump every area: context_tip, duel_decline_message);
            // OP_Damage between two others the victim's flinch and the line (report_successful_hit). The movement
            // updates, OP_WearChange and OP_SpawnAppearance bump by the spawn they are about, in their handlers.
            using core::ui_revision::Source;
            switch (from_wire(p->opcode)) {
            case Op::ClientUpdate:
            case Op::NPCMoveUpdate:
            case Op::WearChange:
            case Op::SpawnAppearance: break; // (by the spawn it is about: handle_zone, handle_combat)
            case Op::Animation: core::ui_revision::bump(Source::Animation); break;
            case Op::MobHealth: core::ui_revision::bump(Source::SpawnHp); break;
            case Op::HPUpdate:
                core::ui_revision::bump(Source::Vitals);
                core::ui_revision::bump(Source::SpawnHp);
                break;
            case Op::ManaUpdate:
            case Op::EnduranceUpdate: core::ui_revision::bump(Source::Vitals); break;
            case Op::Emote:
            case Op::SimpleMessage:
            case Op::FormattedMessage:
            case Op::ChannelMessage: break;
            case Op::Damage:
                if (auto d = decode_combat_damage(*p); d && d->target != world_.player_id && d->source != world_.player_id) {
                    core::ui_revision::bump(Source::Animation);
                    break;
                }
                core::ui_revision::bump_game();
                note_catch_all(p->opcode);
                break;
            default:
                core::ui_revision::bump_game();
                note_catch_all(p->opcode);
                break;
            }
        }
        update_spline_actors();
        expire_resync();
        // CTaskWnd::OnProcessFrame: the task compass mark looked for again once marked (0x76ff70).
        if (task_compass_dirty_ && in_zone_before_exit()) update_task_compass();
        if (zone_session_ && zone_exit_ != ZoneExit::None && zone_session_->state() != SessionState::Disconnected &&
            Clock::now() >= zone_exit_deadline_) {
            if (zone_exit_ == ZoneExit::CampLogout) {
                // The zone kept the link 3 s after OP_Logout: DoMainLoop's exit (exit reason 0x1e6) records the
                // position, saves (SavePCForce(0): OP_SaveOnZoneReq), sends OP_DeleteSpawn and waits again.
                // Neither goes out when the link is down (the connection's status +0x8c, 0x542380) or while the
                // respawn window is up (PlayerZoneClient RespawnTimer).
                if (!respawn_) {
                    send_zone(encode_save_on_zone(save_request(0)));
                    send_zone(encode_delete_own_spawn(world_.player_id));
                }
                zone_exit_ = ZoneExit::CampDeleteSpawn;
                zone_exit_deadline_ = Clock::now() + kZoneDropWait;
            } else {
                log::info("the zone did not drop the link; closing it");
                if (zone_exit_ == ZoneExit::CampDeleteSpawn) {
                    zone_session_->set_no_hold(true);
                    send_zone(AppPacket(kOpLogoutPlayer));
                    if (zone_session_) zone_session_->update();
                }
                if (zone_session_) {
                    zone_session_->disconnect();
                    zone_session_.reset();
                    leave_zone_dropped();
                }
            }
        }
        // A zone resume (CR3) keeps the session that ended while it resumes, and starts on OP_OutOfSession or a closed
        // socket; never without an offer (a stock EQEmu server sends none).
        if (zone_session_ && zone_session_->state() == SessionState::Disconnected && !resume_takes_session_end()) {
            std::string why = zone_session_->error();
            const bool peer_disconnected = zone_session_->peer_disconnected();
            zone_session_.reset();
            if (state_ == ConnectionState::Camping && camp_disconnect_expected_ && camp_token_ != 0 &&
                peer_disconnected && !pstatus_.dead && (pstatus_.stand_state == kStandSitting || mount_id()) &&
                zone_exit_ == ZoneExit::None) {
                // A server may complete an explicitly accepted camp before our ordinary 30-second Logout.
                // No deadline or packet is advanced: only this actual disconnect takes the camp's normal route.
                zone_exit_ = ZoneExit::CampLogout;
            }
            if (zone_exit_ != ZoneExit::None) {
                leave_zone_dropped();
            } else if (state_ != ConnectionState::Zoning && state_ != ConnectionState::Disconnected) {
                zone_link_death(why);
            }
        }
    }
    resume_tick();     // the zone resume (CR3): silence, the attempts and their answers
    resync_ask_tick(); // the client-asked resync (CR5): a frame that stalled, a window back from minimized

    // Drain the zone first so a living spawn already on the link can complete the respawn.
    if (respawn_spawn_deadline_ms_ && in_zone_before_exit() && respawn_now_ms() >= *respawn_spawn_deadline_ms_) {
        fail("Timed out waiting for your character to respawn. Please log in again.");
        return;
    }
    session_control_tick();
    rewards_.update(reward_now_ms());
    update_evolving_transfer();
    update_achievements();
    camp_tick();
    auto_target_tick(); // before attack_hold_tick: a new target ends the attack hold with auto attack still on
    attack_hold_tick();
    apply_poison_tick();
    guild_invite_tick();
    fellowship_invite_tick();
    guild_bank_tick();
    update_shroud_bank();
    real_estate_tick();
    adventure_frame();
    gameplay_offer_tick();
    if (alarm_due_ms_ && now_ms() >= alarm_due_ms_) {
        alarm_due_ms_ = 0;
        ui_message("Your alarm has gone off."); // this client's line (the original's is not decoded)
    }
    path_tick();
    save_tick();
    // A zone resume's gap holds the camp's logout until it ends (client-resume.md 12).
    if (state_ == ConnectionState::Camping && camp_started_ != Clock::time_point{} && !zone_change_pending_ &&
        !resume_.resuming() &&
        (Clock::now() - camp_started_ >= std::chrono::seconds(30) ||
         (fast_camp_ && !camp_client_fast_camp_blocked_ && !client_fast_camp_blocked()))) {
        // DoPassageOfTime ("I have completed camping"): OP_Logout, then up to 3 s for the zone to drop the link.
        // EQEmu's Handle_OP_Logout drops it at once (its OP_LogoutReply has no RoF2 opcode and is not sent).
        // fast_camp: at the first update after OP_Camp (not the original's; set_fast_camp).
        camp_started_ = {};
        // The local player is the controlled one (not riding): Send_OP_FloatListThing(1) first.
        if (world_.controlled_id == 0 || world_.controlled_id == world_.player_id) send_position_history(true);
        zone_exit_ = ZoneExit::CampLogout;
        zone_exit_deadline_ = Clock::now() + kLogoutDropWait;
        send_zone(make_empty(Op::Logout));
    }

    // A zone resume's gap holds a pending zone change's retry and its time-out (the gap would refuse the retry as a
    // player action); after_resume_gap starts its answer wait again.
    if (zone_change_pending_ && !resume_.resuming() && zone_change_retry_at_ != Clock::time_point{} &&
        Clock::now() >= zone_change_retry_at_) {
        zone_change_retry_at_ = {};
        zone_change_sent_ = Clock::now();
        log::info("zone change: the zone was not ready, asking again");
        send_zone(encode(zone_change_request_));
        hand_over(zone_session_.get()); // the server's answer waits for this one too
    }
    if (zone_change_pending_ && !resume_.resuming() && Clock::now() - zone_change_sent_ > kZoneChangeAnswerWait) {
        zone_change_pending_ = false;
        vehicle_transfer_pending_ = false;
        chat(ChatEvent::Kind::System, "The zone change request timed out.");
    }

    update_chat_server();
    if (in_zone()) {
        maintain_tracking();
        // A reopened window can ask for its list once the retired reply drains or times out.
        const bool retired_request_finished = !tracking_request_ && std::exchange(tracking_request_retired_, false);
        // CTrackingWnd::OnProcessFrame: OP_Track every 6 s with auto update on.
        auto f = game::tracking_frame(tracking_.open, static_cast<std::uint32_t>(now_ms()), tracking_.next_controls,
                                      tracking_.next_track, tracking_.auto_update);
        if (f.send_track || (retired_request_finished && tracking_.open)) send_track();
    }
    if (in_zone_before_exit()) {
        // The zone is still live during camp. Spell and window frames stop once OP_Logout goes out.
        // No movement reports while a zone change waits for its answer: the original blocks in
        // RequestZoneChangeStatusBlocking @0x52cee0 (from MoveToZone @0x541710) and its main loop does not run, so a
        // retry still finds the crossing position (send_zone_line_position) as the last report.
        if (!zone_change_pending_) send_position(false, position_);
        if (state_ == ConnectionState::InZone) update_afk();
        update_spells();
        update_npc_interactions();
        update_loot();
        update_merc();
        update_inspect();
        update_doors();
        process_cursor_queue();
    }
    if (state_ == ConnectionState::InZone) {
        update_item_job();
        update_tradeskill_batch();
        // The server extension may run the zone-in's last step again (NMS: its client check was not echoed).
        if (server_ext().retry_zone_entry(*this)) finish_zone_in();
    }
    // The rules last while the character is in the world. From the world login to the zone-in (character select
    // too) the last login's rules hold, provisional: only what has the 'login' permission runs. Disconnected,
    // nothing runs. A zone change passes through world (Zoning, then EnteringWorld after world's OP_EnterWorld):
    // the character is still in the world, so its rules stay, and the plugins and scripts running stay as they are.
    const bool reentering = state_ == ConnectionState::EnteringWorld && zone_reentry_;
    bool in_world = state_ == ConnectionState::InZone || state_ == ConnectionState::Zoning ||
                    state_ == ConnectionState::ZoneConnecting || state_ == ConnectionState::ZoneEntering ||
                    state_ == ConnectionState::Camping || reentering;
    bool logging_in = state_ == ConnectionState::WorldConnecting || state_ == ConnectionState::WorldAuth ||
                      state_ == ConnectionState::CharacterSelect ||
                      (state_ == ConnectionState::EnteringWorld && !reentering) || state_ == ConnectionState::Creating;
    if (logging_in && (!server_rules_ || !server_rules_->provisional)) {
        server_rules_ = cached_server_rules(options_.server_files_dir);
        ++server_rules_serial_;
    } else if (!in_world && !logging_in && server_rules_) {
        server_rules_.reset();
        ++server_rules_serial_;
    }
    update_command_account_status();
    update_server_management();
    // The original reapplies the new-armor filter to a member who joins or leaves the group or raid
    // (PlayerClient_ApplyNewArmorFilterGroupMember / RaidMember); a new spawn has it made in apply_spawn.
    if (new_armor_membership_changed())
        for (auto& entry : world_.spawns) refresh_new_armor_bits(entry.second);
    raise_hook_events();
    marketplace_frame(now_ms());
    check_trader_price_reply();
    // Servers that send only a success have no way to pair it with an earlier update's fades.
    if (!counter_action_.spell) faded_counter_spas_ = 0;
}

void GameConnection::refresh_new_armor_bits(game::Spawn& s) const {
    // Type (+0x125) as the spawn record set it; a spawn that died here keeps the bits it had (the death does not
    // reapply the filter) until the next membership change.
    const std::uint8_t type = s.is_corpse ? 2 : s.is_npc ? 1 : 0;
    s.appearance.new_armor_bits = game::new_armor_bits(type, s.id == world_.player_id, group_.has_member(s.name),
                                                       raid_.is_member(s.name));
}

bool GameConnection::new_armor_membership_changed() {
    bool same = new_armor_player_ == world_.player_id;
    std::size_t n = 0;
    auto visit = [&](const std::string& name) {
        if (same && (n >= new_armor_members_.size() || new_armor_members_[n] != name)) same = false;
        ++n;
    };
    for (const auto& m : group_.slots) visit(m.name);
    for (const auto& m : raid_.members) visit(m.name);
    if (same && n == new_armor_members_.size()) return false;
    new_armor_player_ = world_.player_id;
    new_armor_members_.clear();
    for (const auto& m : group_.slots) new_armor_members_.push_back(m.name);
    for (const auto& m : raid_.members) new_armor_members_.push_back(m.name);
    return true;
}

void GameConnection::send_world(const AppPacket& p) {
    invalidate_character(); // an action: what it changed at once, the TLOs' shared character no longer shows
    core::ui_revision::bump_game(); // and what the HUD shows
    if (!world_session_) return;
    if (options_.hooks && options_.hooks->has_packet_hooks(plugin::Stream::World, plugin::Direction::Out)) {
        AppPacket copy = p;
        if (options_.hooks->packet(plugin::Stream::World, plugin::Direction::Out, copy) == plugin::Flow::Drop) return;
        note_hello_caps(copy);
        if (world_session_) world_session_->send(copy);
        return;
    }
    note_hello_caps(p);
    world_session_->send(p);
}

// The caps the world login's hello asks for, as the packet leaves: a hook may have changed them (playprobe's --nocap),
// and only what was asked for can be granted (resume_granted()).
void GameConnection::note_hello_caps(const AppPacket& p) {
    if (from_wire(p.opcode) != Op::SendLoginInfo) return;
    hello_caps_ = 0;
    if (p.data.size() < kClientHelloOffset + kClientHelloSize) return;
    ByteReader r(std::span<const std::byte>(p.data).subspan(kClientHelloOffset, kClientHelloSize));
    if (const auto hello = read_client_hello(r)) hello_caps_ = hello->caps;
}

bool GameConnection::send_zone(const AppPacket& p, bool reliable, const std::function<bool()>& still_current) {
    invalidate_character(); // an action (an item move, a click-off): what it changed at once, the cache no longer shows
    // The HUD's too; the player's own position updates are movement (core/ui_revision.h).
    if (from_wire(p.opcode) == Op::ClientUpdate) {
        core::ui_revision::bump(core::ui_revision::Source::Motion);
        core::ui_revision::bump(core::ui_revision::Source::SpawnMotion);
    } else {
        core::ui_revision::bump_game();
    }
    // A zone resume's gap (CR3): movement stays local, chat and /camp wait for the new session, the rest is refused.
    if (resume_.resuming()) return resume_gap_send(p, reliable);
    if (!zone_session_ || zone_session_->state() != SessionState::Connected) return false;
    if (still_current && !still_current()) return false;
    const auto* session = zone_session_.get();
    if (options_.hooks && options_.hooks->has_packet_hooks(plugin::Stream::Zone, plugin::Direction::Out)) {
        AppPacket copy = p;
        if (options_.hooks->packet(plugin::Stream::Zone, plugin::Direction::Out, copy) == plugin::Flow::Drop) return false;
        if (zone_session_.get() != session || zone_session_->state() != SessionState::Connected) return false;
        if (still_current && !still_current()) return false;
        zone_session_->send(copy, reliable);
        return true;
    }
    zone_session_->send(p, reliable);
    return true;
}

void GameConnection::hand_over(Session* link) {
    if (link) link->send_queue_now();
}

void GameConnection::raise_hook_events() {
    plugin::Hooks* hooks = options_.hooks;
    if (!hooks) return;
    if (state_ != hook_state_) {
        ConnectionState was = std::exchange(hook_state_, state_);
        if (state_ == ConnectionState::Zoning) hooks->zone(plugin::ZonePhase::Begin);
        if (state_ == ConnectionState::InZone && (was == ConnectionState::ZoneEntering || was == ConnectionState::Zoning)) {
            hooks->zone(plugin::ZonePhase::End);
            hooks->zone(plugin::ZonePhase::Zoned);
        }
        int game_state = 0;
        switch (state_) {
        case ConnectionState::WorldConnecting:
        case ConnectionState::WorldAuth: game_state = plugin::kGameStatePreCharSelect; break;
        case ConnectionState::CharacterSelect: game_state = plugin::kGameStateCharSelect; break;
        // A zone change's pass through world stays in game, as Zoning does below; only an entry from character
        // select is character select.
        case ConnectionState::EnteringWorld:
            game_state = zone_reentry_ && hook_game_state_ == plugin::kGameStateInGame ? plugin::kGameStateInGame
                                                                                        : plugin::kGameStateCharSelect;
            break;
        case ConnectionState::Creating: game_state = plugin::kGameStateCharCreate; break;
        case ConnectionState::InZone:
        case ConnectionState::Camping: game_state = plugin::kGameStateInGame; break;
        case ConnectionState::ZoneConnecting:
        case ConnectionState::ZoneEntering:
        case ConnectionState::Zoning: game_state = hook_game_state_ == plugin::kGameStateInGame ? plugin::kGameStateInGame
                                                                                           : plugin::kGameStateLoggingIn;
            break;
        case ConnectionState::Idle:
        case ConnectionState::Disconnected: game_state = plugin::kGameStatePreCharSelect; break;
        }
        if (game_state != hook_game_state_) {
            hook_game_state_ = game_state;
            hooks->game_state(game_state);
        }
    }
    // OnAddSpawn / OnRemoveSpawn: the spawn list's changes since the last update.
    if (!hooks->has_spawn_hooks()) {
        hook_spawns_.clear();
        return;
    }
    // Unchanged (the usual frame): as many spawns as last time and every one raised still there. That costs a lookup a
    // spawn and no allocation; only a change builds the sorted list again.
    if (hook_spawns_.size() == world_.spawns.size() &&
        std::all_of(hook_spawns_.begin(), hook_spawns_.end(), [&](std::uint32_t id) { return world_.spawns.contains(id); }))
        return;
    std::vector<std::uint32_t>& now = hook_spawns_scratch_; // the last list's buffer, kept to be filled again
    now.clear();
    now.reserve(world_.spawns.size());
    for (const auto& [id, s] : world_.spawns) now.push_back(id);
    std::sort(now.begin(), now.end());
    std::vector<std::uint32_t> gone, added;
    std::set_difference(hook_spawns_.begin(), hook_spawns_.end(), now.begin(), now.end(), std::back_inserter(gone));
    std::set_difference(now.begin(), now.end(), hook_spawns_.begin(), hook_spawns_.end(), std::back_inserter(added));
    hook_spawns_.swap(now);
    for (auto id : gone) hooks->spawn(id, false);
    for (auto id : added) hooks->spawn(id, true);
}

// ---------------------------------------------------------------- world

void GameConnection::send_checksums() {
    std::mt19937 rng(std::random_device{}());
    struct File { const char* path; ChecksumKind kind; };
    for (const File& f : {File{"eqgame.exe", ChecksumKind::Exe}, File{"Resources/SkillCaps.txt", ChecksumKind::SkillCaps},
                          File{"Resources/BaseData.txt", ChecksumKind::BaseData}}) {
        auto data = game_.read(f.path);
        static const std::vector<std::byte> kEmpty;
        // A server's plugin may rewrite them on their way out (OnPacket; the NMS patch's CRC rewrite).
        send_world(encode(f.kind, make_file_checksum(data ? *data : kEmpty, static_cast<std::uint32_t>(rng()))));
    }
}

void GameConnection::request_pending_zone_assignment() {
    ZoneChange request;
    request.zone_id = pending_zone_assignment_->zone;
    request.instance_id = pending_zone_assignment_->instance;
    request.unknown068 = 0xffffffffu;
    request.unknown072 = 0xffffffffu;
    request.zone_reason = 0xffffffffu;
    send_world(encode(request));
}

void GameConnection::finish_pending_zone_assignment() {
    pending_zone_assignment_->deadline_ms = 0;
    pending_zone_assignment_->retry_ms = 0;
    admission_wait_ = {}; // give the replayed EnterWorld a fresh wait even if both replies came together
    status_ = "Entering the world";
    send_world(encode(*world_entry_request_));
}

void GameConnection::reject_zone_admission(std::string message) {
    if (state_ == ConnectionState::EnteringWorld && world_session_ && !zone_reentry_) {
        pending_zone_assignment_.reset();
        world_entry_request_.reset();
        call_off_zone();
        error_ = std::move(message);
        state_ = ConnectionState::CharacterSelect;
        return;
    }
    if (state_ == ConnectionState::ZoneEntering || state_ == ConnectionState::ZoneConnecting ||
        state_ == ConnectionState::EnteringWorld || state_ == ConnectionState::Zoning) {
        fail(std::move(message));
    }
}

void GameConnection::handle_server_hello(const AppPacket& p) {
    auto v = decode_server_hello(p);
    if (!v) {
        log::warn("world: a bad OP_HailstoneHandshake ({} bytes) ignored", p.data.size());
        return;
    }
    server_hello_ = *v;
    log::info("world: Hailstone protocol {} (accepts clients from {}), capabilities {:#x}", v->protocol,
              v->min_client_protocol, v->caps);
    // Resume is the zone's, and world tells each zone what it granted: decided again at every handshake.
    resume_granted_ = (v->caps & hello_caps_ & kCapResume) != 0;
    if (resume_granted_) log::info("world: zone resume granted (capability bit 3)");
    select_message_granted_ = (v->caps & hello_caps_ & kCapSelectMessage) != 0;
    if (select_message_granted_) log::info("world: character select messages granted (capability bit 4)");
    // The server also puts its refusal in the character list; this says why in the client's own words.
    if (v->min_client_protocol > kHailstoneProtocolVersion) {
        fail(std::format("This server needs a newer Hailstone (protocol {} or later; this build has {}). Update Hailstone "
                         "to play here.",
                         v->min_client_protocol, kHailstoneProtocolVersion));
        return;
    }
    begin_content_feed(*v);
}

// OP_HailstoneSelectMessage (net/select_message_packets.h), only with kCapSelectMessage. While an entry waits for
// world's answer: with kSelectMessageReplacesNext the OP_ZoneUnavail that follows shows this text in place of its
// generic line (and moves to character select as it always does); without the flag the message is the answer, and
// moves there itself. At character select it is shown; anywhere else it is logged and left.
void GameConnection::handle_select_message(const AppPacket& p) {
    const auto v = decode_select_message(p);
    if (!v) {
        log::warn("world: a bad OP_HailstoneSelectMessage ({} bytes) ignored", p.data.size());
        return;
    }
    log::info("world: character select message (reason {}, flags {:#x}): {}", v->reason, v->flags, v->text);
    const bool entering = state_ == ConnectionState::EnteringWorld && !zone_reentry_;
    if (entering && (v->flags & kSelectMessageReplacesNext)) {
        select_message_pending_ = select_message_text(*v);
    } else if (entering) {
        pending_zone_assignment_.reset();
        world_entry_request_.reset();
        error_ = select_message_text(*v);
        ++select_message_serial_;
        state_ = ConnectionState::CharacterSelect;
        zone_reentry_ = false;
    } else if (state_ == ConnectionState::CharacterSelect) {
        // Already back at character select (the entry ended before world's answer): shown now, and with the flag it
        // also stands in for the OP_ZoneUnavail that follows, which would otherwise put the generic line over it.
        error_ = select_message_text(*v);
        if (v->flags & kSelectMessageReplacesNext) select_message_pending_ = error_;
        ++select_message_serial_;
    }
}

bool GameConnection::handle_world_admission(const AppPacket& p) {
    switch (p.opcode) {
    case kOpCharacterStillInZone:
    case kOpWorldInvalidLogin:
        if (p.data.empty() && (state_ == ConnectionState::WorldAuth || state_ == ConnectionState::EnteringWorld ||
                               state_ == ConnectionState::Zoning)) {
            fail(p.opcode == kOpCharacterStillInZone ? "Your character is still in the world. Please try again shortly."
                                                   : "The world server rejected your login.");
        }
        return true;
    // HandleWorldMessage only sets a flag for these; DoCharacterSelection then shows the game folder's string
    // (CEverQuest.c around 20370-20420; rof2decomp notes/connection-and-network.md). The fallbacks are Hailstone's.
    case kOpEntryLevelTooHigh:
    case kOpEntryCharacterInaccessible:
        if (p.data.empty()) {
            const bool level = p.opcode == kOpEntryLevelTooHigh;
            const std::uint32_t id = level ? 5122 : 5981;
            reject_zone_admission(files_->strings.has(id) ? files_->strings.format(id, std::vector<std::string>{})
                                  : level        ? std::string("Your character's level is too high to enter the world.")
                                                 : std::string("That character is inaccessible."));
        }
        return true;
    case kOpEntryRaceUnavailable:
        if (auto remaining = decode_selected_zone_unavailable(p)) {
            if (*remaining == 0)
                reject_zone_admission(files_->strings.has(5118) ? files_->strings.format(5118, std::vector<std::string>{})
                                                         : std::string("That character's race needs an expansion."));
            else if (state_ == ConnectionState::EnteringWorld) status_ = "Waiting for the selected zone";
        }
        return true;
    case kOpPendingZoneAssignment:
        if (state_ == ConnectionState::EnteringWorld && world_entry_request_ && !pending_zone_assignment_) {
            if (auto id = decode_pending_zone_assignment(p); id && (*id & 0xffffu) != 0) {
                pending_zone_assignment_ = PendingZoneAssignment{static_cast<std::uint16_t>(*id),
                    static_cast<std::uint16_t>(*id >> 16), session_now_ms() + kPendingZoneAssignmentMs};
                status_ = "Waiting for the assigned zone";
                request_pending_zone_assignment();
            }
        }
        return true;
    case kOpPetitionQueueUpdate:
        // The staff queue is separate from character selection and player state.
        return true;
    default:
        if (state_ == ConnectionState::EnteringWorld && world_entry_request_ && pending_zone_assignment_ &&
            pending_zone_assignment_->deadline_ms != 0 && is_op(p, Op::ZoneChange)) {
            if (auto z = decode_zone_change(p); z && z->zone_id == pending_zone_assignment_->zone &&
                z->instance_id == pending_zone_assignment_->instance &&
                (z->char_name.empty() || z->char_name == world_entry_request_->name)) {
                if (z->success == -1) {
                    if (!pending_zone_assignment_->retry_ms)
                        pending_zone_assignment_->retry_ms = session_now_ms() + kZoneChangeRetryDelay.count();
                } else {
                    finish_pending_zone_assignment();
                }
            }
            return true;
        }
        return false;
    }
}

bool GameConnection::handle_zone_session_control(const AppPacket& p) {
    switch (p.opcode) {
    case kOpZonePlayerRejected:
    case kOpZoneAddPlayerRejected:
        log::warn("{}", p.opcode == kOpZonePlayerRejected ? "Zone rejected this player" : "Zone rejected adding this player");
        return true;
    case kOpZoneDisconnect:
    case kOpLogoutPlayer:
        if (!p.data.empty() || !zone_session_) return true;
        if (zone_exit_ != ZoneExit::None || in_zone()) {
            if (zone_exit_ == ZoneExit::None) zone_exit_ = ZoneExit::CampLogout;
            zone_session_.reset();
            leave_zone_dropped();
        } else if (state_ == ConnectionState::ZoneEntering) {
            fail("The zone server ended the connection during entry.");
        }
        return true;
    case kOpZoneTransfer:
        if (in_zone_before_exit() && !zone_change_pending_) {
            if (auto transfer = decode_zone_transfer(p)) {
                game::MoveToZoneCall move;
                move.zone = static_cast<std::int32_t>(transfer->zone |
                    (static_cast<std::uint32_t>(transfer->instance) << 16));
                move.x = transfer->y;
                move.y = transfer->x;
                move.z = transfer->z;
                move.heading = transfer->heading;
                move.reason = static_cast<std::int32_t>(transfer->reason);
                // An accepted move goes through World even in the same instance. The own spawn supplies the heading.
                move_to_zone(move);
            }
        }
        return true;
    case kOpAccountSessionKick:
        if (in_zone_before_exit() && !zone_change_pending_ && !account_session_kick_ && zone_session_ &&
            zone_session_->state() == SessionState::Connected &&
            (p.data.empty() || p.data.size() == kAccountSessionKickReplySize)) {
            const auto epoch = zone_session_->stats().network.epoch;
            if (epoch == 0) return true;
            account_session_kick_ = AccountSessionKick{epoch, session_now_ms() + kAccountSessionKickMs};
            Confirmation question;
            question.id = kConfirmAccountSessionKick;
            question.text = "Another login on this account has requested that you log off. Allow the other login?";
            question.timeout_ms = static_cast<int>(kAccountSessionKickMs);
            question.plain_text = true;
            ask(std::move(question));
        }
        return true;
    default:
        return false;
    }
}

void GameConnection::answer_account_session_kick(bool yes) {
    auto offer = std::exchange(account_session_kick_, std::nullopt);
    if (!offer) return;
    const auto same_session = [&] {
        return in_zone_before_exit() && !zone_change_pending_ && zone_session_ &&
               zone_session_->stats().network.epoch == offer->epoch;
    };
    send_zone(encode_account_session_kick_reply(yes && session_now_ms() < offer->deadline_ms), true, same_session);
}

void GameConnection::note_user_activity() {
    afk_keepalive_.last_input_ms = now_ms();
    last_session_input_ms_ = session_now_ms();
}

std::string_view GameConnection::admission_wait() const {
    // Only a change of step counts. Connecting, dropping the old link, file sync and a pending assignment
    // have their own timers. Choosing a character or answering an add-on prompt takes as long as the player needs.
    switch (state_) {
    case ConnectionState::WorldAuth: return "the character list";
    case ConnectionState::Creating:
        return pending_create_name_.empty() ? "the updated character list" : "character name approval";
    case ConnectionState::Zoning:
        if (world_session_ && world_login_sent_) return "the world server to resume zoning";
        break;
    case ConnectionState::EnteringWorld:
        if (!pending_zone_assignment_ || !pending_zone_assignment_->deadline_ms) return "the zone server address";
        break;
    case ConnectionState::ZoneEntering:
        if (server_files_ && !server_files_->finished()) break;
        if (!own_spawn_seen_ && !weather_seen_) return "the character and weather in the zone";
        if (!own_spawn_seen_) return "the character in the zone";
        if (!weather_seen_) return "the zone's weather";
        return "the zone to finish loading";
    default: break;
    }
    return {};
}

void GameConnection::session_control_tick() {
    update_petition_requests();
    update_soulmarks();
    const auto now = session_now_ms();
    auto wait = admission_wait();
    if (!wait.empty() && options_.waiting_for_consent && options_.waiting_for_consent()) wait = {};
    if (wait != admission_wait_) {
        admission_wait_ = wait;
        admission_deadline_ms_ = now + kAdmissionWaitMs;
    } else if (!wait.empty() && now >= admission_deadline_ms_) {
        // A late reply on this link must not be mistaken for a new attempt after a retry.
        fail(std::format("Timed out waiting for {}. Please log in again.", wait));
        return;
    }
    if (staff_zone_pending_ && now >= staff_zone_pending_->expires_ms) {
        staff_zone_pending_.reset();
        if (in_zone_before_exit() && !zone_change_pending_)
            chat(ChatEvent::Kind::System, "The staff travel request timed out.");
    }
    if (state_ == ConnectionState::EnteringWorld && world_entry_request_ && pending_zone_assignment_ &&
        pending_zone_assignment_->deadline_ms != 0) {
        if (now >= pending_zone_assignment_->deadline_ms) {
            finish_pending_zone_assignment();
        } else if (pending_zone_assignment_->retry_ms && now >= pending_zone_assignment_->retry_ms) {
            pending_zone_assignment_->retry_ms = 0;
            request_pending_zone_assignment();
        }
    }
    if (account_session_kick_ && (now >= account_session_kick_->deadline_ms || !in_zone_before_exit() || zone_change_pending_)) {
        discard_questions([](const Confirmation& c) { return c.id == kConfirmAccountSessionKick; });
        answer_account_session_kick(false);
    }
    if (!in_zone_before_exit() || zone_change_pending_) return;
    if (!last_session_input_ms_) last_session_input_ms_ = now;
    const bool idle = now - *last_session_input_ms_ > kPlayerIdleMs;
    if (idle != idle_status_sent_ && send_zone(encode_player_idle_status(idle))) idle_status_sent_ = idle;
}

void GameConnection::handle_world(const AppPacket& p) {
    if (options_.world_packet_tap) options_.world_packet_tap(p);
    if (select_message_granted_ && p.opcode == kOpHailstoneSelectMessage) {
        handle_select_message(p);
        return;
    }
    if (p.opcode == kOpHailstoneHandshake) {
        handle_server_hello(p);
        return;
    }
    // The content feed's packets, only from a world that offered it (or the live tables' reset); otherwise the opcode
    // is as unknown as before.
    if ((content_feed_ || live_tables_) && p.opcode == kOpHailstoneContent) {
        handle_content(p, ContentStream::World);
        return;
    }
    // World sends OP_HailstoneSession right after the handshake, only to a client whose hello offered kCapPolicy.
    if (server_policy_ && p.opcode == kOpHailstoneSession) {
        handle_hailstone_session(p);
        return;
    }
    if (handle_world_admission(p)) return;
    Op op = from_wire(p.opcode);
    if (handle_identity_packet(p, true)) return;
    if (handle_merc(p)) return; // HandleWorldMessage_Mercenary (net/game_connection_merc.cpp)
    switch (op) {
    case Op::SendMaxCharacters:
        if (auto limit = decode_max_characters(p)) character_limit_ = *limit;
        break;
    case Op::ExpansionInfo:
        // The account's expansions (0xde09d4): the character creation's combinations need them.
        if (auto e = decode_expansion_info(p)) world_expansions_ = *e;
        break;
    case Op::RandomNameGenerator:
        // Handle_OP_RandomNameGenerator @0x64ae20: the name for the creation window's name box.
        if (auto r = decode_random_name(p)) random_name_ = r->name;
        break;
    case Op::LogServer:
        // WorldAuthenticationHandler::OnRoutePacket: the rule set dword at +4 goes to 0xdcee70 (and 0xddfd2c), the
        // byte at +8 to 0xdcee74. Its readers: con levels, AllowedToAttack, casting, HitBySpell, resists, steal, bind
        // wound, invites, the death coin rule and the PvP windows.
        // worldshortname (+0x24) goes to __ServerName (0xe15e10, 0x562f69): the chat log's and mail's server name.
        if (auto l = decode_log_server(p)) {
            pvp_rules_ = l->pvp;
            spell_scribe_allowed_ = l->spell_scribe;
            server_short_name_ = l->world_short_name;
            log::info("world: PvP rule set {}", pvp_rules_);
        }
        break;
    case Op::SendCharInfo: {
        auto list = decode_character_select(p);
        if (!list) { fail("could not read the character list"); return; }
        characters_ = std::move(*list);
        characters_serial_ = core::next_process_serial();
        bool first = state_ == ConnectionState::WorldAuth;
        call_off_zone();
        state_ = ConnectionState::CharacterSelect;
        zone_reentry_ = false;
        status_.clear();
        if (first) {
            send_checksums(); // Handle_OP_SendCharInfo
            // DoCharacterSelection @0x53ab59, once the character select screen is up. EQEmu's world eats it.
            send_world(make_empty(Op::WorldClientReady));
            send_world(make_empty(Op::CharacterCreateRequest));
        }
        pending_create_.reset();
        break;
    }
    case Op::CharacterCreateRequest:
        create_data_ = decode_char_create_data(p);
        break;
    case Op::SendMembership:
        // FreeToPlayClient::Instance() (GameFeatureRestrictions_ReadEntry); the original then refreshes the character
        // list's membership marks, the creation buttons and the augment slots.
        if (auto m = decode_membership(p)) {
            log::info("world: membership level {}", m->level);
            membership_ = std::move(*m);
        }
        break;
    case Op::SendMembershipDetails:
        if (auto d = decode_membership_details(p)) membership_details_ = std::move(*d);
        break;
    case Op::ApproveName: {
        auto ok = decode_approve_name_reply(p);
        if (state_ != ConnectionState::Creating || !pending_create_) break;
        if (ok && *ok == 1 && !pending_create_name_.empty()) {
            send_world(encode(*pending_create_));
            pending_create_name_.clear(); // a second ApproveName now means creation failed
        } else {
            pending_create_.reset();
            error_ = "The server refused that name or character.";
            // Handle_OP_ApproveName @0x64d070: its refusal as an OK dialog (45 s): 2 1591, 3 5502, 4 6862, 5 6863,
            // -1 1576 (not valid), anything else 1581 (rejected).
            if (ok) {
                std::int32_t r = static_cast<std::int8_t>(*ok);
                std::uint32_t id = r == 2 ? 1591 : r == 3 ? 5502 : r == 4 ? 6862 : r == 5 ? 6863 : r == -1 ? 1576 : 1581;
                Confirmation c;
                c.id = kConfirmNameResult;
                c.text = files_->strings.format(id, std::vector<std::string>{});
                c.timeout_ms = 45000;
                c.ok_only = true;
                ask(std::move(c));
            }
            state_ = ConnectionState::CharacterSelect;
            zone_reentry_ = false;
        }
        break;
    }
    case Op::EnterWorld:
        // While zoning, world names the character to re-enter with.
        if (state_ == ConnectionState::Zoning) {
            auto name = decode_enter_world_name(p);
            EnterWorld e;
            e.name = name && !name->empty() ? *name : character_;
            world_entry_request_ = e;
            send_world(encode(e));
            // World answers with the zone's address only once it has this.
            hand_over(world_session_.get());
            state_ = ConnectionState::EnteringWorld;
            zone_reentry_ = true;
            status_ = "Entering the world";
        }
        break;
    case Op::ZoneServerInfo: {
        // The original reads the address only while it waits for it after OP_EnterWorld (StartNetworkGame, GameState
        // 3), from the character select or after world's OP_EnterWorld while zoning; stock EQEmu sends it only in
        // answer to the client's OP_EnterWorld (world Client::EnterWorld → Clearance). Anywhere else it would end the
        // world and zone state and connect a zone with no character, so it is dropped.
        if (state_ != ConnectionState::EnteringWorld && state_ != ConnectionState::Zoning) {
            log::warn("world: OP_ZoneServerInfo while {}, ignored", to_string(state_));
            break;
        }
        auto info = decode_zone_server_info(p);
        if (!info) { fail("could not read the zone server address"); return; }
        // A login: the character's zone from the list. Return Home goes to another one, which nothing names yet.
        const bool login = state_ == ConnectionState::EnteringWorld && !zone_reentry_;
        if (login && world_entry_request_ && world_entry_request_->return_home == 0) {
            const auto entry = std::ranges::find(characters_, world_entry_request_->name, &CharacterSelectEntry::name);
            if (entry != characters_.end()) announce_zone(entry->zone);
        }
        pending_zone_assignment_.reset();
        world_entry_request_.reset();
        if (state_ == ConnectionState::Zoning) zone_reentry_ = true;
        zone_host_ = info->host.empty() ? ticket_.world_host : info->host;
        zone_port_ = info->port;
        log::info("zone server {}:{}", zone_host_, zone_port_);
        // OP_WorldComplete, then the zone is connected once world has dropped the link (case @0x4cac19; EQEmu
        // closes it on OP_WorldComplete). The fresh zone connection replaces any old one.
        zone_session_.reset();
        leave_resume_zone_in();
        reset_for_zone_change(true);
        state_ = ConnectionState::ZoneConnecting;
        status_ = "Connecting to the zone server";
        break;
    }
    case Op::ZoneUnavail: {
        auto zone = decode_zone_unavail(p);
        // A select message that asked to stand in for this one's line (handle_select_message), for this entry only.
        // At character select it is a message that came after the entry had already ended (handle_select_message).
        auto message = std::exchange(select_message_pending_, std::nullopt);
        if (!((state_ == ConnectionState::EnteringWorld && !zone_reentry_) || state_ == ConnectionState::CharacterSelect))
            message.reset();
        if (message) ++select_message_serial_;
        auto line = message ? std::move(*message)
                            : "That zone is not available" + (zone ? " (" + *zone + ")" : std::string()) + ".";
        if (state_ == ConnectionState::CharacterSelect) error_ = std::move(line);
        else reject_zone_admission(std::move(line));
        break;
    }
    case Op::MOTD:
        if (auto m = decode_motd(p); m && !m->empty()) chat(ChatEvent::Kind::System, *m);
        break;
    case Op::GuildsList:
    case Op::SetChatServer2:
        handle_world_social(op, p);
        break;
    default:
        log::debug("world: {} ({} bytes)", op_name(op), p.data.size());
        break;
    }
}

void GameConnection::reset_for_zone_change(bool hand_off) {
    reset_staff_tools();
    reset_item_transactions();
    reset_inventory_reconcile();
    idle_status_sent_ = false;
    invalidate_interaction_context();
    server_management_offered_ = false;
    // OP_HailstoneSession's status holds for the session (the zone sends it again at the zone-in); the settings
    // reply's is the zone's and is asked for again.
    if (!server_policy_) command_account_status_.reset();
    settings_requested_at_ = {};
    command_account_status_received_at_ = {};
    if (!server_management_waiting_for_zone_) close_server_management();
    if (hand_off) {
        // Hailstone's: the world link's last packet goes at its next service pass, not after the multi-buffer's 150 ms
        // hold, which every zone change waited out.
        if (world_session_) world_session_->set_no_hold(true);
        send_world(make_empty(Op::WorldComplete));
        world_drop_pending_ = true;
        world_drop_deadline_ = Clock::now() + kWorldDropWait;
    }
    world_.spawns.clear();
    ++world_.spawn_set_serial;
    debug_model_saved_.clear(); // /debug_model ends with the zone: the next spawns are the server's
    findable_npcs_.clear(); // the old zone's ids
    reset_find_locations();
    ++findable_npcs_revision_;
    quest_npcs_.clear();    // and quest NPCs: the next zone's are asked for when wanted
    quest_npcs_asked_ = false;
    world_.player_id = 0;
    world_.controlled_id = 0;
    if (world_.eye_id) speed_run_ = 0.0f;
    world_.eye_id = world_.view_id = 0;
    eye_motion_dirty_ = false;
    last_eye_position_send_ = {};
    // No target into the new zone: its spawn ids are the new zone's, so the old one would name another NPC.
    world_.target_id = 0;
    target_of_target_ = target_of_target_for_ = 0;
    clear_zone_environment();
    own_spawn_seen_ = weather_seen_ = client_spawn_requested_ = zone_ready_ = false;
    reset_server_movement();
    instrument_published_ = false;
    // The new local EQPlayer (its constructor @0x596ac0): Send_OP_FloatListThing(1) for it, then the samples
    // are forgotten. MoveToZone sent the last zone's already; here they are only forgotten.
    position_tracker_.flush();
    save_ticks_ = save_tick_ms_ = 0; // SavePCForce on the way out (MoveToZone)
    motion_known_ = false;
    new_zone_.reset();
    spells_.zone_suspends_buffs = false;
    profile_.reset();
    pending_armor_dye_.reset();
    drunkenness_ = 0;
    invis_state_ = 0;
    zone_points_.clear();
    zone_change_pending_ = false;
    auto_attack_ = sent_auto_attack_ = false;
    auto_fire_ = sent_auto_fire_ = false;
    clear_bard_twist(); // the new zone's PlayerClient
    attack_locked_ = false; // CEverQuest_ResetClientStateForZone
    safelock_.clear();      // CDisplay::StartWorldDisplay: each zone-in unlocks the interface (/safelock)
    // The last zone's auras, aggro meter and stun: the new zone's server sends its own (EQEmu keeps none of them
    // across a zone; a stun is a timer on the old zone's Client). The meter window keeps its shown state.
    auras_.clear();
    aggro_.lock_id = aggro_.target_id = aggro_.secondary_id = 0;
    aggro_.pct = {};
    aggro_.received = {};
    stun_timer_ms_ = 0;
    stun_state_ = false;
    // The helm goes with the zone: the new zone may reuse the boat's id for another vehicle, which must smooth.
    controlled_boat_ = standing_on_ = world_.driven_id = 0;
    reset_vehicle_session();
    cancel_local_fling();
    spell_book_open_ = false; // MoveToZone closes the book
    book_request_.reset();    // the old zone's answer will not come
    respawn_.reset();
    clear_hover_rez();
    respawn_spawn_deadline_ms_.reset();
    respawn_placement_.reset();
    pstatus_.dead = false;
    pstatus_.max_mana = 0;
    reported_max_mana_.reset();
    invalidate_interaction_context();
    pstatus_.owner_status = 0;
    pstatus_.stand_state = 100;
    spells_.casting = {};
    spells_.pending = 0;
    cast_reply_.reset();
    late_cast_reply_.reset();
    item_verifications_.clear();
    item_preview_ = {}; // CObjectPreviewWnd::OnPreZone: hidden, its preview actor gone
    poison_started_ms_ = 0; // CEverQuest_ResetClientStateForZone
    poison_slot_ = 0;
    poison_interacting_ = false;
    spells_.memorizing.reset();
    spells_.others.clear();
    cast_stage_shown_.clear();
    presentation_.effect_packets.clear();
    // Cues not yet taken name the old zone's spawn ids, which the new zone reuses for others.
    presentation_.effect_cues.clear();
    presentation_.local_animation_offers.clear();
    presentation_.level_effect_cues.clear();
    // The same for the sound cues tied to a spawn or a place in the old zone (a hit, a cast, a door). A 2D
    // wave, the level-up sound and the new-mail sound name neither and would have played already in the
    // original, which plays a sound as its packet arrives: they stay.
    std::erase_if(presentation_.sound_cues, [](const SoundCue& c) {
        return c.kind != SoundCue::Kind::Wave && c.kind != SoundCue::Kind::LevelUp &&
               c.kind != SoundCue::Kind::NewMail;
    });
    presentation_.blood_spurts.clear();
    spells_.target_buffs.clear();
    spells_.target_buffs_entity = 0;
    loot_.reset();
    loot_popup_pending_ = false; // the corpse's question goes with reset_player_for_zone below
    doors_.clear();
    door_target_.reset();
    ground_objects_.clear();
    item_target_.reset();
    loose_coins_.clear();
    named_scene_objects_.clear();
    replace_spline_paths({});
    world_container_.reset();
    world_container_requested_.reset();
    close_tradeskill();
    switch_clock_ = {};
    reset_group_for_zone();
    reset_social_for_zone();
    reset_fellowship(true);
    reset_guild_banner();
    reset_commerce_for_zone();
    reset_tribute_donations();
    reset_tribute_bonuses();
    // The guild's confirmed rank permissions and names stay: the membership has not changed, and EQEmu's
    // zone-in sends every rank's permissions and the names again (SendGuildRanks / SendGuildRankNames). A
    // staged table for a guild the GuildID appearance never confirmed is dropped; the next zone resends it.
    pending_guild_permissions_.reset();
    reset_progress_for_zone();
    reset_achievements();
    reset_rewards();
    reset_player_for_zone();
    reset_market_for_zone();
    path_.stop();
    // Finds asked in the old zone and never answered there: the new zone's first /find reply is not theirs.
    find_requests_.clear();
    npc_find_identity_.reset();
    expedition_find_identity_.reset();
    quiet_path_.reset();
    shown_find_lease_ = {};
    shown_find_silent_ = false;
    ++shown_find_generation_;
    retire_tracking();
    tracking_request_.reset(); tracking_data_.reset(); tracking_actors_.clear();
    tracking_request_retired_ = false;
    expedition_.compass.clear();
    ++expedition_assignment_revision_;
    // NPC windows close with the zone (a guild bank deposit outside the guild hall would lose the item).
    reset_real_estate_for_zone();
    guild_bank_.banker = 0;
    guild_bank_.pending = 0;
    guild_bank_.selected = -1;
    reset_adventure_for_zone();
    guild_tribute_.master_id = 0;
}

void GameConnection::start_observe(std::unique_ptr<Session> world, std::unique_ptr<Session> zone,
                                   std::string character) {
    observing_ = true;
    recent_teammates_.load({});
    character_ = std::move(character);
    world_session_ = std::move(world);
    zone_session_ = std::move(zone);
    world_login_sent_ = true; // (the box logged in)
    // As after OP_ZoneEntry: the catch-up's zone-in burst (OP_NewZone ... OP_WorldObjectsSent) completes the zone-in
    // through the same handlers as with a server.
    select_zone_spell_limit();
    state_ = ConnectionState::ZoneEntering;
    status_ = "Entering the zone";
}

void GameConnection::observe_zone_change() {
    if (!observing_) return;
    reset_for_zone_change(false);
    select_zone_spell_limit();
    state_ = ConnectionState::ZoneEntering;
    status_ = "Entering the zone";
}

void GameConnection::observe_show() {
    if (!observing_ || state_ != ConnectionState::InZone || world_.zone_short_name.empty()) return;
    zone_to_load_ = world_.zone_short_name;
}

void GameConnection::set_display_moves(bool on) {
    const bool was = display_moves_;
    display_moves_ = observing_ && on;
    if (!was || display_moves_ || pstatus_.dead) return;
    position_ = {last_own_.x, last_own_.y, last_own_.z};
    heading_ = last_own_.heading;
    velocity_ = {last_own_.velocity_x, last_own_.velocity_y, last_own_.velocity_z};
    moving_ = last_own_.moving;
    if (auto it = world_.spawns.find(world_.player_id); it != world_.spawns.end()) {
        it->second.position = position_;
        it->second.heading = heading_;
    }
}

void GameConnection::apply_own_state(const box::OwnState& own) {
    if (!observing_) return;
    invalidate_character(); // (the MQ TLOs' cached character reads what changes here)
    if (!own.character.empty()) character_ = own.character;
    // Recorded, not acted on: the box made the target's requests (set_target's OP_TargetMouse and the buff
    // window's), and their answers come in its stream.
    world_.target_id = own.target;
    pstatus_.dead = own.dead;
    pstatus_.owner_status = own.owner_status;
    pstatus_.stand_state = own.stand_state;
    pstatus_.hp = own.hp;
    pstatus_.max_hp = own.max_hp;
    pstatus_.mana = own.mana;
    pstatus_.max_mana = own.max_mana;
    pstatus_.endurance = own.endurance;
    pstatus_.max_endurance = own.max_endurance;
    // (sent_* too: the copy has nothing to tell the server)
    auto_attack_ = sent_auto_attack_ = own.auto_attack;
    auto_fire_ = sent_auto_fire_ = own.auto_fire;
    running_ = own.running;
    auto it = world_.spawns.find(world_.player_id);
    if (it != world_.spawns.end()) it->second.stand_state = own.stand_state;
    // The player's spawn's HP percent is left to what sets it in the box too: the server's HP packets (forwarded) and a
    // change in the worn items' HP (the box's character sheet's; a copy has none). The 1 s and 6 s ticks change the
    // HP without it, so a percent worked out here from the own state's HP would differ from the box's.
    set_own_hp_items(own.hp_items, own.max_hp_items);
    // The box's cast and spell timers (its CastSpell's, which no packet carries): the cast bar and the gems. The gems'
    // spells are the stream's (OP_MemorizeSpell and the profile).
    static_assert(box::kOwnGems == game::kSpellGems);
    // (Sent as time left, a time comes back a millisecond or two off: only a real change redraws.)
    const auto moved = [](std::int64_t a, std::int64_t b) { return a > b + 5 || b > a + 5; };
    bool spells_changed = moved(own.recovery_ready, spells_.recovery_ready);
    for (std::size_t g = 0; g < own.gem_ready.size(); ++g) spells_changed |= moved(own.gem_ready[g], spells_.gems[g].ready);
    if (own.cast_spell != spells_.casting.spell || moved(own.cast_eta_ms, spells_.casting.eta_ms)) {
        spells_changed = true;
        if (own.cast_spell == game::kNoSpell) {
            spells_.casting = {};
        } else {
            spells_.casting.spell = own.cast_spell;
            spells_.casting.slot = own.cast_slot;
            spells_.casting.target = own.cast_target;
            spells_.casting.cast_time = own.cast_time;
            spells_.casting.eta_ms = own.cast_eta_ms;
        }
    }
    for (std::size_t g = 0; g < own.gem_ready.size(); ++g) spells_.gems[g].ready = own.gem_ready[g];
    spells_.recovery_ready = own.recovery_ready;
    if (spells_changed) core::ui_revision::bump(core::ui_revision::Source::Game); // (the cast bar and gems redraw)
    box_moves_ = own.box_moves;
    box_body_resets_ = own.body_resets;
    last_own_ = own;
    // As set_player_motion: a dead player's spawn is its corpse, which the server places. While the display moves
    // the body its steps place it (set_display_moves).
    if (pstatus_.dead || display_moves_) return;
    position_ = {own.x, own.y, own.z};
    heading_ = own.heading;
    velocity_ = {own.velocity_x, own.velocity_y, own.velocity_z};
    moving_ = own.moving;
    if (it != world_.spawns.end()) {
        it->second.position = position_;
        it->second.heading = heading_;
    }
}

void GameConnection::apply_own_possessions(const box::Possessions& possessions) {
    if (!observing_) return;
    invalidate_character();
    handle_zone(AppPacket(to_wire(Op::CharInventory), possessions.inventory));
    // The model shows what the box wears now: a server tells no client of its own gear (OP_WearChange goes to the
    // others), and the box changes its model's look itself after each move (refresh_worn_slot, do_item_slot), so the
    // copy does the same from the possessions. What it would send goes nowhere (an observer's).
    for (int slot = 0; slot < kEquipmentSlots; ++slot) refresh_worn_slot(slot);
    // A worn slot's dye is the slot's, not the item's: EQEmu's Client::GetEquipmentColor gives the profile's tint to
    // whatever is worn there, and no colour to a bare slot.
    if (profile_) {
        if (auto it = world_.spawns.find(world_.player_id); it != world_.spawns.end()) {
            const std::size_t n = std::min(profile_->equipment_tint.size(), it->second.appearance.tint.size());
            for (int slot = 0; slot < kEquipmentSlots; ++slot) {
                const int ms = game::material_slot(slot);
                if (ms < 0 || static_cast<std::size_t>(ms) >= n) continue;
                if (!inventory_.at(ItemSlot::possessions(static_cast<std::int16_t>(slot)))) continue;
                const std::uint32_t tint = profile_->equipment_tint[static_cast<std::size_t>(ms)];
                if ((tint & 0xffffffu) != 0) it->second.appearance.tint[static_cast<std::size_t>(ms)] = tint;
            }
        }
    }
    do_item_slot(kSlotPrimary);
    coins_ = {possessions.carried[0], possessions.carried[1], possessions.carried[2], possessions.carried[3]};
    // cursor_coins_ is by wire coin type, 0 copper .. 3 platinum.
    for (std::size_t type = 0; type < cursor_coins_.size(); ++type) cursor_coins_[type] = possessions.cursor[3 - type];
    bank_coins_ = {possessions.bank[0], possessions.bank[1], possessions.bank[2], possessions.bank[3],
                   possessions.shared_platinum};
    invalidate_character();
}

std::uint32_t GameConnection::classes_mask(const std::string& name) const {
    auto it = character_classes_.find(name);
    return it == character_classes_.end() ? 0 : it->second;
}

void GameConnection::set_character_classes(const std::string& name, std::uint32_t mask) {
    if (classes_mask(name) == mask) return;
    if (mask) character_classes_[name] = mask;
    else character_classes_.erase(name);
    characters_serial_ = core::next_process_serial();
}

std::string GameConnection::guild_member_class(std::uint32_t class_value) const {
    if (std::uint32_t mask = server_ext().guild_member_classes(*this, class_value)) return game::class_mask_name(mask);
    return class_value ? game::class_short_name(class_value) : std::string();
}


void GameConnection::create_character(const std::string& name, const CharCreate& request) {
    if (state_ != ConnectionState::CharacterSelect) return;
    if (!has_character_slot()) {
        error_ = "This account has reached its character limit.";
        return;
    }
    NameApproval a;
    a.name = name;
    a.race = request.race;
    a.class_ = request.class_;
    a.deity = request.deity;
    send_world(encode(a));
    log::debug("character creation: {} race {} class {} gender {}, face {} hair {} / {} beard {} / {} eyes {} / {} "
               "heritage {} tattoo {} details {}", name, request.race, request.class_, request.gender, request.face,
               request.hair_style, request.hair_color, request.beard, request.beard_color, request.eye_color1,
               request.eye_color2, request.drakkin_heritage, request.drakkin_tattoo, request.drakkin_details);
    pending_create_ = request;
    pending_create_name_ = name;
    error_.clear();
    state_ = ConnectionState::Creating;
}

void GameConnection::request_random_name(std::uint32_t race, std::uint32_t gender) {
    // CCharacterCreation::WndNotification's CC_Get_Name_Button: {race, gender, "Bob"} (72 bytes).
    if (state_ != ConnectionState::CharacterSelect) return;
    RandomName r;
    r.race = race;
    r.gender = gender;
    r.name = "Bob";
    send_world(encode(r));
}

void GameConnection::delete_character(const std::string& name) {
    if (state_ != ConnectionState::CharacterSelect) return;
    DeleteCharacter d;
    d.name = name;
    send_world(encode(d));
}

CharacterFiles GameConnection::own_files() const {
    // The display's copy of a headless box: the box keeps the character's files; a copy writes none of them twice.
    if (observing_) return {};
    std::string profile = options_.profile_id.empty() ? profile_id_for_world(ticket_.server_name) : options_.profile_id;
    return options_.servers_dir.empty() ? character_files(profile, ticket_.server_name, character_)
                                        : character_files(profile, ticket_.server_name, character_, options_.servers_dir);
}

std::optional<ServerProfile> GameConnection::saved_server() const {
    std::string profile = options_.profile_id.empty() ? profile_id_for_world(ticket_.server_name) : options_.profile_id;
    if (!saved_server_ || saved_server_->first != profile) {
        auto loaded = options_.servers_dir.empty() ? load_profile(profile) : load_profile(profile, options_.servers_dir);
        saved_server_.emplace(profile, std::move(loaded));
    }
    return saved_server_->second;
}

void GameConnection::enter_world(const std::string& name, bool return_home) {
    if (state_ != ConnectionState::CharacterSelect) return;
    reset_identity_for_character();
    tasks_.point_changes.reset();
    adventure_ = {};
    ++adventure_assignment_revision_;
    adventure_requested_recruiter_ = 0;
    adventure_offer_until_ms_ = adventure_accept_until_ms_ = adventure_leave_until_ms_ = 0;
    reset_shroud_selection();
    monster_mission_catalog_.reset();
    shroud_mode_ = ShroudMode::Normal;
    typed_shroud_mode_ = false;
    shroud_restoring_ = false;
    shroud_progress_available_ = false;
    shroud_progress_.clear();
    shroud_bank_available_ = false;
    close_shroud_bank();
    recruiter_state_ = 0;
    item_recast_timers_.fill({});
    character_ = name;
    {
        // The files an earlier build kept in characters/<name>/ of the profile, copied once to the world's folder.
        std::string profile = options_.profile_id.empty() ? profile_id_for_world(ticket_.server_name) : options_.profile_id;
        if (options_.servers_dir.empty()) adopt_unsorted_character_files(profile, ticket_.server_name, character_);
        else adopt_unsorted_character_files(profile, ticket_.server_name, character_, options_.servers_dir);
    }
    load_chat_filters(); // the character's chat.ini over the shared defaults
    load_client_options(); // and options.ini
    load_race_change_reminder();
    load_kept_items();     // Hailstone: the Keep marks (kept_items.txt)
    load_sell_items();     // and the Sell marks (sell_items.txt)
    recent_teammates_.load(own_files().recent_teammates());
    blocked_buffs_ = {};   // the character's own come from its ini at the zone-in (restore_blocked_buffs)
    load_bank_snapshot();  // Hailstone: the bank as last seen (bank.dat)
    EnterWorld e;
    e.name = name;
    // DoCharacterSelection @0x53aac0: byte 0x44 is the Return Home flag and byte 0x45 is set with it (or with the
    // tutorial's), so the u32 EQEmu reads as return_home is 0x101.
    if (return_home) e.return_home = 0x101;
    world_entry_request_ = e;
    // A login's content transfer (the content feed) ends before the world is entered: the request waits for it
    // (finish_content_sync sends it), as the zone-in waits for the server's files.
    content_entry_held_ = content_sync_.active() && content_stream_ == ContentStream::World;
    if (!content_entry_held_) {
        send_world(encode(e));
        hand_over(world_session_.get()); // the world answers with the zone's address only once it has this
    }
    error_.clear();
    select_message_pending_.reset();
    state_ = ConnectionState::EnteringWorld;
    zone_reentry_ = false;
    status_ = content_entry_held_ ? std::string("Updating game data")
                                  : (return_home ? "Returning home as " : "Entering the world as ") + name;
}

void GameConnection::quit_character_select() {
    if ((state_ != ConnectionState::CharacterSelect && state_ != ConnectionState::Creating) ||
        !world_session_ || world_session_->state() != SessionState::Connected) return;
    world_session_->set_no_hold(true);
    send_world(AppPacket(kOpQuitCharacterSelect));
    if (world_session_) {
        // Give the reliable send time to leave before the login screen releases the connection.
        world_session_->disconnect();
        const auto deadline = Clock::now() + std::chrono::milliseconds(250);
        while (world_session_->state() == SessionState::Disconnecting && Clock::now() < deadline) {
            world_session_->update();
            if (world_session_->state() == SessionState::Disconnecting)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    disconnect();
}

// ---------------------------------------------------------------- zone

namespace {
double steady_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

// A spawn's position update, as the original takes it: the position and
// heading snap, the deltas become the velocity (units per 50 ms tick), the
// animation field the SpeedRun that Step pushes along the heading.
void GameConnection::set_spawn_motion(game::Spawn& s, const Motion& m) {
    // Handle_OP_ClientUpdate / unpack_physics: the update snaps the physics block
    // (game/mechanics/remote_spawns.h); WorldState::smooth() steps it.
    const glm::vec3 updated = game::server_to_world({m.x, m.y, m.z});
    s.snap_error = glm::length(glm::vec2(updated - s.position));
    if (!s.is_npc && !s.is_corpse && (s.snap_error > 0.0f || s.velocity != glm::vec3(0.0f) || s.speed_run != 0.0f)) {
        // Classify the whole correction when it starts. A repeated stopped endpoint keeps this decision.
        // A single 0.125-unit protocol increment on each axis is still position jitter.
        constexpr float kMinHorizontalCorrection = 0.18f;
        const glm::vec3 drawn_offset = updated - s.display_position;
        s.animate_position_correction = s.display_valid &&
                                        glm::length(glm::vec2(drawn_offset)) >= kMinHorizontalCorrection &&
                                        glm::length(drawn_offset) <= game::WorldState::kAnimateCorrectionReach;
    }
    // A boat keeps its drawn pose and fades the correction in (game/boats.h).
    if (game::is_vehicle_race(s.race, s.gender)) game::vehicle_note_update(s, updated, m.heading);
    s.position = updated;
    s.update_position = updated;
    s.heading = m.heading;
    s.velocity = game::server_to_world({m.delta_x, m.delta_y, m.delta_z});
    s.speed_run = m.speed_run;
    s.speed_heading = m.delta_heading;
    s.update_time = steady_seconds();
}

void GameConnection::apply_spawn_position_update(const SpawnPositionUpdate& update) {
    rider_update(update.spawn_id, update.motion);
    core::ui_revision::bump(core::ui_revision::Source::SpawnMotion);
    if (update.spawn_id != 0 && (update.spawn_id == world_.player_id || update.spawn_id == world_.target_id))
        core::ui_revision::bump(core::ui_revision::Source::Motion);
}

namespace {

bool valid_server_position(const glm::vec3& position) {
    return std::abs(position.x) <= 1.0e7f && std::abs(position.y) <= 1.0e7f && std::abs(position.z) <= 1.0e7f;
}

void snap_spawn_pose(game::Spawn& spawn, const glm::vec3& position, float heading) {
    spawn.position = spawn.display_position = position;
    spawn.heading = spawn.display_heading = heading;
    spawn.velocity = spawn.display_error = glm::vec3(0.0f);
    spawn.fling.reset();
    spawn.display_correction_velocity = glm::vec2(0.0f);
    spawn.speed_run = spawn.speed_heading = spawn.display_heading_error = 0.0f;
    spawn.animate_position_correction = false;
    spawn.display_valid = true;
    spawn.update_position = position;
    spawn.update_time = steady_seconds();
    spawn.on_vehicle = 0;
    spawn.vehicle_checked = -1.0;
}

} // namespace

void GameConnection::reset_server_movement() {
    if (server_frozen_ && pstatus_.stand_state == kStandFreeze) {
        pstatus_.stand_state = kStandStanding;
        if (auto me = world_.spawns.find(world_.player_id); me != world_.spawns.end())
            me->second.stand_state = kStandStanding;
    }
    server_frozen_ = false;
    underworld_state_ = UnderworldState::Above;
    server_motion_correction_.reset();
}

void GameConnection::apply_server_heading(float heading) {
    if (!in_zone_before_exit() || zone_change_pending_ || pstatus_.dead || !std::isfinite(heading)) return;
    auto me = world_.spawns.find(world_.player_id);
    if (me == world_.spawns.end()) return;
    heading_ = me->second.heading = me->second.display_heading = game::wrap_heading(heading);
    if (!server_motion_correction_) server_motion_correction_.emplace();
    server_motion_correction_->heading = heading_;
    motion_dirty_ = true;
    core::ui_revision::bump(core::ui_revision::Source::Motion);
}

void GameConnection::apply_server_position(const glm::vec3& position, std::optional<float> heading,
                                           bool settle_on_ground, bool report_to_zone) {
    if (!valid_server_position(position) || pstatus_.dead) return;
    auto me = world_.spawns.find(world_.player_id);
    if (me == world_.spawns.end()) return;
    cancel_local_fling();
    if (heading) heading_ = game::wrap_heading(*heading);
    snap_spawn_pose(me->second, position, heading_);
    if (const auto mount = world_.spawns.find(me->second.mount_id); mount != world_.spawns.end())
        snap_spawn_pose(mount->second, position, heading_);
    position_ = position;
    velocity_ = glm::vec3(0.0f);
    speed_run_ = 0.0f;
    moving_ = false;
    motion_known_ = motion_dirty_ = true;
    waiting_for_port_ = false;
    standing_on_ = 0;
    underworld_state_ = UnderworldState::Above;
    ++speed_stops_;
    ++turn_stops_;
    // SPA 379 supplies its own final floor and the zone needs its position now. Once the correction is
    // pending, send_position holds any further movement until the app has placed the body.
    if (report_to_zone) send_position_now();
    if (!server_motion_correction_) server_motion_correction_.emplace();
    server_motion_correction_->position = position;
    if (heading) server_motion_correction_->heading = heading_;
    server_motion_correction_->settle_on_ground = settle_on_ground;
    core::ui_revision::bump(core::ui_revision::Source::Motion);
    core::ui_revision::bump(core::ui_revision::Source::SpawnMotion);
}

void GameConnection::set_server_control_frozen(bool frozen) {
    auto me = world_.spawns.find(world_.player_id);
    if (me == world_.spawns.end() || pstatus_.dead) return;
    if (frozen && !server_frozen_) {
        cancel_local_fling();
        send_position_history(true);
        me->second.speed_run = me->second.speed_heading = 0.0f;
        me->second.velocity.x = me->second.velocity.y = 0.0f;
        velocity_.x = velocity_.y = 0.0f;
        speed_run_ = 0.0f;
        moving_ = false;
        ++speed_stops_;
        ++turn_stops_;
    }
    server_frozen_ = frozen;
    pstatus_.stand_state = me->second.stand_state = frozen ? kStandFreeze : kStandStanding;
    core::ui_revision::bump_game();
}

bool GameConnection::handle_movement_packet(const AppPacket& p) {
    if (p.opcode == kOpSpawnPositionBatch) {
        if (auto updates = decode_spawn_position_batch(p)) {
            for (const auto& update : *updates) apply_spawn_position_update(update);
        }
        return true;
    }
    const bool active = in_zone_before_exit() && !zone_change_pending_;
    switch (p.opcode) {
    case kOpSpawnPositionReset: {
        const auto reset = decode_spawn_position_reset(p);
        if (!reset || !active || reset->spawn_id == 0) return true;
        if (reset->spawn_id == world_.player_id || reset->spawn_id == mount_id()) {
            apply_server_position(reset->position, std::nullopt, false);
        } else if (auto spawn = world_.spawns.find(reset->spawn_id); spawn != world_.spawns.end()) {
            snap_spawn_pose(spawn->second, reset->position, spawn->second.heading);
            core::ui_revision::bump(core::ui_revision::Source::SpawnMotion);
            if (reset->spawn_id == world_.target_id) core::ui_revision::bump(core::ui_revision::Source::Motion);
        }
        return true;
    }
    case kOpRubberbandPlayer: {
        const auto correction = decode_rubberband_player(p);
        if (!correction || !active) return true;
        glm::vec3 position = correction->position;
        float heading = game::wrap_heading(correction->heading);
        if (correction->vehicle_id) {
            const auto vehicle = world_.spawns.find(correction->vehicle_id);
            if (vehicle == world_.spawns.end()) return true;
            const auto pose = game::drawn_pose(vehicle->second);
            game::mechanics::VehicleBody body{position.x, position.y, position.z, 0.0f, 0.0f, 0.0f, heading};
            game::mechanics::vehicle_to_world({pose.position.x, pose.position.y, pose.position.z, pose.heading, 0.0f},
                                              body);
            position = {body.x, body.y, body.z};
            heading = body.heading;
        }
        if (valid_server_position(position) && world_.player() && !pstatus_.dead) {
            apply_server_position(position, std::trunc(heading), false);
            standing_on_ = correction->vehicle_id;
        }
        return true;
    }
    case kOpRestoreLocalPosition:
        if (active && new_zone_ && !pstatus_.dead) {
            const glm::vec3 safe{new_zone_->safe_y, new_zone_->safe_x, new_zone_->safe_z};
            apply_server_position(safe, std::nullopt, true);
        }
        return true;
    case kOpFreezePlayer:
    case kOpHoldPlayerFrozen:
    case kOpUnfreezePlayer:
    case kOpUnfreezePlayerAlternate:
        if (active) {
            const auto name = decode_player_control_name(p);
            const auto* me = world_.player();
            if (name && me && *name == me->name)
                set_server_control_frozen(p.opcode == kOpFreezePlayer || p.opcode == kOpHoldPlayerFrozen);
        }
        return true;
    case kOpPlayerControlRestored:
        if (active && world_.player() && !pstatus_.dead) {
            set_server_control_frozen(false);
            if (files_->strings.has(1394)) system(1394, {}, 4);
            else chat(ChatEvent::Kind::System, "You have control of yourself again.", 0, 4);
        }
        return true;
    default:
        return false;
    }
}

void GameConnection::smooth(float dt, const game::WorldState::FloorFn& floor,
                            const game::WorldState::ActorModelFn& actor_model,
                            const game::WorldState::RegionFn& region,
                            const game::WorldState::VehicleFn& vehicle_under,
                            const game::WorldState::FloorFn& ground_floor,
                            const game::WorldState::RemoteCollisionFn& collision,
                            bool ground_floor_includes_zone) {
    mount_up(world_.make_actors(actor_model));
    world_.smooth(dt, steady_seconds(), floor, region, vehicle_under, ground_floor, collision,
                  ground_floor_includes_zone, [this](std::uint32_t id) { return physics_effect_offset(id); });
}

void GameConnection::smooth_vehicles(float dt) { world_.smooth_vehicles(dt, steady_seconds()); }

void GameConnection::apply_spawn(const Spawn& s) {
    if (world_.spawns.contains(s.spawn_id)) {
        forget_leadership_spawn(s.spawn_id);
        forget_auto_target_attacker(s.spawn_id);
    }
    group_.mana_percent.erase(s.spawn_id);
    group_.endurance_percent.erase(s.spawn_id);
    forget_group_vital(s.spawn_id);
    spells_.others.erase(s.spawn_id);
    cast_stage_shown_.erase(s.spawn_id);
    if (spells_.target_buffs_entity == s.spawn_id) {
        spells_.target_buffs_entity = 0;
        spells_.target_buffs.clear();
    }
    if (aggro_.meter_id() == s.spawn_id) aggro_.received = {};
    game::Spawn& out = world_.spawns[s.spawn_id];
    ++world_.spawn_set_serial; // a full same-id replacement also retires the previous identity
    out.id = s.spawn_id;
    out.incarnation = core::next_process_identity();
    out.name = s.name;
    out.last_name = s.last_name;
    out.title = s.title;
    out.suffix = s.suffix;
    out.race = static_cast<std::uint16_t>(s.race);
    out.class_id = s.class_;
    out.level = s.level;
    out.gender = s.gender;
    out.is_npc = s.npc == 1;
    out.is_corpse = s.npc >= 2;
    out.size = s.size;
    // A new EQPlayer: Height is the record's size, then SetHeights(0, 1.0); its actor is made later.
    out.heights = {};
    out.heights.height = s.size;
    out.actor_made = false;
    out.physics_step_ms.reset();
    out.fling.reset();
    if (out.id == world_.player_id) cancel_local_fling();
    out.physics_effects.clear();
    out.physics_effect_offset = glm::vec3(0.0f);
    for (const auto& effect : s.physics_effects) {
        out.physics_effects.push_back({effect[0], effect[1], effect[2], static_cast<std::int32_t>(effect[3])});
    }
    out.form_mount_id = 0;
    world_.set_heights(out);
    set_spawn_motion(out, s.motion);
    out.fly_mode = s.fly_mode; // UnSerializeSpawn's PlayerPhysics_SetFlyMode
    ++out.fly_mode_sets;
    out.npc_name = false;
    out.npc_combat_level_cap.reset();
    out.animation_sound_until_ms = 0;
    copy_spawn_record_state(out, s);
    note_pet_spawn(out);
    reconcile_eye_control();
}

// The spawn record's state as sent, for a full spawn (apply_spawn) and the resync's in-place update (CR2) alike: what
// the record carries besides its identity, its model's heights and its position.
void GameConnection::copy_spawn_record_state(game::Spawn& out, const Spawn& s) {
    out.melee_radius = s.melee_radius;
    out.walk_speed = s.walk_speed;
    out.run_speed = s.run_speed;
    out.hp_percent = s.hp_percent;
    out.hp_known = s.hp_percent <= 100;
    out.stand_state = s.stand_state ? s.stand_state : 100;
    out.targetable = s.targetable;
    out.cyclable = s.targetable_with_hotkey;
    out.show_name = s.show_name;
    out.click_through = (s.bitfield >> 31) != 0;
    out.removal_pending = false;
    out.suppress_fidgets = (s.bitfield & (1u << 30)) != 0;
    out.particle_radius = std::isfinite(s.emitter_scaling_radius) ? s.emitter_scaling_radius : -1.0f;
    out.weapon_animation_columns = s.weapon_animation_columns;
    out.mercenary = s.is_mercenary != 0;
    out.body_type = s.body_type;
    out.properties = s.properties;
    out.summoned = s.is_pet;
    out.temp_pet = s.temp_pet != 0;
    out.pet_owner_id = s.pet_owner_id;
    out.guild_id = s.guild_id;
    out.guild_rank = s.guild_rank;
    out.guild_show = s.guild_show != 0;
    out.anon = s.anon;
    out.afk = s.afk;
    out.lfg = s.lfg;
    out.linkdead = s.linkdead;
    out.gm = s.gm;
    out.invis_rank = s.invis;
    out.light_type = s.light;
    if (out.id == world_.player_id) invis_state_ = out.invis_rank;
    out.pvp = s.pvp;
    out.deity = s.deity;
    out.trader = s.trader;
    out.buyer = (s.other_data & 1) != 0;
    out.offline = (s.other_data & 2) != 0;
    out.player_state = s.player_state;
    game::Appearance& a = out.appearance;
    a = {};
    a.texture = s.texture_type;
    a.helm = s.head_type;
    a.face = s.face;
    a.show_helm = s.show_helm;
    a.hair_style = s.hair_style;
    a.hair_color = s.hair_color;
    a.beard = s.beard;
    a.beard_color = s.beard_color;
    a.eye_color1 = s.eye_color1;
    a.eye_color2 = s.eye_color2;
    a.drakkin_heritage = s.drakkin_heritage;
    a.drakkin_tattoo = s.drakkin_tattoo;
    a.drakkin_details = s.drakkin_details;
    a.npc_tint = s.npc_tint_id;
    a.class_id = s.class_;
    if (s.interactive) a.banner = s.interactive->banner;
    for (std::size_t i = 0; i < 9; ++i) {
        a.material[i] = s.equipment[i].material;
        a.material_variation[i] = s.equipment[i].unknown1;
        a.elite_material[i] = s.equipment[i].elite_material;
        a.hero_forge[i] = s.equipment[i].hero_forge_model;
        a.new_armor_type[i] = s.equipment[i].material2;
        a.tint[i] = s.long_equipment ? s.equipment_tint[i] : 0;
    }
    game::normalize_appearance(a, s.race);
    // EQPlayer::EQPlayer applies the new-armor filter. Every corpse (NPC 2 from EQEmu for a player's and an
    // NPC's alike; RoF2 takes any Type above 1 as a corpse) has hero's forge hidden.
    refresh_new_armor_bits(out);
}

void GameConnection::finish_server_files() {
    if (server_files_->state() == ServerFileSync::State::Failed)
        chat(ChatEvent::Kind::System, "Could not download the server's files: " + server_files_->error());
    server_files_changed_ = server_files_->changed();
    if (!update_server_rules()) {
        fail("This server does not allow Hailstone. Please contact the server owner.");
        return;
    }
    if (zone_session_) zone_session_->set_no_hold(false);
    status_ = "Entering the zone";
    maybe_request_client_spawn();
}

// A transient login reads access, command, TLO and camping policy. A saved profile uses the full policy and keeps its folder for
// plugin settings (server_config_dir), including on a server without the Hailstone script.
// With the server policy (kCapPolicy, Hailstorm's change C1) the policy text is the feed's (fed_policy): the server's
// files still say which scripts and plugins are its own, but a listed hailstone.cfg is not read, and the fed policy
// never refuses the client ([client] deny is the files'; Hailstorm turns an old build away at character select).
bool GameConnection::update_server_rules() {
    plugin::Rules rules;
    rules.dir = options_.server_files_dir;
    bool allow_client = true;
    const bool synced = server_files_ && server_files_->state() == ServerFileSync::State::Done;
    const bool use_cached = server_files_ && server_files_->state() == ServerFileSync::State::Failed &&
                            !options_.server_files_dir.empty();
    const FedPolicy fed = fed_policy();
    if (server_policy_ && !fed.fed)
        log::warn("server rules: no fed policy (the content feed holds nothing of this server's); using the server's files");
    if (fed.fed) {
        std::vector<std::string> warnings;
        auto received = fed.text ? plugin::parse_server_cfg(*fed.text, &warnings) : plugin::Rules{};
        for (const auto& w : warnings) log::warn("the server's policy: {}", w);
        if (synced || use_cached) {
            std::vector<plugin::ListedFile> files;
            for (const auto& f : server_files_->installed()) files.push_back({f.path, f.sha256});
            const auto& files_dir = rules.dir.empty() ? options_.server_access_dir : options_.server_files_dir;
            received.server_files = plugin::server_rules(files_dir, files).server_files;
        }
        if (!options_.server_files_dir.empty()) {
            rules = std::move(received);
            rules.dir = options_.server_files_dir;
        } else {
            rules.commands = std::move(received.commands);
            rules.tlos = std::move(received.tlos);
            rules.client_fast_camp = received.client_fast_camp;
            rules.qol = received.qol;
        }
    } else if (synced || use_cached) {
        std::vector<plugin::ListedFile> files;
        for (const auto& f : server_files_->installed()) files.push_back({f.path, f.sha256});
        std::vector<std::string> warnings;
        const auto& files_dir = rules.dir.empty() ? options_.server_access_dir : options_.server_files_dir;
        auto received = plugin::server_rules(files_dir, files, &warnings);
        for (const auto& w : warnings) log::warn("{}: {}", plugin::kServerCfgName, w);
        // A failed sync can leave an earlier login's rules on disk. Only this login's policy decides access.
        if (synced) allow_client = !received.deny_client;
        if (!options_.server_files_dir.empty()) rules = std::move(received);
        else if (synced) {
            rules.commands = std::move(received.commands);
            rules.tlos = std::move(received.tlos);
            rules.client_fast_camp = received.client_fast_camp;
            rules.qol = received.qol;
        }
    }
    rules_policy_ = fed;
    const bool transient_policy = rules.commands.enabled || !rules.tlos.default_allow || !rules.tlos.block.empty() ||
                                  !rules.client_fast_camp || !rules.qol.all_on();
    const std::string source = fed.fed ? std::format("the server's policy (content version {})", content_version())
                                       : std::string(plugin::kServerCfgName);
    log::info("server rules: {}", rules.configured ? std::format("{} ({} scripts and plugins of its own)", source,
                                                                 rules.server_files.size())
                                                   : std::string(transient_policy ? "client policy (transient login)"
                                                                                  : "none: plugins and scripts run freely"));
    server_rules_ = std::move(rules);
    ++server_rules_serial_;
    return allow_client;
}

void GameConnection::maybe_request_client_spawn() {
    // The client asks for the rest of the zone once it has its own spawn and
    // the weather, and the server's files have come.
    if (client_spawn_requested_ || !own_spawn_seen_ || !weather_seen_) return;
    if (server_files_ && !server_files_->finished()) {
        probe_server_script();
        return;
    }
    client_spawn_requested_ = true;
    request_aa_data();
    request_tributes();
    send_zone(make_empty(Op::ReqClientSpawn));
    // Doors, objects, zone points and OP_WorldObjectsSent come only after this.
    hand_over(zone_session_.get());
    status_ = "Receiving the zone";
}

void GameConnection::request_tributes() {
    // Tribute_SendPendingRequests @0x482d50 from ProcessGame's first zone-in: the personal list, then the guild
    // list (in a guild or not). Its two flags are cleared only by the constructor, so later zone-ins keep the
    // lists. EQEmu answers both only while we zone in (ConnectingOpcodes).
    if (tributes_requested_) return;
    tributes_requested_ = true;
    send_zone(encode_send_tributes());
    send_zone(encode_request_guild_tributes());
}

// A stock zone never answers the request for its files (ServerFileSync), and nothing it says before tells that it
// will not. But a zone handles a client's packets in order, and Hailstone's script (server/) answers the file list and
// the settings request at once, in the handler itself. So the settings are asked for after the list, and then the
// tributes, which EQEmu's own code answers and the zone-in asks for anyway: a tribute answer with neither of the
// script's before it means no script (note_connecting_answer). Not asked when the wait stands whatever comes: a server
// that sent files before, or a world with Hailstone's handshake. Asked once the zone's own burst is in (OP_NewZone ends
// it), so nothing the zone sends by itself is taken for an answer. Without a tribute answer the wait runs its time.
void GameConnection::probe_server_script() {
    if (script_probe_sent_ || tributes_requested_ || server_hello_ || !new_zone_ || !server_files_->may_end_early())
        return;
    script_probe_sent_ = true;
    send_zone(encode_hailstone_settings_request());
    request_tributes();
}

void GameConnection::note_connecting_answer() {
    if (!script_probe_sent_ || hailstone_script_ || !server_files_ || !server_files_->may_end_early()) return;
    server_files_->end_unanswered();
    finish_server_files();
}

void GameConnection::set_alarm(std::int64_t ms) { alarm_due_ms_ = ms > 0 ? now_ms() + ms : 0; }

void GameConnection::send_bug_report(std::uint32_t category, std::uint32_t flags, const std::string& text) {
    const game::Spawn* me = world_.player();
    if (!in_zone_before_exit() || !me || text.empty()) return;
    BugReport b;
    b.category = category;
    b.reporter = character_;
    glm::vec3 at = game::world_to_server(motion_known_ ? position_ : me->position);
    b.x = at.x;
    b.y = at.y;
    b.z = at.z;
    b.heading = static_cast<std::uint32_t>(me->heading);
    b.minutes_played = profile_ ? profile_->time_played_min : 0;
    b.flags = flags;
    if (flags & kBugTargetInfo)
        if (auto it = world_.spawns.find(world_.target_id); it != world_.spawns.end()) {
            b.target_id = world_.target_id;
            b.target_name = it->second.name;
        }
    b.text = text;
    b.system_info = "Hailstone";
    send_zone(encode(b));
    ui_message("Your bug report has been sent."); // this client's line
}

void GameConnection::lfguild_post_player(const LFGuildPlayer& v) {
    if (in_zone_before_exit()) send_zone(encode(v)); // the server answers with the entry
}

void GameConnection::lfguild_post_guild(const LFGuildGuild& v) {
    if (in_zone_before_exit() && guild_.in_guild()) send_zone(encode(v));
}

void GameConnection::lfguild_search_players(std::uint32_t from_level, std::uint32_t to_level, std::uint32_t min_aa,
                                            std::uint32_t time_zone, std::uint32_t classes) {
    if (in_zone_before_exit()) send_zone(encode_lfguild_search_players(from_level, to_level, min_aa, time_zone, classes));
}

void GameConnection::lfguild_search_guilds(std::uint32_t level, std::uint32_t aa, std::uint32_t time_zone, std::uint32_t class_) {
    if (in_zone_before_exit()) send_zone(encode_lfguild_search_guilds(level, aa, time_zone, class_));
}

void GameConnection::set_pvp_leaderboard_open(bool open) {
    pvp_.leaderboard_open = open;
    if (!open) close_pvp_leaderboard_detail();
    if (open && !pvp_.leaderboard) pvp_leaderboard_request(0);
}

void GameConnection::pvp_leaderboard_request(std::uint32_t sort) {
    if (in_zone_before_exit()) send_zone(encode_pvp_leaderboard_request(sort));
}

void GameConnection::set_claims_open(bool open) {
    claims_.open = open;
    if (open) claims_refresh();
}

void GameConnection::claims_refresh() {
    if (in_zone_before_exit()) send_zone(encode_vet_claim(kVetClaimList));
}

void GameConnection::claim_reward(std::uint32_t claim_id) {
    if (in_zone_before_exit()) send_zone(encode_vet_claim(claim_id));
}

std::optional<GameConnection::ArmorDyeSlot> GameConnection::armor_dye_slot(std::size_t slot) const {
    // The material slot for both bracers is saved through the first wrist slot.
    constexpr std::array<std::int16_t, game::kSlotFeet + 1> inventory_slots{
        kSlotHead, kSlotChest, kSlotArms, kSlotWrist1, kSlotHands, kSlotLegs, kSlotFeet};
    if (slot >= inventory_slots.size() || !profile_ || slot >= profile_->equipment_tint.size())
        return std::nullopt;
    const auto* item = inventory_.at(ItemSlot::possessions(inventory_slots[slot]));
    if (!item) return std::nullopt;
    return ArmorDyeSlot{item, profile_->equipment_tint[slot] & 0xffffffu};
}

bool GameConnection::armor_dye_pending() const {
    return pending_armor_dye_ && session_now_ms() < pending_armor_dye_->expires_ms;
}

bool GameConnection::dye_armor(const ArmorDye& colors) {
    if (!in_zone_before_exit() || !profile_ || profile_->equipment_tint.size() < colors.size() ||
        armor_dye_pending()) return false;

    // The request includes every saved tint. Visible tints can include the colors of the worn items themselves.
    std::array<std::uint32_t, 9> tints{};
    std::copy_n(profile_->equipment_tint.begin(), std::min(tints.size(), profile_->equipment_tint.size()), tints.begin());
    ArmorDye changes;
    std::uint32_t needed = 0;
    for (std::size_t slot = 0; slot < colors.size(); ++slot) {
        if (!colors[slot]) continue;
        const auto worn = armor_dye_slot(slot);
        if (!worn || *colors[slot] == worn->saved_rgb) continue;
        tints[slot] = 0xff000000u | *colors[slot];
        changes[slot] = tints[slot];
        ++needed;
    }
    if (needed == 0 || needed > prismatic_dye_count() || !send_zone(encode_dye(tints))) return false;

    // A refusal can end the request without a reply. Already accepted slots still get their wear changes.
    constexpr std::int64_t kDyeReplyWaitMs = 5000;
    pending_armor_dye_ = PendingArmorDye{changes, session_now_ms() + kDyeReplyWaitMs};
    return true;
}

std::uint32_t GameConnection::prismatic_dye_count() const {
    std::uint32_t n = 0;
    for (const auto& [key, item] : inventory_.items()) {
        if (key.first != kInvPossessions || key.second < kSlotGeneral1 || key.second > kSlotGeneral10) continue;
        if (item.id == kPrismaticDye) n += item.stackable() ? item.stack_count : 1;
        for (const auto& b : item.contents)
            if (b.item.id == kPrismaticDye) n += b.item.stackable() ? b.item.stack_count : 1;
    }
    return n;
}

void GameConnection::remove_aura(std::uint32_t spawn_id) {
    // EQEmu removes the aura and echoes the packet, which takes it off the list.
    if (in_zone_before_exit()) send_zone(encode(AuraUpdate{kAuraRemove, 0, spawn_id, 0, {}}));
}

void GameConnection::aggro_lock_toggle() {
    if (!in_zone_before_exit()) return;
    std::uint32_t lock = aggro_.lock_id ? 0 : world_.target_id;
    if (!lock && !aggro_.lock_id) return;
    send_zone(encode_aggro_lock(lock)); // the server answers with OP_AggroMeterTargetInfo
}

void GameConnection::finish_zone_in() {
    bool entered = state_ != ConnectionState::InZone;
    state_ = ConnectionState::InZone;
    if (entered) {
        if (group_.active) remember_teammates();
        last_position_send_ = options_.session.clock ? options_.session.clock() : Clock::now();
        // The new zone has had no update from the player: a stop is not news there (send_stop_at_once), so zoning
        // while running does not send one at once, ahead of the first update's interval.
        last_sent_animation_ = 0;
    }
    status_.clear();
    report_state_ = 1; // Cmd_report's 0xddf640, set at each zone-in (the 0x345d step)
    if (character_fallback_pending_) show_character_fallback_notice();
    // ProcessGame's zone-in after a death (CEverQuest +0x39580, set by 0x531730): the death tip, once.
    if (death_tip_pending_) {
        death_tip_pending_ = false;
        window_toggle_ = "tip:31";
    }
    // ProcessLocalPCIni sends the lists from the character ini after each zone-in (restore_blocked_buffs, which the
    // app calls once it has given the ini); without one, the lists this session has.
    if (!char_ini_get_) resend_blocked_buffs();
    // The original repeats the looted action at zone-in. Hailstone also reapplies saved server hide modes here
    // since the next zone starts with no corpse filter.
    const auto corpse_mode = hide_corpse_mode();
    if (entered && corpse_mode != game::HideCorpseMode::None && corpse_mode != game::HideCorpseMode::Always)
        send_hide_corpse_setting();
    // Which plugins and scripts may run here, once the server's files are checked (back from character select they
    // were at the login's first zone-in).
    if (entered && (!server_rules_ || server_rules_->provisional) && (!server_files_ || server_files_->finished()))
        update_server_rules();
    // Whether the zone carries guild invitations to other zones (server/'s script; net/social_packets.h OP_HailstoneGuild).
    guild_world_invites_ = false;
    if (entered) send_zone(encode_hailstone_guild({}));
    // And the server's settings for the client; a server without Hailstone's script does not answer. One with the
    // server policy (kCapPolicy) pushes them as OP_HailstoneSession instead, and is not asked; the zone-in's time is
    // still noted, so a Server Management window paused for the zone change waits the same 10 s for the zone's push
    // (update_server_management) before it is closed.
    if (entered && !server_policy_) request_hailstone_settings();
    else if (entered) settings_requested_at_ = options_.session.clock ? options_.session.clock() : Clock::now();
    if (entered) request_race_change_options();
    // The camera effect's reset @0x4939b0 runs on the zone-in: a new zone starts unshaken.
    camera_shake_.reset();
    // DoMainLoop after ReadyEnterWorld: the task window rebuilt and the task compass mark looked for (0x76ff50).
    ++tasks_.revision;
    task_compass_dirty_ = true;
}

void GameConnection::request_quest_npcs() {
    // Only of a server whose zone answered the settings request (it runs the script): others never see the opcode.
    const auto policy = server_ext().map_policy(*this);
    if (!policy.npc_find_enabled() || policy.npc_find_server_only() || quest_npcs_asked_ ||
        !zone_ready_ || !hailstone_script_) return;
    quest_npcs_asked_ = true;
    send_zone(encode_quest_npcs_request());
}

void GameConnection::request_hailstone_settings() {
    settings_requested_at_ = options_.session.clock ? options_.session.clock() : Clock::now();
    send_zone(encode_hailstone_settings_request());
}

// OP_HailstoneSession (net/session_packets.h), only with kCapPolicy: what OP_HailstoneSettings says, pushed. From
// world after the handshake (the status alone counts there) and from the zone at each zone-in and on a change.
void GameConnection::handle_hailstone_session(const AppPacket& p) {
    const auto v = decode_hailstone_session(p);
    if (!v) {
        log::warn("server session: a bad OP_HailstoneSession ({} bytes) ignored", p.data.size());
        return;
    }
    log::info("server session: flags {:#x}, account status {}", v->flags,
              v->account_status ? std::to_string(*v->account_status) : std::string("none"));
    hailstone_script_ = true;
    command_account_status_ = v->account_status;
    command_account_status_received_at_ = options_.session.clock ? options_.session.clock() : Clock::now();
    if (state_ == ConnectionState::InZone) {
        server_management_offered_ = (v->flags & kServerManagementOffered) != 0;
        if (!server_management_offered_) close_server_management();
        group_vitals_offered_ = (v->flags & kServerGroupVitals) != 0;
        if (!group_vitals_offered_) clear_group_vitals();
        offer_ping_relay((v->flags & kServerPingRelay) != 0);
    }
}

void GameConnection::update_command_account_status() {
    // OP_HailstoneSession's status does not lapse: the server sends the next one when it changes (C1). Without that,
    // a GM would lose GM-gated commands a minute after the zone-in.
    if (server_policy_) return;
    if (state_ != ConnectionState::InZone || zone_change_pending_ || !server_rules_ || server_rules_->provisional ||
        server_rules_->commands.gm.empty()) return;
    const auto now = options_.session.clock ? options_.session.clock() : Clock::now();
    // Ask the encounter again while this policy needs an account rank. An absent or expired rank denies GM rules.
    if (now - command_account_status_received_at_ >= std::chrono::seconds(60)) command_account_status_.reset();
    if (now - settings_requested_at_ >= std::chrono::seconds(30)) request_hailstone_settings();
}

std::optional<TimeOfDay> GameConnection::current_time_of_day() const {
    if (!time_) return std::nullopt;
    const auto now = options_.session.clock ? options_.session.clock() : Clock::now();
    // EQWorldData::AdvanceTime @0x7dbff0 (net::advance_time_of_day) over whole seconds. The original takes the
    // difference of two Util::FastTime readings (each whole seconds) and advances its copy at most every 3 s, always
    // from the time the packet came; the whole seconds elapsed here differ from that by under a real second. The
    // packet's time already includes the zone's offset.
    const auto seconds = std::max<std::int64_t>(
        0, std::chrono::duration_cast<std::chrono::seconds>(now - time_received_).count());
    return advance_time_of_day(*time_, static_cast<std::uint32_t>(seconds));
}

void GameConnection::remove_zone_spawn(std::uint32_t id, bool decayed) {
    remove_spline_attachment(id);
    re_npc_items_.erase(id);
    placement_.forget_npc(id);
    if (findable_npcs_.erase(id)) ++findable_npcs_revision_;
    duel_spawn_removed(id, decayed);
    if (trade_ && trade_->partner_id == id) trade_cancel();
    spawn_leaving(id);
    forget_leadership_spawn(id);
    group_.mana_percent.erase(id);
    group_.endurance_percent.erase(id);
    forget_group_vital(id);
    spells_.others.erase(id);
    cast_stage_shown_.erase(id);
    if (spells_.target_buffs_entity == id) {
        spells_.target_buffs_entity = 0;
        spells_.target_buffs.clear();
    }
    if (aggro_.meter_id() == id) aggro_.received = {};
    if (world_.spawns.erase(id)) ++world_.spawn_set_serial;
    forget_pet_spawn(id);
    if (world_.target_id == id) {
        if (attack_until_xtarget_clear_ && auto_attack_ && xtarget_holds_spawn(id)) attack_held_for_xtarget_ = true;
        else set_auto_attack(false);
        world_.target_id = 0;
        auto_target_xtarget_due_ = true;
    }
    forget_auto_target_attacker(id);
}

bool GameConnection::handle_spawn_presentation(const AppPacket& p) {
    const auto find = [&](std::uint32_t id) -> game::Spawn* {
        auto it = world_.spawns.find(id);
        return it == world_.spawns.end() ? nullptr : &it->second;
    };
    switch (p.opcode) {
    case kOpSpawnSpellVisual:
    case kOpSpawnSpellVisualBatch:
        if (auto visuals = decode_spawn_spell_visuals(p)) {
            for (const auto& visual : *visuals) {
                if (presentation_.effect_cues.size() >= 1024) break;
                const auto* at = find(visual.spawn_id);
                if (!at || !spell_table_->get(visual.spell_id)) continue;
                // Installed effect records end at the impact stage. Use that stage for direct spell visuals.
                SpellEffectCue cue{2, at->id, at->id, visual.spell_id, 0, at->id};
                cue.spawn_visual_incarnation = at->incarnation;
                presentation_.effect_cues.push_back(cue);
            }
        }
        return true;
    case kOpSpawnClickThrough:
    case kOpSpawnTargetCycle:
    case kOpSpawnNameVisible:
    case kOpSpawnLookingForGroup:
    case kOpSpawnFidgetControl:
        if (auto v = decode_spawn_flag_update(p)) {
            if (auto* at = find(v->spawn_id)) {
                if (p.opcode == kOpSpawnClickThrough && at->click_through != v->enabled) {
                    at->click_through = v->enabled;
                    ++world_.spawn_set_serial;
                }
                if (p.opcode == kOpSpawnTargetCycle) at->cyclable = v->enabled;
                if (p.opcode == kOpSpawnNameVisible) at->show_name = v->enabled;
                if (p.opcode == kOpSpawnLookingForGroup) {
                    at->lfg = v->enabled;
                    if (at->id == world_.player_id) social_.lfg = v->enabled;
                }
                if (p.opcode == kOpSpawnFidgetControl) at->suppress_fidgets = v->enabled;
                if (p.opcode != kOpSpawnFidgetControl) core::ui_revision::bump(core::ui_revision::Source::Game);
            }
        }
        return true;
    case kOpSpawnRemovalPending:
        if (auto id = decode_pending_spawn_removal(p); id && *id != world_.player_id) {
            if (auto* at = find(*id); at && !at->removal_pending) {
                at->removal_pending = true;
                ++world_.spawn_set_serial;
            }
            if (findable_npcs_.erase(*id)) ++findable_npcs_revision_;
        }
        return true;
    case kOpSpawnRemoveByName:
        if (auto name = decode_remove_spawn_name(p)) {
            std::optional<std::uint32_t> match;
            for (const auto& [id, at] : world_.spawns) {
                if (!iequals(at.name, *name)) continue;
                if (match || id == world_.player_id) return true;
                match = id;
            }
            if (match) remove_zone_spawn(*match, false);
        }
        return true;
    case kOpSpawnParticleRadius:
        if (auto v = decode_spawn_radius_update(p))
            if (auto* at = find(v->spawn_id)) at->particle_radius = v->radius;
        return true;
    case kOpSpawnAnimationTimer:
        if (auto v = decode_spawn_value_update(p))
            if (auto* at = find(v->spawn_id))
                at->animation_sound_until_ms = v->value ? now_ms() + v->value : 0;
        return true;
    case kOpSpawnWeaponModel:
    case kOpSpawnBodyHead:
    case kOpSpawnWeaponAnimationColumn:
        if (auto v = decode_spawn_appearance_values(p)) {
            // The reserved body/head marker belongs to the zone heartbeat exchange.
            if (p.opcode == kOpSpawnBodyHead && v->spawn_id == 0xffffdc19u) return true;
            if (auto* at = find(v->spawn_id)) {
                auto& a = at->appearance;
                if (p.opcode == kOpSpawnWeaponModel) {
                    const auto slot = (v->first & 0xffu) != 0 ? game::kSlotPrimary : game::kSlotSecondary;
                    a.material[slot] = static_cast<std::int32_t>(v->second) > 0 ? v->second : 0;
                } else if (p.opcode == kOpSpawnWeaponAnimationColumn) {
                    if (v->first < at->weapon_animation_columns.size() && (v->second < 6 || v->second == 0xffffffffu))
                        at->weapon_animation_columns[v->first] = static_cast<std::int32_t>(v->second);
                } else if (game::is_pc_model_race(at->race)) {
                    a.texture = game::kNoTexture;
                    game::apply_wear_change(a, game::kSlotHead, v->second, 0, 0);
                    for (std::uint8_t slot = game::kSlotChest; slot <= game::kSlotFeet; ++slot)
                        game::apply_wear_change(a, slot, v->first, 0, 0);
                } else if (v->first <= 30 && v->second <= 30) {
                    a.texture = static_cast<std::uint8_t>(v->first);
                    a.helm = static_cast<std::uint8_t>(v->second);
                }
                if (at->id == world_.player_id) core::ui_revision::bump(core::ui_revision::Source::Game);
            }
        }
        return true;
    case kOpLocalAnimation:
        if (in_zone_before_exit() && !zone_change_pending_) {
            if (auto cmd = decode_local_animation_command(p)) {
                if (auto* local = find(world_.player_id); local && presentation_.local_animation_offers.size() < 64)
                    presentation_.local_animation_offers.push_back({*cmd, local->incarnation});
            }
        }
        return true;
    default: return false;
    }
}

void GameConnection::answer_local_animation(const LocalAnimationOffer& offer, std::uint32_t duration_ms) {
    if (!in_zone_before_exit() || zone_change_pending_) return;
    const auto* local = world_.player();
    if (local && local->incarnation == offer.incarnation) send_zone(encode_local_animation_duration(duration_ms));
}

void GameConnection::handle_zone(const AppPacket& p) {
    if (options_.zone_packet_tap) options_.zone_packet_tap(p);
    // The poll catalog, update and eligibility opcodes feed both the neighborhood poll window and the plain poll list
    // (kOpPollList, handle_optional_ui_packet), which keep state of their own.
    if (p.opcode == kOpPollCatalog || p.opcode == kOpPollUpdate || p.opcode == kOpPollEligibility)
        handle_optional_ui_packet(p);
    if (handle_neighborhood_poll(p)) return;
    if (handle_zone_session_control(p)) return;
    if (handle_item_transactions(p)) return;
    if (handle_inventory_reconcile(p) || handle_commerce_compat(p)) return;
    if (handle_find_location_data(p)) return;
    switch (p.opcode) {
    case kZoneEnvironmentOverrides:
        if (auto update = decode_zone_environment_overrides(p)) environment_overrides_ = std::move(*update);
        return;
    case kNamedEnvironmentEmitter:
        if (auto update = decode_named_environment_emitter(p)) {
            auto prior = std::find_if(presentation_.environment_emitters.begin(), presentation_.environment_emitters.end(),
                                      [&](const auto& emitter) { return iequals(emitter.name, update->name); });
            if (prior != presentation_.environment_emitters.end()) *prior = std::move(*update);
            else if (presentation_.environment_emitters.size() < 256) presentation_.environment_emitters.push_back(std::move(*update));
        }
        return;
    case kZonePostEffect:
        if (auto update = decode_zone_post_effect(p)) zone_post_effects_[update->effect] = *update;
        return;
    case kPositionalWave:
        if (auto sound = decode_positional_wave(p); sound && sound->spawn_id != 0 && sound->wave != 0 &&
            world_.spawns.contains(sound->spawn_id)) {
            SoundCue cue;
            cue.kind = SoundCue::Kind::PositionalWave;
            cue.target = sound->spawn_id;
            cue.spell = static_cast<std::uint32_t>(sound->wave);
            presentation_.sound_cues.push_back(cue);
        }
        return;
    case kWelcomeScreenUrl:
        if (auto value = decode_welcome_screen_url(p)) welcome_screen_url_ = std::move(*value);
        return;
    case kOpTrophyTributeReset:
    case kOpTrophyTributeUpdate:
    case kOpTrophyTributeSlot:
    case kOpTrophyTributeTimer:
    case kOpGuildTrophyCatalog:
    case kOpGuildTrophyActive:
    case kOpGuildTrophyEdit:
        handle_tribute(Op{}, p);
        return;
    default:
        break;
    }
    if (handle_scene_object(p)) return;
    if (handle_movement_packet(p)) return;
    if (handle_alternate_combat(p) || handle_spell_updates(p)) return;
    if (handle_petitions(p) || handle_soulmark_packet(p) || handle_staff_action(p) || handle_staff_lookup(p)) return;
    if (handle_zone_compatibility(p)) return;
    if (handle_identity_packet(p, false) || handle_race_change_packet(p)) return;
    if (ping_relay_offered_ && p.opcode == kOpHailstonePing) {
        handle_ping_relay(p);
        return;
    }
    if (p.opcode == kOpHsGroupVitals) {
        handle_group_vitals(p);
        return;
    }
    if (p.opcode == kOpServerManagementReply) {
        handle_server_management(p);
        return;
    }
    if ((content_feed_ || live_tables_) && p.opcode == kOpHailstoneContent) {
        handle_content(p, ContentStream::Zone);
        return;
    }
    // Without the bit (a stock server) 0x1443 goes on down the stock path, as before.
    if (resume_granted_ && p.opcode == kOpHailstoneResume) {
        handle_resume(p);
        return;
    }
    if (p.opcode == kOpHsFiles) {
        if (auto reply = decode_server_files(p); reply && server_files_) {
            if (server_files_->finished()) {
                server_files_->note_late(*reply);
            } else {
                server_files_->handle(*reply, ServerFileSync::Clock::now());
                if (server_files_->finished()) finish_server_files();
            }
        }
        return;
    }
    // The mercenary packets come on the zone stream (EQEmu queues them to the client in zone); the original's
    // HandleWorldMessage serves both streams.
    if (handle_merc(p)) return;
    if (handle_name_change(p)) return; // net/game_connection_names.cpp
    if (handle_spawn_rename(p)) return; // net/game_connection_rename.cpp
    if (handle_spawn_presentation(p)) return;
    if (handle_group_search(p)) return; // the group finder's replies (net/game_connection_group_search.cpp)
    if (handle_marketplace(p)) return;  // the marketplace's packets (net/game_connection_marketplace.cpp)
    if (handle_rewards(p)) return; // the two stock Select Reward managers
    if (handle_achievements(p)) return;
    if (handle_real_estate(p)) return; // net/game_connection_real_estate.cpp
    if (handle_vehicle_transfer(p)) return;
    if (handle_directed_motion(p)) return;
    if (handle_optional_ui_packet(p)) return;
    if (p.opcode == kOpHailstoneGuildReply) {
        if (auto g = decode_hailstone_guild(p)) handle_hailstone_guild(*g);
        else log::warn("a bad OP_HailstoneGuildReply ({} bytes) ignored", p.data.size());
        return;
    }
    if (p.opcode == kOpHsQuestNpcs) {
        if (auto list = decode_quest_npcs(p)) {
            quest_npcs_.clear();
            for (const auto& n : *list) {
                std::string key = game::display_name(n.name);
                for (char& ch : key) ch = ascii_lower(ch);
                auto& f = quest_npcs_[key];
                f = static_cast<std::uint8_t>(f | n.flags);
            }
            log::info("find: {} quest NPCs from the server", quest_npcs_.size());
        } else {
            log::warn("find: a bad OP_HsQuestNpcs ({} bytes) ignored", p.data.size());
        }
        return;
    }
    if (p.opcode == kOpHsZoneLinks) {
        if (auto v = decode_zone_links(p)) {
            log::info("zone links: {} from the server", v->links.size());
            zone_links_ = std::move(*v);
            ++zone_links_serial_;
        } else {
            log::warn("zone links: a bad OP_HsZoneLinks ({} bytes) ignored", p.data.size());
        }
        return;
    }
    if (server_policy_ && p.opcode == kOpHailstoneSession) {
        handle_hailstone_session(p);
        return;
    }
    if (p.opcode == kOpHailstoneSettings) {
        if (auto v = decode_hailstone_settings(p)) {
            log::info("server settings: flags {:#x}", v->flags);
            hailstone_script_ = true;
            command_account_status_ = v->account_status;
            command_account_status_received_at_ = options_.session.clock ? options_.session.clock() : Clock::now();
            if (state_ == ConnectionState::InZone) {
                server_management_offered_ = (v->flags & kServerManagementOffered) != 0;
                if (!server_management_offered_) close_server_management();
                group_vitals_offered_ = (v->flags & kServerGroupVitals) != 0;
                if (!group_vitals_offered_) clear_group_vitals();
                offer_ping_relay((v->flags & kServerPingRelay) != 0);
            }
        } else {
            log::warn("server settings: a bad OP_HailstoneSettings ({} bytes) ignored", p.data.size());
        }
        return;
    }
    if (p.opcode == kOpOfflineModeRefused) {
        // HandleWorldMessage @0x4cb984: opcode 0x5369 (not in EQEmu's RoF2 table) forgets /offlinemode's time.
        offline_mode_at_ = 0;
        return;
    }
    if (p.opcode == kOpDuelRefusal) {
        if (auto r = decode_duel_refusal(p)) handle_duel_refusal(*r);
        return;
    }
    if (auto u = decode_uptime(p)) {
        // HandleWorldMessage 0x344f (/uptime's answer): Handle_Opcode_0x344f(world, 4102), (zone, 4103).
        system(4102, {format_uptime(u->world_seconds)});
        system(4103, {format_uptime(u->zone_seconds)});
        return;
    }
    if (p.opcode == kOpSplitCoin) {
        // Opcode 0x3ed4 (not in EQEmu's RoF2 table): coin to add, {platinum, gold, silver, copper} as int32s,
        // credited by the next ProcessCursorQueue (HandleWorldMessage @0x4cc8xx).
        if (auto c = decode_split_coin(p)) {
            pending_split_.platinum += c->platinum;
            pending_split_.gold += c->gold;
            pending_split_.silver += c->silver;
            pending_split_.copper += c->copper;
        }
        return;
    }
    if (p.opcode == kOpAttackLock || p.opcode == kOpAttackUnlock) {
        // HandleWorldMessage: 0x57da with the player's name sets the attack lock (0xddf70c) and stops auto attack
        // and auto fire; 0x4d09 clears it. Not in EQEmu's RoF2 table.
        if (p.opcode == kOpAttackUnlock) {
            attack_locked_ = false;
        } else {
            std::string text(reinterpret_cast<const char*>(p.data.data()), p.data.size());
            text = text.substr(0, text.find('\0'));
            if (text == character_) {
                attack_locked_ = true;
                set_auto_attack(false);
                set_auto_fire(false);
            }
        }
        return;
    }
    if (p.opcode == game::kOpTeleportIndex) {
        // HandleWorldMessage @0x4d142f: the server's answer to a teleport by index (any payload) ends the wait.
        waiting_for_port_ = false;
        return;
    }
    if (p.opcode == kOpChatBlockOn || p.opcode == kOpChatBlockOff) {
        // HandleWorldMessage @0x4c97xx: opcodes 0x150e / 0x1f65 (no EQEmu name) set / clear the chat block
        // (0xddf70d) when the payload is the player's own name (strcmp).
        std::string name;
        for (std::byte b : p.data) {
            if (b == std::byte{0}) break;
            name.push_back(static_cast<char>(b));
        }
        if (name == character_) chat_blocked_ = p.opcode == kOpChatBlockOn;
        return;
    }
    if (p.opcode == kOpChatCopyRequest || p.opcode == kOpChatCopyCancel) {
        handle_chat_copy_control(p);
        return;
    }
    if (handle_zone_chat_notice(p)) return;
    Op op = from_wire(p.opcode);
    if (handle_profile_progression(op, p) || handle_adventure_status(p) || handle_task_status(p)) return;
    handle_ability(op, p);
    if (handle_fellowship(p)) return;
    if (handle_guild_banner(op, p)) return;
    if (handle_additional_group_packet(p)) return;
    switch (op) {
    case Op::PlayerProfile:
        level_before_snapshot_.reset();
        last_level_gain_notice_.reset();
        pending_armor_dye_.reset();
        profile_ = decode_player_profile(p);
        if (profile_) drunkenness_ = static_cast<std::int32_t>(std::min(profile_->intoxication, 200u));
        if (profile_) {
            // PcClient_ApplyPlayerProfileData @0x57a04a: a non-zero rest timer starts the downtime countdown from
            // now; zero leaves the downtime and the combat flag (+0x31bc) as they were.
            if (profile_->rest_timer != 0) {
                rest_downtime_ = profile_->rest_timer;
                rest_since_ms_ = now_ms();
            }
            sync_shroud_mode();
            fellowship_.vitality.normal = profile_->fellowship_vitality_normal;
            fellowship_.vitality.aa = profile_->fellowship_vitality_aa;
            pstatus_.hp = profile_->cur_hp;
            pstatus_.mana = profile_->mana;
            pstatus_.endurance = profile_->endurance;
            pstatus_.level = profile_->level;
            position_ = game::server_to_world({profile_->x, profile_->y, profile_->z});
            heading_ = profile_->heading;
            motion_known_ = true;
            init_spells_from_profile(zone_reentry_);
            coins_ = {profile_->platinum, profile_->gold, profile_->silver, profile_->copper};
            bank_coins_ = {profile_->platinum_bank, profile_->gold_bank, profile_->silver_bank, profile_->copper_bank,
                           profile_->platinum_shared};
            cursor_coins_ = {profile_->copper_cursor, profile_->silver_cursor, profile_->gold_cursor, profile_->platinum_cursor};
            crystals_ = CrystalCounts{profile_->radiant_crystals, profile_->radiant_crystal_career,
                                      profile_->ebon_crystals, profile_->ebon_crystal_career};
            leadership_.group_exp = profile_->group_leadership_exp;
            leadership_.raid_exp = profile_->raid_leadership_exp;
            leadership_.group_points = profile_->group_leadership_points;
            leadership_.raid_points = profile_->raid_leadership_points;
            leadership_.exp_on = profile_->leadership_exp_on;
            for (std::size_t i = 0; i < leadership_.ranks.size() && i < profile_->leadership_ranks.size(); ++i)
                leadership_.ranks[i] = profile_->leadership_ranks[i];
            tribute_.points = static_cast<std::int32_t>(profile_->tribute_points);
            tribute_.career = static_cast<std::int32_t>(profile_->career_tribute_points);
            adventure_.points.available = profile_->adventure_points_available;
            adventure_.points.theme = profile_->adventure_points;
            for (std::size_t i = 0; i < tribute_.settings.tributes.size() && i < profile_->tributes.size(); ++i) {
                tribute_.settings.tributes[i] = profile_->tributes[i].first;
                tribute_.settings.tiers[i] = profile_->tributes[i].second;
            }
            if (guild_.guild_id != profile_->guild_id) {
                reset_guild_tribute_bonuses(profile_->guild_id);
                reset_guild_permissions(profile_->guild_id);
            }
            guild_.guild_id = profile_->guild_id;
            guild_.rank = profile_->guild_rank;
            guild_.status = profile_->guild_rank;
            init_bandolier_from_profile();
        } else {
            log::warn("could not decode the player profile ({} bytes)", p.data.size());
        }
        break;
    case Op::ZoneEntry:
    case Op::NewSpawn: {
        auto s = decode_spawn(p);
        if (!s) { log::debug("undecodable spawn ({} bytes)", p.data.size()); break; }
        // CR6 case D. Only the matching own record in the accepted bracket
        // can transfer control, including when the server reused the same id.
        const bool placed = pending_placement_ && resync_.resync_id() == pending_placement_ &&
                            resync_.covers(kResyncScopeSpawns) && last_resume_ && s->npc == 0 &&
                            s->spawn_id && s->spawn_id == last_resume_->player_id && s->name == character_;
        // The old ID still belongs to our corpse. A stale living record for that ID cannot publish a respawn.
        if (!placed && respawn_spawn_deadline_ms_ && s->spawn_id == world_.player_id && s->npc == 0 && s->name == character_)
            break;
        // Inside the zone's resync bracket (CR2; never without resume granted): a spawn the client holds under the same
        // identity is updated in place.
        if (resync_.covers(kResyncScopeSpawns) && resync_spawn_record(*s) && !placed) {
            if (s->spawn_id == world_.player_id) refresh_instrument_state();
            break;
        }
        apply_spawn(*s);
        if (group_.active && group_.has_member(s->name)) remember_teammates();
        if ((placed || !own_spawn_seen_ || respawn_spawn_deadline_ms_) && s->npc == 0 && s->spawn_id != 0 && s->name == character_) {
            const bool respawning = placed || respawn_spawn_deadline_ms_;
            if (placed) pending_placement_ = 0;
            world_.player_id = s->spawn_id;
            invis_state_ = s->invis;
            own_spawn_seen_ = true;
            // The character's anonymity is the server's (the spawn record's anon bits, EQEmu's m_pp.anon): the
            // Options window's boxes (Options/Anonymous) take it as Handle_OP_SpawnAppearance 0x15 does for us.
            int kept = client_options_.get(game::ClientOption::Anonymous) |
                       (client_options_.get(game::ClientOption::Roleplaying) << 1);
            if (s->anon != kept) keep_anon_flags(s->anon);
            // The local player is made from its own spawn record (msg_eq_netplayer): its packed position, not
            // the profile's floats.
            position_ = game::server_to_world({s->motion.x, s->motion.y, s->motion.z});
            heading_ = s->motion.heading;
            motion_known_ = true;
            if (respawning) {
                // The corpse keeps the previous ID. Only this living, matching own spawn can release the
                // same-zone respawn wait, and both network motion and the app's physics must use its placement.
                respawn_spawn_deadline_ms_.reset();
                world_.controlled_id = 0;
                standing_on_ = controlled_boat_ = world_.driven_id = 0;
                velocity_ = glm::vec3(0.0f);
                moving_ = false;
                speed_run_ = 0.0f;
                motion_dirty_ = true;
                position_tracker_.flush();
                pstatus_.dead = false;
                invalidate_interaction_context();
                pstatus_.owner_status = 0;
                pstatus_.stand_state = s->stand_state ? s->stand_state : kStandStanding;
                respawn_placement_ = RespawnPlacement{position_, heading_};
                if (profile_) {
                    profile_->x = s->motion.x;
                    profile_->y = s->motion.y;
                    profile_->z = s->motion.z;
                    profile_->heading = heading_;
                }
            } else {
                maybe_request_client_spawn();
            }
            // The spawn record overwrote PlayerState: set the instrument bit again now that the own spawn and the
            // inventory (which may have arrived first) are both here.
            refresh_instrument_state();
        } else if (s->npc == 0 && s->spawn_id == world_.player_id && s->name == character_) {
            // A later record for the same own spawn overwrites PlayerState too.
            refresh_instrument_state();
        }
        break;
    }
    case Op::MobRename: {
        auto rename = decode_mob_rename(p);
        if (!rename) break;
        // GetSpawnByName @0x599b40 compares the full name, including a spawn's numeric suffix. For the player's own
        // spawn (its id against the local player's, 0x4c9acd..0x4c9ae7) the handler (0x4c9a6b) also sets the
        // character's name (0x4d5a10: CharacterBase +0x3c of the character at 0xdd261c), so later readers of the
        // character's name (the profile, leadership, the own-corpse checks, the next zone's entry) take the new one.
        // It then sends 0x2b8e alone while the server list window is up, to refresh it; Hailstone has no such window.
        for (auto& [id, spawn] : world_.spawns) {
            if (!iequals(spawn.name, rename->old_name)) continue;
            if (id == world_.player_id) {
                character_ = rename->new_name;
                recent_teammates_.load(own_files().recent_teammates());
                if (profile_) profile_->name = rename->new_name;
            }
            if (spawn.name != rename->new_name) {
                spawn.name = std::move(rename->new_name);
                ++world_.spawn_set_serial;
            }
            break;
        }
        break;
    }
    case Op::GuildBannerAppearance:
        if (auto update = decode_guild_banner_appearance(p)) {
            if (auto it = world_.spawns.find(update->spawn_id); it != world_.spawns.end() && it->second.is_npc) {
                it->second.appearance.banner = update->appearance;
                if (it->second.name != update->name) {
                    it->second.name = std::move(update->name);
                    ++world_.spawn_set_serial;
                }
            }
        }
        break;
    case Op::ControlBoat:
        handle_control_boat(p);
        break;
    case Op::TimeOfDay:
        time_ = decode_time_of_day(p);
        time_received_ = options_.session.clock ? options_.session.clock() : Clock::now();
        break;
    case Op::Weather:
        if (auto w = decode_weather(p)) {
            log::info("weather: OP_Weather kind {:#x} intensity {}", w->kind, w->intensity);
            presentation_.weather.push_back(*w);
            zone_weather_ = *w;
        }
        weather_seen_ = true;
        maybe_request_client_spawn();
        break;
    case Op::PlayMP3:
        if (auto file = decode_zone_mp3(p)) zone_mp3_ = std::move(*file);
        break;
    case Op::NewZone:
        call_off_zone(); // the zone itself is here: take_zone_to_load has its name
        new_zone_ = decode_new_zone(p);
        if (new_zone_ && !is_zone_short_name(new_zone_->zone_short_name)) {
            // It names the zone's files (archives, map layers, the navmesh cache): a path here could reach outside
            // their folders. Stock short names are letters, digits and '_' (core/zone_name.h); this one is dropped
            // and the zone loads without scenery.
            log::warn("zone: OP_NewZone's short name ({} bytes) is not a zone name; it is not used",
                      new_zone_->zone_short_name.size());
            new_zone_->zone_short_name.clear();
        }
        if (new_zone_) {
            world_.zone_short_name = new_zone_->zone_short_name;
            world_.zone_long_name = new_zone_->zone_long_name;
            zone_to_load_ = new_zone_->zone_short_name;
            world_.set_old_model_scale(new_zone_->old_model_scale != 0); // 0xddfba4 (NewZone +0x2b4)
            spells_.zone_suspends_buffs = new_zone_->suspend_buffs != 0; // 0xddfc5c (NewZone +0x36c)
        }
        maybe_request_client_spawn(); // (the script's probe waits for this packet)
        break;
    case Op::SendExpZonein:
        send_zone(make_empty(Op::SendExpZonein));
        break;
    case Op::WorldObjectsSent:
        if (zone_ready_) break; // only the first one completes the zone-in
        send_zone(make_empty(Op::WorldObjectsSent));
        send_zone(make_empty(Op::ClientReady));
        hand_over(zone_session_.get()); // the zone's first spawn packets come only after these
        zone_ready_ = true;
        // The instrument bit may have been set during the zone-in, before the server accepted PlayerState packets.
        refresh_instrument_state();
        position_tracker_.enable(); // DoMainLoop's start (@0x53d461)
        finish_zone_in();
        send_server_filter(); // the Options' chat filters, for the zone to apply
        send_target_group_buff_setting();
        if (options_.zone_audio_settings)
            send_zone(encode_zone_audio_settings(options_.zone_audio_settings()));
        merc_zone_in(); // CDisplay::StartWorldDisplay → Merc_RequestTimerAndData
        chat(ChatEvent::Kind::System, "You have entered " +
                                          (world_.zone_long_name.empty() ? world_.zone_short_name : world_.zone_long_name) + ".");
        break;
    case Op::ClientUpdate:
    case Op::NPCMoveUpdate: {
        auto u = op == Op::NPCMoveUpdate ? decode_npc_move_update(p) : decode_spawn_position_update(p);
        if (!u) break;
        apply_spawn_position_update(*u);
        break;
    }
    case Op::DeleteSpawn:
        if (auto id = decode_delete_spawn(p)) {
            remove_zone_spawn(*id, decode_delete_spawn_decayed(p).value_or(false));
            resync_.spawn_deleted(*id); // inside a resync bracket: no longer seen
        }
        break;
    case Op::SetBodyType:
        if (auto update = decode_set_body_type(p)) {
            auto it = world_.spawns.find(update->spawn_id);
            if (it == world_.spawns.end()) break;
            auto& spawn = it->second;
            // HandleWorldMessage @0x4c5747 (8 bytes: spawn ID, set ID) -> 0x59fb20 -> 0x8cfd90: the spawn's property
            // list is cleared, then filled with the set's members; an unknown set leaves it empty.
            // Hailstone: without the file (not a RoF2 install) the set ID is kept as the single property instead.
            const auto members = files_->property_sets.find(update->set_id);
            if (!members.empty()) spawn.properties.assign(members.begin(), members.end());
            else if (files_->property_sets.empty()) spawn.properties = {update->set_id};
            else spawn.properties.clear();
            // As for a spawn record, body_type is the list's first entry (0 for an empty list).
            spawn.body_type = spawn.properties.empty() ? 0 : spawn.properties.front();
        }
        break;
    case Op::SetFace:
        // Handle_OP_SetFace @0x4b6b00: another player's OP_FaceChange (the spawn by the id at +0x14): SwapFace, the
        // features, then ApplyFacialFeatures (the renderer dresses the spawn again from them).
        if (auto f = decode_face_change(p)) {
            auto it = world_.spawns.find(f->spawn_id);
            if (it == world_.spawns.end()) break;
            game::Appearance& a = it->second.appearance;
            a.beard = f->beard;
            a.beard_color = f->beard_color;
            a.face = f->face;
            a.hair_style = f->hair_style;
            a.hair_color = f->hair_color;
            a.eye_color1 = f->eye1;
            a.eye_color2 = f->eye2;
            a.drakkin_heritage = f->heritage;
            a.drakkin_tattoo = f->tattoo;
            a.drakkin_details = f->details;
        }
        break;
    case Op::PlayerStateAdd:
    case Op::PlayerStateRemove:
        // Handle_OP_PlayerStateAdd @0x4b6d90 / Handle_OP_PlayerStateRemove @0x4b6dc0: the bit set or cleared on the
        // spawn's PlayerState.
        if (auto s = decode_player_state(p)) {
            auto it = world_.spawns.find(s->spawn_id);
            if (it == world_.spawns.end()) break;
            if (op == Op::PlayerStateAdd) it->second.player_state |= s->state;
            else it->second.player_state &= ~s->state;
        }
        break;
    case Op::WearChange:
        if (auto w = decode_wear_change(p)) {
            auto it = world_.spawns.find(w->spawn_id);
            if (it != world_.spawns.end())
                game::apply_wear_change(it->second.appearance, w->slot, w->armor.material, w->armor.hero_forge_model,
                                        w->tint, w->armor.unknown1, w->armor.elite_material, w->armor.material2);
   // A matching self wear change confirms this slot even if the server later refuses another slot.
            if (w->spawn_id == world_.player_id && pending_armor_dye_ && profile_ &&
                w->slot < pending_armor_dye_->colors.size() && w->slot < profile_->equipment_tint.size() &&
                pending_armor_dye_->colors[w->slot] == w->tint) {
                profile_->equipment_tint[w->slot] = w->tint;
                pending_armor_dye_->colors[w->slot].reset();
                if (std::ranges::none_of(pending_armor_dye_->colors, [](const auto& color) { return color.has_value(); }))
                    pending_armor_dye_.reset();
            }
            // A spawn's model alone: no HUD window shows another's gear (core/ui_revision.h); the player's own, an
            // appearance or item preview may.
            if (w->spawn_id != 0 && w->spawn_id == world_.player_id) core::ui_revision::bump(core::ui_revision::Source::Game);
        }
        break;
    case Op::Dye:
        // The empty OP_Dye reply. EQEmu's Client::DyeArmor sends it only after every changed slot was dyed (it returns
        // without it when the vials run out), and its wear changes can be dropped as unchanged
        // (Mob::SendWearChange's dedup key folds the colour to (rgb * 17) & 0xff), so this confirms what is left.
        if (pending_armor_dye_ && profile_) {
            for (std::size_t slot = 0; slot < pending_armor_dye_->colors.size(); ++slot)
                if (const auto color = pending_armor_dye_->colors[slot]; color && slot < profile_->equipment_tint.size())
                    profile_->equipment_tint[slot] = *color;
            pending_armor_dye_.reset();
        }
        break;
    case Op::Illusion:
        if (auto ill = decode_illusion(p)) {
            auto it = world_.spawns.find(ill->spawn_id);
            // Restore first so fields the server leaves alone come from the real model.
            restore_debug_model(ill->spawn_id);
            if (it != world_.spawns.end()) change_form(it->second, *ill);
        }
        break;
    case Op::ChangeSize:
        // PlayerZoneClient::ChangeHeight(size, viewOffset, animScale) (0x4ccefd). OP_SpawnAppearance's size
        // (type 29) is not handled by the original.
        if (auto c = decode_change_size(p)) {
            auto it = world_.spawns.find(c->spawn_id);
            if (it != world_.spawns.end()) {
                restore_debug_model(c->spawn_id);
                it->second.size = c->size;
                world_.change_height(it->second, c->size, c->view_offset, c->anim_scale);
            }
        }
        break;
    case Op::MobHealth:
    case Op::HPUpdate:
    case Op::ManaChange:
    case Op::ManaUpdate:
    case Op::EnduranceUpdate:
    case Op::ExpUpdate:
    case Op::LevelUpdate:
    case Op::Consider:
    case Op::Damage:
    case Op::Death:
    case Op::Animation:
    case Op::SomeItemPacketMaybe:
    case Op::SpawnAppearance:
    case Op::TargetCommand:
    case Op::ZonePlayerToBind:
    case Op::RespawnWindow:
        handle_combat(op, p);
        break;
    case Op::RestState:
    case Op::BeginCast:
    case Op::InterruptCast:
    case Op::MemorizeSpell:
    case Op::Buff:
    case Op::BuffCreate:
    case Op::TargetBuffs:
    case Op::Action:
        handle_spell(op, p);
        break;
    case Op::DeleteSpell:
    case Op::SwapSpell:
    case Op::ColoredText:
    case Op::Stamina:
    case Op::LinkedReuse:
    case Op::DisciplineTimer:
    case Op::BlockedBuffs:
    case Op::RemoveBlockedBuffs:
    case Op::ClearBlockedBuffs:
    case Op::SpellEffect:
    case Op::AddNimbusEffect:
    case Op::RemoveNimbusEffect:
        handle_spell(op, p);
        break;
    case Op::CharInventory:
    case Op::ItemPacket:
    case Op::ItemLinkResponse:
    case Op::EvolveItem:
    case Op::MoveItem:
    case Op::DeleteItem:
    case Op::DeleteCharge:
    case Op::LootRequest:
    case Op::LootItem:
    case Op::LootComplete:
    case Op::MoneyOnCorpse:
    case Op::MoneyUpdate:
    case Op::Sound:
    case Op::CashReward:
    case Op::ItemVerifyReply:
    case Op::ApplyPoison:
        handle_item(op, p);
        break;
    case Op::AugmentInfo:
        handle_augment_info(p); // game_connection_augments.cpp
        break;
    case Op::ShopRequest:
    case Op::ShopPlayerBuy:
    case Op::ShopPlayerSell:
    case Op::ShopEnd:
    case Op::ShopEndConfirm:
    case Op::ShopDelItem:
    case Op::ShopParcelIcon:
    case Op::ShopDeleteParcel:
    case Op::ShopSendParcel:
    case Op::ShopRetrieveParcel:
    case Op::TradeRequest:
    case Op::TradeRequestAck:
    case Op::TradeAcceptClick:
    case Op::TradeCoins:
    case Op::TradeBusy:
    case Op::CancelTrade:
    case Op::FinishTrade:
    case Op::FinishWindow:
    case Op::FinishWindow2:
    case Op::AltCurrency:
    case Op::AltCurrencyMerchantReply:
    case Op::AltCurrencySellSelection:
    case Op::AltCurrencySell:
    case Op::AdventureMerchantResponse:
    case Op::AdventureMerchantSell:
        handle_commerce(op, p);
        break;
    case Op::GroupInvite:
    case Op::GroupInvite2:
    case Op::GroupFollow:
    case Op::GroupFollow2:
    case Op::CancelInvite:
    case Op::GroupUpdate:
    case Op::GroupRoles:
    case Op::AssistGroup:
    case Op::GroupUpdateB:
    case Op::GroupAcknowledge:
    case Op::GroupDisbandYou:
    case Op::GroupDisbandOther:
    case Op::GroupRename:
    case Op::GroupLeaderChange:
    case Op::GroupDelete:
    case Op::GroupLeadershipAAUpdate:
    case Op::DelegateAbility:
    case Op::RaidDelegateAbility:
    case Op::SetGroupTarget:
    case Op::MarkNPC:
    case Op::MarkRaidNPC:
    case Op::ClearNPCMarks:
    case Op::RaidClearNPCMarks:
    case Op::InspectBuffs:
    case Op::ClearLeadershipAbilities:
    case Op::UpdateLeadershipAA:
    case Op::LeadershipExpUpdate:
    case Op::MobManaUpdate:
    case Op::MobEnduranceUpdate:
    case Op::PetCommandState:
    case Op::PetHoTT:
    case Op::TargetHoTT:
    case Op::XTargetResponse:
    case Op::PetBuffWindow:
        handle_group(op, p);
        break;
    case Op::SpawnDoor:
    case Op::MoveDoor:
    case Op::RemoveAllDoors:
    case Op::GroundSpawn:
    case Op::ClickObject:
    case Op::ClickObjectAction:
    case Op::ClearObject:
        handle_door(op, p);
        break;
    case Op::ChannelMessage:
    case Op::Emote:
    case Op::WhoAllResponse:
    case Op::RandomReply:
    case Op::Assist:
    case Op::SetChatServer2:
    case Op::GuildsList:
    case Op::GuildMOTD:
    case Op::GetGuildMOTDReply:
    case Op::GuildMemberList:
    case Op::GuildMemberUpdate:
    case Op::GuildMemberAdd:
    case Op::GuildMemberDelete:
    case Op::GuildMemberRename:
    case Op::GuildMemberLevel:
    case Op::GuildMemberPublicNote:
    case Op::SetGuildRank:
    case Op::GuildMemberRankAltBanker:
    case Op::GuildDeleteGuild:
    case Op::GuildRenameGuild:
    case Op::GuildDirectoryNameUpdate:
    case Op::GuildIdReassignment:
    case Op::GuildCreationResult:
    case Op::GuildNeighborhoodCreated:
    case Op::GuildBannerPlanted:
    case Op::GuildBannerPulledUp:
    case Op::GuildWar:
    case Op::GuildPeace:
    case Op::GuildWarResult:
    case Op::GuildPeaceResult:
    case Op::GuildInvite:
    case Op::ConsentResponse:
    case Op::DenyResponse:
    case Op::GuildUpdate:
    case Op::RaidUpdate:
        handle_social(op, p);
        break;
    case Op::SendAATable:
    case Op::RespondAA:
    case Op::AAExpUpdate:
    case Op::AAAction:
    case Op::ClearAA:
    case Op::GMTraining:
    case Op::GMTrainSkillConfirm:
    case Op::TradeSkillCombine:
    case Op::RecipeReply:
    case Op::RecipeDetails:
    case Op::RecipeAutoCombine:
    case Op::TaskDescription:
    case Op::TaskActivity:
    case Op::CompletedTasks:
    case Op::TaskSelectWindow:
    case Op::SharedTaskSelectWindow:
    case Op::TaskHistoryReply:
    case Op::TaskActivityComplete:
    case Op::CancelTask:
    case Op::TaskRequestTimer:
    case Op::SharedTaskMemberList:
    case Op::SharedTaskMemberChange:
        handle_progress(op, p);
        break;
    case Op::ShroudSelectionWindow:
    case Op::ShroudRespondStats:
    case Op::ShroudRespondAbility:
    case Op::ShroudRespondItem:
    case Op::ShroudProgress:
    case Op::ShroudProgress2:
    case Op::Shroud:
    case Op::ShroudRemove:
        handle_shroud(op, p);
        break;
    case Op::MonsterMissionCatalog:
    case Op::MonsterMissionStats:
    case Op::MonsterMissionAbility:
    case Op::MonsterMissionItem:
    case Op::MonsterMissionAssignment:
    case Op::MonsterMissionResult:
        handle_monster_mission(op, p);
        break;
    case Op::AltStorage:
    case Op::AltStorageList:
    case Op::AltStorageNoItems:
        handle_shroud_bank(op, p);
        break;
    case Op::Trader:
    case Op::BecomeTrader:
    case Op::TraderShop:
    case Op::TraderBulkSend:
    case Op::BazaarSearch:
    case Op::TraderDelItem:
    case Op::Barter:
    case Op::BuyerItems:
        handle_market(op, p);
        break;
    case Op::TributeInfo:
    case Op::SendGuildTributes:
        note_connecting_answer();
        [[fallthrough]];
    case Op::TributeUpdate:
    case Op::TributeTimer:
    case Op::TributePointUpdate:
    case Op::SelectTribute:
    case Op::OpenTributeMaster:
    case Op::TributeItem:
    case Op::TributeMoney:
    case Op::GuildSelectTribute:
    case Op::GuildSendActiveTributes:
    case Op::GuildTributeToggleReply:
    case Op::GuildTributeFavorAndTimer:
    case Op::GuildOptInOut:
    case Op::GuildTributeDonateItem:
    case Op::GuildTributeDonatePlat:
    case Op::OpenGuildTributeMaster:
    case Op::GuildModifyBenefits:
        handle_tribute(op, p);
        break;
    case Op::DzExpeditionInfo:
    case Op::DzExpeditionInvite:
    case Op::DzExpeditionLockoutTimers:
    case Op::DzMemberList:
    case Op::DzMemberListName:
    case Op::DzMemberListStatus:
    case Op::DzSetLeaderName:
    case Op::DzExpeditionEndsWarning:
    case Op::DzChooseZone:
    case Op::DzCompass:
        handle_dz(op, p);
        break;
    case Op::AdventureInfo:
    case Op::AdventureDetails:
    case Op::AdventureData:
    case Op::AdventureUpdate:
    case Op::AdventureFinish:
    case Op::AdventurePointsUpdate:
    case Op::AdventureStatsReply:
    case Op::AdventureLeaderboardReply:
        handle_adventure(op, p);
        break;
    case Op::GuildBank:
    case Op::GuildBankItemList:
        handle_guild_bank(op, p);
        break;
    case Op::Charm:
        // A charm lands (1) or breaks (0); sent to everyone near the pet, ours when the owner is us.
        if (auto c = decode_charm(p)) {
            auto it = world_.spawns.find(c->pet);
            if (it == world_.spawns.end()) break;
            if (c->on) {
                it->second.pet_owner_id = c->owner;
                group_.pet_owner_changed();
                note_pet_spawn(it->second);
            } else if (it->second.pet_owner_id == c->owner) {
                it->second.pet_owner_id = 0;
                group_.pet_owner_changed();
                forget_pet_spawn(c->pet);
            }
        }
        break;
    case Op::DisciplineUpdate:
        // Sent when a discipline is learned (at zone-in the profile carries the same list).
        if (auto d = decode_disciplines(p); d && profile_) profile_->disciplines = std::move(*d);
        break;
    case Op::Untargetable:
        if (auto u = decode_untargetable(p))
            if (auto it = world_.spawns.find(u->spawn); it != world_.spawns.end()) it->second.targetable = u->targetable;
        break;
    case Op::YellForHelp:
        // Sent to the players near the yeller; the line is this client's.
        if (auto id = decode_yell_for_help(p))
            if (auto it = world_.spawns.find(*id); it != world_.spawns.end())
                ui_message(std::format("{} yells for help!", game::display_name(it->second.name)));
        break;
    case Op::Weblink:
        // The case @0x4c5b5d hands the address to WebManager_CreateHtmlWnd (an in-game HTML window); the app opens it.
        // (at most kWebLinksKept between two takes: a headless box takes none)
        if (auto url = decode_weblink(p); url && web_links_.size() < kWebLinksKept)
            web_links_.push_back(std::move(*url));
        break;
    case Op::Marquee:
        // The case @0x4cb7f7: CTextOverlay::DisplayText(text, colour, priority, alpha, fade-in, fade-out, hold) and a
        // debug log. Nothing goes to chat.
        if (auto m = decode_marquee(p))
            text_overlay_.display(std::move(m->text), m->colour, m->priority, m->alpha, m->fade_in_ms, m->fade_out_ms,
                                  m->hold_ms, static_cast<std::uint32_t>(now_ms()));
        break;
    case Op::CameraEffect:
        // The case @0x4c6f73: the camera effect's Set(strength, duration) (game/camera_shake.h).
        if (auto c = decode_camera_effect(p))
            camera_shake_.set(c->intensity, c->duration_ms, static_cast<std::uint32_t>(now_ms()));
        break;
    case Op::Stun:
        // The case @0x4c7093: StunMe(duration, 0, 0, the lean byte) with a local character. EQEmu's UnStun sends a
        // duration of 0 too (a fear fading with Combat:EnableFearPathing off, a quest's UnStun): StunMe ignores it
        // while a stun runs, and makes it a 1000 ms stun otherwise.
        if (auto s = decode_stun(p)) stun_me(s->duration_ms, s->lean);
        break;
    case Op::ItemPreviewRequest:
        handle_item_preview(p);
        break;
    case Op::ItemRecastDelay:
        if (auto d = decode_item_recast_delay(p); d && profile_) {
            Item* item = valid_cast_item();
            if (item && static_cast<std::uint32_t>(item->effects[kEffectClick].recast_type()) != d->type) item = nullptr;
            // A teleport click can queue a zone change ahead of its recast packet. The linked type still
            // identifies the server's cooldown if the cast record has already been cleared during departure.
            const bool leaving = zone_change_pending_ || state_ == ConnectionState::Zoning;
            if (item || d->ignore_casting || (leaving && d->type < item_recast_timers_.size()))
                set_item_recast_timer(item, static_cast<std::int32_t>(d->delay_s), static_cast<std::int32_t>(d->type), true);
        }
        break;
    case Op::SharedTaskInvite:
        // CTaskManager_HandleSharedTaskInvite @0x4803b0: the invitation id kept (+0x19c64c AddPlayerID), eqstr 8934
        // with the inviter (+0x48) and the task (+8), Yes / No without a time limit.
        if (auto i = decode_shared_task_invite(p))
            ask(Confirmation{kConfirmSharedTask, files_->strings.format(8934, std::vector<std::string>{i->inviter, i->task}), {},
                             ItemSlot::invalid(), p});
        break;
    case Op::Translocate: {
        // Unanswered, the server waits (its own time limit applies). This client's questions (the original's dialogs
        // are not decoded).
        const auto offer = decode_translocate(p);
        if (!offer) break;
        std::string where = game::zone_long_name(offer->zone);
        if (where.empty()) where = std::format("zone {}", offer->zone);
        std::string text = std::format("{} offers to move you to {}. Go?", game::display_name(offer->caster), where);
        ask(Confirmation{kConfirmTranslocate, std::move(text), {}, ItemSlot::invalid(), p});
        break;
    }
    case Op::RezzRequest: {
        // Handle_OP_RezzRequest @0x4bead0: an offer for another character (+0x18, compared without case) is ignored.
        const auto offer = decode_rezz_request(p);
        if (!offer || !iequals(offer->your_name, character_)) break;
        if (respawn_spawn_deadline_ms_ || (respawn_ && respawn_chosen_)) break;
        clear_hover_rez();
        // A new server resurrection offer replaces the old one; queued dialogs must not answer superseded
        // corpse/spell data after the current offer has been accepted or the hover timeout has completed.
        discard_questions([](const Confirmation& c) { return c.id == kConfirmRezz; });

        // The question, with the caster's trimmed name: eqstr 9046 for an invalid or unknown spell, 3563 for a spell
        // with SPA 332 (summon to corpse), else 9047 with the spell's name and its Base[0] as a plain integer (no
        // check of its range or of the resurrection SPA). The text is quoted when the game folder lacks the string.
        const auto rezzer = game::display_name(offer->rezzer);
        const auto eq = [&](std::uint32_t id, std::string fallback, std::vector<std::string> args) {
            return files_->strings.has(id) ? files_->strings.format(id, args) : std::move(fallback);
        };
        std::string text;
        const auto* spell = spell_table_->get(offer->spell);
        if (!spell) {
            text = eq(9046, std::format("{} wants to RESURRECT you. Do you wish this?", rezzer), {rezzer});
        } else if (spell->has_effect(kSpaSummonToCorpse)) {
            text = eq(3563,
                      std::format("{} is attempting to return you to your corpse.  If you accept this, you will "
                                  "still be able to get a resurrection later.  Do you wish this?", rezzer),
                      {rezzer});
        } else {
            const std::string percent = std::to_string(spell->base[0]);
            text = eq(9047, std::format("{} wants to cast {} ({} percent) upon you. Do you wish this?", rezzer,
                                        spell->name, percent),
                      {rezzer, spell->name, percent});
        }
        // Then eqstr 4632 in chat colour 0x108, and ConfirmationDialog 0x67: Yes / No (flags 0xc), 300 s.
        chat(ChatEvent::Kind::System, eq(4632, "You have been offered a resurrection.", {}), 0, 0x108);
        Confirmation question{kConfirmRezz, std::move(text), {}, ItemSlot::invalid(), p};
        question.timeout_ms = 300000;
        ask(std::move(question));
        break;
    }
    case Op::FindPersonReply:
        path_reply(p);
        break;
    case Op::SendFindableNPCs:
        // Handle_OP_SendFindableNPCs: an addition (or a change) of the spawn, or its removal.
        if (auto n = decode_findable_npc(p)) {
            ++findable_npcs_revision_;
            if (n->remove) findable_npcs_.erase(n->spawn_id);
            else findable_npcs_[n->spawn_id] = std::move(*n);
        }
        break;
    case Op::LFGuild:
        if (auto v = decode_lfguild(p)) {
            if (v->player) lfguild_.player = std::move(*v->player);
            if (v->guild) lfguild_.guild = std::move(*v->guild);
            if (v->players) lfguild_.players = std::move(*v->players);
            if (v->guilds) lfguild_.guilds = std::move(*v->guilds);
        }
        break;
    case Op::PVPStats:
        if (auto v = decode_pvp_stats(p)) pvp_.stats = std::move(*v);
        break;
    case Op::PVPLeaderBoardReply:
        if (auto v = decode_pvp_leaderboard(p)) pvp_.leaderboard = std::move(*v);
        break;
    case Op::PVPLeaderBoardDetailsReply:
        handle_pvp_leaderboard_detail(p);
        break;
    case Op::PickZoneWindow:
        handle_zone_instance_list(p);
        break;
    case Op::CrystalCountUpdate:
        if (auto v = decode_crystal_counts(p)) {
            crystals_ = *v;
            crystal_reply_deadline_ms_ = 0;
        }
        break;
    case Op::VetRewardsAvaliable:
        if (auto v = decode_vet_rewards(p)) claims_.rewards = std::move(*v);
        break;
    case Op::VetClaimReply:
        if (auto v = decode_vet_claim_reply(p)) {
            // EQEmu sends no line with it; this client's.
            ui_message(v->claimed ? "Your reward has been claimed." : "That reward could not be claimed.");
            if (v->claimed) claims_refresh();
        }
        break;
    case Op::UpdateAura:
        if (auto v = decode_aura_update(p)) {
            auto same = [&](const AuraUpdate& a) { return a.spawn_id == v->spawn_id; };
            if (v->action == kAuraClear) auras_.clear();
            else if (v->action == kAuraRemove) std::erase_if(auras_, same);
            else if (v->action == kAuraAdd && std::none_of(auras_.begin(), auras_.end(), same)) auras_.push_back(std::move(*v));
        }
        break;
    case Op::AggroMeterTargetInfo:
        if (auto v = decode_aggro_target_info(p)) {
            // Updates carry changed percentages only. A target switch under an unchanged lock keeps the reading.
            const auto previous = aggro_.meter_id();
            aggro_.lock_id = v->lock_id;
            aggro_.target_id = v->target_id;
            if (previous != aggro_.meter_id()) aggro_.received = {};
        }
        break;
    case Op::AggroMeterUpdate:
        if (auto v = decode_aggro_update(p)) {
            if (v->secondary_id) aggro_.secondary_id = *v->secondary_id;
            for (auto [type, pct] : v->entries)
                if (type < kAggroTypes) {
                    aggro_.pct[type] = pct;
                    aggro_.received[type] = true;
                }
            if (!aggro_seen_) aggro_.window_open = aggro_seen_ = true;
        }
        break;
    case Op::RequestDuel:
    case Op::DuelAccept:
    case Op::InspectAnswer:
    case Op::ReadBook:
    case Op::Bandolier:
    case Op::Surname:
    case Op::OnLevelMessage:
    case Op::SendTitleList:
    case Op::SetTitleReply:
    case Op::NewTitlesAvailable:
    case Op::GMKill:
        handle_player(op, p);
        break;
    case Op::SpecialMesg:
        if (auto m = decode_special_message(p)) handle_special_message(*m);
        break;
    case Op::SimpleMessage:
        if (auto m = decode_simple_message(p)) chat(ChatEvent::Kind::System, files_->strings.format(m->string_id, {}), 0, m->color);
        break;
    case Op::FormattedMessage:
        if (auto m = decode_formatted_message(p)) {
            if (m->string_id == 1383) duel_decline_message(m->args); // EQEmu's DUEL_DECLINE
            auto full = files_->strings.format(m->string_id, m->args);
            std::optional<std::string> display;
            auto line = game::spell_message_hit_report(m->string_id, m->args);
            if (!line && m->string_id == 6688 && m->args.size() == 1)
                line = game::spell_text_hit_report(m->args[0], m->type);
            if (line) {
                auto mode = spell_hit_modes_[static_cast<std::size_t>(line->kind)];
                display = game::report_spell_hit_line(*line, full, mode);
            }
            chat(ChatEvent::Kind::System, std::move(full), 0, m->type, {}, std::move(display), true, false, m->string_id);
            if (m->string_id > 0x1d4 && m->string_id < 0x1d9) context_tip(0x1e); // msgTokenText: the faction tip
        }
        break;
    case Op::SendZonepoints:
        if (auto zp = decode_zone_points(p)) {
            zone_points_ = std::move(*zp);
            log::debug("{} zone points", zone_points_.size());
        } else {
            log::warn("could not decode OP_SendZonepoints ({} bytes)", p.data.size());
        }
        break;
    case Op::RequestClientZoneChange:
        // One request at a time: MoveToZone (@0x541710) blocks on the answer to its OP_ZoneChange
        // (RequestZoneChangeStatusBlocking), so a second request the server sends for the same move (a teleport
        // door's click is seen to send two) is never answered. Answering it is harmful: the server has already
        // taken the first and reads the second as unsolicited, and its SendZoneCancel puts the saved position
        // back where the click was, so the character arrives in the new zone at the old zone's x, y.
        if (zone_change_pending_ || state_ == ConnectionState::Zoning) {
            log::debug("ignoring OP_RequestClientZoneChange while a zone change is under way");
            break;
        }
        if (auto r = decode_request_client_zone_change(p)) {
            // CEverQuest::HandleWorldMessage @0x4d13cd: DoTeleportB(zone dword, +8, +0xc, z, heading, "", type,
            // +4, ...) when the zone's .s3d or .eqg exists (the zone is loaded here): a request for the zone the
            // player is in (#goto, a summon) moves the player without zoning; another zone goes on to MoveToZone.
            if (teleport_handler_) {
                game::TeleportBArgs a;
                a.zone = static_cast<std::int32_t>(static_cast<std::uint32_t>(r->zone_id) |
                                                   (static_cast<std::uint32_t>(r->instance_id) << 16));
                a.x = r->y; // world x is the server's y
                a.y = r->x;
                a.z = r->z;
                a.heading = r->heading;
                a.reason = static_cast<std::int32_t>(r->type);
                a.arg8 = static_cast<std::int32_t>(r->unknown004);
                a.arg9 = 0;
                teleport_handler_(a);
                break;
            }
            ZoneChange z;
            z.char_name = character_;
            z.zone_id = r->zone_id;
            z.instance_id = r->instance_id;
            z.x = r->x;
            z.y = r->y;
            z.z = r->z;
            z.zone_reason = r->type;
            start_zone_change(z);
        }
        break;
    case Op::ZoneChange:
        if (auto z = decode_zone_change(p)) {
            if (z->success == -1 && zone_change_pending_ && Clock::now() - zone_change_started_ < kZoneChangeRetryLimit) {
                zone_change_retry_at_ = Clock::now() + kZoneChangeRetryDelay;
                break;
            }
            zone_change_pending_ = false;
            vehicle_transfer_pending_ = false;
            zone_change_retry_at_ = {};
            if (z->success == 1 && state_ == ConnectionState::Zoning) {
                // A second answer (seen live after a zone-line request) must
                // not open a second world session: the server then sees two
                // zone connections and drops the character as link-dead.
                log::debug("ignoring a repeated OP_ZoneChange answer");
            } else if (z->success == 1) {
                // MoveToZone @0x541710: OP_DeleteSpawn with our id, then WaitForWorldDisconnect until the zone drops
                // the link (EQEmu's Handle_OP_DeleteSpawn does); then back in through world (zoning = 1).
                chat(ChatEvent::Kind::System, "Zoning...");
                send_zone(encode_delete_own_spawn(world_.player_id));
                // EQEmu closes the zone link on this spawn's delete; the world leg waits for that. Now, not after the
                // hold.
                hand_over(zone_session_.get());
                // A camp under way ends here, silently: the next zone's EnterZone runs ResetClientStateForZone(1)
                // @0x5319f0, which clears the camp's time (0xddf8a0) and its kind (0xdd2664). Nothing reads them
                // while zoning (a link death then is not in game).
                camp_started_ = {};
                camp_kind_ = 0;
                camp_token_ = 0;
                camp_disconnect_expected_ = false;
                large_dialog_.reset();
                pause_server_management_for_zone();
                state_ = ConnectionState::Zoning;
                leave_resume_zone_in(); // the zone being left: nothing to resume into
                if (!zone_client_messages_) zone_client_messages_.emplace();
                reset_fellowship(true);
                reset_guild_banner();
                reset_achievements();
                reset_rewards();
                status_ = "Leaving the zone";
                zone_exit_ = ZoneExit::Zoning;
                zone_exit_deadline_ = Clock::now() + kZoneDropWait;
                announce_zone(z->zone_id);
            } else if (z->success < 0) {
                chat(ChatEvent::Kind::System, "You can't go there right now.");
            }
        }
        break;
    default:
        log::debug("zone: {} ({} bytes)", op_name(op), p.data.size());
        break;
    }
}

std::optional<std::string> GameConnection::take_zone_to_load() {
    if (server_files_ && !server_files_->finished()) return std::nullopt;
    auto z = std::move(zone_to_load_);
    zone_to_load_.reset();
    return z;
}

std::optional<std::string> GameConnection::take_announced_zone() {
    return std::exchange(announced_zone_, std::nullopt);
}

void GameConnection::announce_zone(std::uint32_t zone_id) {
    call_off_zone();
    if (observing_) return; // a box's copy: the box's own process zones, this one loads what it shows
    auto name = game::zone_short_name(zone_id);
    if (!is_zone_short_name(name)) return; // unknown here, or a server's row that is no file name
    announced_zone_ = std::move(name);
    zone_announced_ = true;
}

void GameConnection::call_off_zone() {
    announced_zone_.reset();
    zone_announced_ = false;
}

void GameConnection::set_combat_report_range(float range) {
    combat_report_range_ = std::isfinite(range) && range > 0.0f ? range : 0.0f;
}

bool GameConnection::hit_reported(std::uint32_t target, std::uint32_t source) const {
    // Handle_OP_Damage reports no hit between others more than 75 units away (@0x4b5a8a). Hailstone extension:
    // combat.report_range replaces the 75 when set.
    const std::uint32_t me = world_.player_id;
    if (target == me || source == me) return true;
    auto t = world_.spawns.find(target);
    auto m = world_.spawns.find(me);
    return t != world_.spawns.end() && m != world_.spawns.end() &&
           glm::distance(t->second.position, m->second.position) <= (combat_report_range_ > 0.0f ? combat_report_range_ : kRof2HitReportRange);
}

void GameConnection::report_successful_hit(const CombatDamage& d, bool reported) {
    const std::uint32_t me = world_.player_id;
    auto spawn = [&](std::uint32_t id) -> game::Spawn* {
        auto it = world_.spawns.find(id);
        return it == world_.spawns.end() ? nullptr : &it->second;
    };
    if (d.type == 231) {
        // A spell hit: ReportSuccessfulHit's spell branch.
        if (const auto* sp = spell_table_->get(d.spell_id))
            if (auto full = game::spell_hit_message(files_->strings, world_, *sp, d.target, d.damage)) {
                std::optional<std::string> display;
                if (auto line = game::spell_damage_hit_report(world_, *sp, d.target, d.damage)) {
                    auto mode = spell_hit_modes_[static_cast<std::size_t>(line->kind)];
                    display = game::report_spell_hit_line(*line, *full, mode);
                }
                chat(ChatEvent::Kind::Spell, std::move(*full), 0, 0, {}, std::move(display));
            }
    } else if (game::is_environment_hit(d.type)) {
        // The environmental branch (game/combat.h environment_hit): its line, fall_hit, and the victim's Hit1..4
        // when there is damage (the shared tail @0x5311ee; no FlshHit for these types).
        if (const game::Spawn* t = spawn(d.target)) {
            game::EnvHitInput in;
            in.type = d.type;
            in.damage = d.damage;
            in.on_me = d.target == me;
            in.victim = game::display_name(t->name);
            in.spell = d.spell_id;
            in.zone_id = static_cast<std::int32_t>(zone_id());
            in.filter_mode = chat_filters_.mode(0x11);
            in.show_damage = environment_damage_amounts_;
            game::EnvHit e = game::environment_hit(files_->strings, in);
            if (e.fall_hit_sound) {
                SoundCue c;
                c.kind = SoundCue::Kind::SpawnWave;
                c.target = d.target;
                c.spell = game::kSoundFallHurt;
                presentation_.sound_cues.push_back(c);
            }
            if (reported && !e.text.empty()) chat(ChatEvent::Kind::Combat, e.text, 0, e.color);
            if (d.damage > 0 && !t->is_corpse) {
                SoundCue c;
                c.kind = SoundCue::Kind::Hit;
                c.target = d.target;
                c.source = d.source;
                c.damage = d.damage;
                c.environment = true;
                presentation_.sound_cues.push_back(c);
            }
        }
    } else {
        if (auto r = game::damage_report(files_->strings, world_, d.target, d.source, d.type, d.damage, d.special)) {
            report_hit(*r, d.source, reported);
            last_hit_ = {d.target, d.source, d.damage, Clock::now()};
        }
        melee_sound(d.target, d.source, d.damage);
        // ReportSuccessfulHit hands a landed melee hit to the victim's PlayerZoneClient::IWasHit @0x5a07b0, which
        // acts only on a spawn with a character: the local player.
        if (const game::Spawn* t = d.target == me && d.type < 231 && d.damage > 0 ? spawn(me) : nullptr) {
            melee_hit_ends_hiding();
            // The push (game/combat.h melee_push) goes on the player's own speeds; the movement takes it as it takes
            // a spell's push. Riding, the movement's body is the mount, which IWasHit never pushes, and nothing
            // shows the rider's own speeds moving it while seated (docs/unknowns.md): nothing is pushed.
            if (!mount_id())
                if (auto push = game::melee_push(d.type, d.damage, d.force, d.hit_heading, d.hit_pitch, t->stand_state)) {
                    landing_.velocity_change += *push;
                    // The position sample (reason 7) only while the player is pinstControlledPlayer: not at a
                    // boat's helm or behind an Eye.
                    if (!controlled_boat_ && !world_.eye_id) record_position_sample(7);
                }
        }
    }
    // ReportSuccessfulHit's animation on the target (game/combat.h hit_animation).
    if (auto* t = spawn(d.target)) {
        game::HitAnimInput h;
        h.type = d.type;
        h.damage = d.damage;
        h.target_alive = !t->is_corpse;
        h.target_stand_state = t->stand_state;
        h.local_stand_state = static_cast<std::uint8_t>(pstatus_.stand_state);
        // Only the local player's maximum HP is known; another's fall plays D03 as in RoF2.
        h.fall_by_damage = fall_reaction_by_damage_;
        if (d.target == me) h.target_max_hp = own_hp().max;
        if (d.type == 231)
            if (const auto* sp = spell_table_->get(d.spell_id)) {
                h.spell_target_anim = sp->target_anim;
                h.spell_detrimental = !sp->beneficial();
            }
        if (auto anim = game::hit_animation(h)) {
            t->action = *anim;
            t->action_speed = 10;
            ++t->action_seq;
        }
        // The tail's landed-hit half (@0x5311ee, game/combat.h hit_landed), for every hit type.
        if (game::hit_landed(h)) {
            // ReportSuccessfulHit's blood branch: only the local attacker's sharp-weapon skills. The renderer
            // checks the target's BLD_DAG attachment and sprite; other hits never invent an attachment.
            if (d.source == me && (d.type <= 3 || d.type == 8 || d.type == 10 || d.type == 36 || d.type == 77) &&
                presentation_.blood_spurts.size() < 128)
                presentation_.blood_spurts.push_back(d.target);
            if (d.target == me) {
                // The spell book closes (its Deactivate: OnShow stands a player it sat down), then a kneeling or
                // sitting player stands, and a mounted one too (unk_SetStandState(100)).
                if (spell_book_open_) spell_book_closed_by_game(true);
                if (pstatus_.stand_state == kStandLooting || pstatus_.stand_state == kStandSitting)
                    set_stand_state(kStandStanding);
                if (mount_id()) set_stand_state(kStandStanding);
            }
            // Hit1..4: the melee and environmental branches above queue theirs (game::hit_sounds); a detrimental
            // spell's plays here, without the melee branch's 0x93 / 0x94.
            if (d.type == 231) {
                SoundCue c;
                c.kind = SoundCue::Kind::Hit;
                c.target = d.target;
                c.source = d.source;
                c.damage = d.damage;
                c.environment = true;
                presentation_.sound_cues.push_back(c);
            }
        }
    }
}

void GameConnection::melee_sound(std::uint32_t target, std::uint32_t source, std::int32_t damage) {
    if (!hit_reported(target, source)) return;
    SoundCue c;
    c.kind = SoundCue::Kind::Hit;
    c.target = target;
    c.source = source;
    c.damage = damage;
    presentation_.sound_cues.push_back(c);
}

void GameConnection::let_presentation_go() {
    // Cleared, not freed: a box in a fight queues cues every update, and the capacity is used again.
    Presentation& p = presentation_;
    p.sound_cues.clear();
    p.effect_cues.clear();
    p.level_effect_cues.clear();
    p.weather.clear();
    p.environment_emitters.clear();
    p.local_animation_offers.clear();
    p.effect_packets.clear();
    p.blood_spurts.clear();
    p.missiles.clear();
    for (auto& d : doors_) d.sound_states.clear();
}

void GameConnection::set_presentation(bool on) {
    presenting_ = on;
    if (!on) let_presentation_go();
}

std::vector<SoundCue> GameConnection::take_sound_cues() {
    for (auto& d : doors_) {
        for (std::uint8_t st : d.sound_states) {
            SoundCue c;
            c.kind = SoundCue::Kind::Door;
            c.door_type = d.type;
            c.door_state = st;
            c.position = d.world_position();
            presentation_.sound_cues.push_back(c);
        }
        d.sound_states.clear();
    }
    std::vector<SoundCue> out;
    out.swap(presentation_.sound_cues);
    return out;
}

std::optional<ChatEvent> GameConnection::poll_chat() {
    if (skipped_chat_events_) {
        // Report the gap once, ahead of the retained lines. Never enqueue the report into the full queue.
        ChatEvent notice;
        const auto skipped = std::exchange(skipped_chat_events_, 0);
        notice.text = std::format("Chat was busy. Skipped {} message{}.", skipped, skipped == 1 ? "" : "s");
        notice.unfiltered = true;
        return notice;
    }
    if (chat_.empty()) return std::nullopt;
    queued_chat_bytes_ -= chat_event_bytes(chat_.front());
    ChatEvent e = std::move(chat_.front());
    chat_.pop_front();
    return e;
}

void GameConnection::set_player_motion(const glm::vec3& position, float heading, const glm::vec3& velocity,
                                       bool moving) {
    // During hover the player ID belongs to the corpse; local physics must not move its server-owned pose.
    if (pstatus_.dead) return;
    // Against the place last sent, not last frame's: at a high frame rate a slow walk (sneaking, snared) moves less
    // than 0.01 a frame and would never be reported.
    if (glm::distance(position, last_sent_position_) > 0.01f || moving != moving_) motion_dirty_ = true;
    float dh = std::abs(heading - last_sent_heading_);
    if (std::min(dh, 512.0f - dh) >= 2.0f) motion_dirty_ = true;
    // PlayerAnimation_SelectMovementAnim (run when 0x4afe60 finds the player moving: squared speed 0.01 or
    // more) deactivates an open spell book unless the horizontal speed is below 0.001 on both axes.
    if (spell_book_open_ && glm::dot(velocity, velocity) >= 0.01f &&
        (std::abs(velocity.x) >= 0.001f || std::abs(velocity.y) >= 0.001f))
        spell_book_closed_by_game(true);
    position_ = position;
    heading_ = heading;
    velocity_ = velocity;
    moving_ = moving;
    // A rider never stands up to move. Catch even a short ride between two camp ticks.
    if (state_ == ConnectionState::Camping && riding_in_motion()) cancel_camp(12290);
    if (auto it = world_.spawns.find(world_.player_id); it != world_.spawns.end()) {
        it->second.position = position;
        it->second.heading = heading;
    }
}

void GameConnection::send_position(bool force, glm::vec3 position, bool reliable) {
    // A dead player's spawn is a corpse now; nothing to report until the re-zone.
    if (!zone_session_ || world_.player_id == 0 || pstatus_.dead) return;
    if (server_motion_correction_ && server_motion_correction_->position) return;
    reconcile_eye_control();
    send_eye_position(force);
    const auto now = options_.session.clock ? options_.session.clock() : Clock::now();
    const auto interval = motion_dirty_ ? kPositionInterval : kStationaryPositionInterval;
    // PackPlayerPositionUpdate @0x4dd360: the animation field is SpeedRun (+0x7c, clamped to -12.8..12.7) x 40,
    // truncated (__ftol2_sse); other clients unpack it x 0.025 as the spawn's SpeedRun (its walk / run animation).
    // A ridden mount's (the controlled spawn's) goes out under the rider's id (DoMainLoop @0x53e28b).
    // While the Eye has the controls, SpeedRun belongs to its frame. The passive player has no run speed.
    // Sending the Eye's speed under the player's ID makes observers extrapolate movement for the caster.
    const float speed_run = std::clamp(world_.eye_id ? 0.0f : speed_run_, -12.8f, 12.7f);
    const auto animation = static_cast<std::int32_t>(speed_run * 40.0f);
    // A deliberate change (set_send_stop_at_once): a stop is not held for the interval.
    const bool stopped = send_stop_at_once_ && animation == 0 && last_sent_animation_ != 0;
    if (!force && !stopped && now - last_position_send_ < interval) return;
    // DoMainLoop: the sequence is the position tracker's sample count, then sample 2 is recorded.
    ClientPositionUpdate u;
    u.sequence = position_tracker_.sequence();
    record_position_sample(game::kPositionUpdate, &position);
    u.spawn_id = static_cast<std::uint16_t>(world_.player_id);
    glm::vec3 world_p = position, world_v = velocity_;
    float heading = heading_;
    // Standing on a vehicle: the physics block in the vehicle's frame (Vehicle_ToLocal) and the vehicle's id
    // (PackPlayerPositionUpdateOnVehicle; the server adds the vehicle's position and heading back). The frame is the
    // boat as it is drawn, the deck the player stands on (game/boats.h): the place on it is what the server needs.
    if (auto veh = standing_on_ ? world_.spawns.find(standing_on_) : world_.spawns.end(); veh != world_.spawns.end()) {
        const game::Spawn& vs = veh->second;
        const game::BoatPose deck = game::drawn_pose(vs);
        game::mechanics::VehicleBody b{world_p.x, world_p.y, world_p.z, world_v.x, world_v.y, world_v.z, heading, 0.0f};
        game::mechanics::vehicle_to_local({deck.position.x, deck.position.y, deck.position.z, deck.heading, 0.0f}, b);
        world_p = glm::vec3(b.x, b.y, b.z);
        world_v = glm::vec3(b.speed_x, b.speed_y, b.speed_z);
        heading = b.heading;
        u.vehicle_id = static_cast<std::uint16_t>(vs.id);
    }
    glm::vec3 p = game::world_to_server(world_p);
    glm::vec3 v = game::world_to_server(world_v);
    u.motion.x = p.x;
    u.motion.y = p.y;
    u.motion.z = p.z;
    u.motion.heading = heading;
    u.motion.delta_x = v.x;
    u.motion.delta_y = v.y;
    u.motion.delta_z = v.z;
    u.motion.animation = animation;
    send_zone(encode(u), reliable);
    // The same deliberate change: the stop leaves now, not after the multi-buffer's 150 ms hold, or other clients
    // still see the player run on past it for that long.
    if (stopped && zone_session_) zone_session_->flush_held();
    last_sent_animation_ = animation;
    last_position_send_ = now;
    last_sent_position_ = position;
    last_sent_heading_ = heading_;
    motion_dirty_ = false;
}

void GameConnection::acquire_eye_control() {
    if (!in_zone_before_exit() || pstatus_.dead || own_effect_with(67) < 0) return;
    if (!game::take_eye_control(world_, game::find_eye_summon(world_))) return;
    // SetViewActor @0x48f030 acknowledges the remote view with its ID (0 restores the local view). Stock EQEmu
    // ignores this message, but it is still part of the original client's view transition.
    ByteWriter ack;
    ack.le(world_.view_id);
    send_zone(AppPacket(to_wire(Op::AckPacket), ack.take()));
    eye_motion_dirty_ = true;
    moving_ = false;
    motion_dirty_ = true;
}

void GameConnection::release_eye_control(bool remove_effect) {
    if (!world_.eye_id) return;
    if (remove_effect)
        if (int slot = own_effect_with(67); slot >= 0) {
            send_zone(encode_buff_remove_request(static_cast<std::uint32_t>(slot), world_.player_id));
            spells_.buffs[static_cast<std::size_t>(slot)] = {};
        }
    if (!game::release_eye_control(world_)) return;
    // A position report can run before the next movement frame supplies the restored body's SpeedRun.
    speed_run_ = 0.0f;
    eye_motion_dirty_ = false;
    last_eye_position_send_ = {};
    ByteWriter ack;
    ack.le<std::uint32_t>(0);
    send_zone(AppPacket(to_wire(Op::AckPacket), ack.take()));
}

void GameConnection::reconcile_eye_control() {
    if (!world_.eye_id) return;
    // The held Eye stays held while its spawn lives under the Eye's name; the ambiguity search is only for taking
    // control. Re-running it here let another player's same-prefix Eye retire ours (and remove our buff).
    const bool retired = !game::is_own_eye(world_, world_.eye_id);
    if (pstatus_.dead || retired || own_effect_with(67) < 0) release_eye_control(retired || pstatus_.dead);
}

void GameConnection::send_eye_position(bool force) {
    const auto eye = world_.spawns.find(world_.eye_id);
    if (eye == world_.spawns.end() || !zone_session_) return;
    const auto now = Clock::now();
    if (!force && (!eye_motion_dirty_ || now - last_eye_position_send_ < kPositionInterval)) return;
    const game::Spawn& spawn = eye->second;
    ClientPositionUpdate u;
    u.sequence = position_tracker_.sequence();
    u.spawn_id = static_cast<std::uint16_t>(spawn.id);
    const auto p = game::world_to_server(spawn.position);
    const auto v = game::world_to_server(spawn.velocity);
    u.motion.x = p.x;
    u.motion.y = p.y;
    u.motion.z = p.z;
    u.motion.heading = spawn.heading;
    u.motion.delta_x = v.x;
    u.motion.delta_y = v.y;
    u.motion.delta_z = v.z;
    u.motion.animation = static_cast<std::int32_t>(std::clamp(spawn.speed_run, -12.8f, 12.7f) * 40.0f);
    send_zone(encode(u), false);
    last_eye_position_send_ = now;
    eye_motion_dirty_ = false;
}

void GameConnection::leave_zone_dropped() {
    reset_server_movement();
    reset_staff_tools();
    reset_neighborhood_polls();
    close_zone_instance_picker();
    close_pvp_leaderboard_detail();
    spell_requirements_.reset();
    reset_item_transactions();
    reset_inventory_reconcile();
    reset_commerce_compat();
    close_race_change();
    race_change_.pending = false;
    discard_questions([](const Confirmation& c) {
        return c.id == kConfirmCharacterNameApproval || c.id == kConfirmNameChangeApproval;
    });
    clear_zone_environment();
    reset_achievements();
    reset_rewards();
    spell_id_limit_ = game::kRof2StockMaxSpellId;
    // The zone has dropped the link (or was closed after the wait).
    ZoneExit exit = std::exchange(zone_exit_, ZoneExit::None);
    camp_token_ = 0;
    camp_disconnect_expected_ = false;
    large_dialog_.reset();
    if (exit == ZoneExit::Zoning) {
        connect_world(true);
    } else if (state_ != ConnectionState::Disconnected) {
        // DoMainLoop's exit: 0x1e6 back to character select, or 0x1e5 for /camp desk and /camp server.
        // ProcessGame's "Cleaning up groups." for those exits: in a raid, CRaid::SetTargetRaidPlayer(0) then
        // RemoveRaidMember (our own leave, sent to the link the zone has already dropped), then ResetRaid.
        if (raid_.active) raid_.target.clear();
        raid_.clear();
        raid_.inviter.clear(); // ResetRaid's state 1 ends an invitation too
        reset_fellowship();
        capture_bank();
        state_ = ConnectionState::Disconnected;
        error_ = "Camped out.";
        camped_out_ = camp_kind_;
    }
}

void GameConnection::start_zone_change(const ZoneChange& request) {
    vehicle_transfer_pending_ = false;
    if (respawn_ || respawn_spawn_deadline_ms_) {
        clear_hover_rez();
        discard_questions([](const Confirmation& c) { return c.id == kConfirmRezz; });
    }
    send_zone(encode(request));
    // The zone answers only once it has this (and the position report before it): the link gives both now.
    hand_over(zone_session_.get());
    zone_change_request_ = request;
    zone_change_pending_ = true;
    zone_change_started_ = zone_change_sent_ = Clock::now();
    zone_change_retry_at_ = {};
}

bool GameConnection::request_zone_change(std::uint16_t zone_id, std::uint16_t instance_id, const glm::vec3& target) {
    if (!in_zone_before_exit() || zone_change_pending_ || !zone_session_) return false;
    // The server picks the zone point nearest to the last reported position,
    // so report where we are first (DoTeleportB sends OP_ClientUpdate first).
    send_zone_line_position(position_);
    ZoneChange z;
    z.char_name = character_;
    z.zone_id = zone_id;
    z.instance_id = instance_id;
    glm::vec3 s = game::world_to_server(target);
    z.x = s.x;
    z.y = s.y;
    z.z = s.z;
    z.zone_reason = 0;
    start_zone_change(z);
    log::info("zone change requested: zone {} instance {} target server ({:.1f}, {:.1f}, {:.1f})", zone_id,
              instance_id, s.x, s.y, s.z);
    return true;
}

void GameConnection::simulate_link_loss() {
    log::info("testing: the links go silent");
    // A zone resume's attempts go nowhere either: the network is gone.
    zone_blackout_until_ = (options_.session.clock ? options_.session.clock() : std::chrono::steady_clock::now()) +
                           std::chrono::hours(24);
    if (zone_session_) zone_session_->simulate_link_loss();
    if (world_session_) world_session_->simulate_link_loss();
}

bool GameConnection::simulate_zone_silence(std::chrono::milliseconds duration) {
    if (!zone_session_) return false;
    log::info("testing: the zone link drops what arrives for {} ms", duration.count());
    zone_session_->simulate_silence(duration);
    return true;
}

bool GameConnection::simulate_zone_blackout(std::chrono::milliseconds duration) {
    if (!zone_session_) return false;
    log::info("testing: the zone link drops everything for {} ms", duration.count());
    zone_session_->simulate_blackout(duration);
    // A zone resume's attempts are blacked out too, from their first SessionRequest (SessionOptions::testing_blackout).
    zone_blackout_until_ =
        (options_.session.clock ? options_.session.clock() : std::chrono::steady_clock::now()) + duration;
    return true;
}

std::optional<Session::Rebind> GameConnection::simulate_zone_rebind() {
    return zone_session_ ? zone_session_->simulate_rebind() : std::nullopt;
}

void GameConnection::disconnect() {
    cancel_local_fling();
    call_off_zone();
    spell_table_ = file_spell_table_;
    ++content_revision_;
    reset_content_feed();
    reset_resume();
    regen_divisors_.reset();
    pstatus_.berserk = false;
    reset_server_movement();
    reset_vehicle_session();
    vehicle_transfer_name_.clear();
    reset_staff_tools();
    reset_neighborhood_polls();
    close_zone_instance_picker();
    close_pvp_leaderboard_detail();
    spell_requirements_.reset();
    reset_item_transactions();
    reset_inventory_reconcile();
    reset_commerce_compat();
    crystals_.reset();
    clear_chat_copy();
    reset_identity_for_character();
    clear_zone_environment();
    first_use_alerts_.clear();
    polls_.clear();
    eligible_poll_ids_.clear();
    server_window_requests_.clear();
    close_server_management();
    pending_armor_dye_.reset();
    group_vitals_offered_ = false;
    clear_group_vitals();
    reset_ping_relay();
    close_evolving_transfer();
    reset_fellowship();
    capture_bank();
    reset_achievements();
    reset_rewards();
    respawn_.reset();
    clear_hover_rez();
    respawn_spawn_deadline_ms_.reset();
    respawn_placement_.reset();
    reset_tribute_donations();
    reset_tribute_bonuses();
    reset_guild_permissions(kTributeNone);
    release_eye_control();
    presentation_.blood_spurts.clear();
    world_drop_pending_ = false;
    pending_zone_assignment_.reset();
    world_entry_request_.reset();
    account_session_kick_.reset();
    last_session_input_ms_.reset();
    idle_status_sent_ = false;
    zone_exit_ = ZoneExit::None;
    camp_token_ = 0;
    camp_disconnect_expected_ = false;
    large_dialog_.reset();
    if (chat_server_) chat_server_->disconnect();
    if (zone_session_) zone_session_->disconnect();
    if (world_session_) world_session_->disconnect();
    // Let the disconnects go out.
    for (int i = 0; i < 5; ++i) {
        if (zone_session_) zone_session_->update();
        if (world_session_) world_session_->update();
    }
    zone_session_.reset();
    world_session_.reset();
    discard_questions(); // nothing is left to answer them to
    spell_id_limit_ = game::kRof2StockMaxSpellId;
    if (state_ != ConnectionState::Disconnected) state_ = ConnectionState::Disconnected;
}

void GameConnection::clear_zone_environment() {
    presentation_.weather.clear();
    zone_weather_.reset();
    environment_overrides_.reset();
    presentation_.environment_emitters.clear();
    zone_mp3_.reset();
    zone_post_effects_ = {};
    welcome_screen_url_.clear();
    std::erase_if(presentation_.sound_cues, [](const SoundCue& cue) { return cue.kind == SoundCue::Kind::PositionalWave; });
}

// ---------------------------------------------------------------- combat

void GameConnection::set_target(std::uint32_t spawn_id) {
    if (!update_target(spawn_id)) return;
    // Group disband on EQEmu reads the server's target, including during a camp countdown.
    if (in_zone_before_exit()) send_zone(encode_target(false, spawn_id));
}

bool GameConnection::update_target(std::uint32_t spawn_id) {
    if (spawn_id == world_.target_id) return false;
    world_.target_id = spawn_id;
    ++target_revision_;
    core::ui_revision::bump(core::ui_revision::Source::Game);
    // CTargetWnd::OnProcessFrame on a new target: the selected group member is its slot (-1 when it is no member
    // or there is no group).
    if (spawn_id) {
        group_member_targeted_ = -1;
        if (group_.active) {
            for (std::size_t i = 0; i < group_.slots.size(); ++i) {
                const auto* member = group_member_spawn(group_.slots[i]);
                if (!member || member->id != spawn_id || member->is_corpse) continue;
                group_member_targeted_ = static_cast<int>(i);
                break;
            }
        }
    }
    return true;
}

bool GameConnection::request_target_of_target() {
    if (!in_zone_before_exit() || !world_.target_id || !target_of_target_ ||
        !world_.spawns.contains(target_of_target_)) return false;
    // RoF2's path: CGaugeWnd's left-button-up @0x66f920 (the target-of-target gauge, EQType 27) calls
    // Send_OP_TargetCommand_00761690, whose case 0x1b (@0x761827) asks the server whether this spawn can be targeted.
    return send_zone(encode_target(true, target_of_target_));
}

void GameConnection::target_by_name(const std::string& name) {
    if (name.empty()) {
        chat(ChatEvent::Kind::System, "Usage: /target NAME");
        return;
    }
    // Nearest spawn whose name starts with the text (case-insensitive).
    auto lower = [](std::string v) {
        for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return v;
    };
    std::string want = lower(name);
    std::uint32_t best = 0;
    float best_d = 1e30f;
    for (const auto& [id, sp] : world_.spawns) {
        if (lower(game::display_name(sp.name)).rfind(want, 0) != 0 && lower(sp.name).rfind(want, 0) != 0) continue;
        float d = glm::distance(sp.position, position_);
        if (d < best_d) {
            best_d = d;
            best = id;
        }
    }
    if (best) set_target(best);
    else chat(ChatEvent::Kind::System, "There is no '" + name + "' here."); // the original's text is not known
}

void GameConnection::set_auto_attack(bool on) {
    auto_attack_ = on;
    if (!on) attack_held_for_xtarget_ = false;
    if (on == sent_auto_attack_ || !in_zone_before_exit()) return;
    // A zone resume's gap refuses it before the client shows it (client-resume.md 12).
    if (resume_gap_refuses(Op::AutoAttack)) {
        auto_attack_ = sent_auto_attack_;
        return;
    }
    // DoPassageOfTime sends both whenever __Attack differs from the last sent value.
    send_zone(encode_auto_attack(false, on));
    send_zone(encode_auto_attack(true, on));
    sent_auto_attack_ = on;
}

void GameConnection::set_auto_fire(bool on) {
    // SetAutoRangeAttack @0x520b40.
    const bool changed = auto_fire_ != on;
    auto_fire_ = on;
    if (attack_locked_) auto_attack_ = auto_fire_ = false; // 0xddf70c clears both flags (+0x83f92 as a word)
    if (changed) system(auto_fire_ ? 278 : 279, {}, 0xd); // Auto fire on. / Auto fire off.
    // DoPassageOfTime sends OP_AutoFire (and the attack pair) when the flags differ from the last sent copies.
    if (!in_zone_before_exit()) return;
    if (auto_fire_ != sent_auto_fire_) {
        send_zone(encode_auto_fire(auto_fire_));
        sent_auto_fire_ = auto_fire_;
    }
    if (auto_attack_ != sent_auto_attack_) set_auto_attack(auto_attack_);
}

void GameConnection::autofire_command() {
    // cmd_autofire @0x4fb9b0.
    if (!in_zone_before_exit()) return;
    if (!world_.target_id) {
        system(12697, {}, 0x12f); // You must first click on the being you wish to attack!
        return;
    }
    if (auto_fire_) {
        set_auto_fire(false);
        return;
    }
    set_auto_attack(false);
    set_auto_fire(true);
}

void GameConnection::play_animation(std::uint32_t spawn_id, AnimationType action) {
    play_animation(spawn_id, static_cast<std::uint8_t>(action));
}

void GameConnection::play_animation(std::uint32_t spawn_id, std::uint8_t action) {
    auto it = world_.spawns.find(spawn_id);
    if (it == world_.spawns.end()) return;
    it->second.action = action;
    it->second.action_speed = 10;
    ++it->second.action_seq;
}

bool GameConnection::allowed_to_attack(std::uint32_t target, std::int32_t spell) const {
    game::AttackCheckInput in;
    in.world = &world_;
    in.spells = spell_table_.get();
    in.target_id = target;
    in.spell = spell;
    in.my_level = static_cast<std::uint8_t>(pstatus_.level);
    in.zone = static_cast<std::uint32_t>(zone_id()) | (static_cast<std::uint32_t>(zone_instance()) << 16);
    in.rules.pvp_rules = pvp_rules_;
    // The duel globals AllowedToAttack reads: 0xddf7ec (the fight is on) and 0xddf7e4 (the opponent).
    in.rules.dueling = duel_.active;
    in.rules.duel_target_id = duel_.challenged;
    in.self_or_group_member = [this](const std::string& name) { return group_.has_member(name); };
    return game::allowed_to_attack(in);
}

bool GameConnection::toggle_auto_attack() {
    if (!in_zone_before_exit() || pstatus_.dead) return false;
    auto say = [&](std::uint32_t id) { chat(ChatEvent::Kind::System, files_->strings.format(id, {})); };
    // __ExecuteCmd case 10 (AUTOPRIM).
    if (pstatus_.stand_state == 100) {
        if (!auto_attack_ && world_.target_id == world_.player_id && world_.player_id) {
            say(12696); // Try attacking someone other than yourself...
            return false;
        }
    } else if (!auto_attack_) {
        say(pstatus_.stand_state == 102 ? 12368 : 12369); // You must be standing to attack!
        return false;
    }
    set_auto_attack(!auto_attack_);
    say(auto_attack_ ? 12370 : 12371); // Auto attack is on. / off.
    return auto_attack_ && face_on_attack_;
}

void GameConnection::attack_command(const std::string& args) {
    // Cmd_attack @0x4e8c70: "off" stops, "on" or a toggle while not attacking
    // starts (not on ourselves), a toggle while attacking stops. No message.
    if (!in_zone_before_exit() || pstatus_.dead) return;
    // With auto fire on, both stop.
    if (auto_fire_) {
        set_auto_attack(false);
        set_auto_fire(false);
        return;
    }
    bool off = args == "off", on = args == "on";
    if (off || (!on && auto_attack_)) {
        set_auto_attack(false);
        return;
    }
    if (world_.target_id == world_.player_id && world_.player_id) {
        chat(ChatEvent::Kind::System, files_->strings.format(12696, {}));
        return;
    }
    set_auto_attack(true);
}

void GameConnection::consider() {
    consider(world_.target_id);
}

void GameConnection::consider(std::uint32_t spawn_id) {
    if (!in_zone_before_exit()) return;
    auto it = world_.spawns.find(spawn_id);
    // Cmd_consider @0x4df830 prints its lines with dsp_chat_2 (colour 0x111, the default). With no target it is
    // 13063 "Consider whom?"; 12240 "Consider who?" is the reply handler's (CEverQuest::Consider @0x5239a0).
    if (it == world_.spawns.end()) {
        chat(ChatEvent::Kind::System, files_->strings.format(13063, {}));
        return;
    }
    // A living target (spawn type below 2) whose PlayerClient vftable slot +0x50 (PlayerClient_IsVehicleRace
    // @0x59e530: the race table's vehicle flag, ships and boats) is set gets 13064 "You can't consider that." and
    // no packet.
    if (!it->second.is_corpse && game::is_vehicle_race(it->second.race, it->second.gender)) {
        chat(ChatEvent::Kind::System, files_->strings.format(13064, {}));
        return;
    }
    Consider c;
    c.player_id = world_.player_id;
    c.target_id = spawn_id;
    // Cmd_consider @0x4df830: spawn type 2 and up (a corpse) sends OP_ConsiderCorpse with the same 20 bytes and no
    // consider tip; the server answers in chat (decay, and a player corpse's resurrection time).
    const auto op = it->second.is_corpse ? Op::ConsiderCorpse : Op::Consider;
    send_zone(encode(c, op));
    if (op == Op::Consider) context_tip(0x1d); // Cmd_consider: the consider tip
}

void GameConnection::report_hit(const game::HitLine& line, std::uint32_t source, bool report) {
    // ReportSuccessfulHit @0x52efd3: PetID, or bTempPet with MasterID equal to the player's SpawnID.
    const auto attacker = world_.spawns.find(source);
    const bool by_my_pet = source != 0 && (source == pets_.focused ||
        (attacker != world_.spawns.end() && attacker->second.temp_pet && world_.player_id != 0 &&
         attacker->second.pet_owner_id == world_.player_id));
    if (!game::hit_line_shown(line, by_my_pet, chat_filters_, report)) return;
    // ReportHit_* @0x4f7d70..0x4f8270: choose the display form but log the original full input independently.
    auto mode = hit_modes_[static_cast<std::size_t>(line.kind)];
    // their user colours: 265 your hits, 267 your misses, 266 / 268 you hit / missed, 279 / 280 others, 328 the pet's
    static constexpr std::uint32_t kColors[] = {265, 267, 266, 268, 279, 280};
    const bool others = line.kind == game::HitReport::OthersHits || line.kind == game::HitReport::OthersMisses;
    if (auto text = game::report_hit_line(files_->strings, line, mode))
        chat(ChatEvent::Kind::Combat, line.text, 0,
             others && by_my_pet ? 0x148u : kColors[static_cast<std::size_t>(line.kind)], {}, std::move(*text));
}

bool GameConnection::set_stand_state(std::uint32_t state, bool room_to_stand) {
    if (server_frozen_) return false;
    // PlayerZoneClient::ChangePosition while camping: the camp is abandoned (12290).
    if (state_ == ConnectionState::Camping && static_cast<std::uint8_t>(state) != pstatus_.stand_state) cancel_camp(12290);
    if (state_ != ConnectionState::InZone || pstatus_.dead || world_.player_id == 0) return false;
    auto want = static_cast<std::uint8_t>(state);
    std::uint8_t current = pstatus_.stand_state;
    if (current == want) return false;
    // PlayerZoneClient::ChangePosition: leaving sitting closes the spell book first (its OnShow would stand the
    // player up; the change below takes it away from sitting either way).
    if (spell_book_open_ && current == kStandSitting && want != kStandSitting) spell_book_closed_by_game(false);
    // Sitting while mounted (EQPlayer::GetMount) does nothing.
    if (want == kStandSitting && mount_id()) return false;
    // The controlled player's auto attack goes off (0xddf720), before the room check.
    if (auto_attack_) set_auto_attack(false);
    // The local player's poison application is cancelled (0xddf724: 12497) by any change.
    if (poison_started_ms_ != 0) {
        system(12497, {}, 0x111); // dsp_chat_2
        poison_started_ms_ = 0;
        poison_slot_ = 0;
    }
    // With 3D on: crouching to standing or sitting needs room (CanIFitHere, floor - z against the height).
    if (current == kStandCrouching && (want == kStandStanding || want == kStandSitting) && !room_to_stand) return false;
    pstatus_.stand_state = want;
    if (auto it = world_.spawns.find(world_.player_id); it != world_.spawns.end()) it->second.stand_state = want;
    SpawnAppearance a;
    a.spawn_id = static_cast<std::uint16_t>(world_.player_id);
    a.type = kAppearanceAnimation;
    a.parameter = want;
    send_zone(encode(a));
    log::debug("stand state {} -> {}: OP_SpawnAppearance {{{}, 14, {}}}", current, want, a.spawn_id, want);
    // Then the new state's animation: lying down ('s', 0x73) gets off the mount and ends the summon mount effect.
    if (want == 0x73 && mount_id()) {
        game::MountEvents ev;
        game::dismount(world_, world_.spawns.at(world_.player_id), ev);
        remove_mount_affect();
        mount_events(ev);
    }
    if (stops_motion(want)) {
        ++speed_stops_;
        ++turn_stops_;
    }
    motion_dirty_ = true; // a sit/stand change marks the position dirty
    return true;
}

void GameConnection::sit_toggle() {
    // Also while camping: CEverQuest::Sit stands a camping player up through ChangePosition, which abandons the
    // camp (set_stand_state: 12290). This is the sit key and moving forward with AllowAutoStand.
    if (state_ != ConnectionState::InZone && state_ != ConnectionState::Camping) return;
    // TotalEffect(31) (mesmerized): "You do not have control of yourself right now."
    for (const auto& b : spells_.buffs) {
        if (b.empty()) continue;
        if (const auto* s = spell_table_->get(b.spell); s && s->has_effect(31)) {
            chat(ChatEvent::Kind::System, files_->strings.format(12368, {}));
            return;
        }
    }
    std::uint8_t st = pstatus_.stand_state;
    if (st == kStandStanding || st == kStandCrouching) {
        if (st != kStandFreeze) {
            set_stand_state(kStandSitting);
            context_tip(0x16); // CEverQuest::Sit / Cmd_sit: the sitting tip
        }
    } else {
        set_stand_state(kStandStanding);
    }
}

void GameConnection::set_sitting(bool sit) { set_stand_state(sit ? kStandSitting : kStandStanding); }

bool GameConnection::handle_alternate_combat(const AppPacket& p) {
    switch (p.opcode) {
    case kOpSpawnCurrentHp:
    case kOpHpTotals:
    case kOpHpPercent:
    case kOpManaTotals:
    case kOpManaPercent:
    case kOpPlayerManaValue:
    case kOpEnduranceTotals:
    case kOpEndurancePercent:
    case kOpPlayerEnduranceValue: {
        const auto v = decode_combat_vitals(p);
        if (!v) return true;
        const auto me = world_.player_id;
        const auto id = v->form == VitalsForm::PlayerCurrent ? me : v->spawn_id;
        if (id == 0) return true;
        if (id == me) {
            // The party percentages use a scale of 100 independently of the player's absolute pools.
            if (v->form == VitalsForm::Percent) return true;
            const bool totals = v->form == VitalsForm::Totals;
            if (v->pool == ResourcePool::Hp) {
                pstatus_.hp = v->current;
                if (profile_) profile_->cur_hp = static_cast<std::uint32_t>(std::max<std::int64_t>(0, v->current));
                if (totals) pstatus_.max_hp = v->maximum;
                set_own_spawn_hp();
            } else if (v->pool == ResourcePool::Mana) {
                pstatus_.mana = static_cast<std::uint32_t>(std::max<std::int64_t>(0, v->current));
                if (profile_) profile_->mana = pstatus_.mana;
                if (totals) {
                    pstatus_.max_mana = static_cast<std::uint32_t>(std::max<std::int64_t>(0, v->maximum));
                    reported_max_mana_ = static_cast<std::int32_t>(pstatus_.max_mana);
                }
            } else {
                pstatus_.endurance = static_cast<std::uint32_t>(std::max<std::int64_t>(0, v->current));
                if (profile_) profile_->endurance = pstatus_.endurance;
                if (totals) pstatus_.max_endurance = static_cast<std::uint32_t>(std::max<std::int64_t>(0, v->maximum));
            }
            invalidate_character();
        } else if (auto it = world_.spawns.find(id); it != world_.spawns.end()) {
            auto& actor = it->second;
            if (v->pool == ResourcePool::Hp && v->form == VitalsForm::Totals)
                actor.hp_maximum = v->maximum;
            const auto maximum = v->form == VitalsForm::Totals ? v->maximum
                : v->form == VitalsForm::SpawnCurrent && actor.hp_maximum > 0 ? actor.hp_maximum : 100;
            const auto percent = maximum > 0 ? spawn_hp_percent(v->current, maximum) : std::uint8_t{0};
            if (v->pool == ResourcePool::Hp) {
                actor.hp_percent = percent;
                actor.hp_known = maximum > 0;
            } else if (v->pool == ResourcePool::Mana) {
                if (maximum > 0) group_.mana_percent[id] = percent;
                else group_.mana_percent.erase(id);
            } else {
                if (maximum > 0) group_.endurance_percent[id] = percent;
                else group_.endurance_percent.erase(id);
            }
        }
        return true;
    }
    case kOpRegenDivisors:
        if (const auto divisors = decode_regen_divisors(p)) {
            regen_divisors_ = *divisors;
            invalidate_character();
        }
        return true;
    case kOpSetBerserk:
    case kOpClearBerserk:
        if (world_.player()) {
            pstatus_.berserk = p.opcode == kOpSetBerserk;
            invalidate_character();
        }
        return true;
    case kOpAbilityReuseTimer:
        if (in_zone_before_exit() && decode_skill_reuse_update(p)) {
            if (ability_packets_.size() >= 64) ability_packets_.pop_front();
            ability_packets_.push_back(p);
        }
        return true;
    case kOpSenseTrapDirection:
        if (const auto v = decode_trap_direction(p); v && in_zone_before_exit()) {
            if (const auto* player = world_.player()) {
                apply_server_heading(static_cast<float>(
                    game::mechanics::bearing(player->position.x, player->position.y, v->y, v->x)));
                system(1369, {}, 0x10e);
            }
        }
        return true;
    case kOpTrapSkillSuccess:
        if (const auto skill = decode_trap_skill_success(p); skill && in_zone_before_exit()) {
            if (*skill == 35) system(1457, {}, 0x10e);
            if (*skill == 17) system(1458, {}, 0x10e);
        }
        return true;
    case kOpFeignResult: {
        const auto result = decode_feign_result(p);
        if (!result || !in_zone_before_exit()) return true;
        const auto actor = world_.spawns.find(result->player);
        if (actor == world_.spawns.end()) return true;
        if (result->player == world_.player_id) {
            set_auto_attack(false);
            set_auto_fire(false);
        }
        const auto opponent = world_.spawns.find(result->opponent);
        if (result->slain) {
            if (opponent != world_.spawns.end())
                system(12114, {actor->second.name, opponent->second.name}, 0x10e);
        } else {
            system(1456, {actor->second.name}, 0x10e);
        }
        return true;
    }
    case kOpSacrificeOffer: {
        const auto offer = decode_sacrifice_offer(p);
        if (!offer || !in_zone_before_exit() || zone_change_pending_ || pstatus_.dead ||
            offer->target != world_.player_id)
            return true;
        const auto existing = [&](const Confirmation& c) {
            return c.id == kConfirmSacrifice && c.data == offer->target && c.data2 == offer->caster;
        };
        if ((confirmation_ && existing(*confirmation_)) ||
            std::any_of(confirm_queue_.begin(), confirm_queue_.end(), existing)) return true;
        discard_questions([](const Confirmation& c) { return c.id == kConfirmSacrifice; });
        const auto caster = world_.spawns.find(offer->caster);
        const std::string name = caster == world_.spawns.end() ? "Someone" : caster->second.name;
        Confirmation prompt;
        prompt.id = kConfirmSacrifice;
        prompt.text = files_->strings.has(9054) ? files_->strings.format(9054, std::array{name})
            : std::format("{} offers to sacrifice you. Accepting will kill you and permanently cost experience. Accept?",
                          name);
        prompt.timeout_ms = 3600000;
        prompt.plain_text = true;
        prompt.data = offer->target;
        prompt.data2 = offer->caster;
        ask(std::move(prompt));
        return true;
    }
    default:
        return false;
    }
}

void GameConnection::handle_combat(Op op, const AppPacket& p) {
    const std::uint32_t me = world_.player_id;
    auto spawn = [&](std::uint32_t id) -> game::Spawn* {
        auto it = world_.spawns.find(id);
        return it == world_.spawns.end() ? nullptr : &it->second;
    };
    switch (op) {
    case Op::MobHealth:
        if (auto h = decode_mob_health(p))
            if (auto* s = spawn(h->spawn_id)) { s->hp_percent = h->percent; s->hp_known = h->percent <= 100; }
        break;
    case Op::HPUpdate:
        if (auto h = decode_hp_update(p)) {
            auto id = static_cast<std::uint32_t>(static_cast<std::uint16_t>(h->spawn_id));
            if (id == me || h->spawn_id == -1) {
                pstatus_.hp = static_cast<std::int32_t>(h->cur_hp);
                pstatus_.max_hp = h->max_hp;
                set_own_spawn_hp(); // the player's own: Cur_HP / Max_HP, the items' HP included (own_hp)
            } else if (auto* s = spawn(id)) {
                s->hp_maximum = h->max_hp;
                if (h->max_hp > 0) {
                    s->hp_percent = spawn_hp_percent(std::int64_t{static_cast<std::int32_t>(h->cur_hp)}, h->max_hp);
                    s->hp_known = true;
                }
            }
        }
        break;
    case Op::ManaChange:
        if (auto m = decode_mana_change(p)) {
            pstatus_.mana = m->mana;
            pstatus_.endurance = m->endurance;
        }
        handle_spell(op, p); // ends the cast (game_connection_spells.cpp)
        break;
    case Op::ManaUpdate:
    case Op::EnduranceUpdate:
        if (auto u = decode_points_update(p); u && (u->spawn_id == me ||
            (u->spawn_id == 0 && pstatus_.dead && (respawn_ || respawn_spawn_deadline_ms_)))) {
            if (op == Op::ManaUpdate) {
                pstatus_.mana = u->current;
                pstatus_.max_mana = u->maximum;
                if (std::in_range<std::int32_t>(u->maximum))
                    reported_max_mana_ = static_cast<std::int32_t>(u->maximum);
                else
                    reported_max_mana_.reset();
            } else {
                pstatus_.endurance = u->current;
                pstatus_.max_endurance = u->maximum;
            }
        }
        break;
    case Op::ExpUpdate:
        if (auto e = decode_exp_update(p)) {
            // Handle_OP_ExpUpdate @0x4b7060 sets only PcBase.Exp; AA experience is OP_AAExpUpdate's. With the
            // second dword 2 and experience above 0, the experience context tip (EQEmu always sends 0 there).
            pstatus_.exp = e->exp;
            if (e->tip == 2 && e->exp > 0) context_tip(9);
        }
        break;
    case Op::LevelUpdate:
        if (auto l = decode_level_update(p)) {
            // Handle_OP_LevelUpdate: the lost-level lines and practice points, the level-up sound when
            // the new level is higher, and the experience (dword 2).
            const auto previous = l->level == pstatus_.level ? level_before_snapshot_.value_or(pstatus_.level) :
                                                              pstatus_.level;
            level_before_snapshot_.reset();
            handle_level_update(previous, l->level, last_level_gain_notice_ != l->level);
            if (l->level == 10) context_tip(0x18); // Handle_OP_LevelUpdate: the level ten tip
            if (l->level > previous && previous != 0) presentation_.sound_cues.push_back({SoundCue::Kind::LevelUp});
            if (l->level != previous) pstatus_.exp = l->exp;
            apply_profile_level(static_cast<std::uint8_t>(l->level));
        }
        break;
    case Op::Consider:
        if (auto c = decode_consider(p)) {
            // CEverQuest::Consider @0x5239a0, as the original: 12240 for an unknown spawn and 12241 for type 2 and
            // up. /consider sends OP_ConsiderCorpse for a corpse, so stock EQEmu never answers one here.
            const game::Spawn* t = spawn(c->target_id);
            if (!t) {
                chat(ChatEvent::Kind::System, files_->strings.format(12240, {}));
            } else if (t->is_corpse) {
                chat(ChatEvent::Kind::System, files_->strings.format(12241, {}));
            } else {
                // BuildConsiderMessage colours by the client's own con level.
                game::Con con = game::con_level(*t, pstatus_.level, pvp_rules_);
                chat(ChatEvent::Kind::System, game::consider_message(files_->strings, *t, pstatus_.level, c->faction, 0, pvp_rules_),
                     game::con_rgb(con));
            }
        }
        break;
    case Op::Damage:
        if (auto d = decode_combat_damage(p)) {
            // Handle_OP_Damage @0x4b5a40, for a hit on the player by another: damage above 0 closes the spell book
            // (any type) and, but for a spell, comes off the HP; a spell's negative damage heals (ModifyCurHP, then
            // Cur_HP caps it). A local prediction until the server's HP update.
            if (d->target == me && d->source != me) {
                if (d->damage > 0) {
                    if (spell_book_open_) spell_book_closed_by_game(true);
                    if (d->type != 231) pstatus_.hp -= d->damage;
                } else if (d->damage < 0 && d->type == 231) {
                    pstatus_.hp -= d->damage;
                    if (pstatus_.max_hp > 0 && pstatus_.hp > pstatus_.max_hp) pstatus_.hp = pstatus_.max_hp;
                }
                update_player_consciousness(true);
            }
            report_successful_hit(*d, hit_reported(d->target, d->source));
            record_auto_target_attack(*d);
        }
        break;
    case Op::Death:
        if (auto d = decode_death(p)) handle_death(*d); // net/game_connection_death.cpp
        break;
    case Op::SomeItemPacketMaybe: // HandleWorldMessage -> the EQMissile constructor (game/missiles.h)
        if (auto m = game::decode_missile_packet(p.data)) presentation_.missiles.push_back(std::move(*m));
        break;
    case Op::Animation:
        if (auto a = decode_animation(p))
            if (auto* s = spawn(a->spawn_id)) {
                s->action = a->action;
                s->action_speed = a->speed;
                ++s->action_seq;
                game::learn_held_type_from_attack(*s, a->action); // what another player holds (packs' weapon=)
            }
        break;
    case Op::SpawnAppearance:
        if (auto a = decode_spawn_appearance(p)) {
            std::uint32_t id = a->spawn_id ? a->spawn_id : me;
            // What the HUD shows (core/ui_revision.h): the player's, its target's, its pet's or a group member's state
            // (a stand state, invisibility, linkdead, a level), anything; another spawn's only the maps' marks and the
            // stock lists (the Tracking and guild lists): Source::SpawnMotion. A guild line it writes bumps the chat.
            // A pet appearance may make the spawn the player's pet (a charm) before the check could see it.
            if (a->type == kAppearancePet || hud_shows_spawn(id)) core::ui_revision::bump_game();
            else core::ui_revision::bump(core::ui_revision::Source::SpawnMotion);
            if (a->type == kAppearancePet) {
                if (auto* s = spawn(id); s && s->pet_owner_id != a->parameter) {
                    // A charm break can clear MasterID before OP_Charm checks the former owner.
                    const bool was_mine = me != 0 && s->pet_owner_id == me;
                    s->pet_owner_id = a->parameter; // MasterID (Handle_OP_SpawnAppearance case 0x19)
                    group_.pet_owner_changed();
                    if (was_mine) forget_pet_spawn(id);
                }
            }
            if (a->type == kAppearanceAnimation) {
                auto want = static_cast<std::uint8_t>(a->parameter);
                game::Spawn* s = spawn(id);
                // PlayerZoneClient::ChangePosition: sitting while mounted does nothing; lying down (0x73) gets off
                // the mount (and ends the local player's SPA 113).
                if ((id != me || !server_frozen_) &&
                    !(s && want == kStandSitting && s->mount_id && s->stand_state != want)) {
                    if (s && want == 0x73 && s->mount_id && s->stand_state != want) {
                        if (id == me) remove_mount_affect();
                        game::MountEvents ev;
                        game::dismount(world_, *s, ev);
                        mount_events(ev);
                    }
                    // ChangePosition's StopMoving: sitting, looting or lying down clears SpeedRun and the turn
                    // rate, so a spawn that feigns while it runs stops where it is instead of running on with its
                    // last update's speed while that update is under 12 s old (mechanics::kSpawnStaleMs).
                    const bool changed = id == me ? pstatus_.stand_state != want : s && s->stand_state != want;
                    if (changed && stops_motion(want)) {
                        if (s) {
                            s->speed_run = 0.0f;
                            s->speed_heading = 0.0f;
                        }
                        if (id == me) {
                            ++speed_stops_;
                            ++turn_stops_;
                        }
                    }
                    if (s) s->stand_state = want;
                    if (id == me) pstatus_.stand_state = want;
                }
            }
            // Social appearance types (EQEmu AppearanceType; Handle_OP_SpawnAppearance).
            if (auto* s = spawn(id)) {
                switch (a->type) {
                case kAppearanceInvisibility: s->invis_rank = static_cast<std::int32_t>(a->parameter); break;
                case 5: s->light_type = static_cast<std::uint8_t>(a->parameter); break;
                case 18: s->linkdead = a->parameter != 0; break;
                case 19: // PlayerPhysics_SetFlyMode
                    s->fly_mode = static_cast<std::uint8_t>(a->parameter);
                    ++s->fly_mode_sets;
                    break;
                case 20:
                    s->gm = a->parameter != 0;
                    if (id == world_.player_id && !s->gm) reset_staff_actions();
                    break;
                case 21:
                    s->anon = static_cast<std::uint8_t>(a->parameter);
                    // Handle_OP_SpawnAppearance 0x15 for us: Options/Anonymous takes the flags (and the save).
                    if (id == me) keep_anon_flags(s->anon);
                    break;
                case 22: {
                    // Case 0x16: the join and leave lines (game::guild_id_appearance_line), then our guild id.
                    auto line = game::guild_id_appearance_line(guild_, id == me, s->guild_id, a->parameter, s->name);
                    if (line.eqstr && profile_) system(line.eqstr, line.args, 0x111);
                    if (id == me && guild_.guild_id != a->parameter) {
                        reset_guild_tribute_bonuses(a->parameter);
                        reset_guild_permissions(a->parameter);
                        // A new guild's rank must arrive before it can authorize the staged permissions. Keep
                        // GuildStatus's native history for rank-change chat; without membership no action is allowed.
                        if (a->parameter && a->parameter != 0xffffffff) {
                            guild_.rank = 0;
                            s->guild_rank = 0;
                        }
                        // another guild's ranks, names, page and channel
                        guild_.url.clear();
                        guild_.channel.clear();
                        guild_.guild_id = a->parameter;
                    }
                    s->guild_id = a->parameter;
                    break;
                }
                case 23: {
                    // Case 0x17: "You are now the rank of %1." / "%1 is now the rank of %2." for ranks 1..8; ours
                    // sets GuildStatus (only then).
                    auto line = game::guild_rank_appearance_line(guild_, id == me, s->guild_id, s->guild_rank,
                                                                 a->parameter, s->name);
                    if (line.eqstr && profile_) system(line.eqstr, line.args, 0x111);
                    if (id == me && a->parameter - 1 < 8) {
                        guild_.status = a->parameter;
                        guild_.rank = a->parameter;
                    }
                    s->guild_rank = a->parameter;
                    break;
                }
                case 31: s->npc_name = a->parameter != 0; break;
                case 52: s->guild_show = a->parameter != 0; break; // bGuildShowAnim
                case 53: s->offline = a->parameter != 0; break;    // bOfflineMode
                case 24:
                    s->afk = a->parameter != 0;
                    // Handle_OP_SpawnAppearance 0x18: the spawn's AFK through vtable +0xd4; ours is the local flag
                    // the away reply and /afk read. The zone sends it for us only from its own auto AFK.
                    if (id == me) {
                        social_.afk = s->afk;
                        afk_manual_ = false;
                        afk_keepalive_.zone_afk_since_ms = s->afk ? now_ms() : -1;
                    }
                    break;
                // NPC tint. Handle_OP_SpawnAppearance @0x4b4b60 stores NpcTintIndex for
                // new-style races and calls ActorClient_ApplyNpcTint @0x40cea0, which leaves
                // the actor as it is for 0 or an index past npct.ini. The index stored here
                // is what the dress is rebuilt from, so an index the original would not
                // apply is not stored: the tint on screen stays the same as in the original.
                case 39:
                    if (a->parameter != 0 && a->parameter <= files_->npc_tint_count && game::is_new_style_model_race(s->race))
                        s->appearance.npc_tint = a->parameter;
                    break;
                case 43: s->appearance.show_helm = a->parameter != 0; break;
                default: break;
                }
                if ((a->type == 21 || a->type == 22 || a->type == 52) && group_.active && group_.has_member(s->name))
                    remember_teammates();
            }
            // Case 38 (FreezeBeneficialBuffs, @0x4b53c1): the spawn's character's buff timers on hold (value != 0).
            if (id == me && a->type == 38) spells_.buff_timers_on_hold = a->parameter != 0;
            if (id == me && a->type == kAppearanceInvisibility)
                invis_state_ = static_cast<std::int32_t>(a->parameter); // the spawn's +0x338
        }
        break;
    case Op::TargetCommand:
        if (auto t = decode_target(p)) {
            // The server accepted a target (or targets our pet for us). RoF2 resolves the spawn and then reports
            // the change with OP_TargetMouse, which lets the server update its selected target and send its HoTT.
            // CEverQuest::HandleWorldMessage (case 0x58e2) sets the target only when GetSpawnByID finds the spawn,
            // so an id of 0 or an unknown one leaves the current target alone.
            if (world_.spawns.contains(*t)) set_target(*t);
        }
        break;
    case Op::ZonePlayerToBind:
        handle_zone_to_bind(p); // net/game_connection_death.cpp
        break;
    case Op::RespawnWindow:
        // Handle_OP_RespawnWindow: CRespawnWnd filled and shown; Select waits for the delay.
        // A malformed packet must not discard a valid window or unlock a selection already sent. Once the server
        // acknowledged a same-zone respawn, only the new own spawn can complete it, not another window.
        if (!respawn_spawn_deadline_ms_)
            if (auto window = decode_respawn_window(p)) {
                const bool chosen = respawn_ && respawn_chosen_;
                if (!respawn_) {
                    respawn_session_ = core::next_process_serial();
                    respawn_choice_.reset();
                    clear_hover_rez();
                }
                respawn_ = std::move(window);
                // A refreshed server list must not apply local consent to a different or withdrawn destination.
                const auto* rez = respawn_resurrection_option();
                if (hover_rez_choice_ && (!rez || *hover_rez_choice_ != *rez)) clear_hover_rez();
                respawn_shown_ms_ = respawn_now_ms();
                respawn_chosen_ = chosen;
                log::debug("hover respawn window: {} options, {} ms left, default {}", respawn_->options.size(),
                           respawn_->time_remaining_ms, respawn_->selected);
            }
        break;
    default:
        break;
    }
}

void GameConnection::request_zone_links() {
    if (!hailstone_script_ || zone_links_asked_ || !zone_session_) return;
    zone_links_asked_ = true;
    send_zone(encode_zone_links_request());
}

void GameConnection::note_catch_all(std::uint16_t wire) {
    const std::int64_t second =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    CatchAllSecond& b = catch_all_[static_cast<std::size_t>(second % static_cast<std::int64_t>(catch_all_.size()))];
    if (b.second != second) b = CatchAllSecond{second, {}};
    if (b.counts.size() < 64 || b.counts.contains(wire)) ++b.counts[wire]; // (bounded: a flood of new opcodes)
}

std::map<std::uint16_t, std::uint32_t> GameConnection::catch_all_packets(std::chrono::steady_clock::time_point now,
                                                                         int seconds) const {
    const std::int64_t current = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    std::map<std::uint16_t, std::uint32_t> out;
    for (const CatchAllSecond& b : catch_all_) // the whole seconds before the running one, as HudRefreshMeter
        if (b.second >= 0 && b.second < current && current - b.second <= seconds)
            for (const auto& [wire, n] : b.counts) out[wire] += n;
    return out;
}

bool GameConnection::hud_shows_spawn(std::uint32_t id) const {
    if (id == 0) return false;
    if (id == world_.player_id || id == world_.target_id) return true;
    auto it = world_.spawns.find(id);
    if (it == world_.spawns.end()) return false;
    const game::Spawn& s = it->second;
    if (s.pet_owner_id != 0 && s.pet_owner_id == world_.player_id) return true;
    if (group_.active)
        for (const auto& member : group_.slots)
            if (!member.name.empty() && member.name == s.name) return true;
    return false;
}

// do_change_form: 0xff / -1 keep a field.
void GameConnection::change_form(game::Spawn& sp, const Illusion& ill) {
    game::Appearance& a = sp.appearance;
    game::MountEvents unseat;
    if (const auto mount = game::change_form_unseat(world_, sp, unseat)) sp.form_mount_id = mount;
    mount_events(unseat);
    if (ill.race != 0xffff && ill.race != 0) sp.race = ill.race;
    if (ill.gender != 0xff) sp.gender = ill.gender;
    if (ill.size > 0.0f) sp.size = ill.size;
    // do_change_form (0x5971e1..0x59722c): a size of 0 keeps Height, any other is stored (-1 then
    // takes racedata's default), then SetHeights(0, 1.0); the actor is made again.
    if (!(ill.size == 0.0f)) sp.heights.height = ill.size;
    world_.set_heights(sp, 0.0f, 1.0f);
    sp.actor_made = false;
    if (game::is_pc_model_race(sp.race)) {
        a.texture = game::kNoTexture;
    } else {
        a.texture = ill.texture;
    }
    if (ill.helm != 0xff) a.helm = ill.helm;
    if (ill.face != 0xffffffffu && ill.face != 0xff) a.face = static_cast<std::uint8_t>(ill.face);
    if (ill.hair_style != 0xff) a.hair_style = ill.hair_style;
    if (ill.hair_color != 0xff) a.hair_color = ill.hair_color;
    if (ill.beard != 0xff) a.beard = ill.beard;
    if (ill.beard_color != 0xff) a.beard_color = ill.beard_color;
    if (ill.drakkin_heritage != 0xffffffffu) a.drakkin_heritage = ill.drakkin_heritage;
    if (ill.drakkin_tattoo != 0xffffffffu) a.drakkin_tattoo = ill.drakkin_tattoo;
    if (ill.drakkin_details != 0xffffffffu) a.drakkin_details = ill.drakkin_details;
}

bool GameConnection::restore_debug_model(std::uint32_t id) {
    const auto saved_it = debug_model_saved_.find(id);
    if (saved_it == debug_model_saved_.end()) return false;
    const DebugModelSaved saved = saved_it->second;
    debug_model_saved_.erase(saved_it);
    const auto it = world_.spawns.find(id);
    if (it == world_.spawns.end() || it->second.incarnation != saved.incarnation) return false;
    game::Spawn& sp = it->second;
    sp.race = saved.race;
    sp.gender = saved.gender;
    sp.size = saved.size;
    sp.heights.height = saved.height;
    sp.appearance.texture = saved.texture;
    world_.set_heights(sp, 0.0f, 1.0f);
    sp.debug_model_rise = 0.0f;
    sp.actor_made = false;
    return true;
}

GameConnection::DebugModel GameConnection::debug_model(std::string_view args, bool on_target) {
    std::string code; // the word, any case, spaces dropped
    for (char ch : args)
        if (!std::isspace(static_cast<unsigned char>(ch)))
            code.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    if (!world_.spawns.contains(world_.player_id)) return DebugModel::NoPlayer;
    const std::uint32_t id = on_target ? world_.target_id : world_.player_id;
    if (code.empty() || code == "OFF") {
        bool restored = false;
        if (on_target) {
            restored = id && restore_debug_model(id);
        } else {
            std::vector<std::uint32_t> ids;
            for (const auto& [changed, saved] : debug_model_saved_) ids.push_back(changed);
            for (const auto changed : ids) restored = restore_debug_model(changed) || restored;
        }
        return restored ? DebugModel::Restored : DebugModel::NotChanged;
    }
    auto it = id ? world_.spawns.find(id) : world_.spawns.end();
    if (it == world_.spawns.end()) return on_target ? DebugModel::NoTarget : DebugModel::NoPlayer;
    game::Spawn& sp = it->second;
    const game::RaceModel* rm = game::find_model_code(code);
    if (!rm) return DebugModel::UnknownCode;
    // A saved look of a gone spawn whose id this one took is not this one's.
    if (const auto saved = debug_model_saved_.find(id);
        saved != debug_model_saved_.end() && saved->second.incarnation != sp.incarnation)
        debug_model_saved_.erase(saved);
    debug_model_saved_.try_emplace(
        id, DebugModelSaved{sp.incarnation, sp.race, sp.gender, sp.size, sp.heights.height, sp.heights.avatar_height,
                            sp.appearance.texture});
    // An illusion that changes race and gender: the look's other fields kept (0xff / -1), and a size of -1, which
    // change_form stores as the height so SetHeights takes the new race's default (0 would keep the old race's).
    Illusion ill;
    ill.spawn_id = id;
    ill.race = rm->race;
    ill.gender = rm->gender;
    ill.size = -1.0f;
    ill.helm = 0xff;
    ill.face = 0xffffffffu;
    ill.hair_style = ill.hair_color = ill.beard = ill.beard_color = 0xff;
    ill.drakkin_heritage = ill.drakkin_tattoo = ill.drakkin_details = 0xffffffffu;
    change_form(sp, ill);
    // The server places a spawn it moves with its own model's AvatarHeight above the feet (its z), the model is drawn
    // from that z down by the new one's: the look is raised by the difference, so the feet stay on the ground. The
    // player's own z is this client's, made with the new height already.
    if (id != world_.player_id)
        sp.debug_model_rise = sp.heights.avatar_height - debug_model_saved_.at(id).avatar_height;
    return DebugModel::Changed;
}

// ---------------------------------------------------------------- the content feed's table and zone rows
// (the rest is net/game_connection_content.cpp; these read game/mechanics/tables.h and game/zone_names.h)

void GameConnection::keep_content_file_tables() {
    if (!content_file_tables_) content_file_tables_ = std::make_unique<game::mechanics::GameTables>(tables());
}

void GameConnection::revert_content_tables() {
    if (!content_file_tables_ || !tables_) return;
    *tables_ = *content_file_tables_;
}

void GameConnection::forget_content_file_tables() { content_file_tables_.reset(); }

void GameConnection::clear_content_zone_names() {
    if (std::exchange(content_zone_names_, false)) game::clear_zone_name_overrides();
}

bool GameConnection::apply_content_base_data(bool erase, std::string_view key, std::string_view payload) {
    const auto id = content_key_pair(key); // <level>:<class>
    if (!id || id->first < 1 || id->first > 100) return false;
    const int level = static_cast<int>(id->first);
    std::optional<game::mechanics::ClassLevelTable::Line> line;
    if (!erase) {
        line = game::mechanics::ClassLevelTable::parse_line(payload);
        if (!line || line->level != level || line->cls != id->second) return false;
    }
    keep_content_file_tables();
    auto& rows = tables_->class_levels;
    if (line) {
        rows.set(level, id->second, line->row);
    } else if (const auto* file = content_file_tables_->class_levels.row(level, id->second)) {
        rows.set(level, id->second, *file); // the deleted row falls back to BaseData.txt's
    } else {
        rows.erase(level, id->second);
    }
    return true;
}

bool GameConnection::apply_content_skill_caps(bool erase, std::string_view key, std::string_view payload) {
    using namespace game::mechanics;
    const auto id = content_key_pair(key); // <class>:<skill>
    if (!id || id->first >= static_cast<std::uint32_t>(kCapClasses) || id->second >= static_cast<std::uint32_t>(kSkillCount))
        return false;
    // {u16 count 1-101; count x u16 cap}, for levels 0 to count - 1; the levels after them have no cap.
    std::vector<std::int32_t> caps;
    if (!erase) {
        try {
            ByteReader r(std::span<const std::byte>(reinterpret_cast<const std::byte*>(payload.data()), payload.size()));
            const auto count = r.le<std::uint16_t>();
            if (count < 1 || count > kCapLevels || r.remaining() != std::size_t{count} * 2) return false;
            caps.reserve(count);
            for (std::uint16_t i = 0; i < count; ++i) caps.push_back(r.le<std::uint16_t>());
        } catch (const std::out_of_range&) {
            return false;
        }
    }
    keep_content_file_tables();
    for (std::uint32_t level = 0; level < static_cast<std::uint32_t>(kCapLevels); ++level) {
        const std::int32_t cap = erase                 ? content_file_tables_->skill_caps.cap(id->first, id->second, level)
                                 : level < caps.size() ? caps[level]
                                                       : 0;
        tables_->skill_caps.set(id->first, id->second, level, cap);
    }
    return true;
}

bool GameConnection::apply_content_zone(bool erase, std::string_view key, std::string_view payload) {
    const auto id = content_key_id(key);
    if (!id || *id == 0) return false;
    if (erase) {
        game::erase_zone_name_override(*id);
        return true;
    }
    // short_name^long_name^expansion
    const auto first = payload.find('^');
    const auto second = first == std::string_view::npos ? first : payload.find('^', first + 1);
    if (second == std::string_view::npos || payload.find('^', second + 1) != std::string_view::npos) return false;
    const auto expansion = content_key_id(payload.substr(second + 1));
    if (!expansion ||
        !game::set_zone_name_override(*id, payload.substr(0, first), payload.substr(first + 1, second - first - 1), *expansion))
        return false;
    content_zone_names_ = true;
    return true;
}

} // namespace hailstone::net
