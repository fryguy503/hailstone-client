// Zone resume on the connection (net/resume_packets.h; Hailstorm's client-resume.md): the grant of capability bit 3
// and the zone's offers (change CR1), the resync bracket and its merge (change CR2, net/resync_state.h), the
// client-asked resync (change CR5, net/resync_ask.h), the resume engine (change CR3, net/resume_engine.h), the
// planned move that starts it (change CR4) and a crash takeover's clean-up (change CR6). An
// extension past RoF2. Nothing here runs until a world's OP_HailstoneHandshake granted kCapResume to a hello that
// asked for it; a stock EQEmu world sends no handshake, and OP_HailstoneResume is then not read, so no bracket ever
// opens, every spawn record replaces its spawn as before, no offer arms the engine and every link death is the
// stock one.

#include "net/game_connection.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/log.h"
#include "core/ui_revision.h"
#include "net/resume_engine.h"
#include "net/resume_packets.h"

namespace hailstone::net {

void GameConnection::reset_resume() {
    hello_caps_ = 0;
    resume_granted_ = false;
    resume_offer_.reset();
    resume_offers_ = 0;
    resume_offer_at_ = {};
    resync_.abandon();
    last_resync_.reset();
    abandon_resume();
    resume_starts_ = resumes_ = 0;
    resume_moves_ = resume_fences_ = 0;
    last_resume_.reset();
    pending_placement_ = 0;
    resume_last_hello_token_.reset();
    zone_blackout_until_ = {};
}

void GameConnection::leave_resume_zone_in() {
    resume_offer_.reset();
    resume_offers_ = 0;
    if (auto s = resync_.abandon()) close_resync(*s);
    // An offer arms the engine only for the zone session it came on (Hailstorm's C5-3 notes): a new one starts unarmed.
    abandon_resume();
}

void GameConnection::handle_resume(const AppPacket& p) {
    const auto v = decode_resume(p);
    if (!v) {
        log::warn("zone resume: a bad OP_HailstoneResume ({} bytes) ignored", p.data.size());
        return;
    }
    if (!v->known) {
        log::info("zone resume: OP_HailstoneResume format {} kind {} is not known here; ignored", v->format, v->kind);
        return;
    }
    switch (static_cast<ResumeKind>(v->kind)) {
    case ResumeKind::Offer: {
        // An offer names the owner first; one without a target leaves nowhere to resume at.
        if (v->targets.empty()) {
            log::warn("zone resume: an offer without a target ignored");
            return;
        }
        const bool first = !resume_offer_;
        resume_offer_ = *v;
        resume_.offer(*v); // arms the engine (CR3); while resuming, the next hellos send this token
        ++resume_offers_;
        resume_offer_at_ = options_.session.clock ? options_.session.clock() : std::chrono::steady_clock::now();
        if (first)
            log::info("zone resume: offered (silence {} ms, window {} s, refresh {} s, {} target{})", v->silence_ms,
                      v->window_s, v->refresh_s, v->targets.size(), v->targets.size() == 1 ? "" : "s");
        return;
    }
    case ResumeKind::Move:
        handle_resume_move(*v);
        return;
    case ResumeKind::ResyncBegin:
        handle_resync_begin(*v);
        return;
    case ResumeKind::ResyncEnd:
        handle_resync_end(*v);
        return;
    case ResumeKind::Accepted:
    case ResumeKind::Refused:
        // Answers to a hello come on the attempt's own session (resume_tick), never on the zone session.
        log::debug("zone resume: OP_HailstoneResume kind {} on the zone session ignored", v->kind);
        return;
    }
}

// ---- the resume engine (client-resume.md sections 6 and 12, change CR3) ----

namespace {
std::chrono::steady_clock::time_point resume_now(const SessionOptions& o) {
    return o.clock ? o.clock() : std::chrono::steady_clock::now();
}
std::int64_t ms_of(std::chrono::steady_clock::duration d) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
}
std::string flags_text(std::uint32_t f) {
    std::string out;
    const auto add = [&](std::uint32_t bit, const char* name) {
        if (!(f & bit)) return;
        if (!out.empty()) out += "+";
        out += name;
    };
    add(kResumeHelloMove, "move");
    add(kResumeHelloSilence, "silence");
    add(kResumeHelloOutOfSession, "out of session");
    add(kResumeHelloSocketError, "socket error");
    return out.empty() ? "none" : out;
}
// The banner waits this long after the silence began (step5-plan.md 4.13: "after 2 s of silence"); a planned move's
// gap (CR4) shows it only past 1.5 s (client-resume.md 12).
constexpr std::chrono::milliseconds kResumeBannerAfter{2000};
constexpr std::chrono::milliseconds kResumeBannerAfterMove{1500};
} // namespace

bool GameConnection::resume_banner() const {
    // Not while recovering: the zone is visibly live again, only a hello's answer is awaited.
    if (!resume_.resuming() || resume_.recovering()) return false;
    const auto after = (resume_.causes() & kResumeHelloMove) ? kResumeBannerAfterMove : kResumeBannerAfter;
    return resume_now(options_.session) - resume_.silence_began() >= after;
}

bool GameConnection::resume_eligible() const {
    return resume_granted_ && resume_.armed() &&
           (state_ == ConnectionState::InZone || state_ == ConnectionState::Camping) && zone_exit_ == ZoneExit::None &&
           !world_drop_pending_;
}

