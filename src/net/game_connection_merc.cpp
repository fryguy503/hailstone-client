// GameConnection: mercenaries. The client mercenary manager (game/mercenary.h) on this connection: the
// HandleWorldMessage_Mercenary @0x569920 opcodes, the zone-in requests (CDisplay::StartWorldDisplay →
// Merc_RequestTimerAndData), the per-frame upkeep countdown (CEverQuest::DoMainLoop → 0x565930), the liaison's
// right click, the three windows' buttons and the /merc* commands.

#include <algorithm>
#include <cstring>
#include <format>

#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "game/eq_names.h"
#include "net/game_connection.h"
#include "net/mercenary_support_packets.h"

namespace hailstone::net {

namespace {

constexpr std::uint32_t kConfirmMercOwnership = 0x10020, kConfirmMercUpgrade = 0x10021, kConfirmMercUpgradeDismiss = 0x10022;

bool is_merc_offer(const Confirmation& c) {
    return c.id == kConfirmMercOwnership || c.id == kConfirmMercUpgrade || c.id == kConfirmMercUpgradeDismiss;
}

std::string offer_cost(std::int32_t gold, std::int32_t alternate, const std::string& currency) {
    if (gold <= 0 && alternate <= 0) return {};
    std::string result = gold > 0 ? std::format("{} gold", gold) : std::string{};
    if (alternate > 0) {
        if (gold > 0) result += " or ";
        result += std::format("{} {}", alternate, currency.empty() ? "alternate currency" : currency);
    }
    return " The cost is " + result + ".";
}

void set_merc_confirmation_deadline(Confirmation& c, std::uint64_t deadline) {
    c.data = static_cast<std::uint32_t>(deadline);
    c.data2 = static_cast<std::uint32_t>(deadline >> 32);
}

} // namespace

// MercHooks on the connection: chat lines, packets on the zone connection, the windows' open flags.
struct GameConnection::MercLink : game::MercHooks {
    GameConnection& c;
    explicit MercLink(GameConnection& conn) : c(conn) {}

