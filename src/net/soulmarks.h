#pragma once

#include "net/soulmark_packets.h"

namespace hailstone::net {

enum class SoulmarkPhase { Waiting, Ready, Unavailable };

struct SoulmarkState {
    std::string character;
    std::string account;
    std::vector<SoulmarkRecord> records;
    std::uint64_t revision = 0;
    SoulmarkCategory compose = SoulmarkCategory::None;
    SoulmarkPhase phase = SoulmarkPhase::Unavailable;
    bool open = false;

private:
    friend class GameConnection;
    void remember_unanswered_account();
    std::int64_t deadline_ms = 0;
    std::int64_t next_inquiry_ms = 0;
    std::int64_t next_add_ms = 0;
    std::int64_t next_change_ms = 0;
    std::optional<std::string> uncertain_account;
};

} // namespace hailstone::net
