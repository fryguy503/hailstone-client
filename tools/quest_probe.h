#pragma once

// playprobe's quest runner (included by tools/playprobe.cpp):
//   --quest FILE     runs the steps in FILE, one per line, and prints "QUEST PASS" / "QUEST FAIL" for each check
//                    and a summary. Meant for a GM character on a test server: it moves with #goto, kills
//                    with #damage and zones with #zone. Coordinates are the server's (#loc order x y z).
//
// Steps ('#' at the start of a line is a comment):
//   say TEXT            says TEXT (a GM command too: "say #level 100")
//   wait SECONDS
//   goto X Y Z          #goto, then waits for the move
//   zone SHORTNAME      #zone, then waits for the new zone (passes at once when already there)
//   near NAME           moves to the nearest living spawn whose name contains NAME (or one of a|b|c) and targets it
//   hail NAME           near NAME, then hails it
//   ask NAME TEXT       near NAME, then says TEXT to it
//   accept TITLE        accepts the offered task whose title contains TITLE
//   kill NAME [N]       N times: near NAME, #damage until it dies
//   open NAME           near NAME, then /open (an adventure chest NPC)
//   loot ITEMID         loots ITEMID from the nearest corpse
//   give NAME ITEMID    near NAME, then trades it ITEMID from the inventory; a trade the client cancels (a patrolling
//                       NPC walked out of reach) is tried again beside it, up to 3 trades in all; a walking NPC is met 1.5 s
//                       ahead on its way and followed while the trade is open
//   click ITEMID        uses ITEMID from the inventory
//   pickup              moves to the nearest ground spawn and picks it up (then auto-inventories it)
//   journal             prints the task journal
//   expect-active TITLE / expect-done TITLE / expect-not-active TITLE
//   expect-element TITLE N   element N (activity id) of the active task is done
//   expect-item ITEMID / expect-no-item ITEMID / expect-chat TEXT (any chat line since the previous expect-chat)
//   expect-no-chat TEXT      no chat line since the previous expect-chat or expect-no-chat holds TEXT (clears as well)
//   addon-send NAME TEXT     sends TEXT to the zone's server add-on NAME (OP_HailstoneAddonMessage)
//   expect-addon NAME TEXT   a message from the add-on NAME containing TEXT since the previous expect-addon
//   cancel TITLE        abandons the active task
//   stop-on-fail        stops the run at the first failed check
//   bandolier N         activates bandolier set N (the client's swap), then prints the possessions
//   dump-inventory      prints the possessions (worn, general, cursor, and the bags there)
//   snapshot            keeps the possessions as the client sees them now
//   expect-snapshot     the possessions are what the snapshot kept (after a zone, the server's own inventory)
//   expect-at SLOT SUB ITEMID   possessions slot SLOT (bag slot SUB, -1 the slot itself) holds ITEMID (0: empty)
//   melee NAME          near NAME, then auto attack it (facing it, following it) until it dies: checks that our hits
//                       landed (OP_Damage from us to it, or OP_Death's killing blow) and it died; reports the lowest
//                       HP the server showed; one that flees after our hits landed is finished with #damage
//   memorize SPELLID GEM   memorizes SPELLID from the book into gem GEM (1-based), forgetting it first where it is
//                       already memorized, so the memorize always runs: checks that the gem holds it
//   cast GEM [NAME]     casts gem GEM on NAME (near it first) or, without one, on ourselves: checks that the server
//                       landed the spell (OP_Action from us with its id) without an interrupt; a fizzle is cast
//                       again, up to 5 casts in all
//   expect-buff SPELLID / expect-no-buff SPELLID   our buff slots hold (or do not hold) SPELLID
//   fade SPELLID SECONDS   waits up to SECONDS for our buff SPELLID to wear off: checks that the server's OP_Buff
//                       fade for it came and the buff is gone
//   click-off SPELLID   clicks off our buff SPELLID (OP_BuffRemoveRequest): checks that it went
//   equip ITEMID SLOT   picks ITEMID up from the inventory and puts it in worn slot SLOT (17 the chest): checks that
//                       the slot holds it
//   dye SLOT RRGGBB     dyes worn armor slot SLOT (0 head .. 6 feet, the material slots) to RRGGBB with a Vial of
//                       Prismatic Dye from the inventory (OP_Dye): checks that the client counts it as saved, and says
//                       what confirmed it (the slot's OP_WearChange or only the empty OP_Dye reply)
//   merchant NAME       near NAME, then opens it as a merchant: checks that the server opened it (and says whether it
//                       has the parcels page)
//   close-merchant      closes the open merchant (OP_ShopEnd)
//   claim-parcels       takes every parcel waiting at the open parcel merchant: checks that none is left
//   parcel-money TO COPPER   sends COPPER copper by parcel to TO ("me": ourselves) from the open parcel merchant: checks that the purse
//                       drops by it at once, that the server answered the parcel, and that the purse still reads the
//                       same a few seconds later (no stale balance put back)
//   camp                /camp: checks that the countdown started; the steps after it run during the countdown (a GM
//                       character camps at once on EQEmu: say #gm off first)
//   uncamp              /camp again, which ends the countdown: checks that we stay in the zone
//   management-open / draft-npc ID|old|new / draft-quest PATH|old|new / expect-management TEXT
//   expect-state STATE  the connection's state is STATE (InZone, Camping)
//
// The content feed (net/content_feed.h; a Hailstorm server). Each waits, up to 60 s, for the feed to bring it:
//   expect-content-version N|any   the feed has applied content version N or later (any: some version)
//   expect-spell-name ID TEXT      spell ID is named TEXT (the spell table's, with the server's rows)
//   expect-dbstr TYPE ID TEXT      dbstr row ID of TYPE reads TEXT ("-": no text)
//   expect-zone-name ID TEXT       zone ID's long or short name is TEXT ("-": the zone is unknown)
//   expect-base-hp LEVEL CLASS VALUE   BaseData's base HP for the level and class (0: no row)
//   expect-skill-cap CLASS SKILL LEVEL VALUE   the skill cap
//
// Fellowship, real estate and marketplace steps (tools/quest_probe_features.inc) call what the windows' buttons call:
//   fs-create, fs-invite NAME (a spawn in the zone), fs-wait-invite, fs-answer yes|no, fs-expire-invite (left
//   unanswered until the client's 100 s limit drops it), fs-expect-member NAME, fs-expect-no-member NAME,
//   fs-expect-leader NAME, fs-expect-none, fs-expect-camp 0|1, fs-expect-sharing NAME 0|1, fs-motd TEXT, fs-promote NAME, fs-remove NAME,
//   fs-share NAME, fs-leave, fs-end, fs-kits, fs-camp KITID, fs-uncamp, fs-print
//   re-door ID (#goto a lot square and click it: the plot window), re-buy, re-sell, re-expect-refused-sell,
//   re-expect-on-plot, re-escrow addday|addweek|withdrawall, re-access-edits N, re-place ITEMID (from the inventory),
//   re-place-row ITEMID (a stored one), re-store ITEMID, re-to-inventory ITEMID, re-store-all,
//   re-destroy-cursor ITEMID (/destroycursor: refused for a housing item or a bag, else destroyed), re-print
//   mk-open, mk-close, mk-expect-wallet N, mk-quantity ENTRY N, mk-buy ENTRY [N [ITEMID]], mk-buy-refused ENTRY [N],
//   mk-preview ENTRY, mk-inspect ENTRY (ENTRY: a catalog entry id, or a one-word name)
//
// Phase two step 4's steps (tools/quest_probe_step4.inc; Hailstorm's step4-plan.md, slice N0). A step marked (w) waits,
// up to 60 s unless said, for what it names (a change applied on the server reaches the zone, then us); the others
// check once. NAME is a spawn's name with underscores for spaces, compared without the trailing digits.
//   group-invite NAME, group-wait-invite (150 s), group-answer yes|no: what the group window calls
//   expect-group-member NAME / expect-no-group-member NAME (w)
//   group-forge-decline NAME [REASON]   a raw OP_CancelInvite (0x2a50) from us to NAME with no invite (reason 3)
//   group-forge-follow NAME             a raw OP_GroupFollow2 accepting an invite from NAME that never came
//   group-forge-invite NAME             a raw OP_GroupInvite to NAME, sent even while an invite to us is open
//   group-leave                         /disband with no invite open: leaves the group
//   guild-invite NAME (/guildinvite), guild-wait-invite (150 s), guild-answer yes|no (within the client's 10 s)
//   expect-guild ID|none, expect-guild-rank N (w)
//   guild-forge-accept GUILDID INVITER RESPONSE   a raw OP_GuildInviteAccept naming us
//   expect-account-status N (w)         the account status the connection holds and gates GM commands by (it lapses
//                                       60 s after the last OP_HailstoneSettings unless refreshed; with capability
//                                       bit 1 it is OP_HailstoneSession's and holds); the packets' last value is
//                                       printed beside it
//   quest-npcs                          asks for the zone's quest NPCs (0x1436) and waits for the answer (30 s)
//   expect-quest-npc NAME [FLAGS] / expect-no-quest-npc NAME (w)   the client's list (pushes count); FLAGS 1 hand-ins,
//                                       2 talks; "no" needs a good answer to have come in this zone
//   zone-links                          asks for the zone links (0x1438) and waits for the answer (30 s)
//   expect-zone-link FROM TO / expect-no-zone-link FROM TO (w)   zone ids or short names; pushes count
//   fs-kit-categories [feed|file]       prints the Fellowship window's kit categories (the feed's domain 7, else the
//                                       game folder's campsitecategories.txt); with feed or file, waits (w) until they
//                                       come from there
//   expect-kit-category ID LABEL (w), fs-kits-in ID N (w: the kits listed for category ID alone, asked again every 5 s;
//                                       in a fellowship only: fs-create first)
//   expect-policy LINE / expect-no-policy LINE (w)   the fed policy (domain 6) has LINE: "[section] key = value", or a
//                                       line in any section without the "[section]"
//   expect-rule SECTION.KEY VALUE (w)   the rule the client plays by (on / off for a switch)
//   logout-now                          OP_Logout without OP_Camp, then drops the link (the run ends there)
//   expect-spawn NAME / expect-no-spawn NAME (w, 10 s)
//   expect-spawn NAME hold S            NAME is here now and stays S seconds: fails the moment it goes
//   expect-item-name ITEMID TEXT (w)    every ITEMID in the possessions, bags and cursor is named TEXT (and one is held)
//   expect-item-count ITEMID N (w)      the possessions, bags and cursor hold N of ITEMID (stacks by their count)
//   expect-item-stat ITEMID FIELD VALUE (w)   FIELD hp, mana, ac, price, delay or damage, of every ITEMID held
//   mark-stat FIELD, expect-stat-delta FIELD N (w)   FIELD max_hp, max_mana or max_endurance as the server last sent
//                                       it; the delta from the last mark
//   expect-aa-cost RANKID N / expect-no-aa RANKID (w)   the client's AA table
//   expect-merchant-item ITEMID (w, 30 s)   the open merchant sells ITEMID
//   expect-npc-name ID TEXT (w)         NPC spawn ID ("target": ours, "newest": the living NPC that arrived last) is named TEXT
//   give-money NAME PLATINUM GOLD SILVER COPPER   near NAME, gives it that coin alone: checks the trade held it and
//                                       ended (what the NPC did with it is for expect-chat; the purse is printed)
//
// Phase two step 5's resume steps (tools/quest_probe_resume.inc; Hailstorm's client-resume.md, slices C5-0, CR1, CR2,
// CR3, CR4, CR5, CR6). The faults act on the zone session through GameConnection's testing calls (a blackout covers the resume
// engine's attempt sessions too). With an offer held (bit 3 granted) the client's resume engine (CR3) resumes after a
// fault shorter than the resume window; without one (a stock server, --nocap resume) each fault ends in the stock link
// death (expect-link-death checks when).
//   resume status [offered | not-offered | granted | not-granted | max-gap MS | offers N | merged | asks N |
//                  resumed N | banner | takeovers N | cleared cast|nothing]
//                                       prints bit 3 as asked and granted, the newest OP_HailstoneResume offer (token
//                                       generation, expiry, targets), the packets by kind, the client's own view (the
//                                       caps its hello asked for, its grant, the offer it holds), the longest gap
//                                       between datagrams received since the zone-in and since the last status (which
//                                       restarts it), and the last hello; then checks: offered (w; the client holds it
//                                       too when granted), not-offered (neither the probe nor the client saw one),
//                                       granted, not-granted (the probe's reading and the client's agree), max-gap (the
//                                       gap since the last status), offers N (w: at least N this zone-in, generations
//                                       rising), merged (w: a resync bracket of the zone's that closed after the last
//                                       spawn-mark, inject-resync or merged step, closed by its end, with the zone's
//                                       record count and id hash equal to the client's; an older or injected bracket
//                                       is not judged; the client's merge is printed with the status: records in
//                                       place, replaced, new, swept), asks N (the client sent exactly N resync
//                                       requests this connection: CR5's trigger, after a stall of 10 s or more or a
//                                       window back from 5 min minimized, only with bit 3 granted), resumed N (w: the
//                                       client's resume engine, CR3, was accepted exactly N times this connection;
//                                       the status prints the engine's state and its last resume), banner (the
//                                       client's "Reconnecting to the zone..." banner showed since the last fault),
//                                       takeovers N (w: exactly N resumes this connection were accepted with the
//                                       failover bit, CR6; the status prints what the last one cleared), cleared
//                                       cast|nothing (the last takeover ended a cast and none runs now, or cleared
//                                       nothing)
//   resume begin-cast GEM               casts gem GEM (1-12) on the current target and does not wait for it to land
//                                       (w: until the gem is ready): checks the client is casting it and prints
//                                       "RESUME: casting ..." with its cast time, for a crash brought on from outside
//                                       while the cast runs (CR6)
//   resume inject-offer held|ignored    hands the client an offer the zone never sent (one owner at 192.0.2.1:7000)
//                                       as if it came on the zone stream: held with bit 3 granted, ignored without
//                                       (a stock server). The client then holds it until the next zone-in or offer
//   resume inject-resync swept|ignored  hands the client an empty resync bracket (begin of spawns, no record, end) as
//                                       if the zone sent it: with bit 3 granted the client sweeps every spawn but its
//                                       own and its eye (until the zone sends them again: a zone-in, a #resync);
//                                       ignored without (a stock server: the spawn table is unchanged)
//   resume inject-move followed|ignored hands the client a planned move (CR4) the zone never sent, as if it came on
//                                       the zone stream: with bit 3 granted and an offer held the client sends the
//                                       fence on the zone session and resumes at the move's target, here the held
//                                       offer's own hosts with its token (a same-host resume on a server without
//                                       planned moves: `resume status resumed N` follows it); ignored without (a
//                                       stock server: no fence, no resume)
//   rebind                              the zone session moves to a new local UDP port (a NAT rebinding, a Wi-Fi change)
//   silence SECONDS                     the zone session drops every datagram that arrives, for SECONDS; it sends on
//   blackout SECONDS                    the zone session (and a hello's session) drops everything both ways, for SECONDS
//   stall SECONDS                       the frame blocks for SECONDS (the sessions' service threads go on); with
//                                       bit 3 granted, a stall of 10 s or more makes the client ask for a resync (CR5)
//                                       at the next frame (not in the first 5 s after the zone-in)
//   expect-link-death MIN MAX           the zone link dies MIN to MAX seconds after the last rebind, silence, blackout
//                                       or stall began (the run ends with it: make it the last step)
//   find NAME [MIN_POINTS]              the /find path (OP_FindPersonRequest) to the nearest living spawn named NAME,
//                                       without moving: waits (15 s) for the zone's OP_FindPersonReply and prints its
//                                       path's points, without the destination the reply puts first and the end it
//                                       repeats (find_path_points; the wire count is printed too): none, the zone has
//                                       no path; two, the straight line of a zone without a path map or with
//                                       Pathing:Find off; three or more, a path from the path map. Passes on any
//                                       answer with at least MIN_POINTS points (default 0; 3 asks for the path map).
//                                       For zone hosts' H5-5b (the path is worked on the host's pool threads)
//   select-message granted|not-granted  capability bit 4 (Hailstorm's W5-4n: the refused entry's message at character
//                                       select) as the probe reads world's handshake and as the client holds it
//                                       (GameConnection::select_message_granted); both must say the same
//   expect-no-zone-load                 no zone load (loading screen) and no zone-in since the run's start or the last
//                                       expect-no-zone-load
//   hello [newest|first|tampered|replay|zero|engine] [to owner|backup|zone|world|HOST:PORT]
//         [expect accepted|refused [REASON]|no-answer|not-offered] [wait SECONDS]
//                                       a raw resume hello (OP_HailstoneResumeRequest kind 1, 136 bytes) on a new
//                                       session of its own: the newest offer's token, this zone-in's first (one that
//                                       has expired after 120 s), the newest with a MAC bit flipped, the last hello's
//                                       again, 96 zero bytes (no offer needed), or the token of the client's resume
//                                       engine's last hello (CR3: replayed after its accept); to the newest offer's owner (else
//                                       the zone's address), its backup, the zone, the world or HOST:PORT; waits 2 s
//                                       (or SECONDS) for accepted or refused. A hello the probe cannot send (no offer)
//                                       passes only with expect not-offered
//   spawn-dump [FILE]                   prints every spawn by id with its incarnation and the id hash (resync end's:
//                                       spawn_id_hash over every id in the table, own spawn and corpses included;
//                                       also printed without the own spawn); FILE also gets the lines
//   spawn-mark, expect-spawns-kept [ignore NAME|NAME]   every spawn marked is still here with the same incarnation
//                                       (no zone-in replaced it; with the client's resync merge, CR2, a resync's record
//                                       of the same identity keeps it), except those whose names hold NAME
// playprobe's --cap NAME / --nocap NAME put a capability bit into the world login's hello or leave it out (resume is
// bit 3, which the client asks for itself since CR1: --nocap resume leaves it out); resume status prints what world
// granted.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <glm/geometric.hpp>