    void chat(const std::string& text, std::int32_t color) override {
        std::string t = text;
        while (!t.empty() && t.back() == '\n') t.pop_back();
        c.chat(ChatEvent::Kind::System, std::move(t), 0, static_cast<std::uint32_t>(color));
    }
    void event(std::uint32_t id, std::int32_t argument) override {
        log::debug("mercenary event {:#x} ({})", id, argument);
        if (id == 0xd) ++c.merc_list_serial_;
        if (id == 0x17) {
            // /stance's event (0x5671d0): the pair whose +0 is the argument becomes the stance, as the stance
            // list's choice does (Send_OP_MercenaryCommand with the pair's stance).
            std::vector<std::uint32_t> rows;
            std::int32_t row = -1;
            for (const auto& s : c.merc_.active.stances) {
                if (s.index == argument && row < 0) row = static_cast<std::int32_t>(rows.size());
                rows.push_back(static_cast<std::uint32_t>(s.stance));
            }
            if (row >= 0) game::merc_send_command(c.merc_, rows, 0, row, [](std::int32_t, std::int32_t, std::uint32_t) {}, *this);
        }
    }
    void send(std::uint16_t opcode, std::vector<std::uint8_t> payload) override {
        log::debug("mercenary: send {:#06x} ({} bytes)", opcode, payload.size());
        std::vector<std::byte> data(payload.size());
        if (!payload.empty()) std::memcpy(data.data(), payload.data(), payload.size());
        c.send_zone(AppPacket(opcode, std::move(data)));
    }
    void debug_log(const std::string& text) override { log::debug("mercenary: {}", text); }
    bool find_window(const char*) override { return true; } // the stock windows always exist
    void hide_window(const char* screen) override {
        std::string_view s = screen;
        c.merc_windows_[s == "MMTW_MerchantWnd" ? 0 : s == "MMGW_ManageWnd" ? 1 : 2] = false;
    }
    void store_window_visibility(const char*) override {} // the Lua layout stores shown states itself
    std::string currency(bool plural, std::uint32_t id = 0) const {
        if (!id) id = c.merc_.active.alt_currency;
        if (!id) return {};
        const auto entry = c.alt_currencies_.find(id);
        const auto name_id = entry != c.alt_currencies_.end() && entry->second.entry.sub_id == 1 && entry->second.entry.name_id
                                 ? entry->second.entry.name_id : id;
        return c.files_->strings.db_string(name_id, plural ? 0x12 : 0x11);
    }
    void report_upkeep_charged(std::uint8_t alt) override {
        chat(game::merc_upkeep_charged_text(c.merc_, alt != 0, currency(c.merc_.active.alt_upkeep_cost >= 2)), -1);
    }
    void report_upkeep_waived() override {
        chat(game::merc_upkeep_waived_text(c.merc_, currency(c.merc_.active.alt_upkeep_cost >= 2)), -1);
    }
    std::uint32_t tick_count() override { return GameConnection::eq_time(); }
    // Util::FastTime: seconds (the switch adds its seconds to it).
    std::uint32_t fast_time() override { return static_cast<std::uint32_t>(GameConnection::now_ms() / 1000); }
    void confirm(std::uint32_t eqstr, std::int32_t, std::int32_t) override {
        Confirmation q;
        q.id = kConfirmMercDismiss;
        q.text = c.files_->strings.format(eqstr, std::vector<std::string>{});
        c.ask(std::move(q)); // queued behind an open question, as every other one is
    }
};

void GameConnection::with_merc(const std::function<void(game::MercManager&, game::MercHooks&)>& fn) {
    if (!in_zone_before_exit()) return;
    MercLink link(*this);
    fn(merc_, link);
}

void GameConnection::merc_zone_in() {
    merc_offer_deadline_ = 0;
    discard_questions(is_merc_offer);
    MercLink link(*this);
    game::merc_request_timer_and_data(merc_, link);
}

void GameConnection::update_merc() {
    // 0x565930 every frame: the upkeep countdown.
    game::merc_tick_upkeep(merc_, eq_time());
}

bool GameConnection::handle_merc(const AppPacket& p) {
    using namespace game;
    MercLink link(*this);
    switch (p.opcode) {
    case kOpMercNotice:
        if (in_zone_before_exit()) {
            if (auto notice = decode_merc_notice(p); notice && !notice->text.empty()) {
                const auto suffix = link.currency(notice->plural, notice->currency_id);
                if (!suffix.empty()) notice->text += suffix;
                if (!notice->text.ends_with('.')) notice->text += '.';
                link.chat(notice->text, 15);
            }
        }
        return true;
    case kOpMercOffer:
    case kOpMercUpgradePrompt: {
        if (!in_zone_before_exit() || pstatus_.dead || !world_.player()) return true;
        const auto now = static_cast<std::uint64_t>(session_now_ms());
        if (merc_offer_deadline_ > now) return true;
        Confirmation c;
        c.plain_text = true;
        if (p.opcode == kOpMercOffer) {
            const auto v = decode_merc_offer(p);
            if (!v || !v->sender || v->sender == v->recipient || v->recipient != world_.player_id) return true;
            const auto source = world_.spawns.find(v->sender);
            if (source == world_.spawns.end() || source->second.is_npc || source->second.is_corpse) return true;
            c.id = kConfirmMercOwnership;
            c.text = std::format("Accept a mercenary from {}?{}", game::display_name(source->second.name),
                                 offer_cost(v->gold, v->alternate, link.currency(v->alternate != 1)));
            c.value = std::to_string(source->second.incarnation);
            c.timeout_ms = 10'000;
        } else {
            const auto v = decode_merc_upgrade(p);
            if (!v) return true;
            c.id = kConfirmMercUpgrade;
            c.text = std::format("Upgrade your mercenary from level {} to level {}?{}", v->current_level, v->new_level,
                                 offer_cost(v->gold, v->alternate, link.currency(v->alternate != 1)));
            c.timeout_ms = 40'000;
        }
        discard_questions(is_merc_offer);
        merc_offer_deadline_ = now + static_cast<std::uint64_t>(c.timeout_ms);
        set_merc_confirmation_deadline(c, merc_offer_deadline_);
        c.offer = p;
        ask(std::move(c));
        return true;
    }
    case kOpMercOfferReply:
        if (in_zone_before_exit()) {
            const auto v = decode_merc_offer(p);
            if (!v || !world_.player_id || (v->sender != world_.player_id && v->recipient != world_.player_id)) return true;
            // Merc_HandleTransferResult @0x565560: results 0..8 (the jump table at 0x565718) in colour 15, naming
            // the recipient (the spawn id at +4) by its trimmed name, else "your target"; result 7 names no one.
            // The original's lines 1, 4 and 8 end in a newline, dropped here.
            static constexpr std::array<std::string_view, 9> results{
                "Your mercenary has been transferred to {}!",
                "Your request to transfer your mercenary to {} was denied!",
                "{} must be in your group to perform a mercenary transfer!",
                "You can not transfer a mercenary to {}, because they already have the maximum number!",
                "{} already has a mercenary transfer pending!",
                "You can not transfer a mercenary to {}, because they do not meet the requirements!",
                "You can not transfer a mercenary to {}, because they do not have the required membership level for "
                "that mercenary!",
                "You can not transfer a mercenary until both parties are in fast regeneration mode.",
                "You cannot transfer a mercenary to {}!"};
            if (v->result < results.size()) {
                const auto target = world_.spawns.find(v->recipient);
                const std::string name =
                    target != world_.spawns.end() ? game::display_name(target->second.name) : "your target";
                link.chat(std::vformat(results[v->result], std::make_format_args(name)), 15);
            }
        }
        return true;
    default:
        break;
    }
    std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(p.data.data()), p.data.size());
    if (p.opcode == kOpMercDataResponse) {
        merc_handle_data_response(merc_, bytes, link);
        return true;
    }
    if (p.opcode == kOpMercDataUpdate) {
        merc_handle_data_update(merc_, bytes, link);
        return true;
    }
    using Handler = void (*)(MercManager&, const std::uint8_t*, MercHooks&);
    Handler fn = nullptr;
    switch (p.opcode) {
    case kOpMercHire: fn = merc_handle_hire; break;
    case kOpMercTimer: fn = merc_handle_timer; break;
    case kOpMercSuspendResponse: fn = merc_handle_suspend_response; break;
    case kOpMercUnsuspendResponse: fn = merc_handle_unsuspend_response; break;
    case kOpMercSuspended: fn = merc_handle_suspended; break;
    case kOpMercDied: fn = merc_handle_died; break;
    case kOpMercTimerCleared: fn = merc_handle_timer_cleared; break;
    case kOpMercEvent7: fn = merc_handle_event7; break;
    case kOpMercUnknown1: fn = merc_handle_unknown1; break;
    case kOpMercTimeLeft: fn = merc_handle_time_left; break;
    case kOpMercUpkeepCharged: fn = merc_handle_upkeep_charged; break;
    case kOpMercCosts: fn = merc_handle_costs; break;
    case kOpMercCommand: fn = merc_handle_command; break;
    case kOpMercSwitch: fn = merc_handle_switch; break;
    case kOpMercDismiss: fn = merc_handle_dismiss; break;
    default: return false;
    }
    // The handlers read fixed offsets of the packet buffer; a short packet reads zeros here (the original reads
    // whatever follows in its buffer).
    std::array<std::uint8_t, 32> buf{};
    // copy_n, not memcpy: an empty packet's data() may be null, which memcpy may not be given even for 0 bytes.
    std::copy_n(bytes.begin(), std::min(bytes.size(), buf.size()), buf.begin());
    fn(merc_, buf.data(), link);
    return true;
}

