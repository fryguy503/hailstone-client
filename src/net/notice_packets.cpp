#include "net/notice_packets.h"

#include <algorithm>
#include <array>
#include <cctype>

#include "core/byte_io.h"
#include "net/packet_io.h"

namespace hailstone::net {

using detail::decode_with;

namespace {

std::string field(ByteReader& r, std::size_t n) { return r.fixed_string(n); }

// The offer echoed with a u32 flag at `at`.
AppPacket echo(const AppPacket& offer, std::size_t at, bool yes, Op op) {
    AppPacket a = offer;
    a.opcode = to_wire(op);
    if (a.data.size() >= at + 4) {
        a.data[at] = std::byte{static_cast<unsigned char>(yes ? 1 : 0)};
        a.data[at + 1] = a.data[at + 2] = a.data[at + 3] = std::byte{0};
    }
    return a;
}

} // namespace

std::optional<Stun> decode_stun(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        Stun s;
        s.duration_ms = r.le<std::uint32_t>();
        if (r.remaining() >= 1) s.lean = r.le<std::uint8_t>() != 0;
        return s;
    });
}

std::optional<ItemRecastDelay> decode_item_recast_delay(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        ItemRecastDelay v;
        v.delay_s = r.le<std::uint32_t>();
        v.type = r.le<std::uint32_t>();
        if (r.remaining() >= 1) v.ignore_casting = r.le<std::uint8_t>() != 0;
        return v;
    });
}

AppPacket encode(const ItemRecastDelay& v) {
    ByteWriter w;
    w.le(v.delay_s);
    w.le(v.type);
    w.le<std::uint8_t>(v.ignore_casting ? 1 : 0);
    w.zeros(3);
    return make_packet(Op::ItemRecastDelay, std::move(w));
}

std::optional<Charm> decode_charm(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        Charm v;
        v.owner = r.le<std::uint32_t>();
        v.pet = r.le<std::uint32_t>();
        v.on = r.le<std::uint32_t>() == 1;
        return v;
    });
}

std::optional<Untargetable> decode_untargetable(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        Untargetable v;
        v.spawn = r.le<std::uint32_t>();
        v.targetable = r.le<std::uint32_t>() != 0;
        return v;
    });
}

std::optional<std::uint32_t> decode_yell_for_help(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) { return r.le<std::uint32_t>(); });
}

std::optional<std::string> decode_weblink(const AppPacket& p) {
    std::string url;
    for (std::byte b : p.data) {
        if (b == std::byte{0}) break;
        url.push_back(static_cast<char>(b));
    }
    if (url.empty()) return std::nullopt;
    return url;
}

std::optional<Marquee> decode_marquee(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        Marquee v;
        v.colour = static_cast<std::int32_t>(r.le<std::uint32_t>());
        v.priority = static_cast<std::int32_t>(r.le<std::uint32_t>());
        v.alpha = static_cast<std::int32_t>(r.le<std::uint32_t>());
        v.fade_in_ms = r.le<std::uint32_t>();
        v.fade_out_ms = r.le<std::uint32_t>();
        v.hold_ms = r.le<std::uint32_t>();
        v.text = r.cstring();
        return v;
    });
}

AppPacket encode(const Marquee& v) {
    ByteWriter w;
    w.le(static_cast<std::uint32_t>(v.colour));
    w.le(static_cast<std::uint32_t>(v.priority));
    w.le(static_cast<std::uint32_t>(v.alpha));
    w.le(v.fade_in_ms);
    w.le(v.fade_out_ms);
    w.le(v.hold_ms);
    detail::write_cstring(w, v.text);
    return make_packet(Op::Marquee, std::move(w));
}

std::optional<CameraEffect> decode_camera_effect(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        CameraEffect v;
        v.duration_ms = r.le<std::uint32_t>();
        v.intensity = r.f32();
        return v;
    });
}

