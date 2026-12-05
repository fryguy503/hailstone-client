#include "net/neighborhood_poll_packets.h"

#include <algorithm>
#include <utility>

#include "net/packet_io.h"

namespace hailstone::net {

namespace {

constexpr std::size_t kMaxEntries = 4096;
std::string read_text(ByteReader& r, std::size_t maximum = 4096) {
    const auto length = r.le<std::uint32_t>();
    if (length > maximum) throw std::length_error("neighborhood poll text");
    if (length == 0) return {};
    const auto bytes = r.bytes(length);
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

void check_count(const ByteReader& r, std::uint32_t count, std::size_t maximum, std::size_t minimum_record_size) {
    if (count > maximum || count > r.remaining() / minimum_record_size)
        throw std::length_error("neighborhood poll count");
}

void check_end(const ByteReader& r) {
    if (!r.empty()) throw std::length_error("trailing neighborhood poll data");
}

} // namespace

std::optional<std::vector<NeighborhoodPoll>> decode_neighborhood_poll_catalog(const AppPacket& p) {
    if (p.opcode != kOpNeighborhoodPollCatalog && p.opcode != kOpNeighborhoodPollUpdate) return std::nullopt;
    return detail::decode_with(p, [&](ByteReader& r) {
        const auto count = r.le<std::uint16_t>();
        check_count(r, count, p.opcode == kOpNeighborhoodPollUpdate ? 1 : kMaxEntries, 46);
        std::vector<NeighborhoodPoll> polls;
        polls.reserve(count);
        for (std::uint16_t i = 0; i < count; ++i) {
            NeighborhoodPoll poll;
            poll.id = r.le<std::uint32_t>();
            r.skip(4); // poll type
            poll.order = r.le<std::uint32_t>();
            poll.question = read_text(r);
            r.skip(8); // start and end times
            const auto status = r.le<std::uint32_t>();
            if (status > static_cast<std::uint32_t>(NeighborhoodPollStatus::Archived))
                throw std::length_error("neighborhood poll status");
            poll.status = static_cast<NeighborhoodPollStatus>(status);
            r.skip(4); // server-independent flag
            const auto choice_count = r.le<std::uint32_t>();
            check_count(r, choice_count, kMaxNeighborhoodPollChoices, 8);
            poll.choices.reserve(choice_count);
            for (std::uint32_t j = 0; j < choice_count; ++j) {
                NeighborhoodPollChoice choice;
                choice.id = r.le<std::uint32_t>();
                choice.order = r.le<std::uint32_t>();
                poll.choices.push_back(choice);
            }
            poll.answer_limit = r.le<std::uint32_t>();
            (void)read_text(r); // polling location
            poll.hide_results = r.le<std::uint8_t>() != 0;
            poll.listed = r.le<std::uint8_t>() != 0;
            std::stable_sort(poll.choices.begin(), poll.choices.end(), [](const auto& a, const auto& b) {
                return a.order < b.order;
            });
            std::set<std::uint32_t> choice_ids;
            for (const auto& choice : poll.choices) {
                if (!choice_ids.insert(choice.id).second) throw std::length_error("duplicate poll choice");
            }
            polls.push_back(std::move(poll));
        }
        check_end(r);
        return polls;
    });
}

std::optional<std::vector<NeighborhoodPollResult>> decode_neighborhood_poll_results(const AppPacket& p) {
    if (p.opcode != kOpNeighborhoodPollResults) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        const auto count = r.le<std::uint16_t>();
        check_count(r, count, kMaxEntries, 8);
        std::vector<NeighborhoodPollResult> polls;
        polls.reserve(count);
        for (std::uint16_t i = 0; i < count; ++i) {
            NeighborhoodPollResult poll;
            poll.poll_id = r.le<std::uint32_t>();
            const auto choice_count = r.le<std::uint32_t>();
            check_count(r, choice_count, kMaxNeighborhoodPollChoices, 16);
            poll.choices.reserve(choice_count);
            for (std::uint32_t j = 0; j < choice_count; ++j) {
                NeighborhoodPollResultChoice choice;
                choice.id = r.le<std::uint32_t>();
                choice.text = read_text(r, 512);
                choice.votes = r.le<std::uint32_t>();
                r.skip(4); // extra result metadata
                poll.choices.push_back(std::move(choice));
            }
            polls.push_back(std::move(poll));
        }
        check_end(r);
        return polls;
    });
}

