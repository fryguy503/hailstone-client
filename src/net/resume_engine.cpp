#include "net/resume_engine.h"

#include <algorithm>

#include "net/opcodes.h"

namespace hailstone::net {

std::chrono::milliseconds resume_backoff(std::uint32_t n) {
    if (n == 0) return std::chrono::milliseconds(500);
    if (n == 1) return std::chrono::milliseconds(1000);
    return std::chrono::milliseconds(2000);
}

const char* resume_refused_name(std::uint16_t reason) {
    switch (reason) {
    case kResumeRefusedBadToken: return "bad token";
    case kResumeRefusedExpired: return "expired";
    case kResumeRefusedNotOwner: return "not owner";
    case kResumeRefusedLoading: return "loading";
    case kResumeRefusedNotHere: return "character not here";
    case kResumeRefusedSuperseded: return "superseded";
    case kResumeRefusedRateLimited: return "rate limited";
    case kResumeRefusedUnknown: return "unknown format or kind";
    default: return "unknown reason";
    }
}

const char* to_string(ResumeEnd e) {
    switch (e) {
    case ResumeEnd::Resumed: return "resumed";
    case ResumeEnd::Recovered: return "recovered";
    case ResumeEnd::Refused: return "refused";
    case ResumeEnd::WindowPassed: return "window passed";
    case ResumeEnd::NoHost: return "no host left";
    case ResumeEnd::Left: return "left";
    }
    return "?";
}

ResumeGapRule resume_gap_rule(std::uint16_t wire_opcode) {
    switch (from_wire(wire_opcode)) {
    case Op::ClientUpdate: return ResumeGapRule::Drop;
    case Op::ChannelMessage:
    case Op::Emote: return ResumeGapRule::Queue;
    case Op::Camp: return ResumeGapRule::Hold;
    // Actions that change state (client-resume.md 12: inventory moves, loot, trade, merchant, casting, zoning), and
    // doors and objects, which change the zone's.
    case Op::MoveItem:
    case Op::MoveCoin:
    case Op::DeleteItem:
    case Op::Consume:
    case Op::LootRequest:
    case Op::LootItem:
    case Op::EndLootRequest:
    case Op::TradeRequest:
    case Op::TradeRequestAck:
    case Op::TradeAcceptClick:
    case Op::TradeCoins:
    case Op::ShopRequest:
    case Op::ShopPlayerBuy:
    case Op::ShopPlayerSell:
    case Op::ShopEnd:
    case Op::CastSpell:
    case Op::MemorizeSpell:
    case Op::ZoneChange:
    case Op::ClickDoor:
    case Op::ClickObject:
    case Op::ClickObjectAction:
    case Op::AutoAttack:
    // More items and money: moves, charges, clicks, augments, splits, dyes, the bandolier and potion belt.
    case Op::MoveMultipleItems:
    case Op::DeleteCharge:
    case Op::ItemVerifyRequest:
    case Op::AugmentItem:
    case Op::Split:
    case Op::Dye:
    case Op::Bandolier:
    case Op::PotionBelt:
    case Op::BankerChange:
    case Op::CancelTrade:
    // Other merchants and currencies.
    case Op::AltCurrencyPurchase:
    case Op::AltCurrencySell:
    case Op::AltCurrencyReclaim:
    case Op::AdventureMerchantPurchase:
    case Op::AdventureMerchantSell:
    case Op::CrystalCreate:
    case Op::CrystalReclaim:
    case Op::TributeItem:
    case Op::TributeMoney:
    case Op::TraderBuy:
    case Op::Barter:
    case Op::ShopSendParcel:
    case Op::ShopRetrieveParcel:
    // Tradeskills.
    case Op::TradeSkillCombine:
    case Op::RecipeAutoCombine:
    case Op::ApplyPoison:
    // Combat, skills and abilities.
    case Op::AutoAttack2:
    case Op::AutoFire:
    case Op::CombatAbility:
    case Op::Taunt:
    case Op::Begging:
    case Op::SenseTraps:
    case Op::DisarmTraps:
    case Op::Disarm:
    case Op::PickPocket:
    case Op::Sneak:
    case Op::Hide:
    case Op::Fishing:
    case Op::Forage:
    case Op::InstillDoubt:
    case Op::FeignDeath:
    case Op::Mend:
    case Op::Bind_Wound:
    case Op::LDoNOpen:
    case Op::LDoNPickLock:
    case Op::LDoNInspect:
    case Op::AAAction:
    case Op::PurchaseLeadershipAA:
    // Spells and buffs.
    case Op::DeleteSpell:
    case Op::LoadSpellSet:
    case Op::SwapSpell:
    case Op::InterruptCast:
    case Op::BuffRemoveRequest:
    case Op::Translocate:
    case Op::Sacrifice:
    case Op::RezzAnswer:
    // Pets and mercenaries.
    case Op::PetCommands:
    case Op::MercenaryHire:
    case Op::MercenaryDismiss:
    case Op::MercenaryCommand:
    case Op::MercenarySuspendRequest: return ResumeGapRule::Refuse;
    case Op::TargetMouse:
    case Op::TargetCommand: return ResumeGapRule::Target;
    default: return ResumeGapRule::Quiet;
    }
}

namespace {
bool same_host(const ResumeTarget& a, const ResumeTarget& b) { return a.host == b.host && a.port == b.port; }
} // namespace

void ResumeEngine::offer(const ResumePacket& offer) {
    if (offer.targets.empty()) return;
    offer_ = offer;
}

std::chrono::milliseconds ResumeEngine::silence() const {
    if (!offer_ || offer_->silence_ms == 0) return kResumeSilenceDefault;
    return std::clamp(std::chrono::milliseconds(offer_->silence_ms), kResumeSilenceMin, kResumeSilenceMax);
}

std::chrono::milliseconds ResumeEngine::window() const {
    if (!offer_ || offer_->window_s == 0) return kResumeWindowDefault;
    return std::chrono::seconds(offer_->window_s);
}

void ResumeEngine::disarm() {
    offer_.reset();
    run_.reset();
}

bool ResumeEngine::move(const ResumePacket& mv, Clock::time_point now) {
    if (!offer_ || mv.targets.empty()) return false;
    // The held offer's numbers stay; the move's token and hosts are the ones the hellos use from now on.
    offer_->token = mv.token;
    offer_->targets = mv.targets;
    run_.reset();
    start(kResumeHelloMove, now, now);
    if (!run_) return false;
    run_->move = true;
    run_->move_id = mv.move_id;
    return true;
}

const ResumeToken& ResumeEngine::token() const {
    static const ResumeToken none{};
    return offer_ ? offer_->token : none;
}

const std::optional<ResumeAttempt>& ResumeEngine::attempt() const {
    static const std::optional<ResumeAttempt> none;
    return run_ ? run_->attempt : none;
}

void ResumeEngine::start(std::uint32_t why, Clock::time_point silence_began, Clock::time_point now) {
    if (!offer_ || run_) return;
    Run r;
    r.flags = why;
    r.silence_began = std::min(silence_began, now);
    r.started = now;
    r.next = now; // the first attempt at once
    run_ = std::move(r);
}

void ResumeEngine::add_cause(std::uint32_t why) {
    if (run_) run_->flags |= why;
}

bool ResumeEngine::is_dropped(const ResumeTarget& t) const {
    return run_ && std::ranges::any_of(run_->dropped, [&](const ResumeTarget& d) { return same_host(d, t); });
}

std::vector<ResumeTarget> ResumeEngine::rotation_targets() const {
    std::vector<ResumeTarget> out;
    if (!offer_) return out;
    // The backup first (it is the one that takes the zone over when the owner died), then the owner. A planned move's
    // owner is the target that has just taken the zone (client-resume.md 8 step 8): it first, then the host that would
    // take over if it failed (8.1).
    const bool backup_first = !(run_ && run_->move);
    for (const auto& t : offer_->targets)
        if ((t.role == kResumeRoleBackup) == backup_first && !is_dropped(t)) out.push_back(t);
    for (const auto& t : offer_->targets)
        if ((t.role == kResumeRoleBackup) != backup_first && !is_dropped(t)) out.push_back(t);
    return out;
}

std::optional<ResumeEngine::Clock::time_point> ResumeEngine::next_at() const {
    if (!run_ || run_->attempt || run_->recovering || run_->late_wait) return std::nullopt;
    return run_->next;
}

std::optional<ResumeAttempt> ResumeEngine::next_attempt(Clock::time_point now) {
    if (!run_ || run_->attempt || run_->recovering || run_->late_wait || now < run_->next) return std::nullopt;
    ResumeAttempt a;
    if (run_->again) {
        a.target = *run_->again;
        a.named = std::ranges::any_of(run_->named, [&](const ResumeTarget& t) { return same_host(t, a.target); });
        run_->again.reset();
    } else if (!run_->named.empty()) {
        a.target = run_->named.front();
        a.named = true;
    } else {
        const auto hosts = rotation_targets();
        if (hosts.empty()) return std::nullopt; // attempt_failed / answer stop the resume when none is left
        a.target = hosts[run_->rotation % hosts.size()];
        ++run_->rotation;
    }
    a.number = ++run_->attempts;
    a.flags = run_->flags;
    run_->attempt = a;
    run_->hello_at.reset();
    return a;
}

void ResumeEngine::hello_sent(Clock::time_point now) {
    if (run_ && run_->attempt && !run_->hello_at) run_->hello_at = now;
}

// The caller has already let go of the attempt.
ResumeEngine::Step ResumeEngine::stop(ResumeEnd why) {
    run_->stop = why;
    return Step::Stop;
}

ResumeEngine::Step ResumeEngine::attempt_failed(Clock::time_point now, bool keep_late) {
    if (!run_ || !run_->attempt) return Step::Continue;
    const ResumeAttempt a = *run_->attempt;
    run_->attempt.reset();
    run_->hello_at.reset();
    if (keep_late) run_->late = a;
    if (run_->recovering) return stop(ResumeEnd::Recovered);
    if (a.named) {
        // A named endpoint that does not answer is a dead primary (client-resume.md 6.1 step 3): out for this resume.
        std::erase_if(run_->named, [&](const ResumeTarget& t) { return same_host(t, a.target); });
        run_->dropped.push_back(a.target);
    }
    if (run_->named.empty() && rotation_targets().empty()) return stop(ResumeEnd::NoHost);
    run_->next = now + resume_backoff(run_->backoffs++);
    return Step::Continue;
}

ResumeEngine::Step ResumeEngine::answer(const ResumePacket& v, Clock::time_point now) {
    if (!run_ || !run_->attempt || !v.known) return Step::Continue;
    const ResumeAttempt a = *run_->attempt;
    const std::string where = a.target.host + ":" + std::to_string(a.target.port);
    if (v.kind == static_cast<std::uint16_t>(ResumeKind::Accepted)) {
        run_->where = where;
        run_->accepted_flags = v.flags;
        run_->player_id = v.player_id;
        run_->resync_id = v.resync_id;
        run_->attempt.reset();
        run_->hello_at.reset();
        return Step::Switch;
    }
    if (v.kind != static_cast<std::uint16_t>(ResumeKind::Refused)) return Step::Continue;
    run_->attempt.reset();
    run_->hello_at.reset();
    run_->where = where;
    run_->reason = v.reason;
    // A host that only stalled came back meanwhile: the old session goes on whatever this one says.
    if (run_->recovering) return stop(ResumeEnd::Recovered);
    const auto retry = v.retry_ms ? std::chrono::milliseconds(v.retry_ms) : kResumeRetryDefault;
    switch (v.reason) {
    case kResumeRefusedNotOwner:
        if (!v.targets.empty() && !same_host(v.targets.front(), a.target)) {
            // The owner's endpoint: tried next, at once (a client whose own address changed comes back to a primary
            // that is alive).
            const auto& owner = v.targets.front();
            if (!is_dropped(owner)) {
                std::erase_if(run_->named, [&](const ResumeTarget& t) { return same_host(t, owner); });
                run_->named.push_front(owner);
            }
            if (a.named) {
                std::erase_if(run_->named, [&](const ResumeTarget& t) { return same_host(t, a.target); });
                run_->dropped.push_back(a.target);
            }
            run_->next = now;
            if (run_->named.empty() && rotation_targets().empty()) return stop(ResumeEnd::NoHost);
            return Step::Continue;
        }
        if (v.retry_ms == 0) {
            // Not the owner, and it does not know who is: this host is out.
            if (a.named) std::erase_if(run_->named, [&](const ResumeTarget& t) { return same_host(t, a.target); });
            run_->dropped.push_back(a.target);
            if (run_->named.empty() && rotation_targets().empty()) return stop(ResumeEnd::NoHost);
            run_->next = now;
            return Step::Continue;
        }
        run_->again = a.target;
        run_->next = now + retry;
        return Step::Continue;
    case kResumeRefusedLoading:
    case kResumeRefusedRateLimited:
        run_->again = a.target;
        run_->next = now + retry;
        return Step::Continue;
    case kResumeRefusedSuperseded:
        if (run_->late) {
            // The late attempt may be the one the zone accepted (it raised the token's generation): its answer decides,
            // for at most a hello's answer wait.
            run_->late_wait = now + answer_wait();
            run_->late_wait_where = where;
            return Step::Continue;
        }
        return stop(ResumeEnd::Refused);
    default:
        // 1 bad token, 2 expired, 5 not here, 8 unknown format, and any reason this build does not know: the token is
        // dead.
        return stop(ResumeEnd::Refused);
    }
}

const std::optional<ResumeAttempt>& ResumeEngine::late() const {
    static const std::optional<ResumeAttempt> none;
    return run_ ? run_->late : none;
}

ResumeEngine::Step ResumeEngine::late_answer(const ResumePacket& v) {
    if (!run_ || !run_->late || !v.known) return Step::Continue;
    if (v.kind == static_cast<std::uint16_t>(ResumeKind::Accepted)) {
        const ResumeAttempt a = *run_->late;
        run_->late.reset();
        run_->late_wait.reset();
        run_->attempt.reset();
        run_->hello_at.reset();
        run_->where = a.target.host + ":" + std::to_string(a.target.port);
        run_->reason = 0;
        run_->accepted_flags = v.flags;
        run_->player_id = v.player_id;
        run_->resync_id = v.resync_id;
        return Step::Switch;
    }
    if (v.kind != static_cast<std::uint16_t>(ResumeKind::Refused)) return Step::Continue;
    return late_gone();
}

ResumeEngine::Step ResumeEngine::late_gone() {
    if (!run_ || !run_->late) return Step::Continue;
    run_->late.reset();
    if (!run_->late_wait) return Step::Continue;
    // The refused 6 stands: the token is dead.
    run_->late_wait.reset();
    run_->where = run_->late_wait_where;
    return stop(ResumeEnd::Refused);
}

ResumeEngine::Step ResumeEngine::late_tick(Clock::time_point now) {
    if (!run_ || !run_->late_wait || now < *run_->late_wait) return Step::Continue;
    run_->late.reset();
    run_->late_wait.reset();
    run_->where = run_->late_wait_where;
    return stop(ResumeEnd::Refused);
}

bool ResumeEngine::old_heard() {
    // A move's old host still sends its keepalives on the old session; the zone is T's (client-resume.md 8 step 9).
    if (!run_ || run_->recovering || run_->move) return false;
    if (run_->hello_at) {
        run_->recovering = true; // the hello's answer decides
        return false;
    }
    run_->attempt.reset();
    run_->late.reset(); // past its wait already: the old session goes on
    run_->late_wait.reset();
    stop(ResumeEnd::Recovered);
    return true;
}

ResumeSummary ResumeEngine::finish(ResumeEnd end, Clock::time_point now) {
    ResumeSummary s;
    s.end = end;
    if (!run_) return s;
    s.flags = run_->flags;
    s.attempts = run_->attempts;
    s.gap = std::chrono::duration_cast<std::chrono::milliseconds>(now - run_->silence_began);
    s.resuming = std::chrono::duration_cast<std::chrono::milliseconds>(now - run_->started);
    s.where = run_->where;
    s.reason = run_->reason;
    s.accepted_flags = run_->accepted_flags;
    s.player_id = run_->player_id;
    s.resync_id = run_->resync_id;
    s.move = run_->move;
    s.move_id = run_->move_id;
    run_.reset();
    return s;
}

} // namespace hailstone::net