bool GameConnection::resume_takes_session_end() {
    if (!zone_session_) return false;
    if (resume_.resuming()) {
        // The old session ended while resuming (the server closed it, or did not know it): the attempts go on.
        const auto end = zone_session_->ended_by();
        if (end == SessionEnd::OutOfSession) resume_.add_cause(kResumeHelloOutOfSession);
        if (end == SessionEnd::Socket) resume_.add_cause(kResumeHelloSocketError);
        return true;
    }
    if (!resume_eligible()) return false;
    std::uint32_t why = 0;
    switch (zone_session_->ended_by()) {
    case SessionEnd::OutOfSession: why = kResumeHelloOutOfSession; break;
    case SessionEnd::Socket: why = kResumeHelloSocketError; break;
    default: return false; // the server's own disconnect, the idle limit, anything else: the stock path
    }
    const auto now = resume_now(options_.session);
    begin_resume(why, zone_session_->last_received().value_or(now), now);
    return true;
}

void GameConnection::begin_resume(std::uint32_t why, std::chrono::steady_clock::time_point silence_began,
                                  std::chrono::steady_clock::time_point now) {
    resume_.start(why, silence_began, now);
    if (!resume_.resuming()) return;
    ++resume_starts_;
    resume_old_rx_ = silence_began;
    open_resume_gap();
    // client-resume.md 6.1 step 1: one KeepAlive on the old session. A process that no longer knows it answers with
    // OP_OutOfSession at once.
    if (zone_session_ && zone_session_->state() == SessionState::Connected) zone_session_->send_keepalive();
    log::info("zone resume: resuming ({}; {} ms since the zone was last heard, window {} s)", flags_text(why),
              ms_of(now - silence_began), resume_.window().count() / 1000);
    core::ui_revision::bump_game();
}

void GameConnection::open_resume_gap() {
    resume_queue_.clear();
    resume_chat_queued_ = 0;
    resume_refused_said_ = {};
    resume_gap_refused_ = resume_gap_target_ = false;
}

// ---- the planned move (client-resume.md section 8, change CR4) ----

void GameConnection::handle_resume_move(const ResumePacket& v) {
    // As a resume could start (an offer of this zone session held, in game or in the camp's 30 s, nothing leaving the
    // zone); otherwise the move is only logged, and the zone's silence later is what any resume (or the stock link
    // death) starts from.
    if (v.targets.empty()) {
        log::warn("zone resume: a move ({}) without a target ignored", v.move_id);
        return;
    }
    if (!resume_eligible() || !zone_session_ || zone_session_->state() != SessionState::Connected) {
        log::info("zone resume: a move ({}) not acted on ({})", v.move_id,
                  resume_.armed() ? "not in the zone, or leaving it" : "no offer held");
        return;
    }
    if (resume_.moving()) {
        // The old host sends a move once, as its last packet for this client; another on the same session is not one.
        log::warn("zone resume: a second move ({}) while move {} is under way ignored", v.move_id, resume_.move_id());
        return;
    }
    const auto now = resume_now(options_.session);
    const bool was_resuming = resume_.resuming();
    if (was_resuming) {
        // A resume under way (the zone went silent and was heard again with this move): the move says where the zone
        // is now. Its attempts are let go; what the gap queued goes to the move's target.
        log::info("zone resume: the resume under way gives way to move {}", v.move_id);
        drop_resume_attempt();
        drop_resume_late();
    }
    // client-resume.md 8 step 8: everything before the move has been handled (the stream is ordered; what it made the
    // client send went out on the old session). The fence is the last thing the client sends there: the old host
    // forwards this player's input up to it to the target before the target answers the hello. Straight onto the
    // session, not through the plugins' packet hooks: a hook that dropped it would hold the move up to the old host's
    // 3 s.
    ResumeRequest fence;
    fence.kind = static_cast<std::uint16_t>(ResumeRequestKind::Fence);
    fence.move_id = v.move_id;
    zone_session_->send(encode(fence));
    ++resume_fences_;
    if (!resume_.move(v, now)) return; // armed was checked: not reached
    // One gap, one start: a move that replaces a resume under way does not count again.
    if (!was_resuming) ++resume_starts_;
    ++resume_moves_;
    resume_old_rx_ = now;
    if (!was_resuming) open_resume_gap();
    std::string to;
    for (const auto& t : v.targets)
        to += std::format("{}{}:{}{}", to.empty() ? "" : ", ", t.host, t.port, t.role == kResumeRoleBackup ? " (backup)" : "");
    log::info("zone resume: move {} (flags {:#x}, deadline {} s) to {}; fence sent, moving", v.move_id, v.flags,
              v.deadline_s, to);
    core::ui_revision::bump_game();
}

void GameConnection::drop_resume_attempt() {
    resume_hello_pending_ = false;
    if (!resume_session_) return;
    resume_session_->disconnect();
    resume_session_.reset();
}

void GameConnection::drop_resume_late() {
    if (!resume_late_session_) return;
    resume_late_session_->disconnect();
    resume_late_session_.reset();
}