bool GameConnection::answer_merc_offer(const Confirmation& c, bool yes) {
    if (!is_merc_offer(c)) return false;
    const auto deadline = (static_cast<std::uint64_t>(c.data2) << 32) | c.data;
    if (!deadline || deadline != merc_offer_deadline_) return true;
    merc_offer_deadline_ = 0;
    const auto now = static_cast<std::uint64_t>(session_now_ms());
    if (now >= deadline || !in_zone_before_exit() || pstatus_.dead || !world_.player()) return true;

    if (c.id == kConfirmMercOwnership) {
        const auto v = decode_merc_offer(c.offer);
        if (!v || v->recipient != world_.player_id) return true;
        const auto source = world_.spawns.find(v->sender);
        if (source == world_.spawns.end() || c.value != std::to_string(source->second.incarnation)) return true;
        if (auto reply = encode_merc_offer_reply(c.offer, yes)) send_zone(std::move(*reply));
        return true;
    }

    if (c.id == kConfirmMercUpgrade && !yes) {
        auto dismiss = c;
        dismiss.id = kConfirmMercUpgradeDismiss;
        dismiss.text = "Dismiss your current mercenary and finish removing your shroud?";
        dismiss.timeout_ms = static_cast<int>(deadline - now);
        merc_offer_deadline_ = deadline;
        ask(std::move(dismiss));
        return true;
    }
    if (yes) {
        if (auto reply = encode_merc_upgrade_reply(c.offer, c.id == kConfirmMercUpgradeDismiss)) send_zone(std::move(*reply));
    }
    return true;
}