AppPacket encode(const CameraEffect& v) {
    ByteWriter w;
    w.le(v.duration_ms);
    w.f32(v.intensity);
    return make_packet(Op::CameraEffect, std::move(w));
}

std::optional<std::vector<std::uint32_t>> decode_disciplines(const AppPacket& p) {
    if (p.data.size() < 4) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        std::vector<std::uint32_t> v;
        while (r.remaining() >= 4) v.push_back(r.le<std::uint32_t>());
        return v;
    });
}

std::optional<Translocate> decode_translocate(const AppPacket& p) {
    if (p.data.size() < 92) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        Translocate v;
        v.zone = r.le<std::uint32_t>();
        v.spell = r.le<std::uint32_t>();
        r.skip(4);
        v.caster = field(r, 64);
        return v;
    });
}

AppPacket answer_translocate(const AppPacket& offer, bool go) { return echo(offer, 88, go, Op::Translocate); }

std::optional<RezzRequest> decode_rezz_request(const AppPacket& p) {
    if (p.data.size() < 236) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        RezzRequest v;
        r.skip(4);
        v.zone = r.le<std::uint16_t>();
        v.instance = r.le<std::uint16_t>();
        r.skip(12 + 4);
        v.your_name = field(r, 64);
        r.skip(4);
        v.rezzer = field(r, 64);
        v.spell = r.le<std::uint32_t>();
        v.corpse = field(r, 64);
        return v;
    });
}

AppPacket answer_rezz(const AppPacket& offer, bool accept) { return echo(offer, 224, accept, Op::RezzAnswer); }

std::optional<SharedTaskInvite> decode_shared_task_invite(const AppPacket& p) {
    if (p.data.size() < 136) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        SharedTaskInvite v;
        r.skip(4);
        v.invite_id = r.le<std::int32_t>();
        v.task = field(r, 64);
        v.inviter = field(r, 64);
        return v;
    });
}

AppPacket encode_shared_task_invite_response(std::int32_t invite_id, bool accepted) {
    ByteWriter w;
    w.le<std::int32_t>(0);
    w.le(invite_id);
    w.le<std::uint8_t>(accepted ? 1 : 0);
    w.zeros(3);
    return make_packet(Op::SharedTaskInviteResponse, std::move(w));
}

AppPacket encode_group_role(const GroupRole& v, std::uint32_t group_id) {
    ByteWriter w;
    w.fixed_string(std::string_view(v.member).substr(0, 63), 64);
    w.fixed_string(std::string_view(v.leader).substr(0, 63), 64);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(0);
    w.le(group_id);
    w.le(v.role);
    w.le(v.on);
    w.zeros(3);
    return make_packet(Op::GroupRoles, std::move(w));
}

std::optional<GroupRole> decode_group_role(const AppPacket& p) {
    if (p.data.size() < 0x91) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        GroupRole v;
        v.member = field(r, 64);
        v.leader = field(r, 64);
        r.skip(12);
        v.role = r.le<std::int32_t>();
        v.on = r.le<std::uint8_t>();
        return v;
    });
}

std::optional<GuildRosterChange> decode_guild_roster_change(const AppPacket& p) {
    Op op = from_wire(p.opcode);
    return decode_with(p, [&](ByteReader& r) {
        GuildRosterChange v;
        v.guild_id = r.le<std::uint32_t>();
        switch (op) {
        case Op::GuildMemberAdd:
            v.kind = GuildRosterChange::Add;
            r.skip(12);
            v.level = r.le<std::uint32_t>();
            v.class_ = r.le<std::uint32_t>();
            v.rank = r.le<std::uint32_t>();
            r.skip(4);
            v.zone_id = r.le<std::uint32_t>();
            v.last_on = r.le<std::uint32_t>();
            v.name = field(r, 64);
            break;
        case Op::GuildMemberDelete:
            v.kind = GuildRosterChange::Delete;
            v.name = field(r, 64);
            break;
        case Op::GuildMemberLevel:
            v.kind = GuildRosterChange::Level;
            v.name = field(r, 64);
            v.level = r.le<std::uint32_t>();
            break;
        case Op::GuildMemberPublicNote:
            v.kind = GuildRosterChange::Note;
            v.name = field(r, 64);
            v.note = r.fixed_string(std::min<std::size_t>(256, r.remaining()));
            break;
        case Op::GuildMemberRename:
            v.kind = GuildRosterChange::Rename;
            v.name = field(r, 64);
            v.new_name = field(r, 64);
            break;
        default: { // SetGuildRank / GuildMemberRankAltBanker (one wire value)
            v.kind = GuildRosterChange::Rank;
            v.rank = r.le<std::uint32_t>();
            v.name = field(r, 64);
            std::uint32_t flags = r.le<std::uint32_t>();
            v.alt = (flags & 2) != 0;
            v.banker = (flags & 1) != 0;
            break;
        }
        }
        return v;
    });
}