void GameConnection::abandon_resume() {
    drop_resume_attempt();
    drop_resume_late();
    if (resume_.resuming()) log::info("zone resume: abandoned (the zone was left or the connection ended)");
    resume_.disarm();
    resume_queue_.clear();
    resume_chat_queued_ = 0;
    resume_gap_refused_ = resume_gap_target_ = false;
}

void GameConnection::start_resume_attempt(const ResumeAttempt& a, std::chrono::steady_clock::time_point now) {
    // client-resume.md 3.4: a SessionRequest every 250 ms, 2 s to answer.
    SessionOptions o = options_.session;
    o.request_interval = kResumeAttemptRequestInterval;
    o.connect_timeout = kResumeAttemptConnectTimeout;
    o.testing_blackout = zone_blackout_until_ > now
                             ? std::chrono::duration_cast<std::chrono::milliseconds>(zone_blackout_until_ - now)
                             : std::chrono::milliseconds(0);
    resume_session_ = Session::create(o);
    resume_session_->connect(a.target.host, a.target.port);
    // The hello is not queued on the session now: the session's service thread would send it as it connects, between
    // two frames, and the resume could then drop an attempt whose hello is already out (6.1 step 4). It goes out from
    // resume_tick once this thread sees the session connected (send_resume_hello).
    resume_hello_pending_ = true;
    log::info("zone resume: attempt {} to {}:{}{} ({})", a.number, a.target.host, a.target.port,
              a.named ? " (the owner a refusal named)" : a.target.role == kResumeRoleBackup ? " (backup)" : "",
              flags_text(a.flags));
}

void GameConnection::send_resume_hello(std::chrono::steady_clock::time_point now) {
    const auto& a = resume_.attempt();
    if (!resume_session_ || !a) return;
    ResumeRequest hello;
    hello.kind = static_cast<std::uint16_t>(ResumeRequestKind::Hello);
    hello.flags = a->flags | resume_.causes();
    hello.attempt = a->number;
    hello.move_id = resume_.move_id(); // a planned move's (CR4), else 0
    if (const game::Spawn* me = world_.player()) {
        // Server coordinates: the world's x and y swapped (game/coords.h world_to_server).
        const glm::vec3 at = motion_known_ ? position_ : me->position;
        hello.x = at.y;
        hello.y = at.x;
        hello.z = at.z;
        hello.heading = motion_known_ ? heading_ : me->heading;
    }
    // As things stand now (a target changed during the gap included).
    hello.target_id = world_.target_id;
    hello.token = resume_.token();
    resume_last_hello_token_ = hello.token;
    // The first application packet of the new session (the zone's resume signature checks it). Not through the
    // plugins' packet hooks: it belongs to no zone session yet.
    resume_session_->send(encode(hello));
    resume_hello_pending_ = false;
    resume_.hello_sent(now);
}

void GameConnection::switch_resume_session(std::chrono::steady_clock::time_point now, bool late) {
    const ResumeSummary s = resume_.finish(ResumeEnd::Resumed, now);
    // client-resume.md 6.2: the attempt is the zone session; the old one gets a SessionDisconnect, best effort.
    auto old = std::move(zone_session_);
    zone_session_ = late ? std::move(resume_late_session_) : std::move(resume_session_);
    drop_resume_attempt();
    drop_resume_late();
    if (old) old->disconnect();
    old.reset();
    ++resumes_;
    last_resume_ = s;
    log::info("zone resume: resumed at {} after {} ms {} ({} ms resuming, {} attempt{}{}; flags {:#x}, player {}, "
              "resync {})",
              s.where, s.gap.count(), s.move ? std::format("since move {}", s.move_id) : std::string("of silence"),
              s.resuming.count(), s.attempts, s.attempts == 1 ? "" : "s", late ? ", a late answer" : "",
              s.accepted_flags, s.player_id, s.resync_id);
    pending_placement_ = (s.accepted_flags & (kResumeAcceptedFresh | kResumeAcceptedPlaced)) ? s.resync_id : 0;
    if (!pending_placement_ && s.player_id != 0 && s.player_id != world_.player_id)
        log::warn("zone resume: unexpected player id {} (client {}) without a placement",
                  s.player_id, world_.player_id);
    // CR6: a takeover's zone came from a copy without the cast, loot and trade the dead host had; cleared before the
    // queued chat goes out and before the zone's resync (which follows on this session) is read.
    if (s.accepted_flags & kResumeAcceptedFailover) {
        ++resume_takeovers_;
        last_takeover_ = takeover_cleanup();
    }
    flush_resume_queue();
    after_resume_gap(true);
    core::ui_revision::bump_game();
}