#include "game/combat.h"
#include "game/coords.h"
#include "game/marketplace.h"
#include "game/mechanics/tables.h"
#include "game/zone_names.h"
#include "game/real_estate.h"
#include "game/spells.h"
#include "game/world_state.h"
#include "game/zoning.h"
#include "net/addon_message_packets.h"
#include "net/game_connection.h"
#include "net/group_packets.h"
#include "net/movement_packets.h"
#include "net/opcodes.h"
#include "net/packet_io.h"
#include "net/quest_npc_packets.h"
#include "net/settings_packets.h"
#include "net/social_packets.h"
#include "net/spell_packets.h"
#include "net/zone_link_packets.h"
#include "net/zone_packets.h"
#include "net/session.h"
#include "quest_probe_checks.h"
#include "resume_probe_checks.h"

namespace hailstone::probe {

class QuestProbe {
public:
    using Clock = std::chrono::steady_clock;

    bool option(const char* name, const char* value) {
        if (std::strcmp(name, "--quest") != 0) return false;
        std::ifstream in(value);
        if (!in) {
            std::printf("  QUEST: cannot read %s\n", value);
            done_ = true;
            return true;
        }
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            std::size_t start = line.find_first_not_of(" \t");
            if (start == std::string::npos || line[start] == '#') continue;
            lines_.push_back(line.substr(start));
        }
        active_ = true;
        return true;
    }

    bool active() const { return active_; }
    // The game folder the kit category steps read (the window's campsitecategories.txt).
    void set_game_dir(const GameDir* game) { game_ = game; }
    bool camping() const { return camping_; } // a camp step's countdown is running
    bool busy() const { return active_ && !done_; }

    void chat(const std::string& text) {
        if (!active_) return;
        chat_.push_back(lower(text));
        // A cast step's failures (the client's own lines for OP_InterruptCast and a fizzle). Runs of spaces count as
        // one: a game folder whose string 173 is "Your %1 spell fizzles!" shows "Your  spell fizzles!", since the
        // server sends it without the spell's name.
        std::string l;
        for (char c : lower(text))
            if (c != ' ' || l.empty() || l.back() != ' ') l += c;
        if (l.rfind("your spell", 0) == 0 && (l.find("interrupted") != std::string::npos || l.find("fizzle") != std::string::npos))
            cast_trouble_ = text;
    }