std::optional<CoinFind> decode_begging(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        r.skip(12);
        CoinFind v;
        v.kind = r.le<std::uint32_t>();
        v.amount = r.le<std::uint32_t>();
        return v;
    });
}

std::optional<CoinFind> decode_pick_pocket(const AppPacket& p) { return decode_begging(p); } // the same offsets

std::optional<std::uint16_t> decode_bind_wound(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        r.skip(4);
        return r.le<std::uint16_t>();
    });
}

std::optional<std::vector<FirstUseAlert>> decode_first_use_catalog(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        auto count = [&](std::size_t minimum) {
            const auto n = r.le<std::uint32_t>();
            if (n > r.remaining() / minimum || n > 2048) throw std::length_error("first-use alert count");
            return n;
        };
        const auto n = count(45);
        std::vector<FirstUseAlert> alerts;
        alerts.reserve(n);
        for (std::uint32_t i = 0; i < n; ++i) {
            FirstUseAlert alert;
            alert.id = r.le<std::uint32_t>();
            const std::string key = r.cstring();
            r.skip(22);
            alert.text = r.cstring();
            r.skip(13);
            alert.string_id = r.le<std::int32_t>();
            if (key.size() > 199 || alert.text.size() > 201) throw std::length_error("first-use alert text");
            alerts.push_back(std::move(alert));
        }
        // Optional index of alert relationships. Direct display requests use the table above.
        if (!r.empty()) {
            const auto groups = count(8);
            for (std::uint32_t group = 0; group < groups; ++group) {
                r.skip(4);
                const auto entries = count(8);
                for (std::uint32_t entry = 0; entry < entries; ++entry) {
                    r.skip(4);
                    r.skip(4 * count(4));
                }
            }
        }
        if (!r.empty()) throw std::length_error("first-use alert trailing data");
        return alerts;
    });
}

std::optional<std::uint32_t> decode_first_use_alert_id(const AppPacket& p) {
    if (p.data.size() != 4) return std::nullopt;
    return decode_with(p, [](ByteReader& r) { return r.le<std::uint32_t>(); });
}

