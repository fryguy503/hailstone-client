#include "app/lua_ui_windows.h"

#include <algorithm>
#include <optional>
#include <string>

#include "net/game_connection.h"

namespace hailstone::app {

namespace {

using net::NeighborhoodPoll;
using net::NeighborhoodPollStatus;
using net::NeighborhoodPolls;

const char* status_text(NeighborhoodPollStatus status) {
    switch (status) {
    case NeighborhoodPollStatus::Initialized:
    case NeighborhoodPollStatus::Upcoming: return "Upcoming";
    case NeighborhoodPollStatus::Open: return "Open";
    case NeighborhoodPollStatus::Closed: return "Closed";
    case NeighborhoodPollStatus::Archived: return "Archived";
    }
    return "";
}

class NeighborhoodPollWindow final : public StockWindow {
public:
    NeighborhoodPollWindow() : StockWindow("VoteWnd", false) {}

    bool shown(UiHost& host) override {
        if (!host.conn || !host.conn->in_zone() || !host.conn->neighborhood_polls().ready()) {
            open_ = false;
            poll_id_.reset();
            choice_id_.reset();
            return false;
        }
        return open_ || host.conn->neighborhood_polls().popup_requested;
    }

    void set_shown(UiHost& host, bool show) override {
        if (!host.conn || !host.conn->in_zone()) return;
        open_ = show && host.conn->neighborhood_polls().ready();
        if (!show) host.conn->dismiss_neighborhood_polls();
    }

    void child(UiHost& host, std::string_view id, Child& out) override {
        if (!host.conn) return;
        const auto& polls = host.conn->neighborhood_polls();
        const auto* poll = current_poll(polls);
        if (id == "VW_Question_Label") {
            if (poll) out.text = poll->question;
        } else if (id == "VW_Submit_Button") {
            const bool selected = poll && choice_id_.has_value();
            const bool remove = selected && polls.has_vote(poll->id, *choice_id_);
            out.text = remove && poll->answer_limit > 1 ? "Remove Vote" : "Vote";
            out.enabled = selected && host.conn->can_vote_in_neighborhood_poll(poll->id, *choice_id_, !remove);
            out.shown = poll && poll->status == NeighborhoodPollStatus::Open;
        } else if (id == "VW_Status_Label" && poll) {
            if (host.conn->neighborhood_poll_vote_pending(poll->id)) out.text = "Waiting for the server to confirm your vote.";
            else if (poll->status == NeighborhoodPollStatus::Open && polls.votes.contains(poll->id)) out.text = "Vote recorded";
            else if (poll->status >= NeighborhoodPollStatus::Closed && poll->hide_results) out.text = "Results are private.";
        }
    }

    bool click(UiHost& host, std::string_view id, std::string_view button, bool) override {
        if (!host.conn || button != "left") return false;
        if (id == "VW_Close_Button") {
            set_shown(host, false);
            return true;
        }
        if (id != "VW_Submit_Button") return false;
        const auto& polls = host.conn->neighborhood_polls();
        const auto* poll = current_poll(polls);
        if (!poll || !choice_id_) return false;
        return host.conn->vote_in_neighborhood_poll(poll->id, *choice_id_, !polls.has_vote(poll->id, *choice_id_));
    }

    const ListData* list(UiHost& host, std::string_view id) override {
        if (!host.conn) return nullptr;
        const auto& polls = host.conn->neighborhood_polls();
        const auto* poll = current_poll(polls);
        if (id == "VW_PollList") {
            fill_catalog(polls);
            return &poll_list_;
        }
        if (id == "VW_ChoiceList") {
            fill_choices(polls, poll);
            return &choice_list_;
        }
        return nullptr;
    }

