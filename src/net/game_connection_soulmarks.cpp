#include "net/game_connection.h"

#include <algorithm>

#include "core/ascii_case.h"
#include "core/ui_revision.h"

namespace hailstone::net {

namespace {

constexpr std::int64_t kReplyWaitMs = 12000;
constexpr std::int64_t kInquiryIntervalMs = 2000;
constexpr std::int64_t kAddIntervalMs = 2000;
constexpr std::int64_t kChangeIntervalMs = 1000;

bool writing_category(SoulmarkCategory category) {
    return category == SoulmarkCategory::Praise || category == SoulmarkCategory::Warning;
}

} // namespace

void SoulmarkState::remember_unanswered_account() {
    if (!uncertain_account) uncertain_account = account;
    else if (!iequals(*uncertain_account, account)) uncertain_account->clear();
}

const SoulmarkState& GameConnection::soulmarks() const { return soulmarks_; }

bool GameConnection::open_soulmarks(std::string_view name, std::string_view account, SoulmarkCategory compose) {
    if (!can_use_petitions() || !valid_soulmark_target(name, account))
        return false;
    update_soulmarks();
    auto& state = soulmarks_;
    if (state.phase == SoulmarkPhase::Waiting) {
        if (!iequals(state.character, name) || !iequals(state.account, account)) return false;
        state.compose = compose;
        state.open = true;
        return true;
    }
    const auto now = session_now_ms();
    if (now < state.next_inquiry_ms || !send_zone(encode_soulmark_inquiry(character_, name, account))) return false;
    // The request may come from this window's own refresh button, so copy before replacing its fields.
    std::string target_name(name);
    std::string target_account(account);
    state.character = std::move(target_name);
    state.account = std::move(target_account);
    state.records.clear();
    state.next_inquiry_ms = now + kInquiryIntervalMs;
    state.deadline_ms = now + kReplyWaitMs;
    state.phase = SoulmarkPhase::Waiting;
    state.compose = compose;
    state.open = true;
    ++state.revision;
    return true;
}

void GameConnection::close_soulmarks() { soulmarks_.open = false; }

void GameConnection::reset_soulmarks() {
    const auto revision = soulmarks_.revision + 1;
    soulmarks_ = {};
    soulmarks_.revision = revision;
}

void GameConnection::update_soulmarks() {
    auto& state = soulmarks_;
    if (state.account.empty() || (zone_change_pending_ && in_zone_before_exit())) return;
    if (!can_use_petitions()) {
        if (state.phase == SoulmarkPhase::Waiting) state.remember_unanswered_account();
        // Losing guide access can leave a reply in flight on the current connection.
        auto previous = std::move(state.uncertain_account);
        reset_soulmarks();
        state.uncertain_account = std::move(previous);
        return;
    }
    if (state.phase != SoulmarkPhase::Waiting || session_now_ms() < state.deadline_ms) return;
    state.remember_unanswered_account();
    state.phase = SoulmarkPhase::Unavailable;
    state.records.clear();
    ++state.revision;
    core::ui_revision::bump_game();
}

bool GameConnection::handle_soulmark_packet(const AppPacket& p) {
    if (p.opcode != kOpSoulmarkInquiry) return false;
    if (!in_zone_before_exit() || !(player_is_gm() || petitions_.server_queue_seen)) return true;
    auto& state = soulmarks_;
    if (state.account.empty() || state.phase == SoulmarkPhase::Ready) return true;
    auto records = decode_soulmark_list(p);
    if (!records) return true;
    // Only populated rows carry an account. A previous unconfirmed inquiry can leave an uncorrelated empty reply.
    if (records->empty()) {
        if (state.uncertain_account && !iequals(*state.uncertain_account, state.account)) return true;
    } else if (!std::ranges::all_of(*records, [&](const SoulmarkRecord& record) {
                   return iequals(record.account, state.account);
               })) {
        return true;
    }
    state.records = std::move(*records);
    state.phase = SoulmarkPhase::Ready;
    state.uncertain_account.reset();
    ++state.revision;
    core::ui_revision::bump_game();
    return true;
}

bool GameConnection::add_soulmark(SoulmarkCategory category, std::string_view text) {
    auto& state = soulmarks_;
    if (!can_use_petitions() || !state.open ||
        state.phase != SoulmarkPhase::Ready || !writing_category(category) || !valid_soulmark_text(text))
        return false;
    const auto now = session_now_ms();
    if (now < state.next_add_ms ||
        !send_zone(encode_soulmark_add(character_, state.character, state.account, category, text)))
        return false;
    state.next_add_ms = now + kAddIntervalMs;
    state.deadline_ms = now + kReplyWaitMs;
    state.phase = SoulmarkPhase::Waiting;
    return true;
}

bool GameConnection::change_soulmark(std::size_t index, std::uint64_t revision, bool remove, std::string_view text) {
    auto& state = soulmarks_;
    if (!can_use_petitions() || !state.open ||
        state.phase != SoulmarkPhase::Ready || state.revision != revision || index >= state.records.size())
        return false;
    const auto& record = state.records[index];
    if (!remove && (!valid_soulmark_text(text) || text == record.text)) return false;
    if (std::ranges::count_if(state.records, [&](const auto& row) { return row.same_identity(record); }) != 1)
        return false;
    const auto now = session_now_ms();
    if (now < state.next_change_ms) return false;
    auto update = state.records;
    // Preserve every identity and send one explicit deletion or text change.
    if (remove) update[index].category = SoulmarkCategory::None;
    else update[index].text = text;
    if (!send_zone(encode_soulmark_update(character_, update))) return false;
    state.next_change_ms = now + kChangeIntervalMs;
    state.deadline_ms = now + kReplyWaitMs;
    state.phase = SoulmarkPhase::Waiting;
    return true;
}

} // namespace hailstone::net
