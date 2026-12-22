// GameConnection: LDoN adventures over EQEmu's packets (net/adventure_packets.h). The windows are
// app/lua_ui_adventure.cpp's; the world server chooses the adventure, checks the group and answers with the offer
// (OP_AdventureDetails) or a refusal (OP_AdventureInfo).

#include <algorithm>
#include <format>
#include <string_view>

#include "core/ascii_case.h"
#include "core/log.h"
#include "game/sound_rules.h"
#include "net/game_connection.h"
#include "net/packet_io.h"

namespace hailstone::net {

namespace {

constexpr std::uint8_t kClassAdventureRecruiter = 60;
// EQEmu checks none. AdventureMgr_Process @0x41fa80 keeps the window within PlayerClient_IsWithinInteractRange(npc,
// 0, 20.0); the right click's own check is not traced.
constexpr float kRecruiterRange = 20.0f;
constexpr std::int64_t kAdventureReplyTimeoutMs = 8000; // EQEmu's pending action timers

bool adventure_notice_is(std::string_view text, std::string_view notice) {
    if (text.ends_with('.')) text.remove_suffix(1);
    return text == notice;
}

} // namespace

bool GameConnection::adventure_recruiter_available() const {
    const auto it = world_.spawns.find(adventure_.recruiter);
    const game::Spawn* me = world_.player();
    if (!in_zone_before_exit() || it == world_.spawns.end() || !me || !it->second.is_npc ||
        it->second.is_corpse || it->second.class_id != kClassAdventureRecruiter)
        return false;
    const glm::vec3 at = motion_known_ ? position_ : me->position;
    return glm::distance(at, it->second.position) <= kRecruiterRange;
}

bool GameConnection::open_adventure_recruiter(std::uint32_t npc) {
    auto it = world_.spawns.find(npc);
    const game::Spawn* me = world_.player();
    if (state_ != ConnectionState::InZone || it == world_.spawns.end() || !me || !it->second.is_npc ||
        it->second.is_corpse || it->second.class_id != kClassAdventureRecruiter)
        return false;
    glm::vec3 at = motion_known_ ? position_ : me->position;
    if (!(glm::distance(at, it->second.position) <= kRecruiterRange)) return false;
    if (adventure_.recruiter == npc && !adventure_.offer.empty()) {
        adventure_.window_open = true;
        return true;
    }
    if (adventure_.recruiter != npc) adventure_answer(false);
    adventure_.recruiter = npc;
    adventure_.window_open = true;
    adventure_.npc_text.clear();
    adventure_.notice.clear();
    recruiter_state_ = 0; // Send_OP_AdventureInfoRequest @0x420030: AdventureMgr_SetState(0) first
    send_zone(encode_adventure_info_request(npc));
    return true;
}

void GameConnection::set_adventure_window_open(bool open) {
    adventure_.window_open = open;
    if (open) return;
    adventure_.notice.clear();
    // CAdventureRequestWnd::AboutToHide @0x618420 runs Send_OP_LDoNButton_0041fe10: an offer up (state 2) is
    // declined, the recruiter's words (state 1) dismissed, and either resets the state, which forgets the recruiter.
    // In state 0 (a request awaiting its answer, an introduction not yet come, or an adventure) nothing changes, so a
    // later OP_AdventureInfo or OP_AdventureDetails shows the window again (0x420130, 0x4201b0).
    const std::uint8_t state = recruiter_state_;
    if (state == 2) adventure_answer(false);
    if (state == 1 || state == 2) {
        recruiter_state_ = 0;
        adventure_.recruiter = 0;
        adventure_.offer.clear();
        adventure_.npc_text.clear();
    }
}

void GameConnection::close_adventure_recruiter() { set_adventure_window_open(false); }

bool GameConnection::adventure_request_options_ready() const {
    return !adventure_.data.assigned && adventure_.offer.empty() && adventure_.notice.empty() &&
           adventure_recruiter_available();
}

bool GameConnection::adventure_request_ready() const {
    return adventure_request_options_ready() &&
           session_now_ms() >= std::max({adventure_.request_next_ms, adventure_offer_until_ms_, adventure_accept_until_ms_});
}

std::uint32_t GameConnection::adventure_request_refusal() const {
    // Send_OP_AdventureRequest @0x4209f0, in its order. (Its first test, an adventure already assigned (states 3 and
    // 4), asks eqstr 8511 and sends OP_LeaveAdventure on Yes (dialog 100, 0x420960). Here Request is off while
    // assigned and the Leave button asks that question instead: adventure_leave_question.)
    if (raid_.active) return iequals(raid_.leader, character_) ? 0 : 5137; // You must be the leader of your raid ...
    // GetNumPlayersInGroup(1) @0x7d5c10 counts every filled slot: the player's own, mercenaries and offline members.
    // A server extension's solo_adventure switch (game/server_ext.h) lets a player with no group ask; stock EQEmu
    // drops such a request unanswered.
    if ((!group_.active || group_.count() <= 1) && !server_ext().solo_adventure(*this))
        return 5125; // You must be in a group before we can send you on an Adventure.
    // The original compares the leader's spawn with the player's; a leader not yet known counts as someone else.
    if (group_.active && !group_.is_leader(character_)) return 5127; // You must be the leader of your group ...
    return 0;
}

std::string GameConnection::adventure_leave_question() const {
    return files_->strings.format(8511, {}); // Are you sure you want to leave the adventure?
}

void GameConnection::adventure_request(std::uint32_t risk, std::uint32_t type) {
    if (!adventure_request_ready() || risk < 1 || risk > 2 || type > 4) return;
    if (const std::uint32_t refusal = adventure_request_refusal()) {
        // 0x4209f0 refuses locally: the line becomes the window's text (0x420230, state 5) and nothing is sent.
        adventure_.npc_text = files_->strings.format(refusal, {});
        return;
    }
    const auto now = session_now_ms();
    adventure_.request_next_ms = now + 5000; // EQEmu's pTimerStartAdventureTimer
    adventure_offer_until_ms_ = now + kAdventureReplyTimeoutMs;
    adventure_requested_recruiter_ = adventure_.recruiter;
    adventure_.npc_text.clear();
    // Send_OP_AdventureRequest @0x4209f0: AdventureMgr_SetState(0), the recruiter kept for the answer.
    recruiter_state_ = 0;
    send_zone(encode_adventure_request(risk, adventure_.recruiter, type));
}

void GameConnection::adventure_answer(bool accept) {
    if (!in_zone_before_exit() || adventure_.offer.empty()) return;
    if (accept && (adventure_.data.assigned || !adventure_recruiter_available())) return;
    adventure_.offer.clear();
    recruiter_state_ = 0; // Send_OP_LDoNButton (0x41fed0 / 0x41ff80 / 0x41fe10): AdventureMgr_SetState(0)
    if (accept) adventure_accept_until_ms_ = session_now_ms() + kAdventureReplyTimeoutMs;
    send_zone(encode_ldon_button(accept));
}

bool GameConnection::adventure_leave_pending() const {
    return adventure_.data.assigned && in_zone_before_exit() &&
           session_now_ms() < adventure_leave_until_ms_;
}

bool GameConnection::adventure_leave_ready() const {
    return adventure_.data.assigned && in_zone_before_exit() && !adventure_leave_pending();
}

void GameConnection::adventure_leave() {
    if (!adventure_leave_ready()) return;
    adventure_leave_until_ms_ = session_now_ms() + kAdventureReplyTimeoutMs;
    send_zone(make_empty(Op::LeaveAdventure));
}

void GameConnection::handle_adventure_leave_denial(const SpecialMessage& m) {
    constexpr std::uint32_t kRedChat = 13;
    if (adventure_leave_pending() && m.speak_mode == 0 && m.sayer.empty() && m.type == kRedChat &&
        adventure_notice_is(m.message, "You cannot leave this adventure at this time")) {
        adventure_leave_until_ms_ = 0;
    }
}

void GameConnection::clear_adventure_assignment() {
    auto& a = adventure_;
    if (a.data.assigned) {
        ++adventure_assignment_revision_;
        if (a.window_open && adventure_recruiter_available()) set_recruiter_state(1);
    }
    a.data = {};
    a.timer_phase.reset();
    a.count = {};
    a.data_at = 0;
    adventure_leave_until_ms_ = 0;
}

void GameConnection::set_adventure_stats_open(bool open) {
    adventure_.stats_open = open;
    if (open) adventure_stats_request();
}

void GameConnection::set_adventure_leaderboard_open(bool open) {
    const bool was_open = adventure_.leaderboard_open;
    adventure_.leaderboard_open = open;
    if (open && !was_open) { // CAdventureLeaderboardWnd::Activate @0x617510 refreshes on hidden -> shown.
        const auto& s = adventure_.leaderboard_selection;
        adventure_leaderboard_request(s.order, s.theme, s.risk);
    }
}

bool GameConnection::adventure_stats_ready() const {
    return in_zone_before_exit() && session_now_ms() >= adventure_.stats_next_ms;
}

bool GameConnection::adventure_leaderboard_ready() const {
    return in_zone_before_exit() && !adventure_.leaderboard_inflight &&
           !adventure_.leaderboard_queued && session_now_ms() >= adventure_.leaderboard_next_ms;
}

std::int64_t GameConnection::adventure_elapsed_seconds() const {
    return std::max<std::int64_t>(0, session_now_ms() - adventure_.data_at) / 1000;
}

void GameConnection::adventure_stats_request() {
    // CAdventureStatsWnd::SendRequest @0x619570 gates requests for 10 s (EQEmu's own guard is 8 s).
    if (!adventure_stats_ready()) return;
    adventure_.stats_queued = false;
    adventure_.stats_next_ms = session_now_ms() + 10000;
    send_zone(encode_adventure_stats_request());
}

void GameConnection::adventure_leaderboard_request(std::uint32_t order, std::uint32_t theme, std::uint32_t risk) {
    if (!in_zone_before_exit() || order > 1 || theme >= kAdventureThemes || risk > 2) return;
    const AdventureLeaderboardSelection selection{order, theme, risk};
    if (selection != adventure_.leaderboard_selection) adventure_.leaderboard.reset();
    adventure_.leaderboard_selection = selection;
    adventure_.leaderboard_failed = false;
    if (adventure_.leaderboard_inflight == selection) {
        adventure_.leaderboard_queued = false;
        return;
    }
    adventure_.leaderboard_queued = true;
    adventure_frame();
}

void GameConnection::adventure_frame() {
    if (!in_zone_before_exit()) return;
    auto& a = adventure_;
    // Hailstone recovery: a missing or malformed reply must not lock Refresh forever. The wire has no request
    // id, so a reply delayed beyond this deadline cannot be distinguished from a later request's reply.
    if (a.leaderboard_inflight && session_now_ms() >= a.leaderboard_deadline_ms) {
        a.leaderboard_inflight.reset();
        a.leaderboard_failed = true;
    }
    if (a.stats_queued && adventure_stats_ready()) adventure_stats_request();
    // CAdventureLeaderboardWnd::SendRequest @0x6173e0 gates requests for 10 s; EQEmu also drops requests
    // inside its 4 s guard. EQEmu replies carry no category, so serialize them and keep the latest selection.
    if (!a.leaderboard_queued || a.leaderboard_inflight || session_now_ms() < a.leaderboard_next_ms) return;
    a.leaderboard_inflight = a.leaderboard_selection;
    a.leaderboard_queued = false;
    a.leaderboard_failed = false;
    a.leaderboard_next_ms = session_now_ms() + 10000;
    a.leaderboard_deadline_ms = session_now_ms() + 30000;
    const auto& s = *a.leaderboard_inflight;
    send_zone(encode_adventure_leaderboard_request(s.order, s.theme, s.risk));
}

void GameConnection::reset_adventure_for_zone() {
    auto& a = adventure_;
    clear_adventure_assignment();
    ++adventure_assignment_revision_;
    adventure_requested_recruiter_ = 0;
    adventure_offer_until_ms_ = adventure_accept_until_ms_ = 0;
    recruiter_state_ = 0;
    a.recruiter = 0;
    a.npc_text.clear();
    a.offer.clear();
    a.notice.clear();
    a.request_next_ms = a.stats_next_ms = a.leaderboard_next_ms = a.leaderboard_deadline_ms = 0;
    a.leaderboard_inflight.reset();
    a.leaderboard_failed = false;
    a.stats_queued = a.stats_open;
    a.leaderboard_queued = a.leaderboard_open;
    if (a.leaderboard_open) a.leaderboard.reset();
}

bool GameConnection::handle_adventure_status(const AppPacket& p) {
    auto& a = adventure_;
    switch (p.opcode) {
    case kOpAdventureStateClear:
        clear_adventure_assignment();
        a.recruiter = 0;
        a.offer.clear();
        a.npc_text.clear();
        a.notice.clear();
        adventure_requested_recruiter_ = 0;
        adventure_offer_until_ms_ = adventure_accept_until_ms_ = 0;
        recruiter_state_ = 0;
        return true;
    case kOpAdventureTimer:
        if (auto timer = decode_adventure_timer(p)) {
            if (!a.data.assigned) ++adventure_assignment_revision_;
            a.data.assigned = true;
            a.timer_phase = timer->phase;
            const bool entering = a.entry_phase();
            a.data.time_to_enter = entering ? timer->seconds : 0;
            a.data.time_left = entering ? 0 : timer->seconds;
            a.data_at = session_now_ms();
            a.offer.clear();
            a.notice.clear();
            adventure_requested_recruiter_ = 0;
            adventure_offer_until_ms_ = adventure_accept_until_ms_ = 0;
            recruiter_state_ = 0;
        }
        return true;
    case kOpAdventureNotice:
        if (auto message = decode_adventure_notice(p)) {
            a.notice = files_->strings.format(*message, {});
            a.offer.clear();
            a.window_open = true;
            adventure_requested_recruiter_ = 0;
            adventure_offer_until_ms_ = adventure_accept_until_ms_ = 0;
            recruiter_state_ = 0;
        }
        return true;
    case kOpAdventureDiverted:
        system(4559, {}, 13);
        return true;
    default:
        return false;
    }
}

void GameConnection::handle_adventure(Op op, const AppPacket& p) {
    auto& a = adventure_;
    switch (op) {
    case Op::AdventureInfo:
        if (auto v = decode_adventure_text(p)) {
            a.notice.clear();
            // EQEmu uses this notice for both a successful leave and an expired assignment (zone/client.cpp
            // Client::ClearCurrentAdventure, zone/worldserver.cpp ServerOP_AdventureDataClear). RoF2 matches no
            // text: AdventureMgr_HandleAdventureInfo @0x420130 enters state 1, the request state, on every
            // AdventureInfo, which also ends the assignment's states 3 / 4. This client keeps the assignment for
            // other notices and clears it only on this one.
            if (adventure_notice_is(*v, "You are not currently assigned to an adventure")) {
                clear_adventure_assignment();
                if (a.window_open && adventure_recruiter_available()) a.npc_text = std::move(*v);
                else ui_message(*v);
                break;
            }
            a.npc_text = std::move(*v);
            if (!a.recruiter) ui_message(a.npc_text); // a notice with no window open
            else {
                // AdventureMgr_HandleAdventureInfo @0x420130: state 1, its range-check clock started, and the window
                // shown, also when it was closed while the request or introduction was on its way.
                a.window_open = true;
                if (!a.data.assigned && a.offer.empty()) set_recruiter_state(1);
            }
        }
        break;
    case Op::AdventureDetails:
        if (auto v = decode_adventure_text(p)) {
            // The reply does not identify its recruiter. A player who opens another recruiter while waiting
            // should never see the first recruiter's offer under the second one.
            const bool same_recruiter = adventure_requested_recruiter_ == 0 ||
                                        adventure_requested_recruiter_ == a.recruiter;
            adventure_requested_recruiter_ = 0;
            adventure_offer_until_ms_ = 0;
            if (a.recruiter && same_recruiter && !a.data.assigned && !v->empty()) {
                // AdventureMgr_HandleAdventureDetails @0x4201b0: state 2, its range-check clock started, and the
                // window shown, also when it was closed while the request was answered (closing it keeps the
                // recruiter in state 0); the player accepts or declines, and closing it again declines.
                a.offer = std::move(*v);
                a.notice.clear();
                a.window_open = true;
                set_recruiter_state(2);
            } else {
                // No recruiter (the player zoned, or the recruiter's words were dismissed), another recruiter
                // opened since the request, or already on an adventure. RoF2 shows this offer too, and its range
                // check (AdventureMgr_Process @0x41fa80) then hides the window with no recruiter in reach,
                // declining it; this client declines at once.
                send_zone(encode_ldon_button(false));
                a.offer.clear();
                if (!a.data.assigned && a.window_open && adventure_recruiter_available()) set_recruiter_state(1);
                else recruiter_state_ = 0;
            }
        }
        break;
    case Op::AdventureData:
        if (auto v = decode_adventure_data(p)) {
            // AdventureMgr_HandleAdventureData @0x420320 enters state 3 (entry timer) or 4 (completion timer)
            // and leaves the state alone when both timers are zero, as in EQEmu's finished-only snapshot.
            if (!v->assigned) {
                clear_adventure_assignment();
                break;
            }
            if (!a.data.assigned || v->text != a.data.text) {
                ++adventure_assignment_revision_;
                a.count = {};
                adventure_leave_until_ms_ = 0;
            }
            a.data = std::move(*v);
            a.timer_phase.reset();
            a.data_at = session_now_ms();
            a.offer.clear();
            a.notice.clear();
            adventure_requested_recruiter_ = 0;
            adventure_offer_until_ms_ = adventure_accept_until_ms_ = 0;
            recruiter_state_ = 0;
        }
        break;
    case Op::AdventureUpdate:
        // AdventureMgr_HandleAdventureUpdate @0x4204e0 stores the count whatever the state and shows it only in
        // state 4 (the completion timer). This client drops a count with no assignment: EQEmu can send the final
        // count after the finish, and it must not show under the next adventure. What is shown is the same.
        if (auto v = decode_adventure_count(p); v && a.data.assigned) a.count = *v;
        break;
    case Op::AdventureFinish:
        if (auto v = decode_adventure_finish(p)) {
            // RoF2's OP_AdventureFinish branch @0x4206eb resets the assignment and hides the request window.
            clear_adventure_assignment();
            a.offer.clear();
            a.npc_text.clear();
            a.notice.clear();
            a.recruiter = 0;
            recruiter_state_ = 0;
            a.window_open = false;
            // EQEmu sends no chat line with it; this client's lines.
            ui_message(v->won ? std::format("You have completed the adventure and earned {} points.", v->points)
                              : std::string("You have failed the adventure."));
            // The finish's wave (0x4207a7 won, 0x4207e7 failed): 0x8d for a won adventure, 0x8c for a failed
            // one, EqSoundManager::WavePlay(..., 0).
            SoundCue cue;
            cue.kind = SoundCue::Kind::Wave;
            cue.spell = v->won ? game::kSoundEndQuest : game::kSoundAdventureFailed;
            presentation_.sound_cues.push_back(cue);
        }
        break;
    case Op::AdventurePointsUpdate:
        if (auto v = decode_adventure_points(p)) {
            a.points = *v;
            // RoF2's points handler @0x4208f5 also sends OP_AdventureStatsRequest whenever the stats window exists
            // (CDisplay::InitGameUI creates it, so open or not). This client queues it behind the ten-second
            // request guard instead, as EQEmu drops a request inside its own eight seconds.
            a.stats_queued = true;
        }
        break;
    case Op::AdventureStatsReply:
        if (auto v = decode_adventure_stats(p)) a.stats = *v;
        break;
    case Op::AdventureLeaderboardReply:
        if (auto v = decode_adventure_leaderboard(p); v && a.leaderboard_inflight) {
            if (*a.leaderboard_inflight == a.leaderboard_selection) a.leaderboard = std::move(*v);
            a.leaderboard_inflight.reset();
            a.leaderboard_failed = false;
            adventure_frame();
        }
        break;
    default:
        break;
    }
}

} // namespace hailstone::net