GameConnection::TakeoverCleanup GameConnection::takeover_cleanup() {
    // client-resume.md section 9: the zone's volatile record holds no cast in progress, its loot windows are closed and
    // its trades cancelled (zone-state.md 9.4 steps 2 and 3), and none of it is told to the client. The zone sends
    // nothing for them, so each is ended here as the zone's own packet would have ended it, without a packet back.
    TakeoverCleanup c;
    c.requests = spells_.pending;
    const std::uint32_t now = eq_time();
    if (spells_.casting.casting()) {
        c.cast_spell = spells_.casting.spell;
        // Handle_OP_ManaChange's spell-bar enable for the cast's gem (the 10 s lock CastSpell put on it and on the
        // recovery until the server answered), then StopSpellCast(3): the cast bar goes, a bard's song ends as a
        // song the server ended (its twist goes on).
        const int gem = spells_.casting.slot;
        if (gem >= 0 && gem < game::kSpellGems) {
            spells_.gems[static_cast<std::size_t>(gem)].ready = now;
            spells_.recovery_ready = now;
            ++c.locks;
        }
        stop_spell_cast(game::kNoSpell);
    }
    // The 10 s locks CastSpell put on until the server answered, for an instant cast or an item click (whose lock is
    // on the recovery too, so every gem waited) and for the item gem: lifted where the answer never replaced them.
    // A timer the server set since (a real recast) is not one of these and stays.
    for (std::size_t g = 0; g < cast_locks_.size(); ++g) {
        if (cast_locks_[g] && spells_.gems[g].ready == cast_locks_[g]) {
            spells_.gems[g].ready = now;
            ++c.locks;
        }
        cast_locks_[g] = 0;
    }
    if (cast_recovery_lock_ && spells_.recovery_ready == cast_recovery_lock_) {
        spells_.recovery_ready = now;
        ++c.locks;
    }
    cast_recovery_lock_ = 0;
    // The requests the dead host never answered (a cast, an item click, a memorise sent): nothing will answer them now.
    spells_.pending = 0;
    if (spells_.memorize_sent_gem != -1) {
        // The memorise the book sent: its OP_MemorizeSpell(1) will not come; the gem keeps what it had.
        spells_.memorize_sent_gem = -1;
        ++c.other_requests;
    }
    // The merchant window stays (zone-state carries the session), but its buys, sells and parcel requests went to the
    // dead host: let go, else the window refuses everything ("Wait for the merchant.") and never closes out of reach.
    // The resync's inventory and money show what really happened.
    if (merchant_) {
        c.merchant_requests = std::max(0, merchant_->pending) + (merchant_->parcel_pending ? 1 : 0) +
                              (merchant_->parcel_sending ? 1 : 0);
        merchant_->pending = 0;
        merchant_->parcel_pending = merchant_->parcel_sending = false;
        merchant_->claiming.clear(); // a Claim All stops; the player asks again
    }
    // A tradeskill combine (OP_TradeSkillCombine) or a recipe's auto-combine waiting for its answer: only a zone change
    // clears them otherwise. A Combine N / All batch stops; the resync's inventory shows the containers' contents.
    if (combine_pending_ || tradeskill_.combining) {
        c.combine = true;
        combine_pending_ = false;
        tradeskill_.combining = false;
    }
    tradeskill_stop_batch("the zone was taken over");
    // The other requests nothing times out: a guildmaster's training window, bazaar purchases, guild bank actions.
    if (training_requested_) {
        training_requested_ = 0;
        ++c.other_requests;
    }
    if (search_pending_ > 0) c.other_requests += std::exchange(search_pending_, 0);
    if (guild_bank_.pending > 0) c.other_requests += std::exchange(guild_bank_.pending, 0);
    if (loot_) {
        c.loot_corpse = loot_->corpse_id;
        reset_loot_session(false);
    }
    if (trade_) {
        c.trade_partner = trade_->partner_id;
        c.trade_open = trade_->open;
        // The trade slots' items go; the resync's OP_CharInventory brings back where the zone has them.
        close_trade(false);
    }
    // What the client was moving between slots: a quantity window of an inventory or corpse slot, and a sort or bulk
    // job planned from the inventory as it was. The cursor comes back with the resync.
    if (quantity_) {
        c.quantity = true;
        quantity_.reset();
    }
    if (item_job_) {
        c.item_job = true;
        item_job_.reset();
    }
    std::string what;
    const auto add = [&](const std::string& part) { what += (what.empty() ? "" : ", ") + part; };
    if (c.cast_spell != game::kNoSpell) add(std::format("cast of spell {} ended", c.cast_spell));
    if (c.requests) add(std::format("{} request{} let go", c.requests, c.requests == 1 ? "" : "s"));
    if (c.loot_corpse) add(std::format("loot of {} closed", c.loot_corpse));
    if (c.trade_partner) add(std::format("{} with {} closed", c.trade_open ? "trade" : "trade request", c.trade_partner));
    if (c.quantity) add("quantity window closed");
    if (c.item_job) add("item job stopped");
    if (c.locks) add(std::format("{} cast lock{} lifted", c.locks, c.locks == 1 ? "" : "s"));
    if (c.merchant_requests)
        add(std::format("{} merchant request{} let go", c.merchant_requests, c.merchant_requests == 1 ? "" : "s"));
    if (c.combine) add("combine let go");
    if (c.other_requests)
        add(std::format("{} other request{} let go", c.other_requests, c.other_requests == 1 ? "" : "s"));
    log::info("zone resume: a takeover (failover): {}", what.empty() ? "nothing to clear" : what);
    return c;
}

void GameConnection::end_resume_recovered(std::chrono::steady_clock::time_point now) {
    drop_resume_attempt();
    drop_resume_late();
    const ResumeSummary s = resume_.finish(ResumeEnd::Recovered, now);
    last_resume_ = s;
    log::info("zone resume: the zone was heard again after {} ms; the old session goes on ({} attempt{})",
              s.gap.count(), s.attempts, s.attempts == 1 ? "" : "s");
    flush_resume_queue();
    after_resume_gap(false);
    core::ui_revision::bump_game();
}