    // The zone's packets (playprobe's zone_packet_tap): our melee hits and the spells we land.
    void tap(const net::AppPacket& p) {
        if (p.opcode == net::kOpHailstoneAddonMessage) {
            if (auto m = net::decode_addon_message(p)) addon_msgs_.push_back(std::move(*m));
            return;
        }
        if (active_) tap_step4(p);
        if (active_) tap_resume(p);
        if (!active_ || !player_) return;
        const net::Op op = net::from_wire(p.opcode);
        if (op == net::Op::Damage) {
            const auto d = net::decode_combat_damage(p);
            if (!d || d->source != player_ || d->target != (target_ & 0xffffu)) return;
            if (d->type == 231) {
                if (cast_spell_ != game::kNoSpell && d->spell_id == cast_spell_ && d->damage > 0) spell_damage_ += d->damage;
            } else if (d->damage > 0) {
                ++hits_;
                damage_ += d->damage;
            } else {
                ++misses_;
            }
        } else if (op == net::Op::Death) {
            // A killing blow comes in OP_Death, not OP_Damage.
            const auto d = net::decode_death(p);
            if (d && (d->killer_id & 0xffffu) == player_ && d->spawn_id == target_ && d->damage > 0) {
                ++hits_;
                damage_ += d->damage;
            }
        } else if (op == net::Op::Buff) {
            const auto b = net::decode_buff(p);
            if (!b || (b->entity_id & 0xffffu) != player_) return;
            const auto spell = static_cast<std::uint32_t>(b->buff.spell_id);
            if (fade_spell_ != game::kNoSpell) {
                std::printf("  QUEST: OP_Buff slot %u spell %d tics %u fade %u\n", b->slot, static_cast<int>(b->buff.spell_id),
                            b->buff.duration, b->fade);
                if (spell == fade_spell_ && b->fade != 0) server_faded_ = true;
            }
        } else if (op == net::Op::BuffCreate && fade_spell_ != game::kNoSpell) {
            const auto b = net::decode_buff_icons(p);
            if (!b || (b->entity_id & 0xffffu) != player_) return;
            std::printf("  QUEST: OP_BuffCreate all %u:", b->all_buffs);
            for (const auto& e : b->entries) std::printf(" [slot %u spell %d tics %d]", e.slot, static_cast<int>(e.spell_id), e.tics);
            std::printf("\n");
        } else if (op == net::Op::WearChange && dye_slot_ >= 0) {
            const auto w = net::decode_wear_change(p);
            if (w && (w->spawn_id & 0xffffu) == player_ && w->slot == dye_slot_) dye_wear_ = true;
        } else if (op == net::Op::Action) {
            const auto a = net::decode_action(p);
            if (a && a->type == 231 && a->source == player_ && cast_spell_ != game::kNoSpell && a->spell_id == cast_spell_)
                landed_ = true;
        }
    }

    void zone_in(net::GameConnection& conn) {
        if (!active_) return;
        if (const auto* me = conn.world().player()) pos_ = me->position;
        player_ = conn.world().player_id & 0xffffu;
        if (!handler_set_) {
            handler_set_ = true;
            // A request for the zone we are in (#goto) moves us without zoning, as DoTeleportB does; another zone
            // zones (MoveToZone).
            conn.set_teleport_handler([this, &conn](const game::TeleportBArgs& a) {
                if ((static_cast<std::uint32_t>(a.zone) & 0xffffu) == (conn.current_zone_dword() & 0xffffu)) {
                    pos_ = glm::vec3(a.x, a.y, a.z);
                    conn.set_player_motion(pos_, a.heading < 513.0f ? a.heading : 0.0f, glm::vec3(0.0f), false);
                    conn.send_position_now();
                    moved_ = true;
                    return;
                }
                game::MoveToZoneCall m;
                m.zone = a.zone;
                m.x = a.x;
                m.y = a.y;
                m.z = a.z;
                m.heading = static_cast<std::int32_t>(a.heading);
                conn.move_to_zone(m);
            });
        }
        zone_in_step4();
        zone_in_resume();
        zoned_ = true;
        since_ = Clock::now();
    }

    void step(net::GameConnection& conn) {
        if (!active_ || done_) return;
        auto now = Clock::now();
        if (!zone_count_started_) {
            // expect-no-zone-load counts from the run's first step: the zone-in that started it is not one.
            zone_count_started_ = true;
            zone_loads_ = zone_ins_ = 0;
            zone_load_names_.clear();
        }
        resume_sample(conn, now);
        if (now < wait_until_) return;
        if (index_ >= lines_.size()) {
            finish_run();
            return;
        }
        std::istringstream words(lines_[index_]);
        std::string cmd;
        words >> cmd;
        std::string rest;
        std::getline(words >> std::ws, rest);
        if (phase_ == 0) {
            std::printf("  QUEST [%zu] %s\n", index_ + 1, lines_[index_].c_str());
            started_ = now;
        }
        if (now - started_ > std::chrono::seconds(step_seconds(cmd, rest))) {
            check(false, detail_.empty() ? "timed out" : "timed out: " + detail_);
            if (cmd == "melee") {
                // Kill it all the same: an NPC still hitting us would stand us up from every camp.
                conn.set_auto_attack(false);
                if (conn.world().spawns.count(target_) && !conn.world().spawns.at(target_).is_corpse) {
                    conn.set_target(target_);
                    conn.say("#damage 2000000000");
                }
            }
            if (cmd == "memorize") end_memorize(conn);
            if (cmd == "fade") print_buffs(conn);
            fade_spell_ = game::kNoSpell;
            next();
            return;
        }
        run(conn, cmd, rest, now);
    }

    void finish(const net::GameConnection& conn) {
        if (!active_) return;
        if (!done_) {
            std::printf("  QUEST: stopped at step %zu of %zu\n", index_ + 1, lines_.size());
            print_journal(conn);
        }
        std::printf("QUEST SUMMARY: %d passed, %d failed, %zu of %zu steps run\n", passed_, failed_, index_,
                    lines_.size());
    }

    bool all_passed() const { return failed_ == 0 && index_ >= lines_.size(); }

    // ---- the resume steps' view of the run (tools/quest_probe_resume.inc), from playprobe ----
    // The caps our world login's hello asked for (after --cap / --nocap), and the world it logged in to.
    void set_hello_caps(std::uint32_t caps) { hello_caps_ = caps; }
    void set_world_endpoint(std::string host, std::uint16_t port) { world_endpoint_ = {std::move(host), port}; }
    // The connection asked for a zone's files to load (the loading screen): expect-no-zone-load counts it.
    void zone_load(const std::string& zone) {
        ++zone_loads_;
        zone_load_names_.push_back(zone);
    }
    // The connection ended while a hello step waits for its answer (resume_probe_checks.h link_loss_action): an
    // attach closes the old game session as it answers, so the close may come first. True while playprobe should
    // keep ticking (the hello's own session still runs, called again each tick); false once the step is judged, or
    // when no hello waits, and playprobe then calls link_lost and stops.
    bool link_lost_in_hello(net::GameConnection& conn) {
        if (!active_ || done_ || index_ >= lines_.size()) return false;
        std::istringstream words(lines_[index_]);
        std::string cmd, rest;
        words >> cmd;
        std::getline(words >> std::ws, rest);
        const auto now = Clock::now();
        const auto step_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - started_).count();
        switch (link_loss_action(cmd, phase_, step_ms, std::int64_t{step_seconds(cmd, rest)} * 1000)) {
        case LinkLossAction::Stop: return false;
        case LinkLossAction::HelloTimedOut:
            finish_hello("hello " + std::to_string(hello_attempts_) + " to " + hello_where_ +
                             ": timed out after the game session closed",
                         false);
            return false;
        case LinkLossAction::WaitForHello: break;
        }
        if (link_lost_at_ == Clock::time_point{}) {
            link_lost_at_ = now;
            std::printf("  RESUME: the game session closed during hello %u (%s); waiting for the hello's answer\n",
                        hello_attempts_, conn.error().c_str());
        }
        const auto step = index_;
        hello_step(conn, rest, now);
        return index_ == step; // not judged yet
    }

    // The connection ended (playprobe's loop stops): an expect-link-death step waiting for it passes or fails here.
    void link_lost(const net::GameConnection& conn) {
        if (!active_ || done_ || index_ >= lines_.size()) return;
        std::istringstream words(lines_[index_]);
        std::string cmd, rest;
        words >> cmd;
        std::getline(words >> std::ws, rest);
        if (cmd != "expect-link-death") return;
        // A hello's attach closed the game session before it was judged: the link died then.
        const auto now = link_lost_at_ != Clock::time_point{} ? link_lost_at_ : Clock::now();
        if (phase_ == 0) std::printf("  QUEST [%zu] %s\n", index_ + 1, lines_[index_].c_str());
        if (fault_at_ == Clock::time_point{}) start_fault("expect-link-death", now);
        const auto a = link_death_args(rest);
        const auto t = since_fault(now);
        check(link_death_passes(conn.error(), t, a),
              "the connection ended " + std::to_string(t) + " ms after " + fault_what_ + ": " + conn.error());
        next();
        if (index_ >= lines_.size()) finish_run();
    }