    bool list_click(UiHost& host, std::string_view id, int row, bool right, int) override {
        if (!host.conn || !shown(host) || right || row < 0) return false;
        const auto& polls = host.conn->neighborhood_polls();
        if (id == "VW_PollList" && static_cast<std::size_t>(row) < poll_rows_.size()) {
            const auto selected = poll_rows_[static_cast<std::size_t>(row)];
            if (!polls.eligibility.contains(selected) || !polls.catalog.contains(selected)) return false;
            poll_id_ = selected;
            choice_id_.reset();
            return true;
        }
        if (id == "VW_ChoiceList" && static_cast<std::size_t>(row) < choice_rows_.size()) {
            const auto* poll = current_poll(polls);
            if (!poll || poll->status != NeighborhoodPollStatus::Open || choice_poll_id_ != poll->id) return false;
            choice_id_ = choice_rows_[static_cast<std::size_t>(row)];
            return true;
        }
        return false;
    }

private:
    const NeighborhoodPoll* current_poll(const NeighborhoodPolls& polls) {
        if (poll_id_ && polls.eligibility.contains(*poll_id_)) {
            const auto found = polls.catalog.find(*poll_id_);
            if (found != polls.catalog.end()) return &found->second;
        }
        poll_id_.reset();
        choice_id_.reset();
        const NeighborhoodPoll* best = nullptr;
        for (const auto& [id, poll] : polls.catalog) {
            if (!polls.eligibility.contains(id)) continue;
            const bool open = poll.status == NeighborhoodPollStatus::Open;
            const bool best_open = best && best->status == NeighborhoodPollStatus::Open;
            if (!best || (open && !best_open) || (open == best_open && poll.order < best->order)) best = &poll;
        }
        if (best) poll_id_ = best->id;
        return best;
    }

    void fill_catalog(const NeighborhoodPolls& polls) {
        poll_rows_.clear();
        poll_list_ = {};
        poll_list_.columns = 2;
        poll_list_.labels = {"Poll", "Status"};
        poll_list_.widths = {260, 110};
        for (const auto& [id, poll] : polls.catalog) {
            if (polls.eligibility.contains(id)) poll_rows_.push_back(id);
        }
        std::stable_sort(poll_rows_.begin(), poll_rows_.end(), [&polls](std::uint32_t a, std::uint32_t b) {
            return polls.catalog.at(a).order < polls.catalog.at(b).order;
        });
        for (const auto id : poll_rows_) {
            const auto& poll = polls.catalog.at(id);
            if (poll_id_ == id) poll_list_.selected = static_cast<int>(poll_list_.rows.size());
            poll_list_.rows.push_back({{poll.question, status_text(poll.status)}});
        }
    }

    void fill_choices(const NeighborhoodPolls& polls, const NeighborhoodPoll* poll) {
        choice_rows_.clear();
        choice_poll_id_ = poll ? poll->id : 0;
        choice_list_ = {};
        choice_list_.columns = 2;
        choice_list_.labels = {"Answer", "Status"};
        choice_list_.widths = {260, 110};
        if (!poll) return;
        if (poll->status >= NeighborhoodPollStatus::Closed && !poll->hide_results) {
            const auto result = polls.results.find(poll->id);
            if (result == polls.results.end()) return;
            choice_list_.labels[1] = "Votes";
            for (const auto& entry : result->second.choices) {
                const auto label = polls.labels.find(entry.id);
                const auto& text = label == polls.labels.end() ? entry.text : label->second;
                choice_list_.rows.push_back({{text, std::to_string(entry.votes)}});
            }
        } else if (poll->status == NeighborhoodPollStatus::Open) {
            for (const auto& entry : poll->choices) {
                const auto label = polls.labels.find(entry.id);
                if (label == polls.labels.end()) continue;
                if (choice_id_ == entry.id) choice_list_.selected = static_cast<int>(choice_list_.rows.size());
                const auto active = polls.has_vote(poll->id, entry.id);
                choice_rows_.push_back(entry.id);
                choice_list_.rows.push_back({{label->second, active ? "Voted" : ""}});
            }
        }
    }

    std::optional<std::uint32_t> poll_id_, choice_id_;
    std::uint32_t choice_poll_id_ = 0;
    std::vector<std::uint32_t> poll_rows_, choice_rows_;
    ListData poll_list_, choice_list_;
};

} // namespace

void add_neighborhood_poll_window(std::vector<std::unique_ptr<StockWindow>>& out) {
    out.push_back(std::make_unique<NeighborhoodPollWindow>());
}

} // namespace hailstone::app
