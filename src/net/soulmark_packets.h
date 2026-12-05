#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpSoulmarkInquiry = 0x1256;
inline constexpr std::uint16_t kOpSoulmarkAdd = 0x50f5;
inline constexpr std::uint16_t kOpSoulmarkUpdate = 0x4d38;
inline constexpr std::size_t kSoulmarkLimit = 12;
inline constexpr std::size_t kSoulmarkTextLimit = 250;

enum class SoulmarkCategory : std::uint32_t { None, Praise, Warning };

struct SoulmarkRecord {
    std::string character;
    std::string account;
    std::string author;
    std::string author_account;
    std::string text;
    std::uint32_t timestamp = 0;
    SoulmarkCategory category = SoulmarkCategory::None;

    bool same_identity(const SoulmarkRecord& other) const;
};

bool valid_soulmark_target(std::string_view character, std::string_view account);
bool valid_soulmark_text(std::string_view text);
AppPacket encode_soulmark_inquiry(std::string_view requester, std::string_view character, std::string_view account);
AppPacket encode_soulmark_add(std::string_view requester, std::string_view character, std::string_view account,
                             SoulmarkCategory category, std::string_view text);
AppPacket encode_soulmark_update(std::string_view requester, std::span<const SoulmarkRecord> records);
std::optional<std::vector<SoulmarkRecord>> decode_soulmark_list(const AppPacket& p);

} // namespace hailstone::net