void GameConnection::after_resume_gap(bool resumed) {
    const bool refused = std::exchange(resume_gap_refused_, false);
    const bool target = std::exchange(resume_gap_target_, false);
    // A zone change that waited through the gap: its answer wait starts again (update() held its retry and time-out).
    if (zone_change_pending_) zone_change_sent_ = std::chrono::steady_clock::now();
    if (!in_zone_before_exit()) return;
    // The target the gap kept local (an accepted hello carried the one of its time; it may have changed since).
    if (target) send_zone(encode_target(false, world_.target_id));
    // Accepted: the zone's resync covers every scope. The old session going on gets no resync by itself; when the gap
    // refused or dropped an action whose effect the client already shows, ask for one (CR5's request, reason 3; the
    // zone allows one per 30 s).
    if (resumed || !refused || !resume_granted_) return;
    ResumeRequest r;
    r.kind = static_cast<std::uint16_t>(ResumeRequestKind::ResyncRequest);
    r.reason = kResyncAskInconsistent;
    if (!send_zone(encode(r))) return;
    ++resume_gap_resyncs_;
    log::info("zone resume: asked the zone for a resync (reason {}, {}: the gap refused an action)",
              kResyncAskInconsistent, resync_ask_reason_name(kResyncAskInconsistent));
}

void GameConnection::give_up_resume(ResumeEnd why, std::chrono::steady_clock::time_point now) {
    drop_resume_attempt();
    drop_resume_late();
    const ResumeSummary s = resume_.finish(why, now);
    last_resume_ = s;
    resume_queue_.clear();
    resume_chat_queued_ = 0;
    resume_gap_refused_ = resume_gap_target_ = false;
    std::string text;
    switch (why) {
    case ResumeEnd::Refused:
        text = std::format("the zone refused to take the client back ({}, {})", s.reason,
                           resume_refused_name(s.reason));
        break;
    case ResumeEnd::WindowPassed:
        text = std::format("could not reconnect within {} s", resume_.window().count() / 1000);
        break;
    default: text = "could not reconnect (no host left to ask)"; break;
    }
    log::warn("zone resume: failed after {} ms, {} attempt{}: {}", s.gap.count(), s.attempts, s.attempts == 1 ? "" : "s",
              text);
    // client-resume.md 12: a chat line only when the resume fails; then today's link death.
    ui_message("Could not reconnect to the zone.");
    resume_.disarm();
    zone_session_.reset();
    zone_link_death(text);
}

void GameConnection::resume_stopped(std::chrono::steady_clock::time_point now) {
    if (resume_.stop_reason() == ResumeEnd::Recovered) end_resume_recovered(now);
    else give_up_resume(resume_.stop_reason(), now);
}

void GameConnection::zone_link_death(const std::string& why) {
    // A link death. In game (also during the camp's 30 s, before OP_Logout) DoMainLoop's HandleWorldDisconnect(…, 0)
    // sets 0xddfd5b = 1 after its pause, and DoMainLoop leaves the camp's way with the camp kind as it stands; during
    // the zone-in, HandleWorldDisconnect(…, 1) goes to the front end.
    bool in_game = state_ == ConnectionState::InZone || state_ == ConnectionState::Camping;
    bool connected = state_ != ConnectionState::ZoneConnecting;
    fail("lost the connection to the zone server" + (why.empty() ? std::string() : ": " + why));
    bool offline = in_game && offline_mode_at_ != 0 && now_ms() - offline_mode_at_ < 15000; // @0x53ddc3: 0x3a98 ms
    if (connected) link_death_ = LinkDeath{in_game, in_game ? camp_kind_ : 0, offline};
}

void GameConnection::resume_say_refused() {
    const auto now = resume_now(options_.session);
    if (resume_refused_said_ == std::chrono::steady_clock::time_point{} ||
        now - resume_refused_said_ >= std::chrono::seconds(1)) {
        resume_refused_said_ = now;
        ui_message(kResumeRefusedLine);
    }
}

bool GameConnection::resume_gap_refuses(Op op) {
    if (!resume_.resuming() || resume_gap_rule(to_wire(op)) != ResumeGapRule::Refuse) return false;
    resume_say_refused();
    return true;
}

bool GameConnection::resume_gap_send(const AppPacket& p, bool reliable) {
    switch (resume_gap_rule(p.opcode)) {
    case ResumeGapRule::Send: break;
    case ResumeGapRule::Drop: return false;
    case ResumeGapRule::Target: resume_gap_target_ = true; return false;
    case ResumeGapRule::Quiet: resume_gap_refused_ = true; return false;
    case ResumeGapRule::Queue:
        if (resume_chat_queued_ < kResumeChatQueue) {
            ++resume_chat_queued_;
            resume_queue_.emplace_back(p, reliable);
            return true;
        }
        break; // past the queue: refused as an action
    case ResumeGapRule::Hold:
        resume_queue_.emplace_back(p, reliable);
        return true;
    case ResumeGapRule::Refuse: break;
    }
    resume_gap_refused_ = true;
    resume_say_refused();
    log::debug("zone resume: opcode {:#06x} refused during the gap", p.opcode);
    return false;
}

