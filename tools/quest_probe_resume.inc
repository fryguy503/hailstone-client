// playprobe's quest runner: the steps phase two step 5's resume tests use (Hailstorm's client-resume.md and
// step5-plan.md, slice C5-0), included inside QuestProbe by tools/quest_probe.h, which lists them in its header
// comment. Test tool code only: the faults go through GameConnection's testing calls (Session::simulate_silence,
// simulate_blackout, simulate_rebind), the hello through a session of the probe's own, and the rest reads what the
// connection already holds. The parts that read no connection are tools/resume_probe_checks.h.

    // ---- what the steps keep ----
    struct ResumeOfferSeen {
        std::uint32_t generation = 0;
        Clock::time_point at{};
    };
    std::uint32_t hello_caps_ = net::kClientCaps;   // what our hello asked for (playprobe --cap / --nocap)
    std::optional<std::uint32_t> granted_caps_;    // the world's handshake on this login, as last seen
    std::pair<std::string, std::uint16_t> world_endpoint_; // the world this login used (hello to world)
    std::optional<ResumePacket> offer_;             // the newest offer (or move) on the zone stream
    std::optional<ResumeToken> first_token_;        // the first token this zone-in (hello first: one that expires)
    std::optional<ResumeToken> last_hello_token_;   // the token the last hello sent (hello replay)
    std::vector<ResumeOfferSeen> offers_;           // this zone-in's offers, oldest first
    std::map<std::uint16_t, int> resume_kinds_;     // OP_HailstoneResume by kind, this zone-in
    // The longest time between two datagrams the zone server sent, as the zone session's service thread saw them
    // arrive (SessionStats::longest_rx_gap_ms, rx_gap_since_mark_ms; the probe's own frame does not count): since the
    // zone session's connect, and since the last resume status (which reports and restarts the second). Kept from the
    // last look, so a status after the session ended still reports them.
    std::int64_t rx_gap_zone_ms_ = 0, rx_gap_window_ms_ = 0;
    int zone_loads_ = 0, zone_ins_ = 0;             // since the last expect-no-zone-load (or the run's start)
    std::vector<std::string> zone_load_names_;
    bool zone_count_started_ = false;
    Clock::time_point fault_at_{};                  // when the last rebind, silence, blackout or stall began
    std::string fault_what_;
    Clock::time_point blackout_until_{};            // a blackout also covers the hello's own session
    std::map<std::uint32_t, std::pair<std::uint64_t, std::string>> spawn_mark_; // id -> incarnation, name
    // resume status merged judges only brackets closed after this count (GameConnection::resyncs_closed()), taken at
    // the last spawn-mark, inject-resync or merged step.
    std::uint64_t merge_baseline_ = 0;
    // hello
    std::unique_ptr<net::Session> hello_session_;
    HelloArgs hello_{};
    Clock::time_point hello_sent_at_{};
    std::string hello_where_;
    std::uint16_t hello_attempts_ = 0;
    std::optional<ResumePacket> hello_answer_;
    std::string hello_last_;                        // the last hello's outcome, for resume status
    // When the game connection ended while a hello waited for its answer (link_lost_in_hello): expect-link-death
    // measures from it, not from when the hello was judged.
    Clock::time_point link_lost_at_{};
    bool injecting_ = false;                        // resume inject-offer is handing the client its packet
    // The client's resume engine (CR3): the token of its last hello (hello engine), and whether its banner showed since
    // the last fault step, first after how long.
    std::optional<ResumeToken> engine_token_;
    bool banner_seen_ = false;
    std::int64_t banner_after_ms_ = 0;
    std::uint64_t engine_starts_seen_ = 0;
    // find
    FindArgs find_{};
    game::ServerPathLease find_lease_{};
    std::uint32_t find_target_ = 0;
    int find_replies_ = 0, find_replies_before_ = 0; // OP_FindPersonReply seen on the zone stream
    std::optional<std::vector<glm::vec3>> find_reply_; // the newest, as the zone sent it (world coordinates)

    // The zone's OP_HailstoneResume (from QuestProbe::tap), as it arrives: the probe's own record, whatever the client
    // makes of it (the client holds an offer only with bit 3 granted: GameConnection::resume_offer()).
    void tap_resume(const net::AppPacket& p) {
        if (net::from_wire(p.opcode) == net::Op::FindPersonReply) {
            ++find_replies_;
            find_reply_ = net::decode_find_person_reply(p);
            return;
        }
        if (p.opcode != kOpHailstoneResume) return;
        // resume inject-offer hands the client a packet the zone never sent: the tap sees it too, but it is no offer
        // of the zone's (resume status not-offered after an ignored injection must still pass)
        if (injecting_) return;
        const auto v = decode_resume(p);
        if (!v) {
            std::printf("  RESUME: an OP_HailstoneResume of %zu bytes that does not decode\n", p.data.size());
            return;
        }
        ++resume_kinds_[v->kind];
        std::printf("  RESUME: zone sent %s\n", describe(*v).c_str());
        if (!v->known || (v->kind != 1 && v->kind != 2)) return;
        offer_ = *v;
        if (!first_token_) first_token_ = v->token;
        if (const auto info = token_info(v->token)) offers_.push_back({info->generation, Clock::now()});
    }

    void zone_in_resume() {
        offer_.reset();
        first_token_.reset();
        offers_.clear();
        resume_kinds_.clear();
        rx_gap_zone_ms_ = rx_gap_window_ms_ = 0;
        ++zone_ins_;
    }

    // Every pass of the loop while in the zone: the receive gaps, the granted caps.
    void resume_sample(const net::GameConnection& conn, Clock::time_point /*now*/) {
        // The world's hello lists what it offers; granted is what both sides named (our hello's caps too).
        if (const auto& h = conn.server_hello()) granted_caps_ = h->caps & hello_caps_;
        if (conn.resume_last_hello_token()) engine_token_ = conn.resume_last_hello_token();
        if (conn.resume_banner() && !banner_seen_) {
            banner_seen_ = true;
            banner_after_ms_ = fault_at_ == Clock::time_point{} ? 0 : since_fault(Clock::now());
            std::printf("  RESUME: the client shows its banner (%lld ms after %s)\n",
                        static_cast<long long>(banner_after_ms_), fault_what_.empty() ? "the start" : fault_what_.c_str());
        }
        if (conn.resume_starts() != engine_starts_seen_) {
            engine_starts_seen_ = conn.resume_starts();
            if (conn.resuming())
                std::printf("  RESUME: the client is resuming (%llu so far this connection)\n",
                            static_cast<unsigned long long>(engine_starts_seen_));
        }
        const auto stats = conn.zone_session_stats();
        if (!stats) return;
        rx_gap_zone_ms_ = stats->longest_rx_gap_ms;
        rx_gap_window_ms_ = stats->rx_gap_since_mark_ms;
    }

    // Restarts the "since the last status" gap, in the session and here.
    void restart_rx_gap(net::GameConnection& conn) {
        conn.mark_zone_rx_gap();
        rx_gap_window_ms_ = 0;
    }

    // find NAME [MIN_POINTS]: the /find request to the nearest NAME, and the zone's answer.
    void find_step(net::GameConnection& conn, const std::string& rest, Clock::time_point now) {
        if (phase_ == 0) {
            const auto a = find_args(rest);
            if (!a) {
                check(false, "find NAME [MIN_POINTS], not \"" + rest + "\"");
                next();
                return;
            }
            find_ = *a;
            find_target_ = nearest_named(conn, a->name);
            if (!find_target_) {
                check(false, "nobody named \"" + a->name + "\" here");
                next();
                return;
            }
            find_replies_before_ = find_replies_;
            // The same OP_FindPersonRequest as /find to a spawn; its answer is not drawn (GameConnection's quiet path).
            find_lease_ = conn.request_quiet_path(find_target_);
            const auto& t = conn.world().spawns.at(find_target_);
            if (!find_lease_) {
                check(false, "the client sent no find request for " + t.name);
                next();
                return;
            }
            const auto from = conn.world().player() ? conn.world().player()->position : pos_;
            std::printf("  FIND: asked the zone for the path to %s (id %u, %.0f units away)\n", t.name.c_str(), find_target_,
                        glm::distance(t.position, from));
            detail_ = "no OP_FindPersonReply from the zone";
            phase_ = 1;
            wait_until_ = now + std::chrono::milliseconds(100);
            return;
        }
        (void)conn.take_quiet_path(find_lease_); // the client's copy: taken so it does not wait
        if (find_replies_ == find_replies_before_) return; // waiting (the step times out)
        const auto& pts = find_reply_ ? *find_reply_ : std::vector<glm::vec3>{};
        const std::size_t path = find_path_points(pts); // without the leading destination and the repeated end
        std::printf("  FIND: the zone answered with %zu points (%zu on the wire)%s\n", path, pts.size(),
                    find_reply_ ? "" : " (a reply that does not decode)");
        for (std::size_t i = 0; i < pts.size(); ++i)
            if (i < 3 || i + 3 >= pts.size()) {
                const auto sp = game::world_to_server(pts[i]);
                std::printf("    point %zu: %.1f %.1f %.1f (#loc order)%s\n", i, sp.x, sp.y, sp.z, i == 0 ? " the destination" : "");
            } else if (i == 3) {
                std::printf("    ...\n");
            }
        const bool ok = find_reply_.has_value() && static_cast<int>(path) >= find_.min_points;
        check(ok, "the zone's path to " + find_.name + ": " + std::to_string(path) + " points" +
                      (path == 0 ? " (no path)" : path == 2 ? " (the straight line)" : "") + " (at least " +
                      std::to_string(find_.min_points) + ")");
        next();
    }

    // The step's time limit, in seconds, for the resume steps; 0 for another step.
    static int resume_seconds(const std::string& cmd, const std::string& rest) {
        if (cmd == "stall") return static_cast<int>(seconds_arg(rest).value_or(0) / 1000) + 20;
        if (cmd == "expect-link-death") {
            const auto a = link_death_args(rest);
            return a ? static_cast<int>(a->max_ms / 1000) + 5 : 20;
        }
        if (cmd == "resume") return 60; // resume status offered / offers N wait for them
        if (cmd == "hello") return 70;  // the connect's 2 s and the answer's wait (at most 60 s)
        if (cmd == "find") return 15;   // the request and the zone's answer (its pool threads work the path)
        return 0;
    }

    void start_fault(const std::string& what, Clock::time_point now) {
        fault_at_ = now;
        fault_what_ = what;
        banner_seen_ = false;
        banner_after_ms_ = 0;
    }

    static std::string ms_text(std::int64_t ms) { return std::to_string(ms) + " ms"; }
    static std::string hex_text(std::uint32_t v) {
        char buf[16];
        std::snprintf(buf, sizeof buf, "%x", v);
        return buf;
    }

    std::string granted_text() const {
        if (!granted_caps_) return "no Hailstone handshake (a stock world)";
        char buf[64];
        std::snprintf(buf, sizeof buf, "world granted caps 0x%x", *granted_caps_);
        return buf;
    }

    bool resume_granted() const { return granted_caps_ && (*granted_caps_ & kProbeCapResume) != 0; }

    // Prints what the probe knows of resume now (the resume step then restarts the receive-gap window).
    void print_resume_status(const net::GameConnection& conn) {
        resume_sample(conn, Clock::now()); // the gaps as of now, the one still open included
        std::printf("  RESUME: bit 3 %s in our hello (caps 0x%x); %s: bit 3 %s\n",
                    (hello_caps_ & kProbeCapResume) ? "asked" : "not asked", hello_caps_, granted_text().c_str(),
                    resume_granted() ? "granted" : "not granted");
        if (!offer_) {
            std::printf("  RESUME: not offered (no OP_HailstoneResume offer this zone-in)\n");
        } else {
            std::printf("  RESUME: newest %s\n", describe(*offer_).c_str());
            if (const auto info = token_info(offer_->token))
                std::printf("  RESUME: token session %llu character %u zone %u/%u entity %u issued %u caps 0x%x issuer %u\n",
                            static_cast<unsigned long long>(info->session), info->character_id, info->zone_id,
                            info->instance_id, info->entity_id, info->issued_at, info->caps, info->issuer);
            std::printf("  RESUME: %zu offers this zone-in, generations", offers_.size());
            for (const auto& o : offers_) std::printf(" %u", o.generation);
            std::printf("\n");
        }
        std::string kinds;
        for (const auto& [k, n] : resume_kinds_) kinds += " " + std::string(resume_kind_name(k)) + " x" + std::to_string(n);
        std::printf("  RESUME: packets this zone-in:%s\n", kinds.empty() ? " none" : kinds.c_str());
        const auto stats = conn.zone_session_stats();
        std::printf("  RESUME: zone session %s, %llu datagrams in; longest gap between them %lld ms since the zone-in, "
                    "%lld ms since the last status\n",
                    stats ? "up" : "gone", static_cast<unsigned long long>(stats ? stats->datagrams_received : 0),
                    static_cast<long long>(rx_gap_zone_ms_), static_cast<long long>(rx_gap_window_ms_));
        std::printf("  RESUME: the client: hello asked caps 0x%x, resume %s, %s (%d offers this zone-in)\n",
                    conn.hello_caps(), conn.resume_granted() ? "granted" : "not granted",
                    conn.resume_offer() ? ("holds an offer: " + describe(*conn.resume_offer())).c_str() : "holds no offer",
                    conn.resume_offers());
        if (const auto& r = conn.last_resync())
            std::printf("  RESUME: the client's last resync: %s\n", describe_merge(*r).c_str());
        else
            std::printf("  RESUME: the client's last resync: none%s\n", conn.resync_open() ? " closed yet (one is open)" : "");
        std::printf("  RESUME: the client asked for %llu resyncs (CR5)%s\n",
                    static_cast<unsigned long long>(conn.resync_asks()),
                    conn.last_resync_ask() ? (", the last of reason " + std::to_string(conn.last_resync_ask()) + " (" +
                                              net::resync_ask_reason_name(conn.last_resync_ask()) + ")").c_str()
                                           : "");
        std::printf("  RESUME: the client's resume engine (CR3): %s; %llu resumes started, %llu accepted; %llu "
                    "planned moves followed (CR4)\n",
                    conn.resume_moving() ? "moving" : conn.resuming() ? "resuming" : conn.resume_armed() ? "armed" : "not armed",
                    static_cast<unsigned long long>(conn.resume_starts()), static_cast<unsigned long long>(conn.resumes()),
                    static_cast<unsigned long long>(conn.resume_moves()));
        if (const auto& a = conn.resume_attempt(); a && conn.resuming())
            std::printf("  RESUME: attempt %u to %s:%u in flight\n", a->number, a->target.host.c_str(), a->target.port);
        if (const auto& a = conn.resume_late_attempt(); a && conn.resuming())
            std::printf("  RESUME: attempt %u to %s:%u still heard for a late answer\n", a->number,
                        a->target.host.c_str(), a->target.port);
        if (conn.resume_gap_resyncs())
            std::printf("  RESUME: %llu resyncs asked after a gap that refused an action (reason 3)\n",
                        static_cast<unsigned long long>(conn.resume_gap_resyncs()));
        if (const auto& r = conn.last_resume())
            std::printf("  RESUME: the last resume: %s\n", describe_resume(*r).c_str());
        if (const auto& c = conn.last_takeover_cleanup())
            std::printf("  RESUME: %llu takeovers (CR6); the last cleared: %s\n",
                        static_cast<unsigned long long>(conn.resume_takeovers()), describe_takeover(*c).c_str());
        if (!hello_last_.empty()) std::printf("  RESUME: last hello: %s\n", hello_last_.c_str());
    }

    // A takeover's clean-up (CR6), as resume status prints it.
    std::string describe_takeover(const net::GameConnection::TakeoverCleanup& c) const {
        std::string out;
        const auto add = [&](const std::string& part) { out += (out.empty() ? "" : ", ") + part; };
        if (c.cast_spell != game::kNoSpell) add("the cast of spell " + std::to_string(c.cast_spell));
        if (c.requests) add(std::to_string(c.requests) + " pending request" + (c.requests == 1 ? "" : "s"));
        if (c.loot_corpse) add("the loot of " + std::to_string(c.loot_corpse));
        if (c.trade_partner)
            add(std::string(c.trade_open ? "the trade" : "the trade request") + " with " + std::to_string(c.trade_partner));
        if (c.quantity) add("a quantity window");
        if (c.item_job) add("an item job");
        if (c.locks) add(std::to_string(c.locks) + " cast lock" + (c.locks == 1 ? "" : "s"));
        if (c.merchant_requests)
            add(std::to_string(c.merchant_requests) + " merchant request" + (c.merchant_requests == 1 ? "" : "s"));
        if (c.combine) add("a combine");
        if (c.other_requests)
            add(std::to_string(c.other_requests) + " other request" + (c.other_requests == 1 ? "" : "s"));
        return out.empty() ? "nothing" : out;
    }

    bool offers_rising() const {
        for (std::size_t i = 1; i < offers_.size(); ++i)
            if (offers_[i].generation <= offers_[i - 1].generation) return false;
        return true;
    }

    // The token a hello sends; nullopt (with why) when there is none to send.
    std::optional<ResumeToken> hello_token(std::string& why) const {
        using T = HelloArgs::Token;
        switch (hello_.token) {
        case T::Zero: return ResumeToken{};
        case T::Engine:
            if (!engine_token_) why = "the client's resume engine sent no hello";
            return engine_token_;
        case T::Replay:
            if (!last_hello_token_) why = "no earlier hello to replay";
            return last_hello_token_;
        case T::First:
            if (!first_token_) why = "not offered";
            return first_token_;
        case T::Newest:
        case T::Tampered:
            if (!offer_) {
                why = "not offered";
                return std::nullopt;
            }
            ResumeToken t = offer_->token;
            if (hello_.token == T::Tampered) t[64] ^= std::byte{1}; // a bit of the MAC
            return t;
        }
        return std::nullopt;
    }

    // Where a hello goes; nullopt (with why) when the probe does not know.
    std::optional<std::pair<std::string, std::uint16_t>> hello_target(const net::GameConnection& conn, std::string& why) const {
        const auto from_offer = [&](std::uint8_t role) -> std::optional<std::pair<std::string, std::uint16_t>> {
            if (!offer_) {
                why = "not offered";
                return std::nullopt;
            }
            for (const auto& t : offer_->targets)
                if (t.role == role) return std::pair{t.host, t.port};
            why = std::string("the offer names no ") + (role == 1 ? "owner" : "backup");
            return std::nullopt;
        };
        const std::string& to = hello_.to;
        if (to == "owner") return from_offer(1);
        if (to == "backup") return from_offer(2);
        if (to == "world") {
            if (world_endpoint_.first.empty()) why = "the world's address is not known";
            else return world_endpoint_;
            return std::nullopt;
        }
        if (to == "zone" || (to.empty() && !offer_)) {
            auto z = conn.zone_endpoint();
            if (z.first.empty()) {
                why = "no zone address";
                return std::nullopt;
            }
            return z;
        }
        if (to.empty()) return from_offer(1);
        return host_port(to);
    }

    void finish_hello(const std::string& outcome, bool ok) {
        hello_last_ = outcome;
        if (hello_session_) hello_session_->disconnect();
        hello_session_.reset();
        check(ok, outcome);
        next();
    }

    // The hello's result against its expectation.
    void judge_hello(std::optional<ResumePacket> answer, const std::string& why_none) {
        using E = HelloArgs::Expect;
        std::string got = answer ? describe(*answer) : "no answer (" + why_none + ")";
        bool ok = true;
        switch (hello_.expect) {
        case E::None: break;
        case E::Accepted: ok = answer && answer->kind == 3; break;
        case E::Refused: ok = answer && answer->kind == 4 && (hello_.reason == 0 || answer->reason == hello_.reason); break;
        case E::NoAnswer: ok = !answer; break;
        case E::NotOffered: ok = false; break; // a hello went, so there was something to send
        }
        finish_hello("hello " + std::to_string(hello_attempts_) + " to " + hello_where_ + ": " + got, ok);
    }

    bool resume_step(net::GameConnection& conn, const std::string& cmd, const std::string& rest, Clock::time_point now) {
        if (cmd == "find") {
            find_step(conn, rest, now);
            return true;
        }
        if (cmd == "select-message") {
            // Bit 4 (Hailstorm's W5-4n, the character select's message): the probe's reading (world's caps and what
            // --cap / --nocap asked for) and the client's own must agree.
            const auto w = words_of(rest);
            if (w.size() != 1 || (w[0] != "granted" && w[0] != "not-granted")) {
                check(false, "select-message granted|not-granted, not \"" + rest + "\"");
                next();
                return true;
            }
            const bool want = w[0] == "granted";
            const bool probe = granted_caps_ && (*granted_caps_ & net::kCapSelectMessage) != 0;
            check(probe == want && conn.select_message_granted() == want,
                  std::string("bit 4 ") + (probe ? "granted" : "not granted") + "; " + granted_text() + "; the client: " +
                      (conn.select_message_granted() ? "granted" : "not granted") + " (its hello asked 0x" +
                      hex_text(conn.hello_caps()) + ")");
            next();
            return true;
        }
        if (cmd == "resume" && words_of(rest).size() >= 1 && words_of(rest)[0] == "inject-offer") {
            // An OP_HailstoneResume offer the zone never sent, handed to the client as if it came on the zone stream:
            // held only with bit 3 granted (a stock server's 0x1443 is ignored).
            const auto held = inject_args(rest);
            if (!held) {
                check(false, "resume inject-offer held|ignored, not \"" + rest + "\"");
                next();
                return true;
            }
            const ResumePacket fake = injected_offer();
            injecting_ = true;
            conn.receive_zone_packet_for_test(encode_resume(fake));
            injecting_ = false;
            const bool holds = conn.resume_offer() && conn.resume_offer()->targets == fake.targets;
            check(holds == *held, std::string("an injected offer ") + (holds ? "is held" : "is ignored") + " (bit 3 " +
                                      (conn.resume_granted() ? "granted" : "not granted") + ")");
            next();
            return true;
        }
        if (cmd == "resume" && words_of(rest).size() >= 1 && words_of(rest)[0] == "inject-move") {
            // A planned move (CR4) the zone never sent, handed to the client as if it came on the zone stream: with
            // bit 3 granted and an offer held the client sends the fence on the zone session and resumes at the move's
            // target (here the offer's own owner: a same-host resume on a server without planned moves); without (a
            // stock server) nothing.
            const auto follow = inject_move_args(rest);
            if (!follow) {
                check(false, "resume inject-move followed|ignored, not \"" + rest + "\"");
                next();
                return true;
            }
            const auto moves = conn.resume_moves(), fences = conn.resume_fences(), starts = conn.resume_starts();
            const ResumePacket fake = injected_move(conn.resume_offer());
            injecting_ = true;
            conn.receive_zone_packet_for_test(encode_resume(fake));
            injecting_ = false;
            const bool took = conn.resume_moves() == moves + 1 && conn.resume_fences() == fences + 1 &&
                              conn.resume_moving();
            const bool untouched = conn.resume_moves() == moves && conn.resume_fences() == fences &&
                                   conn.resume_starts() == starts && !conn.resuming();
            if (took) start_fault("inject-move", now);
            check(*follow ? took : untouched,
                  std::string("an injected move ") +
                      (took ? "was followed (fence sent, resuming at " + describe_target(fake.targets.front()) + ")"
                            : untouched ? "was ignored" : "was half taken") +
                      " (bit 3 " + (conn.resume_granted() ? "granted" : "not granted") + ", " +
                      (conn.resume_offer() ? "an offer held" : "no offer held") + ")");
            next();
            return true;
        }
        if (cmd == "resume" && words_of(rest).size() >= 1 && words_of(rest)[0] == "begin-cast") {
            // A cast from GEM, started and left running (CR6's takeover check kills the zone's host while it is under
            // way): checks only that the client is casting it. Whatever is targeted is the cast's target.
            const auto gem = begin_cast_args(rest);
            if (!gem) {
                check(false, "resume begin-cast GEM (1-12), not \"" + rest + "\"");
                next();
                return true;
            }
            const auto& st = conn.spell_state();
            const auto& g = st.gems[static_cast<std::size_t>(*gem - 1)];
            if (g.spell == game::kNoSpell || g.spell == 0) {
                check(false, "gem " + std::to_string(*gem) + " holds no spell");
                next();
                return true;
            }
            if (st.casting.casting() || st.pending > 0 || !st.gem_castable(*gem - 1, net::GameConnection::eq_time())) {
                detail_ = "gem " + std::to_string(*gem) + " not ready (a cast or request under way, or its timers)";
                return true; // waits (the step times out)
            }
            conn.cast_gem(*gem - 1);
            const bool casting = st.casting.casting() && st.casting.spell == g.spell;
            if (casting)
                std::printf("  RESUME: casting %s from gem %d (cast time %u ms)\n", spell_name(conn, g.spell).c_str(), *gem,
                            st.casting.cast_time);
            std::fflush(stdout);
            check(casting, casting ? "casting " + spell_name(conn, g.spell) + " from gem " + std::to_string(*gem)
                                   : "the client did not start a cast of " + spell_name(conn, g.spell) +
                                         " (refused, or an instant cast)");
            next();
            return true;
        }
        if (cmd == "resume" && words_of(rest).size() >= 1 && words_of(rest)[0] == "inject-resync") {
            // An empty resync bracket the zone never sent (CR2): with bit 3 granted the client sweeps every spawn but
            // its own and its eye (they come back with the zone's next records); without it (a stock server) nothing.
            const auto swept = inject_resync_args(rest);
            if (!swept) {
                check(false, "resume inject-resync swept|ignored, not \"" + rest + "\"");
                next();
                return true;
            }
            const auto& w = conn.world();
            const std::size_t before = w.spawns.size();
            const auto [begin, end] = injected_resync();
            injecting_ = true;
            conn.receive_zone_packet_for_test(encode_resume(begin));
            conn.receive_zone_packet_for_test(encode_resume(end));
            injecting_ = false;
            merge_baseline_ = conn.resyncs_closed(); // resume status merged after it judges the zone's next bracket
            const auto& r = conn.last_resync();
            const bool took = r && r->resync_id == kInjectedResyncId && r->closed == net::ResyncClose::End;
            std::size_t others = 0;
            for (const auto& [id, s] : w.spawns)
                if (id != w.player_id && id != w.eye_id) ++others;
            const bool ok = took == *swept && (took ? others == 0 : w.spawns.size() == before);
            check(ok, std::string("an injected empty resync ") + (took ? "was swept: " : "was ignored: ") +
                          std::to_string(before) + " spawns before, " + std::to_string(w.spawns.size()) + " after (bit 3 " +
                          (conn.resume_granted() ? "granted" : "not granted") + ")");
            next();
            return true;
        }
        if (cmd == "resume") {
            const auto a = status_args(rest);
            if (!a) {
                check(false, "resume status [offered|not-offered|granted|not-granted|max-gap MS|offers N|merged|asks N|"
                             "resumed N|banner|takeovers N|cleared cast|nothing], not \"" + rest + "\"");
                next();
                return true;
            }
            using E = StatusArgs::Expect;
            if (phase_ == 0) {
                print_resume_status(conn);
                phase_ = 1;
            }
            resume_sample(conn, now);
            bool done = true, ok = true;
            std::string what;
            switch (a->expect) {
            case E::None: what = "status printed"; break;
            case E::Offered:
                // The zone sent one, and the client holds it (it holds one only with bit 3 granted).
                ok = offer_.has_value() && (!conn.resume_granted() || conn.resume_offer().has_value());
                done = ok; // waits for one (the step times out)
                what = ok ? std::string("offered") + (conn.resume_offer() ? ", the client holds it" : ", the client holds none (bit 3 not granted)")
                          : offer_ ? "offered, but the client holds no offer" : "not offered";
                break;
            case E::NotOffered:
                ok = !offer_ && !conn.resume_offer();
                what = ok ? "not offered" : offer_ ? "offered: " + describe(*offer_) : "the client holds an offer: " + describe(*conn.resume_offer());
                break;
            case E::Granted:
            case E::NotGranted: {
                // The probe's reading (world's caps and what --cap / --nocap asked for) and the client's own must agree.
                const bool want = a->expect == E::Granted;
                ok = resume_granted() == want && conn.resume_granted() == want;
                what = std::string("bit 3 ") + (resume_granted() ? "granted" : "not granted") + "; " + granted_text() +
                       "; the client: " + (conn.resume_granted() ? "granted" : "not granted") + " (its hello asked 0x" +
                       hex_text(conn.hello_caps()) + ")";
                break;
            }
            case E::MaxGap:
                ok = rx_gap_window_ms_ <= a->value;
                what = "longest gap since the last status " + ms_text(rx_gap_window_ms_) + " (at most " + ms_text(a->value) + ")";
                break;
            case E::Merged: {
                // The client's merge (CR2): a bracket closed since the baseline ended by the zone's end, and agrees
                // with it. Waits while none closed since, or one is still open (the step times out).
                const auto& r = conn.last_resync();
                const auto v = merge_verdict(r, conn.resyncs_closed(), merge_baseline_, conn.resync_open());
                ok = v.ok;
                done = v.done;
                what = v.fresh ? describe_merge(*r)
                               : std::string(conn.resync_open() ? "a resync is open"
                                                                : "no resync closed since the last spawn-mark, "
                                                                  "inject-resync or merged step");
                if (done) merge_baseline_ = conn.resyncs_closed();
                break;
            }
            case E::Resumed: {
                // The client's resume engine (CR3): exactly N accepted resumes this connection. Waits while fewer and
                // the client is resuming or a fault is still recent (the step times out).
                const auto n = conn.resumes();
                const auto want = static_cast<std::uint64_t>(a->value);
                ok = n == want;
                done = ok || n > want || (!conn.resuming() && since_fault(now) > 20000);
                what = std::to_string(n) + " resumes accepted (want " + std::to_string(want) + ")" +
                       (conn.last_resume() ? "; the last: " + describe_resume(*conn.last_resume()) : std::string());
                break;
            }
            case E::Banner:
                // The banner (client-resume.md 12) showed since the last fault step.
                ok = banner_seen_;
                what = banner_seen_ ? "the banner showed " + ms_text(banner_after_ms_) + " after " + fault_what_
                                    : "no banner since " + (fault_what_.empty() ? std::string("the start") : fault_what_);
                break;
            case E::Asks:
                // The client-asked resyncs (CR5) this connection: exactly N.
                ok = conn.resync_asks() == static_cast<std::uint64_t>(a->value);
                what = std::to_string(conn.resync_asks()) + " resync requests sent (want " + std::to_string(a->value) +
                       ")" + (conn.last_resync_ask() ? ", the last of reason " + std::to_string(conn.last_resync_ask()) : "");
                break;
            case E::Takeovers: {
                // Resumes accepted with the failover bit (CR6): exactly N. Waits while fewer (a crash takeover the
                // test brings on from outside: the step times out).
                const auto n = conn.resume_takeovers();
                const auto want = static_cast<std::uint64_t>(a->value);
                ok = n == want;
                done = ok || n > want;
                what = std::to_string(n) + " takeovers (want " + std::to_string(want) + ")" +
                       (conn.last_takeover_cleanup() ? "; the last cleared: " + describe_takeover(*conn.last_takeover_cleanup())
                                                     : std::string());
                break;
            }
            case E::Cleared: {
                // The newest takeover's clean-up (CR6): a cast ended (and the client casts nothing now), or nothing.
                const auto& c = conn.last_takeover_cleanup();
                const bool cast = c && c->cast_spell != game::kNoSpell && !conn.spell_state().casting.casting();
                ok = c && (a->value == 1 ? cast : !c->any());
                what = c ? "the last takeover cleared: " + describe_takeover(*c) +
                               (conn.spell_state().casting.casting() ? "; the client is casting now" : "")
                         : std::string("no takeover this connection");
                break;
            }
            case E::Offers:
                ok = offers_.size() >= static_cast<std::size_t>(a->value) && offers_rising();
                done = ok || !offers_rising();
                what = std::to_string(offers_.size()) + " offers, generations " + (offers_rising() ? "rising" : "not rising");
                break;
            }
            detail_ = what;
            if (!done) return true;
            restart_rx_gap(conn);
            check(ok, what);
            next();
        } else if (cmd == "rebind") {
            const auto r = conn.simulate_zone_rebind();
            start_fault("rebind", now);
            check(r.has_value(), r ? "the zone session moved from local port " + std::to_string(r->old_port) + " to " +
                                         std::to_string(r->new_port)
                                   : std::string("no zone session to move (or no new socket)"));
            next();
        } else if (cmd == "silence" || cmd == "blackout") {
            const auto ms = seconds_arg(rest);
            if (!ms) {
                check(false, cmd + " SECONDS, not \"" + rest + "\"");
                next();
                return true;
            }
            const std::chrono::milliseconds d(*ms);
            const bool ok = cmd == "silence" ? conn.simulate_zone_silence(d) : conn.simulate_zone_blackout(d);
            if (cmd == "blackout") blackout_until_ = now + d;
            start_fault(cmd + " " + rest, now);
            check(ok, ok ? "the zone session " + std::string(cmd == "silence" ? "drops what arrives" : "drops everything") +
                               " for " + ms_text(*ms)
                         : std::string("no zone session"));
            next();
        } else if (cmd == "stall") {
            const auto ms = seconds_arg(rest);
            if (!ms) {
                check(false, "stall SECONDS, not \"" + rest + "\"");
                next();
                return true;
            }
            start_fault("stall " + rest, now);
            std::printf("  RESUME: the frame blocks for %lld ms\n", static_cast<long long>(*ms));
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::milliseconds(*ms)); // the session's thread goes on receiving
            check(true, "the frame blocked for " + ms_text(*ms) + "; state " + net::to_string(conn.state()));
            next();
        } else if (cmd == "expect-no-zone-load") {
            std::string names;
            for (const auto& n : zone_load_names_) names += " " + n;
            check(zone_loads_ == 0 && zone_ins_ == 0,
                  std::to_string(zone_loads_) + " zone loads" + (names.empty() ? "" : " (" + names.substr(1) + ")") + ", " +
                      std::to_string(zone_ins_) + " zone-ins since the last check");
            zone_loads_ = zone_ins_ = 0;
            zone_load_names_.clear();
            next();
        } else if (cmd == "spawn-dump") {
            print_spawns(conn, rest);
            check(true, std::to_string(conn.world().spawns.size()) + " spawns dumped");
            next();
        } else if (cmd == "spawn-mark") {
            spawn_mark_.clear();
            for (const auto& [id, s] : conn.world().spawns) spawn_mark_[id] = {s.incarnation, s.name};
            merge_baseline_ = conn.resyncs_closed();
            check(true, std::to_string(spawn_mark_.size()) + " spawns marked");
            next();
        } else if (cmd == "expect-spawns-kept") {
            const auto ignore = spawns_kept_args(rest);
            if (!ignore) {
                check(false, "expect-spawns-kept [ignore NAME|NAME], not \"" + rest + "\"");
                next();
                return true;
            }
            spawns_kept(conn, *ignore);
            next();
        } else if (cmd == "expect-link-death") {
            const auto a = link_death_args(rest);
            if (!a) {
                check(false, "expect-link-death MIN MAX (seconds), not \"" + rest + "\"");
                next();
                return true;
            }
            if (phase_ == 0) {
                if (fault_at_ == Clock::time_point{}) start_fault("expect-link-death", now);
                phase_ = 1;
            }
            detail_ = "still in the zone " + ms_text(since_fault(now)) + " after " + fault_what_;
            // Passes from link_lost(), when the connection ends; times out otherwise.
        } else if (cmd == "hello") {
            hello_step(conn, rest, now);
        } else {
            return false;
        }
        return true;
    }

    std::int64_t since_fault(Clock::time_point now) const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(now - fault_at_).count();
    }

    void hello_step(net::GameConnection& conn, const std::string& rest, Clock::time_point now) {
        if (phase_ == 0) {
            const auto a = hello_args(rest);
            if (!a) {
                check(false, "hello [newest|first|tampered|replay|zero] [to owner|backup|zone|world|HOST:PORT] "
                             "[expect accepted|refused [N]|no-answer|not-offered] [wait S], not \"" + rest + "\"");
                next();
                return;
            }
            hello_ = *a;
            hello_answer_.reset();
            std::string why;
            const auto token = hello_token(why);
            const auto where = token ? hello_target(conn, why) : std::nullopt;
            if (!token || !where) {
                const bool ok = hello_.expect == HelloArgs::Expect::NotOffered && why == "not offered";
                hello_last_ = "no hello sent: " + why;
                check(ok, hello_last_);
                next();
                return;
            }
            hello_where_ = where->first + ":" + std::to_string(where->second);
            // A resume attempt's connect (client-resume.md 3.4): SessionRequest every 250 ms, 2 s to answer.
            net::SessionOptions o;
            o.request_interval = std::chrono::milliseconds(250);
            o.connect_timeout = std::chrono::milliseconds(2000);
            // A blackout covers the attempt from its first SessionRequest on (armed inside connect(), before it sends).
            if (now < blackout_until_)
                o.testing_blackout = std::chrono::duration_cast<std::chrono::milliseconds>(blackout_until_ - now);
            hello_session_ = net::Session::create(o);
            hello_session_->connect(where->first, where->second);
            ResumeHello h;
            h.attempt = ++hello_attempts_;
            if (const auto* me = conn.world().player()) {
                const auto s = game::world_to_server(me->position);
                h.x = s.x;
                h.y = s.y;
                h.z = s.z;
                h.heading = me->heading;
            }
            h.target_id = conn.target();
            h.token = *token;
            last_hello_token_ = *token;
            hello_packet_ = encode_resume_hello(h);
            phase_ = 1;
            return;
        }
        hello_session_->update();
        const auto state = hello_session_->state();
        if (phase_ == 1) {
            if (state == net::SessionState::Disconnected)
                return judge_hello(std::nullopt, "the session did not connect: " + hello_session_->error());
            if (state != net::SessionState::Connected) return;
            hello_session_->send(hello_packet_);
            hello_sent_at_ = now;
            std::printf("  RESUME: hello %u (%zu bytes) sent to %s\n", hello_attempts_, hello_packet_.data.size(),
                        hello_where_.c_str());
            phase_ = 2;
            return;
        }
        // phase 2: the answer, or none within the wait.
        while (auto p = hello_session_->receive()) {
            const auto v = decode_resume(*p);
            if (!v) {
                std::printf("  RESUME: hello session got opcode 0x%04x (%zu bytes)\n", p->opcode, p->data.size());
                continue;
            }
            std::printf("  RESUME: hello session got %s\n", describe(*v).c_str());
            if (v->kind == 3 || v->kind == 4) return judge_hello(*v, "");
        }
        if (hello_session_->state() == net::SessionState::Disconnected)
            return judge_hello(std::nullopt, "the session ended: " + hello_session_->error());
        if (now - hello_sent_at_ >= std::chrono::milliseconds(hello_.wait_ms))
            return judge_hello(std::nullopt, "nothing within " + ms_text(hello_.wait_ms));
    }
    net::AppPacket hello_packet_;

    // spawn-dump [FILE]: every spawn by id with its incarnation; FILE also gets the lines, to compare two probes.
    static void print_spawns(const net::GameConnection& conn, const std::string& file) {
        const auto& w = conn.world();
        std::vector<std::uint32_t> ids;
        for (const auto& [id, s] : w.spawns) ids.push_back(id);
        std::sort(ids.begin(), ids.end());
        std::vector<std::string> lines;
        for (const auto id : ids) {
            const auto& s = w.spawns.at(id);
            const auto at = game::world_to_server(s.position);
            char buf[256];
            std::snprintf(buf, sizeof buf, "%u %s %s inc %llu at %.1f %.1f %.1f hp %u%%%s", id, s.name.c_str(),
                          s.is_corpse ? "corpse" : s.is_npc ? "npc" : "pc", static_cast<unsigned long long>(s.incarnation),
                          static_cast<double>(at.x), static_cast<double>(at.y), static_cast<double>(at.z), s.hp_percent,
                          id == w.player_id ? " (me)" : "");
            lines.emplace_back(buf);
        }
        // The id hash as resync end's (spawn_id_hash: own spawn and corpses included); the one without the own spawn
        // only helps find a server that left it out.
        std::vector<std::uint32_t> others;
        for (const auto id : ids)
            if (id != w.player_id) others.push_back(id);
        char summary[192];
        std::snprintf(summary, sizeof summary, "%zu spawns in %s, id hash %u (own spawn and corpses included; %u without "
                      "the own spawn)", ids.size(), w.zone_short_name.c_str(), spawn_id_hash(ids), spawn_id_hash(others));
        std::printf("  SPAWNS: %s\n", summary);
        for (const auto& l : lines) std::printf("  SPAWN %s\n", l.c_str());
        if (!file.empty()) {
            std::ofstream out(file, std::ios::trunc);
            for (const auto& l : lines) out << l << '\n';
            out << summary << '\n';
            if (!out) std::printf("  SPAWNS: could not write %s\n", file.c_str());
        }
    }

    // expect-spawns-kept: every spawn of the last spawn-mark is here with the same incarnation (its record was never
    // sent again: no zone-in, no resync that replaced it), except those named in `ignore`.
    void spawns_kept(const net::GameConnection& conn, const std::vector<std::string>& ignore) {
        if (spawn_mark_.empty()) {
            check(false, "no spawn-mark before it");
            return;
        }
        const auto ignored = [&](const std::string& name) {
            std::string n = lower(name);
            std::replace(n.begin(), n.end(), ' ', '_');
            return std::any_of(ignore.begin(), ignore.end(), [&](const std::string& i) { return n.find(i) != std::string::npos; });
        };
        int kept = 0, skipped = 0;
        std::string missing, changed, added;
        for (const auto& [id, mark] : spawn_mark_) {
            if (ignored(mark.second)) {
                ++skipped;
                continue;
            }
            const auto it = conn.world().spawns.find(id);
            if (it == conn.world().spawns.end()) missing += " " + std::to_string(id) + " " + mark.second;
            else if (it->second.incarnation != mark.first)
                changed += " " + std::to_string(id) + " " + mark.second + " (" + std::to_string(mark.first) + " -> " +
                           std::to_string(it->second.incarnation) + ")";
            else ++kept;
        }
        for (const auto& [id, s] : conn.world().spawns)
            if (!spawn_mark_.count(id)) added += " " + std::to_string(id) + " " + s.name;
        if (!added.empty()) std::printf("  SPAWNS: new since the mark:%s\n", added.c_str());
        check(missing.empty() && changed.empty(),
              std::to_string(kept) + " kept, " + std::to_string(skipped) + " ignored" +
                  (missing.empty() ? "" : "; gone:" + missing) + (changed.empty() ? "" : "; replaced:" + changed));
    }
