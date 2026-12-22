#pragma once

// Zone → client notices about the player and nearby spawns, in EQEmu's layouts (the RoF2 translator passes most of
// these through; noted per packet), and the answers to the server's offers. The original's handlers are not
// decoded; GameConnection mirrors what each one changes.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "net/opcodes.h"
#include "net/packet.h"

namespace hailstone::net {

// OP_Stun (RoF2 Stun_Struct, 8 bytes): u32 duration (ms), then a byte the case @0x4c7093 hands StunMe as its last
// argument (the lean: the turn rate set to 32), then two EQEmu fills (163, 67). EQEmu sends the lean byte 0.
struct Stun {
    std::uint32_t duration_ms = 0;
    bool lean = false;
};
std::optional<Stun> decode_stun(const AppPacket& p);

// OP_ItemRecastDelay (12 bytes, ItemRecastDelay_Struct): u32 delay (s), u32 recast type, bool
// ignore_casting_requirement (the case @0x4c70e8 reads its byte at +8).
struct ItemRecastDelay {
    std::uint32_t delay_s = 0, type = 0;
    bool ignore_casting = false;
};
std::optional<ItemRecastDelay> decode_item_recast_delay(const AppPacket& p);
AppPacket encode(const ItemRecastDelay& v); // server direction (the headless box's catch-up, tests)

// OP_Charm (12 bytes, Charm_Struct): u32 owner, u32 pet, u32 command (1 the charm lands, 0 it breaks).
struct Charm {
    std::uint32_t owner = 0, pet = 0;
    bool on = false;
};
std::optional<Charm> decode_charm(const AppPacket& p);

// OP_Untargetable (8 bytes, Untargetable_Struct): u32 spawn, u32 targetable (0 not).
struct Untargetable {
    std::uint32_t spawn = 0;
    bool targetable = true;
};
std::optional<Untargetable> decode_untargetable(const AppPacket& p);

// OP_YellForHelp (4 bytes): the yeller's spawn id.
std::optional<std::uint32_t> decode_yell_for_help(const AppPacket& p);

// OP_Weblink (EQEmu's Weblink_Struct, SendWebLink): the address, NUL-terminated; the case @0x4c5b5d takes it as a C
// string. Bytes after the NUL are ignored; none at all ends the address at the packet's end; an empty one is nullopt.
std::optional<std::string> decode_weblink(const AppPacket& p);

// OP_Marquee (EQEmu's ClientMarqueeMessage_Struct, zone → client, 0x502e): six u32 and the text, NUL-terminated, at
// byte 24. The original's case @0x4cb7f7 hands them to CTextOverlay::DisplayText (game/text_overlay.h) as the colour,
// the priority, the alpha, the fade-in, the fade-out and the hold: EQEmu's first three fields are its type, unk04 and
// priority. Only a debug log is written; nothing goes to chat.
struct Marquee {
    std::int32_t colour = 0, priority = 0, alpha = 0;
    std::uint32_t fade_in_ms = 0, fade_out_ms = 0, hold_ms = 0;
    std::string text;
};
std::optional<Marquee> decode_marquee(const AppPacket& p);
AppPacket encode(const Marquee& v); // server direction, for tests

// OP_CameraEffect (8 bytes, EQEmu's Camera_Struct, 0x127f): u32 duration (ms), f32 intensity. The case @0x4c6f73
// sets the camera shake (game/camera_shake.h).
struct CameraEffect {
    std::uint32_t duration_ms = 0;
    float intensity = 0.0f;
};
std::optional<CameraEffect> decode_camera_effect(const AppPacket& p);
AppPacket encode(const CameraEffect& v); // server direction, for tests

// OP_DisciplineUpdate (RoF2 Disciplines_Struct): 300 × u32 spell ids (0 empty).
std::optional<std::vector<std::uint32_t>> decode_disciplines(const AppPacket& p);

// OP_Translocate (92 bytes, Translocate_Struct, not translated): u32 zone, u32 spell, u32, char[64] caster, f32 y,
// x, z, u32 complete. The client answers by echoing the offer with complete 1 (go) or 0.
struct Translocate {
    std::uint32_t zone = 0, spell = 0;
    std::string caster;
};
std::optional<Translocate> decode_translocate(const AppPacket& p);
AppPacket answer_translocate(const AppPacket& offer, bool go);

// OP_RezzRequest (236 bytes, RoF2 Resurrect_Struct): u32, u16 zone, u16 instance, f32 y, x, z, u32, char[64] us,
// u32, char[64] rezzer, u32 spell, char[64] corpse, u32 action, 2 × u32. OP_RezzAnswer echoes it with action 1
// (accept) or 0.
struct RezzRequest {
    std::uint32_t zone = 0, spell = 0;
    std::uint16_t instance = 0; // +6: with `zone`, the dword ConfirmationDialog_HandleResponse compares (+4)
    std::string your_name;      // +0x18: the character offered the resurrection (EQEmu: the corpse's owner)
    std::string rezzer, corpse;
};
std::optional<RezzRequest> decode_rezz_request(const AppPacket& p);
AppPacket answer_rezz(const AppPacket& offer, bool accept);

// OP_SharedTaskInvite (136 bytes, SharedTaskInvite_Struct): i32, i32 invitation id, char[64] task, char[64]
// inviter; OP_SharedTaskInviteResponse (12 bytes): i32 0, i32 the id, i8 accepted, 3.
struct SharedTaskInvite {
    std::int32_t invite_id = 0;
    std::string task, inviter;
};
std::optional<SharedTaskInvite> decode_shared_task_invite(const AppPacket& p);
AppPacket encode_shared_task_invite_response(std::int32_t invite_id, bool accepted);

// OP_GroupRoles (148 bytes, GroupRole_Struct): char[64] member, char[64] leader, 3 × u32, u32 role, u8 on.
struct GroupRole {
    std::string member, leader;
    std::int32_t role = 0;
    std::uint8_t on = 0;
};
std::optional<GroupRole> decode_group_role(const AppPacket& p);
// Send_OP_GroupRoles @0x525d30 (C→Z): the member, our name, +0x80 and +0x84 unset by the original (zero here), +0x88
// the group's id (CGroupBase m_id; the client does not know EQEmu's, 0 here), the role, the on byte, 3 bytes unset.
AppPacket encode_group_role(const GroupRole& v, std::uint32_t group_id = 0);

// EQEmu's live guild roster changes (zone/guild.cpp EntityList::SendGuildMember*), u32 guild first:
// OP_GuildMemberAdd (104 B: 3 × u32, level, class, rank, show, zone, last on, char[64] name), OP_GuildMemberDelete
// (char[64]), OP_GuildMemberLevel (char[64], level), OP_GuildMemberPublicNote (char[64], char[256]), the rank
// (OP_SetGuildRank and OP_GuildMemberRankAltBanker share 0x0b9c: rank, char[64], u32 alt << 1 | banker, offline),
// OP_GuildMemberRename (char[64] old name, char[64] new name).
struct GuildRosterChange {
    enum Kind { Add, Delete, Level, Note, Rank, Rename } kind = Add;
    std::uint32_t guild_id = 0;
    std::string name, note, new_name;
    std::uint32_t level = 0, class_ = 0, rank = 0, zone_id = 0, last_on = 0;
    bool alt = false, banker = false;
};
std::optional<GuildRosterChange> decode_guild_roster_change(const AppPacket& p);

// OP_Begging (20 bytes, BeggingResponse_Struct): 3 × u32, u32 result (0 fail, 1 platinum, 2 gold, 3 silver, 4
// copper), u32 amount. OP_PickPocket (sPickPocket_Struct): u32 to, u32 from, u32 skill, u32 type (1..4 platinum ..
// copper), u32 coin, char[64] item. Both add coin without a coin update.
struct CoinFind {
    std::uint32_t kind = 0, amount = 0;
};
std::optional<CoinFind> decode_begging(const AppPacket& p);
std::optional<CoinFind> decode_pick_pocket(const AppPacket& p);

// OP_Bind_Wound (RoF2 BindWound_Struct, 8 bytes): u16 target, u16, u16 type (3 start, 1 done, 4 target dead, 5 it
// left the zone, 7 no bandage), u16.
std::optional<std::uint16_t> decode_bind_wound(const AppPacket& p);

inline constexpr std::uint16_t kOpFirstUseCatalog = 0x42c4, kOpFirstUseDisplay = 0x05a8;
inline constexpr std::uint16_t kOpServerWindow = 0x18d3, kOpWindowVisibility = 0x5bd2;
inline constexpr std::uint16_t kOpPollList = 0x7a4d, kOpPvpPrompt = 0x3588, kOpTestCopySimulation = 0x1ff4;
inline constexpr std::uint16_t kOpPollCatalog = 0x15e2, kOpPollUpdate = 0x39bb, kOpPollEligibility = 0x7497;

struct FirstUseAlert {
    std::uint32_t id = 0;
    std::string text;
    std::int32_t string_id = -1;
};
std::optional<std::vector<FirstUseAlert>> decode_first_use_catalog(const AppPacket& p);
std::optional<std::uint32_t> decode_first_use_alert_id(const AppPacket& p);

enum class WindowVisibility { Show, Hide, Toggle };
struct ServerWindowRequest {
    std::string_view window; // a canonical stock window from the packet allowlist
    WindowVisibility visibility = WindowVisibility::Show;
};
std::optional<ServerWindowRequest> decode_server_window_request(const AppPacket& p);

struct PollList {
    std::uint32_t selected_id = 0; // zero requests all eligible polls
    std::string heading;
};
std::optional<PollList> decode_poll_list(const AppPacket& p);

struct PollSummary {
    std::uint32_t id = 0;
    std::string title;
    bool open = false;
    bool listed = false;
};
std::optional<std::vector<PollSummary>> decode_poll_catalog(const AppPacket& p);
std::optional<std::vector<std::uint32_t>> decode_poll_eligibility(const AppPacket& p);

} // namespace hailstone::net
