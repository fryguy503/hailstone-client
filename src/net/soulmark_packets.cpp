#include "net/soulmark_packets.h"

#include <algorithm>

#include "net/packet_io.h"

namespace hailstone::net {

namespace {

constexpr std::size_t kNameSize = 64;
constexpr std::size_t kAccountSize = 32;
constexpr std::size_t kTextSize = 256;
constexpr std::size_t kRecordSize = 456;
constexpr std::size_t kListSize = kNameSize + kSoulmarkLimit * kRecordSize;

bool valid_field(std::string_view field, std::size_t size) {
    return !field.empty() && field.size() < size && field.find_first_not_of(' ') != std::string_view::npos &&
           std::ranges::none_of(field, [](unsigned char ch) { return ch < 32 || ch == 127; });
}

std::string read_string(ByteReader& r, std::size_t size) {
    auto value = r.fixed_string(size);
    if (value.size() == size) throw std::out_of_range("unterminated soulmark field");
    return value;
}

void write_record(ByteWriter& w, std::string_view character, std::string_view account, std::string_view author,
                  std::string_view author_account, std::uint32_t timestamp, SoulmarkCategory category,
                  std::string_view text) {
    w.fixed_string(character, kNameSize);
    w.fixed_string(account, kAccountSize);
    w.fixed_string(author, kNameSize);
    w.fixed_string(author_account, kAccountSize);
    w.le(timestamp);
    w.le(static_cast<std::uint32_t>(category));
    w.fixed_string(text, kTextSize);
}

} // namespace

bool SoulmarkRecord::same_identity(const SoulmarkRecord& other) const {
    return character == other.character && account == other.account && author == other.author &&
           author_account == other.author_account && timestamp == other.timestamp;
}

bool valid_soulmark_target(std::string_view character, std::string_view account) {
    return valid_field(character, kNameSize) && valid_field(account, kAccountSize);
}

bool valid_soulmark_text(std::string_view text) {
    return valid_field(text, kSoulmarkTextLimit + 1) && text.find_first_of("<>&") == std::string_view::npos &&
           text.find("\xef\xbf\xbd") == std::string_view::npos;
}

AppPacket encode_soulmark_inquiry(std::string_view requester, std::string_view character, std::string_view account) {
    ByteWriter w;
    w.fixed_string(requester, kNameSize);
    w.zeros(32);
    w.fixed_string(character, kNameSize);
    w.fixed_string(account, kAccountSize);
    return AppPacket(kOpSoulmarkInquiry, w.take());
}

AppPacket encode_soulmark_add(std::string_view requester, std::string_view character, std::string_view account,
                             SoulmarkCategory category, std::string_view text) {
    ByteWriter w;
    write_record(w, character, account, requester, {}, 0, category, text);
    return AppPacket(kOpSoulmarkAdd, w.take());
}

AppPacket encode_soulmark_update(std::string_view requester, std::span<const SoulmarkRecord> records) {
    ByteWriter w;
    w.reserve(kListSize);
    w.fixed_string(requester, kNameSize);
    for (const auto& record : records.first(std::min(records.size(), kSoulmarkLimit))) {
        write_record(w, record.character, record.account, record.author, record.author_account, record.timestamp,
                     record.category, record.text);
    }
    w.zeros(kListSize - w.size());
    return AppPacket(kOpSoulmarkUpdate, w.take());
}

std::optional<std::vector<SoulmarkRecord>> decode_soulmark_list(const AppPacket& p) {
    if (p.opcode != kOpSoulmarkInquiry || p.data.size() != kListSize) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        r.skip(kNameSize);
        std::vector<SoulmarkRecord> result;
        bool reached_empty = false;
        for (std::size_t i = 0; i < kSoulmarkLimit; ++i) {
            SoulmarkRecord record;
            record.character = read_string(r, kNameSize);
            record.account = read_string(r, kAccountSize);
            record.author = read_string(r, kNameSize);
            record.author_account = read_string(r, kAccountSize);
            record.timestamp = r.le<std::uint32_t>();
            record.category = static_cast<SoulmarkCategory>(r.le<std::uint32_t>());
            record.text = read_string(r, kTextSize);
            if (record.character.empty() && record.category == SoulmarkCategory::None) {
                reached_empty = true;
                continue;
            }
            if (reached_empty || !valid_soulmark_target(record.character, record.account) || record.timestamp == 0 ||
                (record.category != SoulmarkCategory::Praise && record.category != SoulmarkCategory::Warning))
                throw std::out_of_range("invalid soulmark record");
            result.push_back(std::move(record));
        }
        return result;
    });
}

} // namespace hailstone::net