void GameConnection::flush_resume_queue() {
    auto queued = std::move(resume_queue_);
    resume_queue_.clear();
    resume_chat_queued_ = 0;
    for (auto& [p, reliable] : queued) send_zone(p, reliable);
}

bool GameConnection::resume_old_heard_check(std::chrono::steady_clock::time_point now) {
    // 6.1 step 4: the old session heard the server again (a host that only stalled). update() asks before it reads the
    // old session's packets, so what they make the client send goes out on it again. Whether the hello is out is exact:
    // only this thread sends it (send_resume_hello).
    // A planned move's old host (CR4) keeps the old session alive after the move; hearing it changes nothing.
    if (!resume_.resuming() || resume_.recovering() || resume_.moving() || !zone_session_ ||
        zone_session_->state() == SessionState::Disconnected)
        return false;
    const auto last = zone_session_->last_received();
    if (!last || *last <= resume_old_rx_) return false;
    if (resume_.old_heard()) {
        end_resume_recovered(now);
        return true;
    }
    log::info("zone resume: the zone was heard again; waiting for the hello's answer");
    core::ui_revision::bump_game(); // the banner goes
    return false;
}

namespace {
// An answer to a hello (kind 3 or 4) on an attempt's session; nullopt for anything else.
std::optional<ResumePacket> resume_answer_of(const AppPacket& p) {
    auto v = p.opcode == kOpHailstoneResume ? decode_resume(p) : std::nullopt;
    if (v && v->known &&
        (v->kind == static_cast<std::uint16_t>(ResumeKind::Accepted) ||
         v->kind == static_cast<std::uint16_t>(ResumeKind::Refused)))
        return v;
    log::debug("zone resume: opcode {:#06x} ({} bytes) before the hello's answer ignored", p.opcode, p.data.size());
    return std::nullopt;
}
void log_refused(const char* which, const ResumePacket& v) {
    if (v.kind != static_cast<std::uint16_t>(ResumeKind::Refused)) return;
    log::info("zone resume: {} refused: {} ({}), retry {} ms{}", which, v.reason, resume_refused_name(v.reason),
              v.retry_ms,
              v.targets.empty() ? "" : std::format(", owner {}:{}", v.targets.front().host, v.targets.front().port));
}
} // namespace

void GameConnection::resume_late_tick(std::chrono::steady_clock::time_point now) {
    if (resume_late_session_) {
        resume_late_session_->update();
        while (auto p = resume_late_session_->receive()) {
            const auto v = resume_answer_of(*p);
            if (!v) continue;
            log_refused("the late attempt", *v);
            const auto step = resume_.late_answer(*v);
            if (step == ResumeEngine::Step::Switch) {
                // The zone did take the late hello (and raised its token generation).
                switch_resume_session(now, true);
                return;
            }
            drop_resume_late();
            if (step == ResumeEngine::Step::Stop) resume_stopped(now);
            return;
        }
        if (resume_late_session_->state() == SessionState::Disconnected) {
            drop_resume_late();
            if (resume_.late_gone() == ResumeEngine::Step::Stop) {
                resume_stopped(now);
                return;
            }
        }
    } else if (resume_.late() && resume_.late_gone() == ResumeEngine::Step::Stop) {
        resume_stopped(now);
        return;
    }
    if (resume_.late_tick(now) == ResumeEngine::Step::Stop) {
        drop_resume_late();
        resume_stopped(now);
    }
}

void GameConnection::resume_tick() {
    const auto now = resume_now(options_.session);
    if (!resume_.resuming()) {
        // client-resume.md 6: no datagram of any kind on the zone session for the offer's silence.
        if (!resume_eligible() || !zone_session_ || zone_session_->state() != SessionState::Connected) return;
        const auto last = zone_session_->last_received();
        if (!last || now - *last < resume_.silence()) return;
        begin_resume(kResumeHelloSilence, *last, now);
        if (!resume_.resuming()) return;
    }
    if (!in_zone() || state_ == ConnectionState::Disconnected) {
        abandon_resume();
        return;
    }
    if (resume_old_heard_check(now)) return;
    // 6.1 step 5: the window ran out.
    if (resume_.expired(now)) {
        give_up_resume(ResumeEnd::WindowPassed, now);
        return;
    }
    // A late attempt's answer first: it may be the one the zone took.
    resume_late_tick(now);
    if (!resume_.resuming()) return;
    if (resume_session_) {
        resume_session_->update();
        if (resume_hello_pending_ && resume_session_->state() == SessionState::Connected) send_resume_hello(now);
        while (auto p = resume_session_->receive()) {
            const auto v = resume_answer_of(*p);
            if (!v) continue;
            log_refused("attempt", *v);
            switch (resume_.answer(*v, now)) {
            case ResumeEngine::Step::Switch:
                // What follows the answer on this session (the zone's buffered packets, the resync, an offer) is the
                // zone session's: read by update() from now on.
                switch_resume_session(now);
                return;
            case ResumeEngine::Step::Stop: resume_stopped(now); return;
            case ResumeEngine::Step::Continue: break;
            }
            drop_resume_attempt();
            break;
        }
        if (resume_session_ &&
            (resume_session_->state() == SessionState::Disconnected || resume_.answer_overdue(now))) {
            // An overdue answer may still come (a lost datagram, a resend): the session is kept as the late attempt.
            const bool keep = resume_session_->state() != SessionState::Disconnected && resume_.hello_out();
            log::info("zone resume: attempt {} got no answer ({}){}", resume_.attempt() ? resume_.attempt()->number : 0,
                      resume_session_->state() == SessionState::Disconnected ? resume_session_->error()
                                                                             : "the hello was not answered in time",
                      keep ? "; still heard for a late answer" : "");
            if (keep) {
                drop_resume_late();
                resume_late_session_ = std::move(resume_session_);
                resume_hello_pending_ = false;
            } else {
                drop_resume_attempt();
            }
            if (resume_.attempt_failed(now, keep) == ResumeEngine::Step::Stop) {
                resume_stopped(now);
                return;
            }
        }
    }
    if (!resume_session_) {
        if (auto a = resume_.next_attempt(now)) start_resume_attempt(*a, now);
    }
}

