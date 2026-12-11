// playprobe's quest runner: the fellowship, real estate and marketplace steps (included inside QuestProbe by
// tools/quest_probe.h). They press the windows' buttons by calling the GameConnection functions the windows call,
// so they check the client's requests and the server's answers, not the windows' layout. The steps are listed in
// tools/quest_probe.h's header comment.

    // Waits (polling every frame) for `ok`; the step's time limit fails it with `what` as the last state seen.
    void until(bool ok, const std::string& what, Clock::time_point now, int pause_ms = 500) {
        detail_ = what;
        if (!ok) {
            if (phase_ == 0) phase_ = 1; // polling: the step's clock keeps running from its first frame
            return;
        }
        check(true, what);
        pause(now, pause_ms);
    }

    const game::Spawn* spawn_named(const net::GameConnection& conn, const std::string& name) const {
        for (const auto& [id, s] : conn.world().spawns)
            if (!s.is_corpse && id != conn.world().player_id && contains(s.name, name)) return &s;
        return nullptr;
    }

    static std::string member_list(const net::FellowshipState& f) {
        std::string out;
        for (const auto& m : f.members) {
            if (!out.empty()) out += ", ";
            out += m.name + (m.sharing ? " (sharing)" : "") + (m.offline ? " (offline)" : "");
        }
        return out.empty() ? "no fellowship" : "fellowship " + std::to_string(f.id) + ": " + out;
    }

    static std::uint32_t member_id(const net::GameConnection& conn, const std::string& name) {
        for (const auto& m : conn.fellowship().members)
            if (contains(m.name, name)) return m.character_id;
        return 0;
    }

    // How many of game item `id` the possessions hold (stacks counted by charges; bags included).
    static std::uint32_t count_item(const net::GameConnection& conn, std::uint32_t id) {
        const auto count = [id](const net::Item& it) { return it.id == id ? std::max<std::uint32_t>(1, it.stack_count) : 0u; };
        std::uint32_t n = 0;
        for (const auto& [key, it] : conn.inventory().items()) {
            if (key.first != net::kInvPossessions) continue;
            n += count(it);
            for (const auto& b : it.contents) n += count(b.item);
        }
        return n;
    }

    static std::uint32_t entry_id(const net::GameConnection& conn, const std::string& what) {
        const auto& cat = conn.marketplace().catalog;
        const auto n = static_cast<std::uint32_t>(std::strtoul(what.c_str(), nullptr, 10));
        for (const auto& e : cat)
            if (n != 0 ? e.id == n : lower(e.name) == lower(what)) return e.id;
        return 0;
    }

    static const net::MarketplaceEntry* entry(const net::GameConnection& conn, std::uint32_t id) {
        for (const auto& e : conn.marketplace().catalog)
            if (e.id == id) return &e;
        return nullptr;
    }

    // The housing item rows (the Items window's) holding game item `item_id`, placed or stored as asked.
    static const net::ReItemRow* re_row(const net::GameConnection& conn, std::uint32_t item_id, int placed) {
        for (const auto& [re, s] : conn.real_estate().summaries())
            for (const auto& r : s.rows)
                if (r.item.id == item_id && (placed < 0 || r.placed == (placed != 0))) return &r;
        return nullptr;
    }

    std::uint32_t re_plot(const net::GameConnection& conn) const {
        if (re_plot_ != game::kReNone) return re_plot_;
        return conn.real_estate().occupancy().yard;
    }

    std::string re_record_text(const net::GameConnection& conn, std::uint32_t re) const {
        const net::ReRecord* r = conn.real_estate().record(re);
        if (!r) return "no record " + std::to_string(re);
        std::string s = "plot " + std::to_string(r->id) + " '" + r->name + "' owner '" + r->owner + "' escrow";
        for (const auto& b : r->escrow) s += " " + std::to_string(b.currency) + ":" + std::to_string(static_cast<long long>(b.amount));
        return s;
    }

    // A placement the server began (0x626e): the ghost a few units in front of us, validated, then confirmed.
    bool place_ghost(net::GameConnection& conn) {
        const auto* me = conn.world().player();
        if (!me || !conn.placement().active()) return false;
        const float rad = me->heading / 512.0f * 6.2831853f;
        const glm::vec3 at = me->position + glm::vec3(std::sin(rad), std::cos(rad), 0.0f) * 8.0f;
        const glm::vec3 lo(-1.0f, -1.0f, 0.0f), hi(1.0f, 1.0f, 2.0f);
        conn.placement_update(at, lo, hi, 0);
        detail_ = "placement code " + std::to_string(conn.placement().code());
        if (conn.placement().code() != 0) return false;
        return conn.placement_click(at + lo, at + hi);
    }

    bool feature(net::GameConnection& conn, const std::string& cmd, const std::string& rest, Clock::time_point now) {
        if (cmd.rfind("fs-", 0) == 0) return fellowship(conn, cmd, rest, now);
        if (cmd.rfind("re-", 0) == 0) return real_estate(conn, cmd, rest, now);
        if (cmd.rfind("mk-", 0) == 0) return marketplace(conn, cmd, rest, now);
        return false;
    }

    bool fellowship(net::GameConnection& conn, const std::string& cmd, const std::string& rest, Clock::time_point now) {
        const auto& f = conn.fellowship();
        if (cmd == "fs-create") {
            if (phase_ == 0) {
                conn.fellowship_create();
                phase_ = 1;
            }
            until(f.active() && f.is_leader(conn.character_name()), member_list(f), now);
        } else if (cmd == "fs-invite") {
            if (phase_ == 0) {
                const game::Spawn* s = spawn_named(conn, rest);
                if (!s) {
                    check(false, "nobody named \"" + rest + "\" in the zone");
                    next();
                    return true;
                }
                conn.set_target(s->id);
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(500);
            } else {
                conn.fellowship_invite_target();
                check(true, "invite sent");
                pause(now, 1000);
            }
        } else if (cmd == "fs-wait-invite") {
            const auto& q = conn.confirmation();
            until(f.invite.has_value() && q && q->id == net::kConfirmFellowshipInvite,
                  q ? "question: " + q->text : std::string("no invite"), now, 200);
        } else if (cmd == "fs-answer") {
            if (phase_ == 0) {
                const auto& q = conn.confirmation();
                if (!q || q->id != net::kConfirmFellowshipInvite) {
                    check(false, "no invite to answer");
                    next();
                    return true;
                }
                conn.answer_confirmation(lower(rest) == "yes");
                phase_ = 1;
            }
            until(!f.invite.has_value(), "invite answered " + rest, now);
        } else if (cmd == "fs-expire-invite") {
            // Left unanswered: the client's 100 s limit drops it and sends the decline itself.
            if (phase_ == 0) {
                if (!f.invite) {
                    check(false, "no invite pending");
                    next();
                    return true;
                }
                phase_ = 1;
            }
            until(!f.invite.has_value() && !conn.confirmation(), "invite expired after " +
                  std::to_string(std::chrono::duration_cast<std::chrono::seconds>(now - started_).count()) + " s", now);
        } else if (cmd == "fs-expect-member" || cmd == "fs-expect-no-member") {
            const bool want = cmd == "fs-expect-member";
            until(want == (member_id(conn, rest) != 0), member_list(f), now, 200);
        } else if (cmd == "fs-expect-leader") {
            until(!f.members.empty() && contains(f.members.front().name, rest), member_list(f), now, 200);
        } else if (cmd == "fs-expect-none") {
            until(!f.active(), member_list(f), now, 200);
        } else if (cmd == "fs-expect-sharing") {
            std::istringstream in(rest);
            std::string name;
            int on = 0;
            in >> name >> on;
            const auto* m = f.member(member_id(conn, name));
            until(m && m->sharing == (on != 0), member_list(f), now, 200);
        } else if (cmd == "fs-motd") {
            if (phase_ == 0) {
                conn.fellowship_set_motd(rest);
                phase_ = 1;
            }
            until(f.motd == rest, "motd '" + f.motd + "'", now);
        } else if (cmd == "fs-promote" || cmd == "fs-remove" || cmd == "fs-share") {
            const std::uint32_t id = member_id(conn, rest);
            if (!id) check(false, member_list(f));
            else if (cmd == "fs-promote") conn.fellowship_promote(id);
            else if (cmd == "fs-remove") conn.fellowship_remove(id);
            else conn.fellowship_toggle_sharing(id);
            if (id) check(true, cmd.substr(3) + " " + rest + " sent");
            pause(now, 1500);
        } else if (cmd == "fs-leave" || cmd == "fs-end") {
            if (phase_ == 0) {
                if (cmd == "fs-leave") conn.fellowship_leave();
                else conn.fellowship_end();
                phase_ = 1;
            }
            until(!f.active(), member_list(f), now);
        } else if (cmd == "fs-kits") {
            if (phase_ == 0) {
                conn.fellowship_refresh_kits(false, 0xffffffffu);
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(1500); // the answer replaces an earlier list
                return true;
            }
            std::string names;
            for (const auto& k : f.kits)
                if (names.size() < 300) names += " [" + std::to_string(k.camp_type_id) + (k.available ? "" : " n/a") + "] " + k.name;
            until(!f.kits.empty(), std::to_string(f.kits.size()) + " kits:" + names, now);
        } else if (cmd == "fs-camp") {
            if (phase_ == 0) {
                conn.fellowship_create_camp(static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10)));
                phase_ = 1;
            }
            until(f.camp.active, "camp " + std::string(f.camp.active ? "up" : "down") + " in zone " +
                  std::to_string(f.camp.zone_id), now, 1500);
        } else if (cmd == "fs-expect-camp") {
            const bool want = std::atoi(rest.c_str()) != 0;
            until(f.camp.active == want, std::string("camp ") + (f.camp.active ? "up" : "down"), now, 200);
        } else if (cmd == "fs-uncamp") {
            if (phase_ == 0) {
                conn.fellowship_destroy_camp();
                phase_ = 1;
            }
            until(!f.camp.active, std::string("camp ") + (f.camp.active ? "up" : "down"), now);
        } else if (cmd == "fs-print") {
            std::printf("  QUEST: %s motd '%s' camp %d\n", member_list(f).c_str(), f.motd.c_str(), f.camp.active ? 1 : 0);
            next();
        } else {
            return false;
        }
        return true;
    }

    bool real_estate(net::GameConnection& conn, const std::string& cmd, const std::string& rest, Clock::time_point now) {
        const auto& m = conn.real_estate();
        const auto& ui = conn.real_estate_ui();
        if (cmd == "re-door") {
            // #goto the lot square, then click it: the server answers with the plot window.
            const auto id = static_cast<std::uint8_t>(std::atoi(rest.c_str()));
            const game::Door* door = nullptr;
            for (const auto& d : conn.doors())
                if (d.id == id) door = &d;
            if (phase_ == 0) {
                if (!door) {
                    check(false, "no door " + rest);
                    next();
                    return true;
                }
                moved_ = false;
                conn.say("#goto " + std::to_string(door->default_x) + " " + std::to_string(door->default_y) + " " +
                         std::to_string(door->default_z + 2.0f));
                phase_ = 1;
            } else if (phase_ == 1) {
                if (!moved_) return true;
                phase_ = 2;
                wait_until_ = now + std::chrono::milliseconds(1500);
            } else if (phase_ == 2) {
                conn.set_real_estate_window(net::GameConnection::ReWindow::Purchase, false);
                step_note_ = conn.click_door(id, 3.0f) ? "clicked" : "click refused (out of reach)";
                phase_ = 3;
            } else {
                until(ui.purchase_open && ui.purchase_re != game::kReNone, step_note_ + "; " +
                      (ui.purchase_open ? re_record_text(conn, ui.purchase_re) : std::string("no plot window")), now);
                if (ui.purchase_open) re_plot_ = ui.purchase_re;
            }
        } else if (cmd == "re-buy") {
            const net::ReRecord* r = m.record(re_plot_);
            const net::ReDefinition* d = r ? m.definition(r->definition) : nullptr;
            if (phase_ == 0) {
                const net::ReCostSet* price = d ? m.cost_set(d->price_group) : nullptr;
                const net::ReCostSet* upkeep = d ? m.cost_set(d->upkeep_group) : nullptr;
                if (!price || price->entries.empty()) {
                    check(false, "no plot window or no price for " + std::to_string(re_plot_));
                    next();
                    return true;
                }
                if (!conn.re_can_purchase(re_plot_, true)) {
                    check(false, "the client refused the purchase");
                    next();
                    return true;
                }
                const auto& c = conn.coins();
                purse_before_ = static_cast<std::uint64_t>(c.platinum) * 1000 + c.gold * 100ull + c.silver * 10ull + c.copper;
                conn.re_purchase(price->entries.front().key, upkeep && !upkeep->entries.empty() ? upkeep->entries.front().key : 0);
                phase_ = 1;
            }
            const auto& c = conn.coins();
            const auto purse = static_cast<std::uint64_t>(c.platinum) * 1000 + c.gold * 100ull + c.silver * 10ull + c.copper;
            until(r && lower(r->owner) == lower(conn.character_name()),
                  re_record_text(conn, re_plot_) + "; purse " + std::to_string(purse_before_) + " -> " + std::to_string(purse), now, 1500);
        } else if (cmd == "re-sell") {
            if (phase_ == 0) {
                if (!conn.re_can_sell(true)) {
                    check(false, "the client refused the sale (" + re_record_text(conn, re_plot(conn)) + ")");
                    next();
                    return true;
                }
                conn.re_sell();
                phase_ = 1;
            }
            const net::ReRecord* r = m.record(re_plot(conn));
            until(r && r->owner.empty(), re_record_text(conn, re_plot(conn)), now);
        } else if (cmd == "re-expect-refused-sell") {
            // The sale the server refuses (a plot still holding items): the owner stays.
            if (phase_ == 0) {
                if (conn.re_can_sell(true)) conn.re_sell();
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(4000);
                return true;
            }
            const net::ReRecord* r = m.record(re_plot(conn));
            check(r && lower(r->owner) == lower(conn.character_name()), re_record_text(conn, re_plot(conn)));
            next();
        } else if (cmd == "re-expect-on-plot") {
            until(m.occupancy().yard != game::kReNone && m.occupancy().yard == re_plot(conn),
                  "yard " + std::to_string(m.occupancy().yard) + ", current " + std::to_string(m.occupancy().current), now, 200);
        } else if (cmd == "re-escrow") {
            // addday | addweek | withdrawall: the plot's escrow changes.
            const net::ReRecord* r = m.record(re_plot(conn));
            if (phase_ == 0) {
                const std::string a = lower(rest);
                detail_ = re_record_text(conn, re_plot(conn));
                escrow_before_ = detail_;
                if (a == "addday") conn.re_escrow(net::ReEscrowAction::AddDay);
                else if (a == "addweek") conn.re_escrow(net::ReEscrowAction::AddWeek);
                else if (a == "withdrawall") conn.re_escrow(net::ReEscrowAction::WithdrawAll);
                else {
                    check(false, "unknown escrow action " + rest);
                    next();
                    return true;
                }
                phase_ = 1;
            }
            const std::string after = re_record_text(conn, re_plot(conn));
            until(r && after != escrow_before_, escrow_before_ + " -> " + after, now);
        } else if (cmd == "re-access-edits") {
            // N edits in quick succession: queued, and sent together once 3 s pass after the last.
            const net::ReAccess* a = m.access(m.occupancy().yard);
            if (phase_ == 0) {
                if (m.occupancy().yard == game::kReNone) {
                    check(false, "not on a plot");
                    next();
                    return true;
                }
                access_edits_ = std::max(1, std::atoi(rest.c_str()));
                access_sent_ = 0;
                phase_ = 1;
            }
            if (phase_ == 1) {
                if (access_sent_ < access_edits_) {
                    net::ReAccess edit = a ? *a : net::ReAccess{};
                    edit.groups[0].bits ^= 1u; // Everyone's first bit, flipped each time
                    conn.re_save_access(m.occupancy().yard, edit);
                    ++access_sent_;
                    wait_until_ = now + std::chrono::milliseconds(300);
                    return true;
                }
                last_edit_ = now;
                phase_ = 2;
                wait_until_ = now + std::chrono::milliseconds(2000);
                return true;
            }
            if (phase_ == 2) {
                check(conn.re_queued_access_edits() == 1, std::to_string(conn.re_queued_access_edits()) +
                      " estate queued 2 s after the last of " + std::to_string(access_edits_) + " edits");
                phase_ = 3;
                return true;
            }
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_edit_).count();
            until(conn.re_queued_access_edits() == 0, "queue " + std::to_string(conn.re_queued_access_edits()) + " at " +
                  std::to_string(ms) + " ms", now);
        } else if (cmd == "re-place") {
            // ITEMID from the inventory: on the cursor, the place request, then the ghost confirmed.
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            if (phase_ == 0) {
                if (conn.inventory().cursor()) conn.auto_inventory();
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(800);
            } else if (phase_ == 1) {
                if (!pick_up(conn, id)) {
                    check(false, "no item " + rest + " to place");
                    next();
                    return true;
                }
                phase_ = 2;
                wait_until_ = now + std::chrono::milliseconds(1000);
            } else if (phase_ == 2) {
                step_note_ = conn.re_place_cursor_item(400, 300) ? "place request sent" : "the client refused to place it";
                phase_ = 3;
            } else if (phase_ == 3) {
                if (place_ghost(conn)) phase_ = 4;
            } else {
                until(re_row(conn, id, 1) != nullptr && !conn.inventory().cursor(), step_note_ + "; " +
                      (re_row(conn, id, 1) ? "placed" : "not placed yet"), now, 1500);
            }
        } else if (cmd == "re-place-row") {
            // A stored ITEMID placed from the Items window.
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            if (phase_ == 0) {
                const net::ReItemRow* r = re_row(conn, id, 0);
                if (!r) {
                    check(false, "no stored " + rest);
                    next();
                    return true;
                }
                conn.re_place_row(r->item.serial, r->re, r->item_id, 400, 300);
                phase_ = 1;
            } else if (phase_ == 1) {
                if (place_ghost(conn)) phase_ = 2;
            } else {
                until(re_row(conn, id, 1) != nullptr, re_row(conn, id, 1) ? "placed" : "not placed yet", now, 1500);
            }
        } else if (cmd == "re-store" || cmd == "re-to-inventory") {
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            const bool store = cmd == "re-store";
            if (phase_ == 0) {
                const net::ReItemRow* r = re_row(conn, id, store ? 1 : -1);
                if (!r) {
                    check(false, "no " + std::string(store ? "placed " : "") + rest + " in the housing rows");
                    next();
                    return true;
                }
                if (store) conn.re_to_storage(r->item.serial, r->re, r->item_id, net::re_container_index(m.record_type(r->re)));
                else conn.re_to_inventory(r->item.serial, r->re, r->item_id);
                phase_ = 1;
            }
            if (store) until(re_row(conn, id, 0) != nullptr, re_row(conn, id, 0) ? "stored" : "not stored yet", now, 1500);
            else until(re_row(conn, id, -1) == nullptr && find_item(conn, id).has_value(), "in the inventory", now, 1500);
        } else if (cmd == "re-store-all") {
            if (phase_ == 0) {
                conn.re_store_all();
                phase_ = 1;
            }
            bool any_placed = false;
            for (const auto& [re, s] : m.summaries())
                for (const auto& r : s.rows) any_placed |= r.placed;
            until(!any_placed, any_placed ? "something still placed" : "nothing placed", now, 1500);
        } else if (cmd == "re-destroy-cursor") {
            // ITEMID on the cursor and /destroycursor: refused for a housing item, which stays on the cursor.
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            if (phase_ == 0) {
                if (conn.inventory().cursor()) conn.auto_inventory();
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(800);
            } else if (phase_ == 1) {
                if (!pick_up(conn, id)) {
                    check(false, "no item " + rest);
                    next();
                    return true;
                }
                phase_ = 2;
                wait_until_ = now + std::chrono::milliseconds(1000);
            } else if (phase_ == 2) {
                const net::Item* held = conn.inventory().cursor();
                re_item_ = held && game::is_or_contains_real_estate(*held);
                bag_ = held && held->is_bag();
                std::printf("  QUEST: cursor item %u, real estate marker %d\n", held ? held->id : 0, held ? held->unknowna4 : 0);
                conn.send_command("/destroycursor " + std::to_string(id));
                phase_ = 3;
                wait_until_ = now + std::chrono::milliseconds(2000);
            } else {
                const net::Item* held = conn.inventory().cursor();
                const bool kept = held && held->id == id;
                // /destroycursor never destroys a bag (it may hold other items) or a housing item.
                check(kept == (re_item_ || bag_), std::string(re_item_ ? "a housing item: refused"
                                                             : bag_    ? "a bag: refused"
                                                                       : "not a housing item: destroyed") +
                      " (cursor holds " + (held ? std::to_string(held->id) : "nothing") + ")");
                if (held) conn.auto_inventory();
                pause(now, 1000);
            }
        } else if (cmd == "re-print") {
            std::printf("  QUEST: real estate: %zu records, %zu areas, %zu placed objects; yard %u current %u\n",
                        m.records().size(), m.areas().size(), m.placed_items().size(), m.occupancy().yard,
                        m.occupancy().current);
            std::printf("  QUEST: %s\n", re_record_text(conn, re_plot(conn)).c_str());
            for (const auto& [re, s] : m.summaries())
                for (const auto& r : s.rows)
                    std::printf("  QUEST:   item row re %u item %u game item %u '%s' %s\n", r.re, r.item_id, r.item.id,
                                r.name.c_str(), r.placed ? "placed" : "stored");
            next();
        } else {
            return false;
        }
        return true;
    }

    bool marketplace(net::GameConnection& conn, const std::string& cmd, const std::string& rest, Clock::time_point now) {
        auto& mk = conn.marketplace();
        if (cmd == "mk-open") {
            if (phase_ == 0) {
                conn.set_marketplace_open(true);
                phase_ = 1;
            }
            until(mk.open && !mk.catalog.empty() && mk.wallet != 0xffffffffu, std::to_string(mk.catalog.size()) +
                  " entries, wallet " + (mk.wallet == 0xffffffffu ? std::string("unknown") : std::to_string(mk.wallet)), now);
        } else if (cmd == "mk-close") {
            conn.set_marketplace_open(false);
            check(!mk.open, "closed");
            next();
        } else if (cmd == "mk-expect-wallet") {
            const auto want = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            until(mk.wallet == want, "wallet " + std::to_string(mk.wallet), now, 200);
        } else if (cmd == "mk-quantity") {
            // ENTRY N: the quantity the window settles on (the client caps a purchase at 10).
            std::istringstream in(rest);
            std::string what;
            std::uint32_t qty = 0;
            in >> what >> qty;
            const std::uint32_t id = entry_id(conn, what);
            conn.marketplace_open_to_entry(id);
            conn.marketplace_set_quantity_text(std::to_string(qty));
            std::printf("  QUEST: asked for %u, the window holds %u\n", qty, mk.window.quantity);
            check(id != 0 && mk.window.quantity <= 10, "quantity " + std::to_string(mk.window.quantity));
            next();
        } else if (cmd == "mk-buy" || cmd == "mk-buy-refused") {
            // ENTRY [N]: Buy, the tax page if asked, Confirm, then the result; the wallet and inventory checked.
            std::istringstream in(rest);
            std::string what;
            std::uint32_t qty = 1;
            in >> what;
            if (!(in >> qty)) qty = 1;
            std::uint32_t item_id = 0; // the game item (the catalog does not carry it)
            in >> item_id;
            const bool refused = cmd == "mk-buy-refused";
            if (phase_ == 0) {
                mk_entry_ = entry_id(conn, what);
                const net::MarketplaceEntry* e = entry(conn, mk_entry_);
                if (!e) {
                    check(false, "no catalog entry \"" + what + "\"");
                    next();
                    return true;
                }
                wallet_before_ = mk.wallet;
                item_count_ = count_item(conn, item_id);
                conn.marketplace_open_to_entry(mk_entry_);
                conn.marketplace_set_quantity_text(std::to_string(qty));
                std::printf("  QUEST: '%s' entry %u price %u x %u, wallet %u\n", e->name.c_str(), e->id, e->price,
                            mk.window.quantity, mk.wallet);
                conn.marketplace_buy();
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(500);
            } else if (phase_ == 1) {
                if (mk.window.page == game::MarketplacePage::TaxInfo) {
                    mk.zip_text = "10001"; // a placeholder; the test server keeps no tax data
                    conn.marketplace_tax_next();
                    wait_until_ = now + std::chrono::milliseconds(500);
                    return true;
                }
                if (mk.window.page != game::MarketplacePage::Confirm) {
                    check(refused, "the Buy did not reach the confirm page (page " +
                          std::to_string(static_cast<int>(mk.window.page)) + ")");
                    next();
                    return true;
                }
                conn.marketplace_confirm();
                phase_ = 2;
            } else if (phase_ == 2) {
                detail_ = "page " + std::to_string(static_cast<int>(mk.window.page)) + " busy " + std::to_string(mk.busy) +
                          " result '" + mk.result_text + "'";
                if (mk.window.page != game::MarketplacePage::Results || mk.result_text.empty() ||
                    mk.result_text.find("Processing") != std::string::npos)
                    return true;
                phase_ = 3;
                wait_until_ = now + std::chrono::milliseconds(2000);
            } else {
                const net::MarketplaceEntry* e = entry(conn, mk_entry_);
                std::printf("  QUEST: result '%s', wallet %u -> %u\n", mk.result_text.c_str(), wallet_before_, mk.wallet);
                if (refused) {
                    check(mk.wallet == wallet_before_, "refused with no charge (wallet " + std::to_string(mk.wallet) + ")");
                } else {
                    const std::uint32_t cost = e ? e->price * qty : 0;
                    check(wallet_before_ - mk.wallet == cost, "charged " + std::to_string(wallet_before_ - mk.wallet) +
                          " of " + std::to_string(cost));
                    if (item_id != 0)
                        check(count_item(conn, item_id) >= item_count_ + qty, "the inventory holds " +
                              std::to_string(count_item(conn, item_id)) + " of item " + std::to_string(item_id) + " (" +
                              std::to_string(item_count_) + " before)");
                }
                conn.marketplace_cancel(); // Results OK
                pause(now, 1000);
            }
        } else if (cmd == "mk-preview") {
            if (phase_ == 0) {
                mk_entry_ = entry_id(conn, rest);
                if (!mk_entry_) {
                    check(false, "no catalog entry \"" + rest + "\"");
                    next();
                    return true;
                }
                preview_serial_ = mk.preview.serial;
                conn.marketplace_open_to_entry(mk_entry_); // ShowItemDetails asks for the preview
                phase_ = 1;
            }
            until(mk.preview.serial != preview_serial_, std::string("preview ") +
                  (mk.preview.item ? "of item " + std::to_string(mk.preview.item->id) : std::string("without an item")) +
                  (mk.preview_pending ? " (pending)" : ""), now);
        } else if (cmd == "mk-inspect") {
            // Alt is the preview window, plain the inspect (a kind-3 entry: the reward inspect request).
            mk_entry_ = entry_id(conn, rest);
            conn.marketplace_open_to_entry(mk_entry_);
            conn.marketplace_inspect(false);
            check(mk_entry_ != 0, "inspect sent for " + rest);
            pause(now, 1500);
        } else {
            return false;
        }
        return true;
    }
