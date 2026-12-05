#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpNeighborhoodPollCatalog = 0x15e2;
inline constexpr std::uint16_t kOpNeighborhoodPollVote = 0x15a8;
inline constexpr std::uint16_t kOpNeighborhoodPollResults = 0x3311;
inline constexpr std::uint16_t kOpNeighborhoodPollUpdate = 0x39bb;
inline constexpr std::uint16_t kOpNeighborhoodPollVoteReceipt = 0x52b5;
inline constexpr std::uint16_t kOpNeighborhoodPollEnabled = 0x593a;
inline constexpr std::uint16_t kOpNeighborhoodPollLabels = 0x6860;
inline constexpr std::uint16_t kOpNeighborhoodPollEligibility = 0x7497;
inline constexpr std::size_t kMaxNeighborhoodPollChoices = 512;

enum class NeighborhoodPollStatus : std::uint32_t { Initialized, Upcoming, Open, Closed, Archived };

struct NeighborhoodPollChoice {
    std::uint32_t id = 0;
    std::uint32_t order = 0;
};

struct NeighborhoodPoll {
    std::uint32_t id = 0;
    std::uint32_t order = 0;
    std::string question;
    NeighborhoodPollStatus status = NeighborhoodPollStatus::Initialized;
    std::uint32_t answer_limit = 0;
    std::vector<NeighborhoodPollChoice> choices;
    bool hide_results = false;
    bool listed = false;
};

struct NeighborhoodPollResultChoice {
    std::uint32_t id = 0;
    std::string text;
    std::uint32_t votes = 0;
};

struct NeighborhoodPollResult {
    std::uint32_t poll_id = 0;
    std::vector<NeighborhoodPollResultChoice> choices;
};

struct NeighborhoodPollVoteReceipt {
    std::uint32_t poll_id = 0;
    std::uint32_t response_id = 0;
    bool active = false;
};

struct NeighborhoodPollChoiceLabel {
    std::uint32_t id = 0;
    std::string text;
};

struct NeighborhoodPollEligibility {
    std::uint32_t poll_id = 0;
    bool may_vote = false;
};

// The eligibility record also limits visibility. A visible poll may be read-only.
struct NeighborhoodPolls {
    std::map<std::uint32_t, NeighborhoodPoll> catalog;
    std::map<std::uint32_t, std::string> labels;
    std::map<std::uint32_t, bool> eligibility;
    std::map<std::uint32_t, NeighborhoodPollResult> results;
    std::map<std::uint32_t, std::set<std::uint32_t>> votes;
    std::map<std::uint32_t, std::int64_t> pending_votes;
    bool enabled = false;
    bool catalog_received = false;
    bool labels_received = false;
    bool eligibility_received = false;
    bool votes_received = false;
    bool popup_requested = false;
    bool popup_offered = false;

    bool ready() const { return enabled && catalog_received && labels_received && eligibility_received && votes_received; }
    bool can_vote(std::uint32_t poll_id, std::uint32_t response_id, bool active, std::int64_t now_ms) const;
    bool has_vote(std::uint32_t poll_id, std::uint32_t response_id) const;
    bool vote_pending(std::uint32_t poll_id, std::int64_t now_ms) const;
};

std::optional<std::vector<NeighborhoodPoll>> decode_neighborhood_poll_catalog(const AppPacket& p);
std::optional<std::vector<NeighborhoodPollResult>> decode_neighborhood_poll_results(const AppPacket& p);
std::optional<std::vector<NeighborhoodPollVoteReceipt>> decode_neighborhood_poll_vote_receipts(const AppPacket& p);
std::optional<bool> decode_neighborhood_poll_enabled(const AppPacket& p);
std::optional<std::vector<NeighborhoodPollChoiceLabel>> decode_neighborhood_poll_labels(const AppPacket& p);
std::optional<std::vector<NeighborhoodPollEligibility>> decode_neighborhood_poll_eligibility(const AppPacket& p);
AppPacket encode_neighborhood_poll_vote(std::uint32_t poll_id, std::uint32_t response_id, bool active,
                                        std::span<const std::uint32_t> other_responses);

} // namespace hailstone::net