// ---- the resync bracket and its merge (client-resume.md 10.2, change CR2) ----

namespace {
std::chrono::steady_clock::time_point resync_now(const SessionOptions& o) {
    return o.clock ? o.clock() : std::chrono::steady_clock::now();
}
// The client-asked resync's clock (CR5): the test clock when given, else one that counts a suspend (the machine slept
// is the stall the trigger is for; steady_clock stops during it on Linux and macOS).
std::chrono::steady_clock::time_point resync_ask_now(const SessionOptions& o) {
    return o.clock ? o.clock() : resync_ask_clock_now();
}
} // namespace

void GameConnection::close_resync(const ResyncSummary& s) {
    if (s.closed == ResyncClose::End) {
        log::info("zone resume: resync {} (reason {}, scope {:#x}) merged: {} records ({} in place, {} replaced, {} "
                  "new), {} deleted; swept {} spawns, {} doors, {} objects",
                  s.resync_id, s.reason, s.scope, s.records, s.in_place, s.replaced, s.added, s.deleted,
                  s.swept_spawns, s.swept_doors, s.swept_objects);
        // Logged, never acted on (10.2).
        if (!s.count_matches)
            log::warn("zone resume: resync {}: the zone sent {} spawn records, the client counted {}", s.resync_id,
                      s.spawns_sent, s.records);
        if (!s.hash_matches)
            log::warn("zone resume: resync {}: the zone's id hash {} is not the client's {} after the sweep",
                      s.resync_id, s.server_hash, s.client_hash);
    } else {
        log::info("zone resume: resync {} (reason {}, scope {:#x}) ended without a sweep ({}) after {} records",
                  s.resync_id, s.reason, s.scope, to_string(s.closed), s.records);
    }
    if (pending_placement_ == s.resync_id) pending_placement_ = 0;
    last_resync_ = s;
    ++resyncs_closed_;
}

void GameConnection::handle_resync_begin(const ResumePacket& v) {
    if (auto old = resync_.begin(v, resync_now(options_.session))) close_resync(*old);
    log::info("zone resume: resync {} begins (reason {}, scope {:#x}, {} spawns announced)", v.resync_id,
              v.resync_reason, v.scope, v.spawn_count);
}

void GameConnection::handle_resync_end(const ResumePacket& v) {
    std::vector<std::uint32_t> spawns, doors, objects;
    spawns.reserve(world_.spawns.size());
    for (const auto& [id, spawn] : world_.spawns) spawns.push_back(id);
    for (const auto& d : doors_) doors.push_back(d.id);
    for (const auto& o : ground_objects_) objects.push_back(o.drop_id);
    const ResyncState::Tables tables{spawns, world_.player_id, world_.eye_id, doors, objects};
    auto sweep = resync_.end(v, resync_now(options_.session), tables);
    if (!sweep) {
        log::info("zone resume: resync end {} ignored ({})", v.resync_id,
                  resync_.open() ? "another resync is open" : "no resync is open");
        return;
    }
    // The ghost sweep: what the zone did not send is gone. A spawn as an OP_DeleteSpawn takes it; a door as the
    // zone's door definition of an invisible door; a ground object as OP_ClickObject.
    for (const auto id : sweep->spawns) remove_zone_spawn(id, false);
    for (const auto id : sweep->doors) {
        const auto it = std::ranges::find(doors_, static_cast<std::uint8_t>(id), &game::Door::id);
        if (it == doors_.end()) continue;
        if (it->particle && door_particles_ && door_particles_->stop) door_particles_->stop(*it);
        doors_.erase(it);
        if (door_target_ == id) door_target_.reset();
    }
    if (!sweep->objects.empty())
        std::erase_if(ground_objects_, [&](const game::GroundObject& o) {
            return std::ranges::find(sweep->objects, o.drop_id) != sweep->objects.end();
        });
    close_resync(sweep->summary);
}

// ---- the client-asked resync (client-resume.md 11, change CR5) ----

void GameConnection::note_window_minimized(bool minimized) {
    resync_ask_.window_minimized(minimized, resync_ask_now(options_.session));
}