bool GameConnection::open_merc_liaison(std::uint32_t npc_id) {
    if (state_ != ConnectionState::InZone || pstatus_.dead) return false;
    auto it = world_.spawns.find(npc_id);
    const game::Spawn* me = world_.player();
    if (it == world_.spawns.end() || !me || it->second.class_id != game::kMercLiaisonClass || it->second.is_corpse)
        return false;
    glm::vec3 at = motion_known_ ? position_ : me->position;
    if (glm::distance(at, it->second.position) >= game::kMercLiaisonRange) return false;
    // 0x5649e0: the liaison's id; the merchant window shows.
    merc_.liaison_id = npc_id;
    set_merc_window_open(0, true);
    return true;
}

void GameConnection::set_merc_window_open(int which, bool open) {
    if (which < 0 || which > 2) return;
    bool was = merc_windows_[static_cast<std::size_t>(which)];
    merc_windows_[static_cast<std::size_t>(which)] = open;
    if (which == 0 && open) {
        // 0x6eca10, the merchant window's show handler: the saved liaison id comes back (0x564a00), then
        // OP_MercenaryDataRequest asks for the list.
        if (merc_.liaison_id == 0) merc_.liaison_id = merc_.saved_liaison_id;
        with_merc([](game::MercManager& m, game::MercHooks& h) { game::merc_send_data_request(m, h); });
    } else if (which == 0 && was && !open) {
        merc_.saved_liaison_id = merc_.liaison_id; // 0x5649f0
        merc_.liaison_id = 0;
    }
}

void GameConnection::merc_windows_command() {
    MercLink link(*this);
    if (!game::merc_windows_allowed(merc_, link)) return;
    set_merc_window_open(1, !merc_windows_[1]);
}

void GameConnection::merc_select_entry(std::size_t index) {
    if (index < merc_.merchant_list.size()) merc_.selected = merc_.merchant_list[index];
}

void GameConnection::merc_hire(std::uint32_t merc_id) {
    with_merc([merc_id](game::MercManager& m, game::MercHooks& h) { game::merc_send_hire(m, merc_id, h); });
}

void GameConnection::merc_dismiss() {
    // CMercenaryManageWnd's Dismiss: Options/DismissMercenaryConfirm (0xde0d2c, loadOptions' ReadClientINIBool, on
    // by default) asks first.
    bool confirm = client_option(game::ClientOption::DismissMercenaryConfirm);
    with_merc([confirm](game::MercManager& m, game::MercHooks& h) { game::merc_send_dismiss(m, confirm, true, h); });
}

void GameConnection::merc_set_assist(bool on) {
    with_merc([on](game::MercManager& m, game::MercHooks& h) { game::merc_send_assist_mode(m, on ? 1 : 0, h); });
}

void GameConnection::merc_switch(std::int32_t index) {
    with_merc([index](game::MercManager& m, game::MercHooks& h) { game::merc_send_switch(m, index, h); });
}

void GameConnection::merc_set_owner() {
    std::uint32_t target = world_.target_id, me = world_.player_id;
    int kind = target == 0 || !world_.spawns.count(target) ? 0 : target == me ? 1 : 2;
    with_merc([&](game::MercManager& m, game::MercHooks& h) { game::merc_request_set_owner(m, kind, me, target, h); });
}

std::vector<std::pair<std::int32_t, std::uint32_t>> GameConnection::merc_choose_stance(
    const std::vector<std::uint32_t>& row_data, std::int32_t row) {
    std::vector<std::pair<std::int32_t, std::uint32_t>> colors;
    with_merc([&](game::MercManager& m, game::MercHooks& h) {
        game::merc_send_command(m, row_data, 0, row,
                                [&](std::int32_t r, std::int32_t, std::uint32_t argb) { colors.emplace_back(r, argb); }, h);
    });
    return colors;
}

bool GameConnection::merc_command(std::string_view handler, const std::string& args) {
    MercLink link(*this);
    if (handler == "Cmd_mercwindows") {
        merc_windows_command();
        return true;
    }
    if (handler == "Cmd_stance") {
        game::merc_stance_command(merc_, args, [&](std::uint32_t stance) { return files_->strings.db_string(stance, 24); }, link);
        return true;
    }
    if (handler == "Cmd_mercassist") {
        game::merc_assist_command(merc_, args, link);
        return true;
    }
    if (handler == "Cmd_mercswitch") {
        game::merc_switch_command(merc_, args, link);
        return true;
    }
    if (handler == "Cmd_merclog") {
        // Cmd_merclog @0x478a30: the line, then opcode 0xee80 with no payload.
        link.chat("Generating mercenary logfile on the server.", -1);
        link.send(game::kOpMercLog, {});
        return true;
    }
    return false;
}

} // namespace hailstone::net
