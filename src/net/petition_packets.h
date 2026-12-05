#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "net/packet.h"
#include "net/world_packets.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpPetitionReminder = 0x0dd4;
inline constexpr std::uint16_t kOpPetitionRefresh = 0x166c;
inline constexpr std::uint16_t kOpPetitionCheckout = 0x376b;
inline constexpr std::uint16_t kOpPetitionCheckIn = 0x09d3;
inline constexpr std::uint16_t kOpPetitionUncheckout = 0x012c;
inline constexpr std::uint16_t kOpPetitionDelete = 0x381c;
inline constexpr std::uint16_t kOpPetitionResolve = 0x4e42;
inline constexpr std::uint16_t kOpPetitionBug = 0x4b36;
inline constexpr std::uint16_t kOpPetitionFeedback = 0x36d5;
inline constexpr std::uint16_t kOpPetitionGuide = 0x5f21;
inline constexpr std::size_t kPetitionTextSize = 1024;

enum class PetitionAction { Checkout, CheckIn, Uncheckout, Delete, Resolve, LogBug, LogFeedback, LogGuideEvent };

struct PetitionDetails {
    std::uint32_t number = 0, urgency = 0;
    std::string account, guide, character;
    std::uint32_t unavailable = 0, sent_at = 0;
    std::string text, guide_note;
};

struct PetitionCheckoutResult {
    std::optional<PetitionDetails> detail; // Valid reply with no detail means the checkout failed.
};

struct PetitionDesk {
    std::map<std::uint32_t, PetitionQueueUpdate> available;
    std::optional<PetitionDetails> checkout;
    std::optional<PetitionQueueUpdate> requested;
    std::optional<PetitionAction> finishing;
    std::int64_t reply_deadline_ms = 0;
    std::int64_t refresh_deadline_ms = 0;
    std::int64_t next_refresh_ms = 0;
    std::uint32_t queue_total = 0;
    bool server_queue_seen = false;
    std::string status;
};

std::optional<std::string> decode_petition_reminder(const AppPacket& packet);
std::optional<PetitionCheckoutResult> decode_petition_checkout(const AppPacket& packet);
std::optional<AppPacket> encode_petition_action(PetitionAction action, std::uint32_t number,
                                                std::uint32_t urgency = 0, std::uint32_t unavailable = 0,
                                                std::string_view note = {});

} // namespace hailstone::net