private:
    void run(net::GameConnection& conn, const std::string& cmd, const std::string& rest, Clock::time_point now) {
        const auto& w = conn.world();
        if (cmd == "management-open") {
            check(conn.open_server_management(), "management request sent");
            pause(now, 1500);
        } else if (cmd == "expect-management") {
            const auto& receipt = conn.server_management_message();
            check(!conn.server_management_saving() && !rest.empty() && receipt.find(rest) != std::string::npos,
                  "management reply " + receipt);
            next();
        } else if (cmd == "draft-npc" || cmd == "draft-quest") {
            const auto& snapshot = conn.server_management_snapshot();
            const auto split = rest.find('|');
            const auto second = split == std::string::npos ? split : rest.find('|', split + 1);
            bool sent = false;
            if (snapshot && second != std::string::npos) {
                const std::string kind = cmd == "draft-npc" ? "draft_npc" : "draft_quest";
                const net::ServerManagementEdit fields[] = {
                    {kind, "target", rest.substr(0, split)},
                    {kind, "before", rest.substr(split + 1, second - split - 1)},
                    {kind, "after", rest.substr(second + 1)}
                };
                sent = conn.save_server_management(snapshot->revision, fields);
            }
            check(sent, "management draft sent");
            pause(now, 1500);
        } else if (cmd == "say") {
            conn.say(rest);
            pause(now, 1500);
        } else if (cmd == "wait") {
            pause(now, static_cast<int>(std::strtof(rest.c_str(), nullptr) * 1000.0f));
        } else if (cmd == "stop-on-fail") {
            stop_on_fail_ = true;
            next();
        } else if (cmd == "goto") {
            if (phase_ == 0) {
                moved_ = false;
                conn.say("#goto " + rest);
                phase_ = 1;
            } else if (moved_) {
                pause(now, 1000);
            }
        } else if (cmd == "zone") {
            if (phase_ == 0 && w.zone_short_name == rest) {
                // #zone to the zone we are in moves us to its safe point without a zone-in, so there is nothing to
                // wait for; a script starts from a known zone with it whatever zone it began in.
                check(true, "already in " + rest);
                next();
            } else if (phase_ == 0) {
                zoned_ = false;
                conn.say("#zone " + rest);
                phase_ = 1;
            } else if (zoned_ && w.zone_short_name == rest && now - since_ > std::chrono::seconds(4)) {
                check(true, "in " + rest);
                next();
            }
        } else if (cmd == "near" || cmd == "hail" || cmd == "ask" || cmd == "open" || cmd == "give") {
            std::string name = rest, text;
            std::uint32_t item = 0;
            if (cmd == "ask" || cmd == "give") {
                // The NPC name is the first word (underscores for spaces); the rest is the text or the item id.
                std::size_t sp = rest.find(' ');
                name = rest.substr(0, sp);
                text = sp == std::string::npos ? "" : rest.substr(sp + 1);
                if (cmd == "give") item = static_cast<std::uint32_t>(std::strtoul(text.c_str(), nullptr, 10));
            }
            if (phase_ == 0) {
                if (!go_near(conn, name)) {
                    check(false, "nobody named \"" + name + "\" here");
                    next();
                    return;
                }
                phase_ = 1;
                return;
            }
            if (phase_ == 1) {
                if (!moved_) return;
                conn.set_target(target_);
                phase_ = 2;
                wait_until_ = now + std::chrono::milliseconds(800);
                return;
            }
            if (cmd == "near") {
                next();
            } else if (cmd == "hail") {
                conn.hail();
                pause(now, 2000);
            } else if (cmd == "ask") {
                conn.say(text);
                pause(now, 2000);
            } else if (cmd == "open") {
                conn.send_command("/open");
                pause(now, 2500);
            } else if (phase_ == 2 && conn.inventory().cursor()) {
                std::printf("  QUEST: cursor holds %s; auto inventory\n", conn.inventory().cursor()->name.c_str());
                conn.auto_inventory();
                wait_until_ = now + std::chrono::milliseconds(1200);
            } else if (phase_ == 2) {
                if (!pick_up(conn, item)) {
                    check(false, "no item " + text + " to give");
                    next();
                    return;
                }
                phase_ = 3;
                wait_until_ = now + std::chrono::milliseconds(700);
            } else if (phase_ == 6) {
                if (!moved_) return;
                phase_ = 3;
                wait_until_ = now + std::chrono::milliseconds(500);
            } else if (phase_ == 3 && !reapproached_ && conn.world().spawns.count(target_) &&
                       glm::distance(conn.world().spawns.at(target_).position, pos_) > 15.0f) {
                // A patrolling NPC walks off while the item is picked up, and the client cancels a trade out of
                // reach: go beside it again, once, before opening the trade.
                reapproached_ = true;
                moved_ = false;
                conn.say(goto_text(beside(conn.world().spawns.at(target_))));
                phase_ = 6;
            } else if (phase_ == 7) {
                if (!moved_) return;
                phase_ = 2; // the server has handed the item back by now: pick it up again
                wait_until_ = now + std::chrono::milliseconds(500);
            } else if ((phase_ == 4 || phase_ == 5) && !conn.trade() && give_tries_ < kGiveTries &&
                       conn.world().spawns.count(target_)) {
                // The client cancelled the trade (a patrolling guard walked out of reach while it was open): go
                // beside it again and give again. The server returns the item first (OP_CancelTrade).
                ++give_tries_;
                std::printf("  QUEST: the trade was cancelled; giving again (try %d of %d)\n", give_tries_ + 1,
                            kGiveTries + 1);
                moved_ = false;
                conn.say(goto_text(beside(conn.world().spawns.at(target_))));
                phase_ = 7;
                wait_until_ = now + std::chrono::milliseconds(1500);
            } else if ((phase_ == 4 || phase_ == 5) && conn.trade() && conn.world().spawns.count(target_) &&
                       glm::distance(conn.world().spawns.at(target_).position, pos_) > 10.0f) {
                // The trade is open and a patrolling NPC walks on: keep beside it (the client cancels a trade whose
                // partner is out of reach, checked every 500 ms), then carry on with the same phase.
                conn.say(goto_text(beside(conn.world().spawns.at(target_))));
                wait_until_ = now + std::chrono::milliseconds(300);
            } else if (phase_ == 3) {
                conn.give_to(target_);
                phase_ = 4;
                wait_until_ = now + std::chrono::milliseconds(1200);
            } else if (phase_ == 4) {
                conn.trade_drop_cursor();
                phase_ = 5;
                wait_until_ = now + std::chrono::milliseconds(700);
            } else if (phase_ == 5) {
                conn.trade_accept();
                pause(now, 3000);
            }
        } else if (cmd == "accept") {
            const auto& offers = conn.tasks().offers;
            if (!offers) return; // wait for the window (the step times out)
            for (const auto& t : offers->offers)
                if (contains(t.title, rest)) {
                    std::printf("  QUEST: accepting task %u '%s'\n", t.task_id, t.title.c_str());
                    conn.accept_task(t.task_id);
                    pause(now, 2500);
                    return;
                }
            std::string seen;
            for (const auto& t : offers->offers) seen += " '" + t.title + "'";
            check(false, "no offer named \"" + rest + "\"; offered:" + seen);
            conn.decline_tasks();
            next();
        } else if (cmd == "kill") {
            kill(conn, rest, now);
        } else if (cmd == "loot") {
            loot(conn, static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10)), now);
        } else if (cmd == "click" && phase_ == 0 && conn.inventory().cursor()) {
            // An item is used from the inventory, never the cursor ("Invalid inventory slot for using effects").
            std::printf("  QUEST: cursor holds %s; auto inventory\n", conn.inventory().cursor()->name.c_str());
            conn.auto_inventory();
            phase_ = 1;
            wait_until_ = now + std::chrono::milliseconds(1200);
        } else if (cmd == "click") {
            auto slot = find_item(conn, static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10)));
            if (!slot) {
                check(false, "no item " + rest);
                next();
                return;
            }
            std::printf("  QUEST: use_item -> %d\n", conn.use_item(*slot));
            pause(now, 4000);
        } else if (cmd == "pickup") {
            if (phase_ == 0) {
                const game::GroundObject* best = nullptr;
                for (const auto& o : conn.ground_objects())
                    if (o.type <= 1 && (!best || glm::distance(o.position, pos_) < glm::distance(best->position, pos_))) best = &o;
                if (!best) {
                    check(false, "no ground spawn here");
                    next();
                    return;
                }
                object_ = best->drop_id;
                std::printf("  QUEST: ground spawn %u %s at world (%.0f %.0f %.0f)\n", best->drop_id, best->name.c_str(),
                            best->position.x, best->position.y, best->position.z);
                moved_ = false;
                conn.say(goto_text(best->position));
                phase_ = 1;
            } else if (phase_ == 1) {
                if (!moved_) return;
                std::printf("  QUEST: click_object -> %d\n", conn.click_object(object_));
                phase_ = 2;
                wait_until_ = now + std::chrono::seconds(2);
            } else {
                const net::Item* held = conn.inventory().cursor();
                bool ok = conn.auto_inventory();
                std::printf("  QUEST: cursor %s, auto_inventory -> %d\n", held ? held->name.c_str() : "empty", ok);
                pause(now, 1500);
            }
        } else if (cmd == "journal") {
            print_journal(conn);
            next();
        } else if (cmd == "expect-active" || cmd == "expect-not-active") {
            bool on = find_task(conn, rest) != nullptr;
            check(cmd == "expect-active" ? on : !on, rest + (on ? " is active" : " is not active"));
            if (failed_last_) print_journal(conn);
            next();
        } else if (cmd == "expect-done") {
            bool found = false;
            for (const auto& c : conn.tasks().completed) found |= contains(c.title, rest);
            check(found, rest + (found ? " is completed" : " is not in the completed list"));
            if (failed_last_) print_journal(conn);
            next();
        } else if (cmd == "expect-element") {
            std::size_t sp = rest.rfind(' ');
            std::string title = rest.substr(0, sp);
            auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str() + sp + 1, nullptr, 10));
            const game::Task* t = find_task(conn, title);
            auto e = t ? t->elements.find(id) : decltype(t->elements.end()){};
            bool ok = t && e != t->elements.end() && e->second.done();
            check(ok, title + " element " + std::to_string(id) +
                          (!t ? ": task not active"
                              : e == t->elements.end() ? ": no such element"
                                                       : " " + std::to_string(e->second.done_count) + "/" +
                                                             std::to_string(e->second.goal_count)));
            if (failed_last_) print_journal(conn);
            next();
        } else if (cmd == "expect-item" || cmd == "expect-no-item") {
            bool have = find_item(conn, static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10))).has_value();
            check(cmd == "expect-item" ? have : !have, "item " + rest + (have ? " in the inventory" : " not in the inventory"));
            next();
        } else if (cmd == "expect-chat" || cmd == "expect-no-chat") {
            // Both check, then clear, the chat lines seen since the last chat step.
            std::string want = lower(rest);
            bool ok = std::any_of(chat_.begin(), chat_.end(), [&](const std::string& c) { return c.find(want) != std::string::npos; });
            chat_.clear();
            if (cmd == "expect-chat") check(ok, "chat \"" + rest + "\"");
            else check(!ok, ok ? "chat \"" + rest + "\" was seen" : "no chat \"" + rest + "\"");
            next();
        } else if (cmd == "addon-send" || cmd == "expect-addon") {
            const auto sp = rest.find(' ');
            const std::string name = rest.substr(0, sp);
            const std::string text = sp == std::string::npos ? std::string() : rest.substr(sp + 1);
            if (cmd == "addon-send") {
                const auto pkt = net::encode(net::AddonMessage{name, text});
                check(pkt.has_value(), "add-on message to " + name);
                if (pkt) conn.send_zone_packet(*pkt);
            } else {
                const bool ok = std::any_of(addon_msgs_.begin(), addon_msgs_.end(), [&](const net::AddonMessage& m) {
                    return m.addon == name && m.payload.find(text) != std::string::npos;
                });
                addon_msgs_.clear();
                check(ok, "add-on " + name + " sent \"" + text + "\"");
            }
            next();
        } else if (cmd == "bandolier") {
            const bool ok = conn.bandolier_activate(std::atoi(rest.c_str()));
            check(ok, "bandolier set " + rest + (ok ? " swapped" : " not swapped"));
            print_possessions(conn);
            pause(now, 1500);
        } else if (cmd == "dump-inventory") {
            print_possessions(conn);
            next();
        } else if (cmd == "snapshot") {
            snapshot_ = possessions(conn);
            std::printf("  QUEST: snapshot of %zu slots\n", snapshot_.size());
            next();
        } else if (cmd == "expect-snapshot") {
            const auto have = possessions(conn);
            for (const auto& l : snapshot_)
                if (std::find(have.begin(), have.end(), l) == have.end()) std::printf("  QUEST: was   %s\n", l.c_str());
            for (const auto& l : have)
                if (std::find(snapshot_.begin(), snapshot_.end(), l) == snapshot_.end()) std::printf("  QUEST: now   %s\n", l.c_str());
            check(have == snapshot_, "possessions match the snapshot (" + std::to_string(have.size()) + " slots)");
            next();
        } else if (cmd == "expect-at") {
            std::istringstream in(rest);
            int slot = 0, sub = -1;
            std::uint32_t id = 0;
            in >> slot >> sub >> id;
            const net::Item* it = conn.inventory().at(
                net::ItemSlot::possessions(static_cast<std::int16_t>(slot), static_cast<std::int16_t>(sub)));
            const std::uint32_t got = it ? it->id : 0;
            check(got == id, "slot " + std::to_string(slot) + "/" + std::to_string(sub) + " holds " + std::to_string(got) +
                                 (got == id ? "" : ", wanted " + std::to_string(id)));
            next();
        } else if (cmd == "melee") {
            melee(conn, rest, now);
        } else if (cmd == "memorize") {
            memorize(conn, rest, now);
        } else if (cmd == "cast") {
            cast(conn, rest, now);
        } else if (cmd == "expect-buff" || cmd == "expect-no-buff") {
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            const int slot = buff_slot(conn, id);
            check(cmd == "expect-buff" ? slot >= 0 : slot < 0,
                  spell_name(conn, id) + (slot >= 0 ? " in buff slot " + std::to_string(slot) : " not among the buffs"));
            if (failed_last_) print_buffs(conn);
            next();
        } else if (cmd == "fade") {
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            if (phase_ == 0) {
                if (buff_slot(conn, id) < 0) {
                    check(false, spell_name(conn, id) + " is not among the buffs to fade");
                    next();
                    return;
                }
                fade_spell_ = id;
                server_faded_ = dropped_early_ = false;
                phase_ = 1;
            } else if (!server_faded_ && buff_slot(conn, id) < 0 && !dropped_early_) {
                // A lead, not a failure: the client's own countdown ended first (its OP_Buff to the server).
                dropped_early_ = true;
                std::printf("  QUEST: the client dropped %s after %lld s, before the server's fade\n", spell_name(conn, id).c_str(),
                            static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - started_).count()));
            } else if (server_faded_ && buff_slot(conn, id) < 0) {
                // The server's fade, not the client's own countdown (which can end a tick before the server's).
                check(true, spell_name(conn, id) + " faded (the server's OP_Buff) after " +
                                std::to_string(std::chrono::duration_cast<std::chrono::seconds>(now - started_).count()) + " s");
                fade_spell_ = game::kNoSpell;
                pause(now, 1000);
            }
        } else if (cmd == "click-off") {
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            const int slot = buff_slot(conn, id);
            if (phase_ == 0) {
                if (slot < 0) {
                    check(false, spell_name(conn, id) + " is not among the buffs to click off");
                    next();
                    return;
                }
                conn.remove_buff(slot);
                phase_ = 1;
            } else if (slot < 0) {
                check(true, spell_name(conn, id) + " clicked off");
                pause(now, 1000);
            }
        } else if (cmd == "cancel") {
            if (const game::Task* t = find_task(conn, rest)) conn.cancel_task(t->type, t->sequence);
            pause(now, 2000);
        } else if (cmd == "equip") {
            std::istringstream in(rest);
            std::uint32_t id = 0;
            int slot = 0;
            in >> id >> slot;
            const auto worn = net::ItemSlot::possessions(static_cast<std::int16_t>(slot));
            if (phase_ == 0) {
                if (conn.inventory().cursor()) conn.auto_inventory();
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(800);
            } else if (phase_ == 1) {
                if (!pick_up(conn, id)) {
                    check(false, "no item " + std::to_string(id) + " to equip");
                    next();
                    return;
                }
                phase_ = 2;
                wait_until_ = now + std::chrono::milliseconds(800);
            } else if (phase_ == 2) {
                conn.click_slot(worn);
                phase_ = 3;
                wait_until_ = now + std::chrono::milliseconds(1200);
            } else {
                const net::Item* it = conn.inventory().at(worn);
                check(it && it->id == id, "slot " + std::to_string(slot) + " holds " + (it ? std::to_string(it->id) : "nothing"));
                if (conn.inventory().cursor()) conn.auto_inventory();
                pause(now, 800);
            }
        } else if (cmd == "dye") {
            dye(conn, rest, now);
        } else if (cmd == "merchant") {
            if (phase_ == 0) {
                if (!go_near(conn, rest)) {
                    check(false, "nobody named \"" + rest + "\" here");
                    next();
                    return;
                }
                phase_ = 1;
            } else if (phase_ == 1) {
                if (!moved_) return;
                conn.set_target(target_);
                conn.open_merchant(target_);
                phase_ = 2;
            } else if (const auto& m = conn.merchant(); m && m->open && m->npc_id == target_) {
                check(true, "merchant open (tabs " + std::to_string(m->tabs) + ((m->tabs & 4) ? ", parcels" : "") + ")");
                pause(now, 1000);
            }
        } else if (cmd == "claim-parcels") {
            const auto& m = conn.merchant();
            if (phase_ == 0) {
                std::printf("  QUEST: %zu parcels waiting\n", m ? m->parcels.size() : 0);
                conn.claim_all_parcels();
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(1000);
            } else if (m && m->parcels.empty() && !m->parcel_pending) {
                check(true, "no parcels left");
                pause(now, 1000);
            }
        } else if (cmd == "close-merchant") {
            conn.close_merchant();
            pause(now, 1500);
        } else if (cmd == "parcel-money") {
            parcel_money(conn, rest, now);
        } else if (cmd == "camp") {
            if (phase_ == 0) {
                camping_ = true;
                conn.camp();
                phase_ = 1;
            } else if (conn.state() == net::ConnectionState::Camping) {
                check(true, "camping");
                pause(now, 1000);
            }
        } else if (cmd == "uncamp") {
            if (phase_ == 0) {
                conn.camp(); // a second /camp ends the countdown
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(1500);
            } else {
                check(conn.state() == net::ConnectionState::InZone, std::string("after uncamp: ") + net::to_string(conn.state()));
                camping_ = false;
                pause(now, 1000);
            }
        } else if (cmd == "expect-state") {
            std::string state = lower(net::to_string(conn.state())), want = lower(rest);
            std::erase(state, ' ');
            std::erase(want, ' ');
            check(state == want, std::string("state ") + net::to_string(conn.state()));
            next();
        } else if (cmd.rfind("expect-content-", 0) == 0 || cmd == "expect-spell-name" || cmd == "expect-dbstr" ||
                   cmd == "expect-zone-name" || cmd == "expect-base-hp" || cmd == "expect-skill-cap") {
            content(conn, cmd, rest, now);
        } else if (!step4(conn, cmd, rest, now) && !resume_step(conn, cmd, rest, now) && !feature(conn, cmd, rest, now)) {
            check(false, "unknown step \"" + cmd + "\"");
            next();
        }
    }

    // The content feed's steps: what the connection's tables answer now, polled until it is what the step names.
    void content(net::GameConnection& conn, const std::string& cmd, const std::string& rest, Clock::time_point now) {
        std::istringstream in(rest);
        // The words after the step's numbers, as one text.
        const auto text_after = [&in] {
            std::string text;
            std::getline(in >> std::ws, text);
            return text;
        };
        const std::string feed = conn.content_feed() ? "" : " (the server offers no content feed)";
        if (cmd == "expect-content-version") {
            const std::uint32_t want = rest == "any" ? 1 : static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            until(conn.content_feed() && conn.content_version() >= want && conn.content_version() != 0,
                  "content version " + std::to_string(conn.content_version()) + ", " +
                      std::to_string(conn.content_rows()) + " rows (wanted " + rest + ")" + feed,
                  now, 0);
        } else if (cmd == "expect-spell-name") {
            std::uint32_t id = 0;
            in >> id;
            const std::string want = text_after();
            const game::SpellData* spell = conn.spell_table().get(id);
            until(spell && spell->name == want,
                  "spell " + std::to_string(id) + " is " + (spell ? "\"" + spell->name + "\"" : std::string("unknown")) +
                      " (wanted \"" + want + "\")" + feed,
                  now, 0);
        } else if (cmd == "expect-dbstr") {
            std::uint32_t type = 0, id = 0;
            in >> type >> id;
            std::string want = text_after();
            if (want == "-") want.clear();
            const std::string have = conn.strings().db_string(id, type);
            until(have == want,
                  "dbstr " + std::to_string(type) + ":" + std::to_string(id) + " is \"" + have + "\" (wanted \"" + want +
                      "\")" + feed,
                  now, 0);
        } else if (cmd == "expect-zone-name") {
            std::uint32_t id = 0;
            in >> id;
            std::string want = text_after();
            if (want == "-") want.clear();
            const std::string long_name = game::zone_long_name(id), short_name = game::zone_short_name(id);
            until(want.empty() ? short_name.empty() && long_name.empty() : long_name == want || short_name == want,
                  "zone " + std::to_string(id) + " is \"" + long_name + "\" (" + short_name + "), wanted \"" + want +
                      "\"" + feed,
                  now, 0);
        } else if (cmd == "expect-base-hp") {
            int level = 0;
            std::uint32_t cls = 0;
            double want = 0;
            in >> level >> cls >> want;
            const auto* row = conn.stat_tables().class_levels.row(level, cls);
            const double have = row ? row->base_hp : 0.0;
            until(std::abs(have - want) < 0.0005,
                  "base HP of level " + std::to_string(level) + " class " + std::to_string(cls) + " is " +
                      std::to_string(have) + " (wanted " + std::to_string(want) + ")" + feed,
                  now, 0);
        } else if (cmd == "expect-skill-cap") {
            std::uint32_t cls = 0, skill = 0, level = 0;
            std::int32_t want = 0;
            in >> cls >> skill >> level >> want;
            const std::int32_t have = conn.stat_tables().skill_caps.cap(cls, skill, level);
            until(have == want,
                  "skill cap of class " + std::to_string(cls) + " skill " + std::to_string(skill) + " level " +
                      std::to_string(level) + " is " + std::to_string(have) + " (wanted " + std::to_string(want) + ")" + feed,
                  now, 0);
        } else {
            check(false, "unknown step \"" + cmd + "\"");
            next();
        }
    }

    void kill(net::GameConnection& conn, const std::string& rest, Clock::time_point now) {
        std::istringstream in(rest);
        std::string name;
        in >> name;
        int want = count_arg(rest);
        const auto& w = conn.world();
        if (phase_ == 0) {
            kills_ = 0;
            phase_ = 1;
        }
        if (phase_ == 1) {
            if (kills_ >= want) {
                check(true, "killed " + std::to_string(kills_) + " " + name);
                pause(now, 1500);
                return;
            }
            if (!go_near(conn, name)) {
                check(false, "no living \"" + name + "\" left after " + std::to_string(kills_));
                next();
                return;
            }
            phase_ = 2;
        } else if (phase_ == 2) {
            if (!moved_) return;
            conn.set_target(target_);
            phase_ = 3;
            wait_until_ = now + std::chrono::milliseconds(600);
        } else if (phase_ == 3) {
            auto it = w.spawns.find(target_);
            if (it == w.spawns.end() || it->second.is_corpse) {
                ++kills_;
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(800);
                return;
            }
            conn.say("#damage 2000000000");
            wait_until_ = now + std::chrono::milliseconds(700);
        }
    }

    void loot(net::GameConnection& conn, std::uint32_t item, Clock::time_point now) {
        const auto& w = conn.world();
        if (phase_ == 0 && conn.inventory().cursor()) {
            // The server refuses to loot onto a full cursor ("You may not loot an item while you have an item on your
            // cursor"): put away what is there first.
            std::printf("  QUEST: cursor holds %s; auto inventory\n", conn.inventory().cursor()->name.c_str());
            conn.auto_inventory();
            wait_until_ = now + std::chrono::milliseconds(1200);
            return;
        }
        if (phase_ == 0) {
            std::uint32_t corpse = 0;
            float best = 1e30f;
            for (const auto& [id, s] : w.spawns) {
                if (!s.is_corpse || !s.is_npc) continue;
                float d = glm::distance(s.position, pos_);
                if (d < best) { best = d; corpse = id; }
            }
            if (!corpse || best > 60.0f) {
                check(false, "no corpse near");
                next();
                return;
            }
            corpse_ = corpse;
            conn.loot(corpse);
            phase_ = 1;
            wait_until_ = now + std::chrono::milliseconds(1500);
        } else if (phase_ == 1) {
            const auto& s = conn.loot_session();
            if (!s || !s->open || !s->complete) return; // every item first (OP_LootComplete)
            for (const auto& [slot, it] : s->items)
                if (it.id == item) {
                    std::printf("  QUEST: looting %s from corpse slot %d\n", it.name.c_str(), slot);
                    conn.loot_item(slot, true);
                    phase_ = 2;
                    wait_until_ = now + std::chrono::milliseconds(2500);
                    return;
                }
            check(false, "item " + std::to_string(item) + " is not on the corpse (" + std::to_string(s->items.size()) + " items)");
            conn.end_loot();
            next();
        } else if (phase_ == 2 && conn.confirmation() && conn.confirmation()->id == net::kConfirmLootNoDrop) {
            // A NO DROP item asks first (LootNoDrop); a player says yes.
            std::printf("  QUEST: yes to \"%s\"\n", conn.confirmation()->text.c_str());
            conn.answer_confirmation(true);
            phase_ = 3;
            wait_until_ = now + std::chrono::milliseconds(2500);
        } else {
            conn.end_loot();
            check(find_item(conn, item).has_value(), "looted " + std::to_string(item));
            pause(now, 1000);
        }
    }

    // Auto attack, as a player fights: face the target, stay in reach, and let the server's rounds kill it.
    void melee(net::GameConnection& conn, const std::string& name, Clock::time_point now) {
        const auto& w = conn.world();
        if (phase_ == 0) {
            if (!go_near(conn, name)) {
                check(false, "nobody named \"" + name + "\" here");
                next();
                return;
            }
            phase_ = 1;
            return;
        }
        if (phase_ == 1 || phase_ == 4) {
            if (!moved_) return;
            if (phase_ == 1) {
                conn.set_target(target_);
                hits_ = misses_ = 0;
                damage_ = 0;
                lowest_hp_ = 100;
            }
            phase_ = 2;
            wait_until_ = now + std::chrono::milliseconds(600);
            return;
        }
        auto it = w.spawns.find(target_);
        if (it == w.spawns.end() || it->second.is_corpse) {
            conn.set_auto_attack(false);
            // Our hits are what count: a strong character can kill it before the server's next HP update.
            const bool ok = hits_ > 0;
            check(ok, "melee killed " + name + ": " + std::to_string(hits_) + " hits for " + std::to_string(damage_) +
                          " damage, " + std::to_string(misses_) + " misses, its HP down to " +
                          std::to_string(lowest_hp_) + "% before it died");
            pause(now, 1500);
            return;
        }
        const auto& foe = it->second;
        if (foe.hp_known) lowest_hp_ = std::min<int>(lowest_hp_, foe.hp_percent);
        glm::vec3 d = foe.position - pos_;
        d.z = 0.0f;
        if (glm::length(d) > 10.0f) {
            // It moved off (an NPC flees at low HP): go beside it again. Once our hits have landed, chasing it
            // proves nothing more and a #goto lags its run (a 60 HP dummy fled at 22% and outran the step's 120 s),
            // so finish it with #damage there, which leaves the corpse in reach for a loot step.
            moved_ = false;
            conn.say(goto_text(foe.position + glm::vec3(3.0f, 0.0f, 0.0f)));
            if (hits_ > 0) {
                std::printf("  QUEST: %s fled after %d hits; finishing it with #damage\n", name.c_str(), hits_);
                conn.set_auto_attack(false);
                conn.set_target(target_);
                conn.say("#damage 2000000000");
            }
            phase_ = 4;
            return;
        }
        conn.set_player_motion(pos_, game::heading_to(pos_, foe.position), glm::vec3(0.0f), false);
        if (conn.target() != target_) conn.set_target(target_);
        if (!conn.auto_attack()) conn.set_auto_attack(true);
        phase_ = 3;
        wait_until_ = now + std::chrono::milliseconds(500);
    }

    void memorize(net::GameConnection& conn, const std::string& rest, Clock::time_point now) {
        const auto& st = conn.spell_state();
        std::istringstream in(rest);
        std::uint32_t id = 0;
        int gem = 0;
        in >> id >> gem;
        --gem;
        if (phase_ == 0) {
            if (gem < 0 || gem >= conn.usable_gems()) {
                check(false, "gem " + std::to_string(gem + 1) + " is not usable (" + std::to_string(conn.usable_gems()) + " gems)");
                next();
                return;
            }
            book_slot_ = -1;
            for (int slot = 0; slot < game::kSpellBookSize; ++slot)
                if (st.book[static_cast<std::size_t>(slot)] == id) book_slot_ = slot;
            if (book_slot_ < 0) {
                check(false, spell_name(conn, id) + " is not in the spell book");
                next();
                return;
            }
            forget_gem_ = -1;
            for (int g = 0; g < game::kSpellGems; ++g)
                if (st.gems[static_cast<std::size_t>(g)].spell == id) forget_gem_ = g;
            if (forget_gem_ >= 0) {
                std::printf("  QUEST: %s is in gem %d; forgetting it first\n", spell_name(conn, id).c_str(), forget_gem_ + 1);
                conn.forget_gem(forget_gem_);
            }
            phase_ = 1;
            wait_until_ = now + std::chrono::milliseconds(500);
        } else if (phase_ == 1) {
            if (st.pending > 0 || st.casting.casting() ||
                (forget_gem_ >= 0 && st.gems[static_cast<std::size_t>(forget_gem_)].spell != game::kNoSpell))
                return;
            if (!conn.sitting()) conn.set_sitting(true); // the book works sitting
            phase_ = 2;
            wait_until_ = now + std::chrono::milliseconds(500);
        } else if (phase_ == 2) {
            conn.memorize(book_slot_, gem);
            if (!st.memorizing) return; // refused for now (something pending): try again next frame
            mem_started_ = now;
            phase_ = 3;
        } else if (st.gems[static_cast<std::size_t>(gem)].spell == id && !st.memorizing) {
            end_memorize(conn);
            check(true, "memorized " + spell_name(conn, id) + " into gem " + std::to_string(gem + 1) + " in " +
                            std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - mem_started_).count()) +
                            " ms");
            pause(now, 1000);
        }
    }

    static void end_memorize(net::GameConnection& conn) {
        if (conn.spell_book_open()) conn.close_spell_book();
        if (conn.sitting()) conn.set_sitting(false);
    }

    void cast(net::GameConnection& conn, const std::string& rest, Clock::time_point now) {
        const auto& st = conn.spell_state();
        std::istringstream in(rest);
        int gem = 0;
        std::string name;
        in >> gem >> name;
        --gem;
        if (gem < 0 || gem >= game::kSpellGems || st.gems[static_cast<std::size_t>(gem)].spell == game::kNoSpell) {
            check(false, "gem " + std::to_string(gem + 1) + " holds no spell");
            next();
            return;
        }
        const std::uint32_t id = st.gems[static_cast<std::size_t>(gem)].spell;
        if (phase_ == 0) {
            if (!name.empty()) {
                if (!go_near(conn, name)) {
                    check(false, "nobody named \"" + name + "\" here");
                    next();
                    return;
                }
            } else {
                target_ = conn.world().player_id;
                moved_ = true;
            }
            cast_fizzles_ = 0;
            phase_ = 1;
        } else if (phase_ == 1) {
            if (!moved_) return;
            const auto* s = conn.spell_table().get(id);
            if (!(s && s->target_type == game::kTargetSelf && name.empty())) conn.set_target(target_);
            if (conn.sitting()) conn.set_sitting(false);
            phase_ = 2;
            wait_until_ = now + std::chrono::milliseconds(600);
        } else if (phase_ == 2) {
            // The gem's recast and the global recovery first.
            if (!st.gem_castable(gem, net::GameConnection::eq_time()) || st.casting.casting() || st.pending > 0) return;
            cast_trouble_.clear();
            landed_ = false;
            cast_spell_ = id;
            spell_damage_ = 0;
            std::printf("  QUEST: casting %s from gem %d\n", spell_name(conn, id).c_str(), gem + 1);
            conn.cast_gem(gem);
            mem_started_ = now;
            phase_ = 3;
        } else if (!cast_trouble_.empty() && lower(cast_trouble_).find("fizzle") != std::string::npos &&
                   ++cast_fizzles_ < kCastTries) {
            // A fizzle is the server's dice (a low-level caster's skill), not a fault: cast again, as a player does.
            std::printf("  QUEST: %s fizzled, casting again (try %d of %d)\n", spell_name(conn, id).c_str(),
                        cast_fizzles_ + 1, kCastTries);
            phase_ = 2;
            wait_until_ = now + std::chrono::milliseconds(600);
        } else if (!cast_trouble_.empty()) {
            check(false, "cast " + spell_name(conn, id) + ": " + cast_trouble_);
            cast_spell_ = game::kNoSpell;
            pause(now, 1000);
        } else if (landed_ && !st.casting.casting() && st.pending == 0) {
            check(true, "cast " + spell_name(conn, id) + ": landed after " +
                            std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - mem_started_).count()) +
                            " ms" + (spell_damage_ > 0 ? ", " + std::to_string(spell_damage_) + " damage" : ""));
            cast_spell_ = game::kNoSpell;
            pause(now, 1000);
        } else if (!landed_ && !st.casting.casting() && st.pending == 0 && now - mem_started_ > std::chrono::seconds(4) &&
                   phase_ == 3) {
            // The cast ended without the server's OP_Action: give it a moment more, then fail.
            phase_ = 4;
            wait_until_ = now + std::chrono::seconds(2);
        } else if (phase_ == 4) {
            check(false, "cast " + spell_name(conn, id) + ": the server never landed it");
            cast_spell_ = game::kNoSpell;
            pause(now, 1000);
        }
    }

    // dye SLOT RRGGBB: GameConnection::dye_armor, then waits for it to count as saved (armor_dye_pending ends with the
    // slot's tint set).
    void dye(net::GameConnection& conn, const std::string& rest, Clock::time_point now) {
        std::istringstream in(rest);
        std::size_t slot = 0;
        std::string hex;
        in >> slot >> hex;
        const auto rgb = static_cast<std::uint32_t>(std::strtoul(hex.c_str(), nullptr, 16)) & 0xffffffu;
        if (phase_ == 0 && conn.inventory().cursor()) {
            // A summoned vial waits on the cursor, and only the bags' vials count (EQEmu's invWherePersonal).
            std::printf("  QUEST: cursor holds %s; auto inventory\n", conn.inventory().cursor()->name.c_str());
            conn.auto_inventory();
            wait_until_ = now + std::chrono::milliseconds(1200);
        } else if (phase_ == 0) {
            net::GameConnection::ArmorDye colors;
            if (slot >= colors.size() || !conn.armor_dye_slot(slot)) {
                check(false, "nothing worn in material slot " + std::to_string(slot));
                next();
                return;
            }
            std::printf("  QUEST: slot %zu saved %06x, dyeing %06x (%u vials)\n", slot, conn.armor_dye_slot(slot)->saved_rgb,
                        rgb, conn.prismatic_dye_count());
            colors[slot] = rgb;
            dye_slot_ = static_cast<int>(slot);
            dye_wear_ = false;
            if (!conn.dye_armor(colors)) {
                check(false, "dye_armor refused (no vial, same colour, or a dye still pending)");
                dye_slot_ = -1;
                next();
                return;
            }
            phase_ = 1;
        } else if (!conn.armor_dye_pending()) {
            const auto worn = conn.armor_dye_slot(slot);
            const bool saved = worn && worn->saved_rgb == rgb;
            check(saved, "slot " + std::to_string(slot) + (saved ? " saved as " : " not saved as ") + hex +
                             (dye_wear_ ? " (its OP_WearChange came)" : " (no OP_WearChange; the OP_Dye reply)"));
            dye_slot_ = -1;
            pause(now, 1000);
        }
    }

    // parcel-money TO COPPER: the purse drops at once, the server answers, and it still reads the same after.
    void parcel_money(net::GameConnection& conn, const std::string& rest, Clock::time_point now) {
        std::istringstream in(rest);
        std::string to;
        std::uint32_t copper = 0;
        in >> to >> copper;
        if (to == "me" && conn.world().player()) to = conn.world().player()->name;
        const auto purse = [&conn] {
            const auto& c = conn.coins();
            return static_cast<std::uint64_t>(c.platinum) * 1000 + c.gold * 100ull + c.silver * 10ull + c.copper;
        };
        if (phase_ == 0) {
            purse_before_ = purse();
            const std::string why = conn.send_parcel_money({0, 0, 0, copper}, to, "");
            if (!why.empty()) {
                check(false, "send_parcel_money: " + why);
                next();
                return;
            }
            const auto after = purse();
            check(after + copper == purse_before_, "purse " + std::to_string(purse_before_) + " -> " + std::to_string(after) +
                                                       " copper as the money went out");
            phase_ = 1;
        } else if (phase_ == 1) {
            const auto& m = conn.merchant();
            if (m && (m->parcel_sending || m->pending)) return;
            phase_ = 2;
            wait_until_ = now + std::chrono::seconds(3); // room for a late MoneyUpdate
        } else {
            const auto after = purse();
            check(after + copper == purse_before_, "purse " + std::to_string(after) + " copper after the server's answer");
            pause(now, 500);
        }
    }

    static int buff_slot(const net::GameConnection& conn, std::uint32_t id) {
        const auto& st = conn.spell_state();
        for (int i = 0; i < game::kBuffSlots; ++i)
            if (st.buffs[static_cast<std::size_t>(i)].spell == id) return i;
        return -1;
    }

    static std::string spell_name(const net::GameConnection& conn, std::uint32_t id) {
        const auto* s = conn.spell_table().get(id);
        return (s ? s->name : "spell") + " (" + std::to_string(id) + ")";
    }

    static void print_buffs(const net::GameConnection& conn) {
        const auto& st = conn.spell_state();
        std::printf("  QUEST: buffs:");
        for (int i = 0; i < game::kBuffSlots; ++i)
            if (!st.buffs[static_cast<std::size_t>(i)].empty())
                std::printf(" [%d %s]", i, spell_name(conn, st.buffs[static_cast<std::size_t>(i)].spell).c_str());
        std::printf("\n");
    }

    static int step_seconds(const std::string& cmd, const std::string& rest) {
        if (cmd == "zone" || cmd == "memorize") return 60;
        if (const int s = step4_seconds(cmd, rest)) return s;
        if (const int s = resume_seconds(cmd, rest)) return s;
        if (cmd.rfind("expect-content-", 0) == 0 || cmd == "expect-spell-name" || cmd == "expect-dbstr" ||
            cmd == "expect-zone-name" || cmd == "expect-base-hp" || cmd == "expect-skill-cap")
            return 60; // a change applied on the server reaches the zone, then us
        if (cmd == "kill") return 30 * std::max(1, count_arg(rest));
        if (cmd == "melee") return 120;
        if (cmd == "cast") return 60;  // room for a fizzle's recasts
        if (cmd == "fade") return count_arg(rest) + 5;
        if (cmd == "camp") return 10;
        if (cmd == "fs-expire-invite") return 130;
        if (cmd == "fs-wait-invite" || cmd == "fs-expect-camp") return 150;
        if (cmd.rfind("fs-expect", 0) == 0) return 60;
        if (cmd == "mk-buy" || cmd == "mk-buy-refused" || cmd.rfind("re-place", 0) == 0) return 60;
        return 20;
    }

    // The nearest living spawn (not ourselves) whose name holds NAME (case-insensitive; '_' or ' '; "a|b|c": any of
    // them); 0 for none.
    std::uint32_t nearest_named(const net::GameConnection& conn, const std::string& name) const {
        const auto& w = conn.world();
        std::string want = lower(name);
        std::replace(want.begin(), want.end(), ' ', '_');
        float best = 1e30f;
        std::uint32_t found = 0;
        for (const auto& [id, s] : w.spawns) {
            if (s.is_corpse || id == w.player_id) continue;
            std::string n = lower(s.name);
            std::replace(n.begin(), n.end(), ' ', '_');
            bool match = false;
            for (std::size_t from = 0; from <= want.size();) {
                std::size_t bar = want.find('|', from);
                if (bar == std::string::npos) bar = want.size();
                match |= bar > from && n.find(want.substr(from, bar - from)) != std::string::npos;
                from = bar + 1;
            }
            if (!match) continue;
            float d = glm::distance(s.position, pos_);
            if (d < best) { best = d; found = id; }
        }
        return found;
    }

    // #goto beside the nearest living spawn named NAME (case-insensitive; '_' or ' '); remembers it in target_.
    bool go_near(net::GameConnection& conn, const std::string& name) {
        const auto& w = conn.world();
        target_ = nearest_named(conn, name);
        if (!target_) return false;
        moved_ = false;
        conn.say(goto_text(beside(w.spawns.at(target_))));
        return true;
    }

    // Where to stand by a spawn: beside it, and for one that walks, 1.5 s ahead on its way, so it walks to us rather
    // than off while we trade. The lead is capped so a stale velocity cannot throw us far. EQEmu's NPC updates carry
    // no deltas (a walking guard's velocity is zero here), so against it this is only "beside".
    static glm::vec3 beside(const game::Spawn& s) {
        glm::vec3 lead(0.0f);
        if (!s.stalled && !s.is_corpse) {
            lead = s.velocity * 30.0f; // 30 ticks of 50 ms
            float len = glm::length(lead);
            if (len > 20.0f) lead *= 20.0f / len;
        }
        return s.position + lead + glm::vec3(3.0f, 0.0f, 0.0f);
    }

    // world (x, y, z) -> "#goto" with the server's x y z.
    static std::string goto_text(const glm::vec3& world) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "#goto %.1f %.1f %.1f", static_cast<double>(world.y), static_cast<double>(world.x),
                      static_cast<double>(world.z));
        return buf;
    }

    static std::optional<net::ItemSlot> find_item(const net::GameConnection& conn, std::uint32_t id) {
        for (const auto& [key, it] : conn.inventory().items()) {
            if (key.first != net::kInvPossessions) continue;
            if (it.id == id) return net::ItemSlot::possessions(key.second);
            for (const auto& b : it.contents)
                if (b.item.id == id)
                    return net::ItemSlot::possessions(key.second, static_cast<std::int16_t>(b.index));
        }
        return std::nullopt;
    }

    bool pick_up(net::GameConnection& conn, std::uint32_t id) {
        auto slot = find_item(conn, id);
        if (!slot) return false;
        conn.click_slot(*slot);
        return true;
    }

    static const game::Task* find_task(const net::GameConnection& conn, const std::string& title) {
        for (const auto& t : conn.tasks().tasks)
            if (contains(t.title, title)) return &t;
        return nullptr;
    }

    void print_journal(const net::GameConnection& conn) const {
        const auto& ts = conn.tasks();
        std::printf("  QUEST: %zu active tasks, %zu completed\n", ts.tasks.size(), ts.completed.size());
        for (const auto& t : ts.tasks) {
            std::printf("    task %u '%s'\n", t.task_id, t.title.c_str());
            for (const auto& [id, e] : t.elements)
                std::printf("      [%u] step %u %s %d/%d%s\n", id, e.step, e.hidden ? "? ? ?" : conn.task_element_text(e).c_str(),
                            e.done_count, e.goal_count, e.done() ? " done" : "");
        }
        for (const auto& c : ts.completed) std::printf("    completed %u '%s'\n", c.task_id, c.title.c_str());
    }

    // "slot/sub id count name" for every possessions item, in slot order.
    static std::vector<std::string> possessions(const net::GameConnection& conn) {
        std::vector<std::string> out;
        auto line = [&](int slot, int sub, const net::Item& it) {
            out.push_back(std::to_string(slot) + "/" + std::to_string(sub) + " " + std::to_string(it.id) + " x" +
                          std::to_string(it.stackable() ? it.stack_count : 1) + " " + it.name);
        };
        for (const auto& [key, top] : conn.inventory().items()) {
            if (key.first != net::kInvPossessions) continue;
            line(key.second, -1, top);
            std::vector<const net::BagItem*> in(top.contents.size());
            for (std::size_t i = 0; i < in.size(); ++i) in[i] = &top.contents[i];
            std::sort(in.begin(), in.end(), [](const net::BagItem* a, const net::BagItem* b) { return a->index < b->index; });
            for (const auto* b : in) line(key.second, static_cast<int>(b->index), b->item);
        }
        return out;
    }

    static void print_possessions(const net::GameConnection& conn) {
        for (const auto& l : possessions(conn)) std::printf("  QUEST:   %s\n", l.c_str());
    }

    void check(bool ok, const std::string& what) {
        std::printf("  QUEST %s [%zu]: %s\n", ok ? "PASS" : "FAIL", index_ + 1, what.c_str());
        (ok ? passed_ : failed_)++;
        failed_last_ = !ok;
        if (!ok && stop_on_fail_) {
            std::printf("  QUEST: stopping at the first failure\n");
            index_ = lines_.size();
        }
    }

    void pause(Clock::time_point now, int ms) {
        wait_until_ = now + std::chrono::milliseconds(ms);
        next();
    }

    void next() {
        if (index_ < lines_.size()) ++index_;
        phase_ = 0;
        reapproached_ = false;
        give_tries_ = 0;
        detail_.clear();
    }

    void finish_run() {
        done_ = true;
        std::printf("  QUEST: all %zu steps run\n", lines_.size());
    }

    static int count_arg(const std::string& rest) {
        std::size_t sp = rest.rfind(' ');
        if (sp == std::string::npos) return 1;
        int n = std::atoi(rest.c_str() + sp + 1);
        return n > 0 ? n : 1;
    }

    static std::string lower(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    static bool contains(const std::string& hay, const std::string& needle) {
        return lower(hay).find(lower(needle)) != std::string::npos;
    }

#include "quest_probe_features.inc"
#include "quest_probe_step4.inc"
#include "quest_probe_resume.inc"

    std::vector<std::string> lines_;
    std::vector<std::string> chat_;
    std::vector<net::AddonMessage> addon_msgs_; // OP_HailstoneAddonMessage since the last expect-addon
    std::vector<std::string> snapshot_;
    std::size_t index_ = 0;
    int phase_ = 0;
    int kills_ = 0;
    int passed_ = 0, failed_ = 0;
    bool active_ = false, done_ = false, handler_set_ = false, moved_ = false, zoned_ = false, reapproached_ = false;
    bool stop_on_fail_ = false, failed_last_ = false;
    std::uint32_t target_ = 0, corpse_ = 0, object_ = 0;
    std::uint32_t player_ = 0;                     // our spawn id as OP_Damage and OP_Action carry it
    int hits_ = 0, misses_ = 0, lowest_hp_ = 100;  // melee: OP_Damage from us to the target, its lowest HP %
    std::int64_t damage_ = 0, spell_damage_ = 0;
    int book_slot_ = -1, forget_gem_ = -1;         // memorize
    std::uint32_t cast_spell_ = game::kNoSpell;    // cast: the spell whose OP_Action we wait for
    bool landed_ = false;
    std::uint32_t fade_spell_ = game::kNoSpell;    // fade: the buff whose OP_Buff fade we wait for
    bool server_faded_ = false, dropped_early_ = false;
    std::string cast_trouble_;                     // cast: an interrupt or fizzle line
    static constexpr int kCastTries = 5;           // cast: casts before a fizzle fails the step
    int cast_fizzles_ = 0;
    static constexpr int kGiveTries = 2;           // give: trades again after the client cancels one
    int give_tries_ = 0;
    Clock::time_point mem_started_{};
    bool camping_ = false;                         // camp: our countdown, which the steps run through
    int dye_slot_ = -1;                            // dye: the material slot whose OP_WearChange we watch for
    bool dye_wear_ = false;
    std::uint64_t purse_before_ = 0;               // parcel-money: the purse in copper before the send
    std::string detail_;                           // the last state a polling step saw (printed if it times out)
    std::uint32_t re_plot_ = game::kReNone;        // re-door: the plot whose window opened
    std::string escrow_before_;                    // re-escrow
    std::string step_note_;                        // what a step did before it began to poll
    bool re_item_ = false, bag_ = false;           // re-destroy-cursor: the held item is a housing item, a bag
    int access_edits_ = 0, access_sent_ = 0;       // re-access-edits
    Clock::time_point last_edit_{};
    std::uint32_t mk_entry_ = 0, wallet_before_ = 0, preview_serial_ = 0; // mk-buy, mk-preview
    std::uint32_t item_count_ = 0;
    glm::vec3 pos_{0.0f};
    Clock::time_point wait_until_{}, started_{}, since_{};
    // Phase two step 4 (quest_probe_step4.inc).
    const GameDir* game_ = nullptr;
    std::optional<int> account_status_;            // from the last OP_HailstoneSettings / OP_HailstoneSession
    std::uint32_t quest_npc_replies_ = 0, zone_link_replies_ = 0, replies_before_ = 0;
    std::map<std::string, std::int64_t> stat_marks_; // mark-stat
    Purse give_purse_;                             // give-money
    Clock::time_point kits_asked_{};               // fs-kits-in
    Clock::time_point hold_from_{};                // expect-spawn NAME hold S
    std::vector<std::uint32_t> spawn_arrivals_;    // spawn ids by arrival, oldest first (expect-npc-name newest)
};

} // namespace hailstone::probe