std::optional<ServerWindowRequest> decode_server_window_request(const AppPacket& p) {
    // Preserve the stock numeric order. Empty entries are windows without a safe local mapping.
    static constexpr std::array<std::string_view, 20> windows{
        "", "", "HotButtonWnd", "CastSpellWnd", "SpellBookWnd", "BuffWindow", "ShortDurationBuffWindow",
        "PlayerWindow", "TargetWindow", "GroupWindow", "", "InventoryWindow", "", "CombatAbilityWnd",
        "ActionsWindow", "CompassWindow", "TaskTemplateSelectWnd", "HotButtonWnd2", "HotButtonWnd3", "HotButtonWnd4",
    };
    static constexpr std::array<std::string_view, 5> named_windows{
        "MapViewWnd", "FindLocationWnd", "ZoneGuideWnd", "ZonePathWnd", "TaskWnd",
    };
    std::uint32_t type;
    auto read_name = [](std::span<const std::byte> field) -> std::string_view {
        const auto end = std::ranges::find(field, std::byte{0});
        if (end == field.end()) return {};
        return {reinterpret_cast<const char*>(field.data()), static_cast<std::size_t>(end - field.begin())};
    };
    std::string_view name;
    std::uint32_t action = 0;
    ByteReader r(p.data);
    if (p.opcode == kOpServerWindow && p.data.size() == 136) {
        type = r.le<std::uint32_t>();
        if (type == 0xffffffffu) {
            name = read_name(r.bytes(128));
        }
    } else if (p.opcode == kOpWindowVisibility && p.data.size() >= 12 && p.data.size() <= 140) {
        r.skip(4);
        type = r.le<std::uint32_t>();
        action = r.le<std::uint32_t>();
        if (type == 0) {
            name = read_name(r.bytes(r.remaining()));
        }
    } else return std::nullopt;
    if (action > static_cast<std::uint32_t>(WindowVisibility::Toggle)) return std::nullopt;
    const auto visibility = static_cast<WindowVisibility>(action);
    if (name.empty()) {
        if (p.opcode == kOpServerWindow && type == 16) return std::nullopt;
        if (type >= windows.size() || windows[type].empty()) return std::nullopt;
        return ServerWindowRequest{windows[type], visibility};
    }
    auto matches = [&name](std::string_view window) {
        return !window.empty() && std::ranges::equal(name, window, [](unsigned char a, unsigned char b) {
            return std::tolower(a) == std::tolower(b);
        });
    };
    const auto numeric = std::ranges::find_if(windows, matches);
    if (numeric != windows.end()) return ServerWindowRequest{*numeric, visibility};
    const auto named = std::ranges::find_if(named_windows, matches);
    if (named != named_windows.end()) return ServerWindowRequest{*named, visibility};
    return std::nullopt;
}

std::optional<PollList> decode_poll_list(const AppPacket& p) {
    if (p.data.size() > 4101) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        PollList poll;
        poll.selected_id = r.le<std::uint32_t>();
        poll.heading = r.cstring();
        if (!r.empty()) throw std::length_error("poll list trailing data");
        return poll;
    });
}

std::optional<std::vector<PollSummary>> decode_poll_catalog(const AppPacket& p) {
    return decode_with(p, [&](ByteReader& r) {
        const auto count = r.le<std::uint16_t>();
        if (count > 1024 || count > r.remaining() / 40 || (p.opcode == kOpPollUpdate && count > 1))
            throw std::length_error("poll catalog count");
        std::vector<PollSummary> polls;
        polls.reserve(count);
        for (std::uint16_t i = 0; i < count; ++i) {
            PollSummary poll;
            poll.id = r.le<std::uint32_t>();
            r.skip(8);
            poll.title = r.cstring();
            r.skip(8);
            poll.open = r.le<std::uint32_t>() == 2;
            r.skip(4);
            const auto choices = r.le<std::uint32_t>();
            if (choices > 1024 || choices > r.remaining() / 8 || poll.title.size() > 512)
                throw std::length_error("poll catalog entry");
            r.skip(8 * choices);
            r.skip(4);
            (void)r.cstring(); // supplementary text
            r.skip(1);
            poll.listed = r.le<std::uint8_t>() != 0;
            polls.push_back(std::move(poll));
        }
        if (!r.empty()) throw std::length_error("poll catalog trailing data");
        return polls;
    });
}

std::optional<std::vector<std::uint32_t>> decode_poll_eligibility(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        const auto count = r.le<std::uint32_t>();
        if (count > 4096 || r.remaining() != 5 * count) throw std::length_error("poll eligibility count");
        std::vector<std::uint32_t> ids;
        ids.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto id = r.le<std::uint32_t>();
            if (r.le<std::uint8_t>() != 0) ids.push_back(id);
        }
        return ids;
    });
}

} // namespace hailstone::net
