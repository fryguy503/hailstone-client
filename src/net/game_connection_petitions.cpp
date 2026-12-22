#include "net/game_connection.h"

#include <limits>
#include <utility>

#include "core/ascii_case.h"
#include "net/petition_packets.h"

namespace hailstone::net {

namespace {

constexpr std::size_t kMaximumQueueRows = 4096;
constexpr std::int64_t kPetitionRefreshIntervalMs = 2000;
constexpr std::int64_t kPetitionReplyTimeoutMs = 12000;
constexpr auto kRefreshRequested = "Refresh requested.";

bool changes_checkout(PetitionAction action) {
    return action == PetitionAction::CheckIn || action == PetitionAction::Uncheckout ||
           action == PetitionAction::Delete || action == PetitionAction::Resolve;
}

} // namespace

bool GameConnection::can_use_petitions() const {
    return in_zone_before_exit() && !zone_change_pending_ && (player_is_gm() || petitions_.server_queue_seen);
}

bool GameConnection::refresh_petitions() {
    // The server checks the guide rank on this request. It can identify eligible guides whose GM flag is off.
    const auto current = [&] {
        return in_zone_before_exit() && !zone_change_pending_ && session_now_ms() >= petitions_.next_refresh_ms;
    };
    if (!current() || !send_zone(AppPacket(kOpPetitionRefresh), true, current)) return false;
    const auto now = session_now_ms();
    petitions_.next_refresh_ms = now + kPetitionRefreshIntervalMs;
    petitions_.refresh_deadline_ms = now + kPetitionReplyTimeoutMs;
    if (!petitions_.requested && !petitions_.finishing) petitions_.status = kRefreshRequested;
    return true;
}

bool GameConnection::checkout_petition(std::uint32_t number) {
    if (!can_use_petitions() || petitions_.requested || petitions_.checkout) return false;
    const auto row = petitions_.available.find(number);
    if (row == petitions_.available.end()) return false;
    const auto expected = row->second;
    const auto current = [&] {
        if (!can_use_petitions() || petitions_.requested || petitions_.checkout) return false;
        const auto latest = petitions_.available.find(number);
        return latest != petitions_.available.end() && latest->second.sent_at == expected.sent_at &&
               latest->second.character == expected.character && latest->second.account == expected.account;
    };
    const auto request = encode_petition_action(PetitionAction::Checkout, number);
    if (!request || !send_zone(*request, true, current)) return false;
    petitions_.requested = expected;
    petitions_.reply_deadline_ms = session_now_ms() + kPetitionReplyTimeoutMs;
    petitions_.status = "Waiting for checkout.";
    return true;
}

bool GameConnection::submit_petition_action(PetitionAction action, std::uint32_t number, std::uint32_t urgency,
                                              std::string_view note, bool player_unavailable) {
    if (!can_use_petitions() || action == PetitionAction::Checkout || !petitions_.checkout ||
        petitions_.checkout->number != number || petitions_.finishing)
        return false;
    const auto sent_at = petitions_.checkout->sent_at;
    const auto current = [&] {
        return can_use_petitions() && petitions_.checkout && !petitions_.finishing &&
               petitions_.checkout->number == number && petitions_.checkout->sent_at == sent_at;
    };
    auto unavailable = petitions_.checkout->unavailable;
    if (player_unavailable && unavailable < static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        ++unavailable;
    const auto request = encode_petition_action(action, number, urgency, unavailable, note);
    if (!request || !send_zone(*request, true, current)) return false;
    if (changes_checkout(action)) {
        petitions_.finishing = action;
        petitions_.reply_deadline_ms = session_now_ms() + kPetitionReplyTimeoutMs;
        petitions_.status = "Waiting for the server to update this petition.";
    } else {
        petitions_.status = "Logging requested. See chat for the server response.";
    }
    return true;
}

void GameConnection::update_petition_requests() {
    const auto now = session_now_ms();
    if (petitions_.refresh_deadline_ms && now >= petitions_.refresh_deadline_ms) {
        petitions_.refresh_deadline_ms = 0;
        if (petitions_.status == kRefreshRequested)
            petitions_.status = "No queue response. Guide access and server support are required.";
    }
    if (!petitions_.reply_deadline_ms || now < petitions_.reply_deadline_ms) return;
    if (petitions_.requested) {
        // The request may still have acquired a checkout on the server.
        petitions_.status = "Checkout unconfirmed. Refresh the queue before requesting another petition.";
    }
    if (petitions_.finishing) {
        petitions_.finishing.reset();
        petitions_.status = "Action unconfirmed. Refresh the queue to check its status.";
    }
    petitions_.reply_deadline_ms = 0;
}

bool GameConnection::handle_petitions(const AppPacket& packet) {
    const bool current_zone = zone_session_ && zone_session_->state() == SessionState::Connected;
    switch (packet.opcode) {
    case kOpPetitionReminder:
        if (current_zone && in_zone_before_exit()) {
            if (const auto text = decode_petition_reminder(packet)) {
                if (files_->strings.has(5058)) system(5058, {*text}, 0x111);
                else show_chat("Your petition text is: " + *text, 0x111);
            }
        }
        return true;
    case kOpPetitionQueueUpdate: {
        // A guide can receive a snapshot during entry even with the visible GM flag off.
        if (!current_zone || (!in_zone_before_exit() && state_ != ConnectionState::ZoneEntering))
            return true;
        const auto row = decode_petition_queue_update(packet);
        if (!row) return true;
        const bool hidden = row->status == -1;
        const bool empty = hidden && row->number == 0 && row->sent_at == 0 && row->queue_total == 0;
        if ((!empty && row->number == 0) || row->number == std::numeric_limits<std::uint32_t>::max() ||
            (hidden && (!row->account.empty() || !row->character.empty() || !row->assigned_to.empty())) ||
            (!hidden && (row->priority > 2 || row->character.empty() || row->account.empty() ||
                         !iequals(row->assigned_to, character_))))
            return true;
        petitions_.server_queue_seen = true;
        petitions_.queue_total = row->queue_total;
        petitions_.refresh_deadline_ms = 0;
        if (petitions_.status == kRefreshRequested) petitions_.status.clear();
        if (petitions_.requested && !petitions_.reply_deadline_ms &&
            (empty || (row->number == petitions_.requested->number && (!hidden || row->sent_at == 0)))) {
            petitions_.requested.reset();
            petitions_.status = hidden ? "The petition is no longer available." : "The petition is available again.";
        }
        const bool released = empty || (petitions_.checkout && row->number == petitions_.checkout->number &&
            (!hidden || row->sent_at == 0 || row->sent_at != petitions_.checkout->sent_at));
        if (released && petitions_.checkout) {
            petitions_.checkout.reset();
            petitions_.finishing.reset();
            petitions_.reply_deadline_ms = 0;
            petitions_.status = "Petition is no longer checked out to you.";
        }
        if (empty) {
            petitions_.available.clear();
        } else if (hidden) {
            petitions_.available.erase(row->number);
        } else if (petitions_.available.contains(row->number) || petitions_.available.size() < kMaximumQueueRows) {
            petitions_.available.insert_or_assign(row->number, *row);
        }
        return true;
    }
    case kOpPetitionCheckout: {
        // A transfer request can be denied. Follow the current session until it actually starts leaving.
        if (!current_zone || !in_zone_before_exit() || !petitions_.requested) return true;
        auto reply = decode_petition_checkout(packet);
        if (!reply) return true;
        if (!reply->detail) {
            petitions_.requested.reset();
            petitions_.reply_deadline_ms = 0;
            petitions_.status = "The petition could not be checked out.";
            if (files_->strings.has(1372)) system(1372, {}, 0x12);
            else show_chat("The petition was already checked out or has been deleted.", 0x12);
            return true;
        }
        const auto& detail = *reply->detail;
        const auto& target = *petitions_.requested;
        if (detail.number != target.number || detail.sent_at != target.sent_at ||
            !iequals(detail.character, target.character) || !iequals(detail.account, target.account) ||
            !iequals(detail.guide, character_))
            return true;
        petitions_.checkout = std::move(reply->detail);
        petitions_.requested.reset();
        petitions_.reply_deadline_ms = 0;
        petitions_.available.erase(petitions_.checkout->number);
        petitions_.status.clear();
        return true;
    }
    default: return false;
    }
}

} // namespace hailstone::net