std::optional<std::vector<NeighborhoodPollVoteReceipt>> decode_neighborhood_poll_vote_receipts(const AppPacket& p) {
    if (p.opcode != kOpNeighborhoodPollVoteReceipt) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        const auto count = r.le<std::uint16_t>();
        check_count(r, count, kMaxEntries, 17);
        std::vector<NeighborhoodPollVoteReceipt> votes;
        votes.reserve(count);
        for (std::uint16_t i = 0; i < count; ++i) {
            NeighborhoodPollVoteReceipt vote;
            vote.poll_id = r.le<std::uint32_t>();
            r.skip(4); // voter identifier is local to the server
            vote.response_id = r.le<std::uint32_t>();
            (void)read_text(r); // receipt note
            vote.active = r.le<std::uint8_t>() != 0;
            votes.push_back(vote);
        }
        check_end(r);
        return votes;
    });
}

std::optional<bool> decode_neighborhood_poll_enabled(const AppPacket& p) {
    if (p.opcode != kOpNeighborhoodPollEnabled || p.data.size() != 1) return std::nullopt;
    return p.data.front() != std::byte{0};
}

std::optional<std::vector<NeighborhoodPollChoiceLabel>> decode_neighborhood_poll_labels(const AppPacket& p) {
    if (p.opcode != kOpNeighborhoodPollLabels) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        const auto count = r.le<std::uint16_t>();
        check_count(r, count, kMaxEntries, 8);
        std::vector<NeighborhoodPollChoiceLabel> labels;
        labels.reserve(count);
        for (std::uint16_t i = 0; i < count; ++i) {
            const auto id = r.le<std::uint32_t>();
            labels.push_back({id, read_text(r, 512)});
        }
        check_end(r);
        return labels;
    });
}

std::optional<std::vector<NeighborhoodPollEligibility>> decode_neighborhood_poll_eligibility(const AppPacket& p) {
    if (p.opcode != kOpNeighborhoodPollEligibility) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        const auto count = r.le<std::uint32_t>();
        check_count(r, count, kMaxEntries, 5);
        std::vector<NeighborhoodPollEligibility> eligibility;
        eligibility.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto id = r.le<std::uint32_t>();
            eligibility.push_back({id, r.le<std::uint8_t>() != 0});
        }
        check_end(r);
        return eligibility;
    });
}

AppPacket encode_neighborhood_poll_vote(std::uint32_t poll_id, std::uint32_t response_id, bool active,
                                        std::span<const std::uint32_t> other_responses) {
    ByteWriter w;
    w.le(poll_id);
    w.le(response_id);
    w.le<std::uint8_t>(active ? 1 : 0);
    w.le<std::uint32_t>(static_cast<std::uint32_t>(other_responses.size()));
    for (const auto other : other_responses) w.le(other);
    return AppPacket(kOpNeighborhoodPollVote, w.take());
}

bool NeighborhoodPolls::has_vote(std::uint32_t poll_id, std::uint32_t response_id) const {
    const auto it = votes.find(poll_id);
    return it != votes.end() && it->second.contains(response_id);
}

bool NeighborhoodPolls::vote_pending(std::uint32_t poll_id, std::int64_t now_ms) const {
    const auto it = pending_votes.find(poll_id);
    return it != pending_votes.end() && now_ms < it->second;
}

bool NeighborhoodPolls::can_vote(std::uint32_t poll_id, std::uint32_t response_id, bool active, std::int64_t now_ms) const {
    if (!ready() || vote_pending(poll_id, now_ms)) return false;
    const auto rule = eligibility.find(poll_id);
    if (rule == eligibility.end() || !rule->second) return false;
    const auto entry = catalog.find(poll_id);
    if (entry == catalog.end() || entry->second.status != NeighborhoodPollStatus::Open ||
        !labels.contains(response_id)) return false;
    const auto& poll = entry->second;
    if (std::ranges::find(poll.choices, response_id, &NeighborhoodPollChoice::id) == poll.choices.end()) return false;
    if (has_vote(poll_id, response_id) == active) return false;
    const auto prior_votes = votes.find(poll_id);
    if (!active) return poll.answer_limit > 1;
    return poll.answer_limit < 2 || prior_votes == votes.end() || prior_votes->second.size() < poll.answer_limit;
}

} // namespace hailstone::net
