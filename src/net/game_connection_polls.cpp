#include "net/game_connection.h"

#include <algorithm>
#include <utility>

namespace hailstone::net {

namespace {

void offer_poll_window(NeighborhoodPolls& polls) {
    if (!polls.ready() || polls.popup_offered) return;
    for (const auto& [id, poll] : polls.catalog) {
        const auto rule = polls.eligibility.find(id);
        if (poll.status == NeighborhoodPollStatus::Open && poll.listed && rule != polls.eligibility.end() &&
            rule->second && !polls.votes.contains(id)) {
            polls.popup_requested = true;
            polls.popup_offered = true;
            break;
        }
    }
}

void apply_vote_receipt(NeighborhoodPolls& polls, const NeighborhoodPollVoteReceipt& receipt) {
    const auto poll = polls.catalog.find(receipt.poll_id);
    if (poll != polls.catalog.end() &&
        std::ranges::find(poll->second.choices, receipt.response_id, &NeighborhoodPollChoice::id) ==
            poll->second.choices.end()) return;
    if (receipt.active) {
        auto& votes = polls.votes[receipt.poll_id];
        if (poll != polls.catalog.end() && poll->second.answer_limit < 2) votes.clear();
        if (votes.size() < kMaxNeighborhoodPollChoices) votes.insert(receipt.response_id);
    } else {
        const auto votes = polls.votes.find(receipt.poll_id);
        if (votes != polls.votes.end()) {
            votes->second.erase(receipt.response_id);
            if (votes->second.empty()) polls.votes.erase(votes);
        }
    }
    polls.pending_votes.erase(receipt.poll_id);
}

constexpr std::size_t kMaxCachedPolls = 4096;
constexpr std::size_t kMaxCachedResults = 256;

} // namespace

void GameConnection::reset_neighborhood_polls() {
    neighborhood_polls_ = {};
}

void GameConnection::dismiss_neighborhood_polls() {
    neighborhood_polls_.popup_requested = false;
}

bool GameConnection::neighborhood_poll_vote_pending(std::uint32_t poll_id) const {
    return neighborhood_polls_.vote_pending(poll_id, session_now_ms());
}

bool GameConnection::can_vote_in_neighborhood_poll(std::uint32_t poll_id, std::uint32_t response_id, bool enabled) const {
    return in_zone_before_exit() && !zone_change_pending_ &&
           neighborhood_polls_.can_vote(poll_id, response_id, enabled, session_now_ms());
}

bool GameConnection::vote_in_neighborhood_poll(std::uint32_t poll_id, std::uint32_t response_id, bool enabled) {
    auto& polls = neighborhood_polls_;
    const auto current = [this, poll_id, response_id, enabled] {
        return can_vote_in_neighborhood_poll(poll_id, response_id, enabled);
    };
    if (!current()) return false;
    const auto& poll = polls.catalog.at(poll_id);
    std::vector<std::uint32_t> other_votes;
    if (poll.answer_limit > 1) {
        for (const auto& choice : poll.choices) {
            if (choice.id != response_id && polls.has_vote(poll_id, choice.id))
                other_votes.push_back(choice.id);
        }
    }
    const auto generation = interaction_context();
    const bool sent = send_zone(encode_neighborhood_poll_vote(poll_id, response_id, enabled, other_votes), true,
                                [this, generation, current] { return interaction_context() == generation && current(); });
    if (sent) polls.pending_votes[poll_id] = session_now_ms() + 8000;
    return sent;
}

bool GameConnection::handle_neighborhood_poll(const AppPacket& p) {
    auto& polls = neighborhood_polls_;
    const bool live = state_ == ConnectionState::ZoneEntering || in_zone_before_exit();
    switch (p.opcode) {
    case kOpNeighborhoodPollEnabled:
        if (const auto enabled = decode_neighborhood_poll_enabled(p); live && enabled) {
            polls.enabled = *enabled;
            if (!polls.enabled) {
                polls.popup_requested = false;
                polls.popup_offered = false;
                polls.pending_votes.clear();
            }
        }
        break;
    case kOpNeighborhoodPollCatalog:
    case kOpNeighborhoodPollUpdate:
        if (auto catalog = decode_neighborhood_poll_catalog(p); live && catalog) {
            if (p.opcode == kOpNeighborhoodPollCatalog) {
                polls.catalog.clear();
                polls.catalog_received = true;
            }
            for (auto& entry : *catalog) {
                if (const auto cached = polls.votes.find(entry.id); cached != polls.votes.end()) {
                    std::erase_if(cached->second, [&entry](std::uint32_t id) {
                        return std::ranges::find(entry.choices, id, &NeighborhoodPollChoice::id) == entry.choices.end();
                    });
                    if (cached->second.empty()) polls.votes.erase(cached);
                }
                const auto existing = polls.catalog.find(entry.id);
                if (existing != polls.catalog.end() && p.opcode == kOpNeighborhoodPollUpdate) {
                    existing->second.status = entry.status;
                } else if (polls.catalog.size() < kMaxCachedPolls) {
                    polls.catalog.insert_or_assign(entry.id, std::move(entry));
                }
            }
        }
        break;
    case kOpNeighborhoodPollLabels:
        if (auto labels = decode_neighborhood_poll_labels(p); live && labels) {
            polls.labels_received = true;
            for (auto& label : *labels) {
                if (polls.labels.size() < kMaxCachedPolls || polls.labels.contains(label.id))
                    polls.labels.insert_or_assign(label.id, std::move(label.text));
            }
        }
        break;
    case kOpNeighborhoodPollEligibility:
        if (const auto eligibility = decode_neighborhood_poll_eligibility(p); live && eligibility) {
            polls.eligibility_received = true;
            polls.eligibility.clear();
            for (const auto& rule : *eligibility) polls.eligibility.insert_or_assign(rule.poll_id, rule.may_vote);
        }
        break;
    case kOpNeighborhoodPollVoteReceipt:
        if (const auto votes = decode_neighborhood_poll_vote_receipts(p); live && votes) {
            polls.votes_received = true;
            for (const auto& receipt : *votes) {
                if (polls.votes.size() < kMaxCachedPolls || polls.votes.contains(receipt.poll_id))
                    apply_vote_receipt(polls, receipt);
            }
        }
        break;
    case kOpNeighborhoodPollResults:
        if (auto results = decode_neighborhood_poll_results(p); live && results) {
            for (auto& result : *results) {
                if (polls.results.size() < kMaxCachedResults || polls.results.contains(result.poll_id))
                    polls.results.insert_or_assign(result.poll_id, std::move(result));
            }
        }
        break;
    default:
        return false;
    }
    if (live) offer_poll_window(polls);
    return true;
}

} // namespace hailstone::net
