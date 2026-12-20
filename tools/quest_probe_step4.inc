// playprobe's quest runner: the steps phase two step 4's live tests use (Hailstorm's step4-plan.md, slice N0),
// included inside QuestProbe by tools/quest_probe.h, which lists them in its header comment. Test tool code only:
// the steps read what the connection already holds, call what the windows call, or send the packets a test needs
// forged. The parts that read no connection are tools/quest_probe_checks.h.

    // The zone's packets the step 4 checks read themselves (from QuestProbe::tap).
    void tap_step4(const net::AppPacket& p) {
        if (p.opcode == net::kOpHailstoneSettings) {
            if (auto v = net::decode_hailstone_settings(p); v && v->account_status) account_status_ = *v->account_status;
        } else if (auto status = session_account_status(p)) {
            account_status_ = *status;
        } else if (is_quest_npcs_reply(p)) {
            ++quest_npc_replies_;
        } else if (is_zone_links_reply(p)) {
            ++zone_link_replies_;
        } else if (const net::Op op = net::from_wire(p.opcode); op == net::Op::ZoneEntry || op == net::Op::NewSpawn) {
            if (const auto s = net::decode_spawn(p)) note_arrival(spawn_arrivals_, s->spawn_id);
        }
    }

    // A new zone's state for the step 4 checks (from QuestProbe::zone_in): the connection dropped the last zone's
    // quest NPCs as it zoned, so an answer counts only once this zone has given one.
    void zone_in_step4() { quest_npc_replies_ = 0; }

    static bool step4_polls(const std::string& cmd) {
        static constexpr const char* kPolled[] = {
            "expect-group-member", "expect-no-group-member", "expect-guild", "expect-guild-rank",
            "expect-account-status", "expect-quest-npc", "expect-no-quest-npc", "expect-zone-link",
            "expect-no-zone-link", "expect-kit-category", "fs-kits-in", "expect-policy", "expect-no-policy",
            "expect-rule", "expect-item-name", "expect-item-count", "expect-item-stat", "expect-stat-delta",
            "expect-aa-cost", "expect-no-aa", "expect-npc-name"};
        return std::any_of(std::begin(kPolled), std::end(kPolled), [&](const char* c) { return cmd == c; });
    }

    // The step's time limit, in seconds, for the step 4 steps; 0 for another step.
    static int step4_seconds(const std::string& cmd, const std::string& rest) {
        if (cmd == "group-wait-invite" || cmd == "guild-wait-invite") return 150;
        if (cmd == "expect-spawn") {
            const auto a = spawn_arg(rest);
            return a && a->hold_seconds ? a->hold_seconds + 10 : 10;
        }
        if (cmd == "expect-no-spawn") return 10;
        if (cmd == "quest-npcs" || cmd == "zone-links" || cmd == "fs-kit-categories" || cmd == "expect-merchant-item")
            return 30;
        if (cmd == "give-money") return 60;
        if (step4_polls(cmd)) return 60; // a change applied on the server reaches the zone, then us
        return 0;
    }

    // The items of game item `id` in the possessions, their bags and the cursor.
    static std::vector<const net::Item*> items_of(const net::GameConnection& conn, std::uint32_t id) {
        std::vector<const net::Item*> out;
        for (const auto& [key, it] : conn.inventory().items()) {
            if (key.first != net::kInvPossessions) continue;
            if (it.id == id) out.push_back(&it);
            for (const auto& b : it.contents)
                if (b.item.id == id) out.push_back(&b.item);
        }
        return out;
    }

    static std::optional<std::int64_t> item_stat(const net::Item& it, const std::string& field) {
        if (field == "hp") return it.hp;
        if (field == "mana") return it.mana;
        if (field == "ac") return it.ac;
        if (field == "price") return it.value; // the items row's price, the base price in copper
        if (field == "delay") return it.delay;
        if (field == "damage") return it.damage;
        return std::nullopt;
    }

    static std::optional<std::int64_t> player_stat(const net::GameConnection& conn, const std::string& field) {
        const auto& st = conn.player_status();
        if (field == "max_hp") return st.max_hp;
        if (field == "max_mana") return st.max_mana;
        if (field == "max_endurance") return st.max_endurance;
        return std::nullopt;
    }

    // The applied feed's rows (none before a feed version is laid over the tables).
    static const net::ContentStore& fed(const net::GameConnection& conn) {
        static const net::ContentStore kNone;
        return conn.content_version() != 0 ? conn.content_store() : kNone;
    }

    // The Fellowship window's kit categories, from where the window takes them: the ones the feed laid over the
    // file (GameConnection::kit_categories, domain 7) when there are any, else the game folder's
    // Resources/campsitecategories.txt. `from` names which ("the feed" or "campsitecategories.txt").
    std::vector<game::KitCategory> kit_categories(const net::GameConnection& conn, std::string& from) const {
        if (!conn.kit_categories().empty()) {
            from = "the feed";
            std::vector<game::KitCategory> out;
            for (const auto& [id, label] : conn.kit_categories()) out.push_back({id, label});
            return out;
        }
        from = "campsitecategories.txt";
        return game_ ? game::load_kit_categories(*game_, "Resources/campsitecategories.txt") : std::vector<game::KitCategory>{};
    }

    const game::Spawn* spawn_called(const net::GameConnection& conn, const std::string& name) const {
        const std::string want = name_key(name);
        for (const auto& [id, s] : conn.world().spawns)
            if (!s.is_corpse && id != conn.world().player_id && name_key(s.name) == want) return &s;
        return nullptr;
    }

    static std::string zone_links_text(const net::GameConnection& conn) {
        const auto& z = conn.zone_links();
        if (!z) return "no zone links from the server";
        return std::to_string(z->links.size()) + " zone links, " + std::to_string(z->zones.size()) + " zones";
    }

    static bool has_zone_link(const net::GameConnection& conn, std::uint32_t from, std::uint32_t to) {
        const auto& z = conn.zone_links();
        return z && std::any_of(z->links.begin(), z->links.end(), [&](const auto& l) { return l.first == from && l.second == to; });
    }

    bool step4(net::GameConnection& conn, const std::string& cmd, const std::string& rest, Clock::time_point now) {
        std::istringstream in(rest);
        const auto text_after = [&in] {
            std::string text;
            std::getline(in >> std::ws, text);
            return text;
        };
        const std::string feed = conn.content_feed() ? "" : " (the server offers no content feed)";
        // ---- groups (hailstone-native.md slice 2)
        if (cmd == "group-invite") {
            conn.group_invite(rest);
            check(true, "group invite to " + rest + " sent");
            pause(now, 1000);
        } else if (cmd == "group-wait-invite") {
            until(!conn.group().inviter.empty(), conn.group().inviter.empty() ? "no invite" : "invited by " + conn.group().inviter,
                  now, 200);
        } else if (cmd == "group-answer") {
            const std::string inviter = conn.group().inviter;
            if (inviter.empty()) {
                check(false, "no group invite to answer");
                next();
                return true;
            }
            if (lower(rest) == "yes") conn.accept_group_invite();
            else conn.decline_group_invite();
            check(true, "group invite from " + inviter + " answered " + rest);
            pause(now, 1000);
        } else if (cmd == "expect-group-member" || cmd == "expect-no-group-member") {
            const auto& g = conn.group();
            std::string members;
            for (const auto& m : g.slots)
                if (!m.name.empty()) members += (members.empty() ? "" : ", ") + m.name;
            const bool want = cmd == "expect-group-member";
            until(want == g.has_member(rest), g.active ? "group: " + members + " (leader " + g.leader + ")" : "no group", now, 200);
        } else if (cmd == "group-leave") {
            // /disband with no invitation open: leave the group (the leader's disbands it).
            const bool was = conn.group().active;
            if (!conn.group().inviter.empty()) {
                check(false, "a group invite from " + conn.group().inviter + " is open (group-answer it first)");
                next();
                return true;
            }
            conn.group_disband();
            check(true, was ? "left the group" : "not in a group; /disband sent anyway");
            pause(now, 1000);
        } else if (cmd == "group-forge-invite") {
            // A raw OP_GroupInvite (OP_GroupInvite2 when grouped), sent even while an invitation is open: the client's
            // /invite would accept that invitation instead.
            net::GroupInvite inv;
            inv.invitee = rest;
            inv.inviter = conn.character_name();
            conn.send_zone_packet(net::encode(inv, conn.group().active));
            check(!rest.empty(), "forged OP_GroupInvite to " + rest);
            pause(now, 1000);
        } else if (cmd == "group-forge-decline" || cmd == "group-forge-follow") {
            // Raw packets naming this character with no invitation behind them: what the server must refuse.
            std::string name;
            std::uint32_t reason = net::kCancelDeclined;
            in >> name >> reason;
            if (cmd == "group-forge-decline") {
                net::GroupCancel c;
                c.inviter = name;
                c.invitee = conn.character_name();
                c.reason = reason;
                conn.send_zone_packet(net::encode(c));
                check(true, "forged OP_CancelInvite naming " + name + " (reason " + std::to_string(reason) + ")");
            } else {
                net::GroupFollow f;
                f.inviter = name;
                f.invitee = conn.character_name();
                conn.send_zone_packet(net::encode(f, true));
                check(true, "forged OP_GroupFollow2 naming " + name);
            }
            pause(now, 1500);
        // ---- guilds (slice 3)
        } else if (cmd == "guild-invite") {
            conn.send_command("/guildinvite " + rest);
            check(true, "guild invite to " + rest + " sent");
            pause(now, 1000);
        } else if (cmd == "guild-wait-invite") {
            const auto& g = conn.guild();
            // The client declines an invitation left 10 s (Handle_OP_GuildInvite's dialog): answer it in the next step.
            until(!g.inviter.empty(), g.inviter.empty() ? "no invite" : "invited by " + g.inviter + " to guild " +
                  std::to_string(g.invite_guild) + " at rank " + std::to_string(g.invite_rank), now, 200);
        } else if (cmd == "guild-answer") {
            const std::string inviter = conn.guild().inviter;
            if (inviter.empty()) {
                check(false, "no guild invite to answer");
                next();
                return true;
            }
            conn.answer_guild_invite(lower(rest) == "yes");
            check(true, "guild invite from " + inviter + " answered " + rest);
            pause(now, 1000);
        } else if (cmd == "expect-guild") {
            const auto& g = conn.guild();
            const bool none = lower(rest) == "none";
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            until(none ? !g.in_guild() : g.in_guild() && g.guild_id == id,
                  g.in_guild() ? "in guild " + std::to_string(g.guild_id) + " rank " + std::to_string(g.rank) : "in no guild", now, 200);
        } else if (cmd == "expect-guild-rank") {
            const auto& g = conn.guild();
            const auto rank = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            until(g.in_guild() && g.rank == rank,
                  g.in_guild() ? "guild " + std::to_string(g.guild_id) + " rank " + std::to_string(g.rank) : "in no guild", now, 200);
        } else if (cmd == "guild-forge-accept") {
            std::uint32_t guild = 0, response = 0;
            std::string inviter;
            in >> guild >> inviter >> response;
            net::GuildInviteAccept a;
            a.inviter = inviter;
            a.new_member = conn.character_name();
            a.response = response;
            a.guild_id = guild;
            conn.send_zone_packet(net::encode(a));
            check(true, "forged OP_GuildInviteAccept: guild " + std::to_string(guild) + " from " + inviter + " response " +
                            std::to_string(response));
            pause(now, 1500);
        // ---- settings and session (slices 4, 8c)
        } else if (cmd == "expect-account-status") {
            // The status the connection holds and gates GM commands by (GameConnection::command_account_status, which
            // update_command_account_status lets lapse), not the probe's copy of the packets: a status that lapses
            // after 60 s must fail here (slice 8c). The packets' last value is printed beside it.
            const int want = std::atoi(rest.c_str());
            const auto held = conn.command_account_status();
            const std::string seen = std::string("the connection holds ") + (held ? "account status " + std::to_string(*held) : "no account status") +
                                     "; the last 0x1433 / 0x1442 said " + (account_status_ ? std::to_string(*account_status_) : "nothing");
            until(held && *held == want, seen, now, 200);
        // ---- quest NPCs (slice 5)
        } else if (cmd == "quest-npcs") {
            if (phase_ == 0) {
                replies_before_ = quest_npc_replies_;
                conn.send_zone_packet(net::encode_quest_npcs_request());
                phase_ = 1;
            }
            if (quest_npc_replies_ != replies_before_) {
                std::string list;
                for (const auto& [name, flags] : conn.quest_npcs())
                    if (list.size() < 400) list += " [" + name + " " + std::to_string(flags) + "]";
                check(true, std::to_string(conn.quest_npcs().size()) + " quest NPCs:" + list);
                pause(now, 500);
            } else {
                detail_ = "no OP_HsQuestNpcs";
            }
        } else if (cmd == "expect-quest-npc" || cmd == "expect-no-quest-npc") {
            // NAME [FLAGS]: the name's first word (underscores for spaces).
            std::string name;
            in >> name;
            const auto& list = conn.quest_npcs();
            const auto it = list.find(name_key(name));
            const std::string seen = it == list.end() ? name + " not listed" : name + " flags " + std::to_string(it->second);
            const std::string of = " (" + std::to_string(list.size()) + " listed, " + std::to_string(quest_npc_replies_) + " replies)";
            if (cmd == "expect-quest-npc") {
                int flags = -1;
                if (!(in >> flags)) flags = -1;
                until(it != list.end() && (flags < 0 || it->second == flags), seen + of, now, 200);
            } else {
                until(quest_npc_replies_ > 0 && it == list.end(), seen + of, now, 200);
            }
        // ---- zone links (slice 6)
        } else if (cmd == "zone-links") {
            if (phase_ == 0) {
                replies_before_ = zone_link_replies_;
                conn.send_zone_packet(net::encode_zone_links_request());
                phase_ = 1;
            }
            if (zone_link_replies_ != replies_before_) {
                check(true, zone_links_text(conn));
                pause(now, 500);
            } else {
                detail_ = "no OP_HsZoneLinks";
            }
        } else if (cmd == "expect-zone-link" || cmd == "expect-no-zone-link") {
            std::string a, b;
            in >> a >> b;
            const std::uint32_t from = zone_arg(a), to = zone_arg(b);
            if (!from || !to) {
                check(false, "unknown zone in \"" + rest + "\"");
                next();
                return true;
            }
            const bool have = has_zone_link(conn, from, to);
            const std::string what = std::to_string(from) + " -> " + std::to_string(to) + (have ? " listed" : " not listed") +
                                     "; " + zone_links_text(conn);
            if (cmd == "expect-zone-link") until(have, what, now, 200);
            else until(conn.zone_links().has_value() && !have, what, now, 200);
        // ---- fellowship kits and categories (slice 7)
        } else if (cmd == "fs-kit-categories") {
            // [feed|file]: also waits (30 s) for them to come from there: "feed" on Hailstorm (domain 7 applied),
            // "file" on a stock server or a Hailstorm without the feed.
            std::string want;
            in >> want;
            std::string from;
            const auto cats = kit_categories(conn, from);
            std::string list;
            for (const auto& c : cats) list += " [" + std::to_string(c.id) + " " + c.name + "]";
            const std::string what = std::to_string(cats.size()) + " kit categories from " + from + ":" + list;
            if (want.empty()) {
                check(!cats.empty(), what);
                next();
            } else if (want != "feed" && want != "file") {
                check(false, "fs-kit-categories takes feed or file, not " + want);
                next();
            } else {
                const bool from_feed = from == "the feed";
                until(!cats.empty() && from_feed == (want == "feed"), what + " (wanted from the " + want + ")" + feed, now, 200);
            }
        } else if (cmd == "expect-kit-category") {
            std::uint32_t id = 0;
            in >> id;
            const std::string want = text_after();
            std::string from;
            const auto cats = kit_categories(conn, from);
            const auto it = std::find_if(cats.begin(), cats.end(), [&](const game::KitCategory& c) { return c.id == id; });
            until(it != cats.end() && it->name == want,
                  "category " + std::to_string(id) + (it == cats.end() ? " absent" : " is \"" + it->name + "\"") + " in " + from +
                      " (wanted \"" + want + "\")" + feed,
                  now, 200);
        } else if (cmd == "fs-kits-in") {
            // ID N: the kit list asked for category ID alone (its bit, as the window's filter asks) holds N kits.
            std::uint32_t id = 0;
            std::size_t want = 0;
            in >> id >> want;
            const auto& f = conn.fellowship();
            if (phase_ == 0) {
                if (id == 0 || id > 31) {
                    check(false, "category " + std::to_string(id) + " has no bit");
                    next();
                    return true;
                }
                if (!f.active()) { // the connection asks for kits only in a fellowship
                    check(false, "not in a fellowship (fs-create first)");
                    next();
                    return true;
                }
                conn.fellowship_refresh_kits(false, 1u << id);
                kits_asked_ = now;
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(1500); // the answer replaces the earlier list
                return true;
            }
            if (now - kits_asked_ > std::chrono::seconds(5)) { // asked again now and then: a change applied meanwhile
                conn.fellowship_refresh_kits(false, 1u << id);
                kits_asked_ = now;
            }
            until(f.kits.size() == want, std::to_string(f.kits.size()) + " kits in category " + std::to_string(id) +
                  " (wanted " + std::to_string(want) + ")", now, 200);
        // ---- policy (slices 8a, 8c)
        } else if (cmd == "expect-policy" || cmd == "expect-no-policy") {
            const auto text = fed_row(fed(conn), kFedPolicyDomain, "1");
            const bool have = text && policy_has_line(*text, rest);
            const std::string what = (text ? "the fed policy (" + std::to_string(text->size()) + " bytes) " : "no fed policy; ") +
                                     (have ? "has" : "lacks") + " \"" + rest + "\" at content version " +
                                     std::to_string(conn.content_version()) + feed;
            if (cmd == "expect-policy") until(have, what, now, 200);
            else until(conn.content_version() != 0 && !have, what, now, 200);
        } else if (cmd == "expect-rule") {
            std::string name;
            in >> name;
            const std::string want = rule_word(text_after());
            const auto& rules = conn.server_rules();
            const auto have = rules ? rule_value(*rules, name) : std::nullopt;
            const std::string source = !conn.server_policy() ? "the server's files" :
                                       conn.server_policy_fed() ? "the fed policy" : "the server's files, no fed policy";
            until(have && rule_word(*have) == want,
                  name + (!rules ? ": no rules yet" : have ? " is " + *have : " is not a rule") + " (wanted " + want +
                      "; rules from " + source + ")",
                  now, 200);
        // ---- logout and spawns (slice 8b)
        } else if (cmd == "logout-now") {
            // OP_Logout without OP_Camp, then the link dropped: the server decides whether the character stays.
            if (phase_ == 0) {
                conn.send_zone_packet(net::make_empty(net::Op::Logout));
                phase_ = 1;
                wait_until_ = now + std::chrono::milliseconds(300); // the session sends it before the drop
                return true;
            }
            check(true, "OP_Logout sent without a camp; dropping the link");
            next();
            conn.disconnect();
        } else if (cmd == "expect-spawn" || cmd == "expect-no-spawn") {
            const auto a = spawn_arg(rest);
            if (!a) {
                check(false, cmd + " NAME" + (cmd == "expect-spawn" ? " [hold SECONDS]" : "") + ", not \"" + rest + "\"");
                next();
                return true;
            }
            const game::Spawn* s = spawn_called(conn, a->name);
            const std::string seen = s ? a->name + " is spawn " + std::to_string(s->id) : a->name + " is not in the spawn list";
            if (cmd == "expect-spawn" && a->hold_seconds) {
                // NAME here now and at every look for S seconds: fails the moment it goes (a linkdead character
                // that stays, not one whose despawn has yet to reach us).
                if (!s) {
                    const auto held = phase_ == 0 ? 0 : std::chrono::duration_cast<std::chrono::milliseconds>(now - hold_from_).count();
                    check(false, seen + (phase_ == 0 ? " at the start of the hold" : " after " + std::to_string(held) + " ms of " +
                                                       std::to_string(a->hold_seconds) + " s"));
                    next();
                } else if (phase_ == 0) {
                    hold_from_ = now;
                    phase_ = 1;
                } else if (now - hold_from_ >= std::chrono::seconds(a->hold_seconds)) {
                    check(true, seen + ", held " + std::to_string(a->hold_seconds) + " s");
                    next();
                }
            } else {
                until(cmd == "expect-spawn" ? s != nullptr : s == nullptr, seen, now, 200);
            }
        // ---- items, stats and AAs (content-registry.md)
        } else if (cmd == "expect-item-name") {
            std::uint32_t id = 0;
            in >> id;
            const std::string want = text_after();
            const auto items = items_of(conn, id);
            std::string names;
            bool all = !items.empty();
            for (const auto* it : items) {
                all = all && it->name == want;
                names += " \"" + it->name + "\"";
            }
            until(all, "item " + std::to_string(id) + (items.empty() ? " not held" : " named" + names) + " (wanted \"" + want + "\")", now, 200);
        } else if (cmd == "expect-item-count") {
            std::uint32_t id = 0, want = 0;
            in >> id >> want;
            std::uint32_t n = 0;
            for (const auto* it : items_of(conn, id)) n += it->stackable() ? it->stack_count : 1;
            until(n == want, "item " + std::to_string(id) + ": " + std::to_string(n) + " held (wanted " + std::to_string(want) + ")", now, 200);
        } else if (cmd == "expect-item-stat") {
            std::uint32_t id = 0;
            std::string field;
            std::int64_t want = 0;
            in >> id >> field >> want;
            const auto items = items_of(conn, id);
            if (items.empty() || !item_stat(*items.front(), field)) {
                until(false, items.empty() ? "item " + std::to_string(id) + " not held" : "no item field \"" + field + "\"", now);
                return true;
            }
            std::string seen;
            bool all = true;
            for (const auto* it : items) {
                const auto v = *item_stat(*it, field);
                all = all && v == want;
                seen += " " + std::to_string(v);
            }
            until(all, "item " + std::to_string(id) + " " + field + ":" + seen + " (wanted " + std::to_string(want) + ")", now, 200);
        } else if (cmd == "mark-stat") {
            const auto v = player_stat(conn, rest);
            if (v) stat_marks_[rest] = *v;
            check(v.has_value(), v ? rest + " marked at " + std::to_string(*v) : "no stat \"" + rest + "\" (max_hp, max_mana, max_endurance)");
            next();
        } else if (cmd == "expect-stat-delta") {
            std::string field;
            std::int64_t want = 0;
            in >> field >> want;
            const auto v = player_stat(conn, field);
            const auto mark = stat_marks_.find(field);
            if (!v || mark == stat_marks_.end()) {
                check(false, !v ? "no stat \"" + field + "\"" : field + " was not marked (mark-stat " + field + ")");
                next();
                return true;
            }
            until(*v - mark->second == want, field + " " + std::to_string(mark->second) + " -> " + std::to_string(*v) + " (wanted " +
                  (want >= 0 ? "+" : "") + std::to_string(want) + ")", now, 200);
        } else if (cmd == "expect-aa-cost" || cmd == "expect-no-aa") {
            std::uint32_t rank = 0;
            std::int32_t want = 0;
            in >> rank >> want;
            const game::AltAbility* a = conn.alt_adv().get(rank);
            const std::string seen = "AA rank " + std::to_string(rank) + (a ? " costs " + std::to_string(a->cost) : " not in the table") +
                                     " (" + std::to_string(conn.alt_adv().table.size()) + " ranks)";
            if (cmd == "expect-aa-cost") until(a && a->cost == want, seen, now, 200);
            else until(a == nullptr, seen, now, 200);
        // ---- merchants and NPCs (management.md)
        } else if (cmd == "expect-merchant-item") {
            const auto id = static_cast<std::uint32_t>(std::strtoul(rest.c_str(), nullptr, 10));
            const auto& m = conn.merchant();
            const bool have = m && m->open && std::any_of(m->items.begin(), m->items.end(), [&](const auto& e) { return e.second.id == id; });
            until(have, m && m->open ? "the merchant sells " + std::to_string(m->items.size()) + " items" : std::string("no merchant open"), now, 200);
        } else if (cmd == "expect-npc-name") {
            // ID TEXT: ID a spawn id, "target" (ours) or "newest" (the living NPC that arrived last, after a #spawn).
            std::string which;
            in >> which;
            const std::string want = text_after();
            const auto& w = conn.world();
            std::uint32_t id = 0;
            if (which == "target") id = conn.target();
            else if (which == "newest") id = newest_npc(spawn_arrivals_, w.spawns); // by arrival: ids are reused
            else id = static_cast<std::uint32_t>(std::strtoul(which.c_str(), nullptr, 10));
            const auto it = w.spawns.find(id);
            const bool ok = it != w.spawns.end() && it->second.is_npc &&
                            (it->second.name == want || name_key(it->second.name) == name_key(want));
            until(ok, it == w.spawns.end() ? "no spawn " + std::to_string(id) : "spawn " + std::to_string(id) + " is \"" + it->second.name + "\"",
                  now, 200);
        // ---- money hand-ins (quest-data.md)
        } else if (cmd == "give-money") {
            give_money(conn, rest, now);
        } else {
            return false;
        }
        return true;
    }

    // give-money NAME PLATINUM GOLD SILVER COPPER: near NAME, a trade (give) with it holding that coin and nothing
    // else, Give pressed. Checks the trade held the coin and that the trade ended.
    void give_money(net::GameConnection& conn, const std::string& rest, Clock::time_point now) {
        const auto sp = rest.find(' ');
        const std::string name = rest.substr(0, sp);
        const auto purse_now = [&conn] {
            const auto& c = conn.coins();
            return static_cast<std::uint64_t>(c.platinum) * 1000 + c.gold * 100ull + c.silver * 10ull + c.copper;
        };
        if (phase_ == 0) {
            const auto p = sp == std::string::npos ? std::nullopt : purse_arg(std::string_view(rest).substr(sp + 1));
            if (!p) {
                check(false, "give-money NAME PLATINUM GOLD SILVER COPPER, not \"" + rest + "\"");
                next();
                return;
            }
            give_purse_ = *p;
            if (conn.inventory().cursor()) conn.auto_inventory();
            if (!go_near(conn, name)) {
                check(false, "nobody named \"" + name + "\" here");
                next();
                return;
            }
            phase_ = 1;
        } else if (phase_ == 1) {
            if (!moved_) return;
            conn.set_target(target_);
            purse_before_ = purse_now();
            phase_ = 2;
            wait_until_ = now + std::chrono::milliseconds(800);
        } else if (phase_ == 2) {
            conn.give_to(target_);
            phase_ = 3;
            detail_ = "the trade did not open";
        } else if (phase_ == 3) {
            if (!conn.trade() || !conn.trade()->open) return;
            for (int type = 3; type >= 0; --type)
                if (give_purse_.coin[type]) conn.trade_coin(type, give_purse_.coin[type]);
            phase_ = 4;
            wait_until_ = now + std::chrono::milliseconds(1000);
        } else if (phase_ == 4) {
            const auto& t = conn.trade();
            if (!t || !t->open) {
                check(false, "the trade closed before Give");
                next();
                return;
            }
            bool all = true;
            for (int type = 0; type < 4; ++type) all = all && t->my_coins[static_cast<std::size_t>(type)] == give_purse_.coin[type];
            check(all, "the trade holds " + std::to_string(give_purse_.coin[3]) + "p " + std::to_string(give_purse_.coin[2]) + "g " +
                           std::to_string(give_purse_.coin[1]) + "s " + std::to_string(give_purse_.coin[0]) + "c");
            conn.trade_accept();
            phase_ = 5;
            detail_ = "the trade did not end";
        } else if (phase_ == 5) {
            if (conn.trade()) return;
            phase_ = 6;
            wait_until_ = now + std::chrono::seconds(2); // room for the MoneyUpdate after the trade
        } else {
            // What the NPC does with the coin (keeps it, or hands it back) is the quest's: the script checks that with
            // expect-chat; the purse is printed for the log.
            check(true, "the trade ended; purse " + std::to_string(purse_before_) + " -> " + std::to_string(purse_now()) +
                            " copper (gave " + std::to_string(give_purse_.copper()) + ")");
            pause(now, 1000);
        }
    }
