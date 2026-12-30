// The spell book's open and close rules (game/spell_book.h) on the connection's state.
#include "net/game_connection.h"

#include "core/log.h"
#include "game/spell_book.h"
#include "net/spell_packets.h"

namespace hailstone::net {

bool GameConnection::open_spell_book() {
    if (!in_zone_before_exit()) return false;
    if (spell_book_open_) return true;
    game::SpellBookState s;
    s.spellcaster = is_spellcaster(); // EQ_Character::IsSpellcaster (server_ext() may answer)
    s.profile = profile_.has_value();
    s.controlled_speed = speed_run_;
    s.stand_state = pstatus_.stand_state;
    s.auto_attack = auto_attack_;
    s.auto_fire = auto_fire_;
    std::vector<game::SpellBookCall> calls;
    bool ok = game::spell_book_about_to_show(s, calls);
    for (const auto& c : calls) {
        using K = game::SpellBookCall::Kind;
        switch (c.kind) {
        case K::Chat:
        case K::Chat2: chat(ChatEvent::Kind::System, files_->strings.format(c.value, {}), 0, c.color); break;
        case K::ChangePosition: set_stand_state(c.value); break;
        case K::SetAutoAttack: set_auto_attack(false); break;
        case K::SetAutoFire: set_auto_fire(false); break;
        default: break; // window focus and the cast window are the UI's
        }
    }
    if (!ok) return false;
    spell_book_open_ = true;
    book_swap_slot_ = -1; // ResetBookState (sub_0075c930)
    book_was_sitting_ = s.was_sitting;
    return true;
}

void GameConnection::spell_book_closed_by_game(bool stand) {
    if (!spell_book_open_) return;
    spell_book_open_ = false;
    // unk_CSpellBookWnd_HideWorker: a memorization in progress is aborted (12045), else a scribe whose request is
    // not yet sent (ScribeBookSlot +0x240, cleared when GetSpellScribeTicksLeft sends it) is aborted (12044).
    if (spells_.memorizing) {
        chat(ChatEvent::Kind::System, files_->strings.format(12045, {}));
        spells_.memorizing.reset();
    } else if (spells_.scribing && !spells_.scribing->sent) {
        chat(ChatEvent::Kind::System, files_->strings.format(12044, {}));
        spells_.scribing.reset();
    }
    set_mem_ = {}; // A queued gem must not start when the book next opens.
    // OnShow (hidden): stand up when the book sat the player down.
    game::SpellBookState s;
    s.stand_state = pstatus_.stand_state;
    s.was_sitting = book_was_sitting_;
    std::vector<game::SpellBookCall> calls;
    game::spell_book_on_show(s, false, calls);
    if (!stand) return;
    for (const auto& c : calls)
        if (c.kind == game::SpellBookCall::Kind::ChangePosition) set_stand_state(c.value);
}

void GameConnection::close_spell_book() { spell_book_closed_by_game(true); }

void GameConnection::spell_book_swap_click(int book_slot) {
    // Send_OP_SwapSpell @0x75ceb0 (the slot already has LeftPageNbr * 8 added): only sitting (StandState 'n') or
    // with the controlled spawn's SpeedRun at 0. WndNotification ignores every click while a scribe runs.
    if (!in_zone_before_exit() || spells_.scribing) return;
    if (!sitting() && speed_run_ != 0.0f) return;
    if (book_slot < 0 || book_slot >= game::kSpellBookSize) return;
    if (book_slot == book_swap_slot_) { // the picked slot again: put it back
        book_swap_slot_ = -1;
        return;
    }
    if (book_swap_slot_ == -1) {
        book_swap_slot_ = book_slot;
        system(12046, {}, 15); // Right click on another Scribe Slot in your Spell Book to swap this Spell position ...
        const std::uint32_t id = spells_.book[static_cast<std::size_t>(book_slot)];
        const game::SpellData* s = id != game::kNoSpell && spell_table_ ? spell_table_->get(id) : nullptr;
        if (s && s->deletable) system(4027, {}, 15); // ... can be permanently removed ... by pressing the delete key
        return;
    }
    // One unanswered swap or delete at a time: the pick stays until the server's echo.
    if (book_request_pending()) return;
    const auto from = static_cast<std::uint32_t>(book_swap_slot_);
    const auto to = static_cast<std::uint32_t>(book_slot);
    // (read first: a plugin's packet hook can open the book, which drops the picked slot)
    const std::uint32_t from_spell = spells_.book[from];
    if (!send_zone(encode(SwapSpell{from, to}))) return;
    if (from_spell != game::kNoSpell && from_spell != 0) {
        book_request_ = BookRequest{true, from, to, 0, session_now_ms() + kBookReplyLimitMs};
    }
}

bool GameConnection::delete_spell(int book_slot, std::uint32_t spell_id) {
    // CSpellBookWnd::WndNotification VK_DELETE @0x75d5d0 sends after its confirmation
    // (eqstr 9065) only for a Deletable spell (0x75c620 +0x23a). Hailstone keeps the swap click's sitting-or-still
    // rule and refuses while a scribe, a memorization of that spell, a spell set or an unanswered swap or delete uses
    // the book.
    if (!in_zone_before_exit() || book_slot < 0 || book_slot >= game::kSpellBookSize) return false;
    if (spell_id == game::kNoSpell || spell_id == 0 ||
        spells_.book[static_cast<std::size_t>(book_slot)] != spell_id) {
        chat(ChatEvent::Kind::System, "That spell is no longer in that book slot. Nothing was deleted.");
        return false;
    }
    const game::SpellData* s = spell_table_ ? spell_table_->get(spell_id) : nullptr;
    if (!s || !s->deletable) {
        chat(ChatEvent::Kind::System, "That spell cannot be deleted.");
        return false;
    }
    if (spells_.scribing || (!sitting() && speed_run_ != 0.0f) ||
        (spells_.memorizing && spells_.memorizing->spell == spell_id) || set_mem_.mode != 0 ||
        book_request_pending()) {
        chat(ChatEvent::Kind::System, "You cannot delete that spell right now.");
        return false;
    }
    // The book and the picked slot stay until the server answers.
    if (!send_zone(encode(DeleteSpell{static_cast<std::int16_t>(book_slot), 0}))) return false;
    book_request_ = BookRequest{false, static_cast<std::uint32_t>(book_slot), static_cast<std::uint32_t>(book_slot),
                                spell_id, session_now_ms() + kBookReplyLimitMs};
    return true;
}

} // namespace hailstone::net