void GameConnection::resync_ask_tick() {
    // Only in a zone whose world granted bit 3, on a connected zone session: a stock EQEmu server is never asked.
    const bool eligible = resume_granted_ && state_ == ConnectionState::InZone && zone_session_ &&
                          zone_session_->state() == SessionState::Connected;
    const auto reason = resync_ask_.frame(resync_ask_now(options_.session), eligible);
    if (!reason) return;
    ResumeRequest r;
    r.kind = static_cast<std::uint16_t>(ResumeRequestKind::ResyncRequest);
    r.reason = reason;
    if (!send_zone(encode(r))) return;
    ++resync_asks_;
    last_resync_ask_ = reason;
    if (reason == kResyncAskMinimized)
        log::info("zone resume: asked the zone for a resync (reason {}, {}: minimized {} ms)", reason,
                  resync_ask_reason_name(reason), resync_ask_.last_minimized().count());
    else
        log::info("zone resume: asked the zone for a resync (reason {}, {}: {} ms without a frame)", reason,
                  resync_ask_reason_name(reason), resync_ask_.last_gap().count());
}

void GameConnection::expire_resync() {
    if (!resync_.open()) return;
    if (auto s = resync_.expire(resync_now(options_.session))) close_resync(*s);
}

bool GameConnection::resync_spawn_record(const Spawn& s) {
    const auto it = world_.spawns.find(s.spawn_id);
    if (it == world_.spawns.end()) {
        resync_.spawn_record(s.spawn_id, ResyncRecord::Added);
        return false;
    }
    game::Spawn& have = it->second;
    // The same identity (10.2): the same name, race, and NPC / player / corpse kind. A corpse is a corpse whatever its
    // is_npc says: the client's own death path (handle_death) keeps is_npc on an NPC it saw die, where the zone's
    // record for that corpse says NPC 2. Its name agrees too: OP_Death's rename gives "name's_corpse<id>" and the
    // zone's OP_MobRename then gives EQEmu's "name`s_corpse<id>", the name its record carries.
    const bool same_kind = have.is_corpse ? s.npc >= 2 : s.npc < 2 && have.is_npc == (s.npc == 1);
    const bool same = have.name == s.name && have.race == static_cast<std::uint16_t>(s.race) && same_kind;
    if (same) {
        merge_spawn_in_place(have, s);
        resync_.spawn_record(s.spawn_id, ResyncRecord::InPlace);
        return true;
    }
    // Another spawn under the id: the old one goes as an OP_DeleteSpawn takes it, and apply_spawn adds the record. The
    // own spawn is never removed this way (apply_spawn alone replaces it, as a record outside the bracket would).
    if (s.spawn_id != world_.player_id) remove_zone_spawn(s.spawn_id, false);
    resync_.spawn_record(s.spawn_id, ResyncRecord::Replaced);
    return false;
}

// The record's state over a spawn the client holds under the same identity. Unlike apply_spawn: the incarnation, the
// actor (made again only when the model's gender or size changed, as an OP_CharacterGenderUpdate does), the target,
// casting, buffs and every per-spawn side table stay, and the position comes as a movement update (smoothed), not a
// placement. The own spawn, the mount it rides and a spawn it controls (the Eye) are not moved: the client places
// those itself (CR3 moves the own one only for an accepted resume that says "placed").
void GameConnection::merge_spawn_in_place(game::Spawn& out, const Spawn& s) {
    const bool set_changed = out.last_name != s.last_name || out.title != s.title || out.suffix != s.suffix ||
                             out.guild_id != s.guild_id || out.click_through != ((s.bitfield >> 31) != 0) ||
                             out.removal_pending;
    out.last_name = s.last_name;
    out.title = s.title;
    out.suffix = s.suffix;
    out.class_id = s.class_;
    out.level = s.level;
    if (out.gender != s.gender || out.size != s.size) {
        out.gender = s.gender;
        out.size = s.size;
        out.heights.height = s.size;
        world_.set_heights(out, 0.0f, 1.0f);
        out.actor_made = false;
    }
    std::vector<SpawnPhysicsEffect> effects;
    for (const auto& effect : s.physics_effects)
        effects.push_back({effect[0], effect[1], effect[2], static_cast<std::int32_t>(effect[3])});
    const auto same_effect = [](const SpawnPhysicsEffect& a, const SpawnPhysicsEffect& b) {
        return a.same_effect(b) && a.magnitude == b.magnitude;
    };
    if (!std::ranges::equal(effects, out.physics_effects, same_effect)) {
        out.physics_effects = std::move(effects);
        out.physics_effect_offset = glm::vec3(0.0f);
    }
    const std::uint32_t id = out.id;
    const bool placed_here = id == world_.player_id || id == world_.controlled_id || id == world_.eye_id ||
                             (id != 0 && id == mount_id());
    if (!placed_here) {
        // As the zone's OP_ClientUpdate for it would.
        rider_update(id, s.motion);
        core::ui_revision::bump(core::ui_revision::Source::SpawnMotion);
        if (id == world_.target_id) core::ui_revision::bump(core::ui_revision::Source::Motion);
    }
    if (out.fly_mode != s.fly_mode) {
        out.fly_mode = s.fly_mode;
        ++out.fly_mode_sets;
    }
    const std::uint32_t owner = out.pet_owner_id;
    copy_spawn_record_state(out, s);
    if (out.pet_owner_id != owner) note_pet_spawn(out);
    reconcile_eye_control();
    if (set_changed) ++world_.spawn_set_serial;
}

} // namespace hailstone::net
