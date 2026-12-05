#include "net/petition_packets.h"

#include <limits>

#include "net/packet_io.h"

namespace hailstone::net {

namespace {

constexpr std::size_t kCheckoutSize = 2220;
constexpr std::size_t kUnavailableOffset = 160;
constexpr std::size_t kGuideNoteOffset = 1196;

} // namespace

std::optional<std::string> decode_petition_reminder(const AppPacket& packet) {
    if (packet.opcode != kOpPetitionReminder || packet.data.empty() || packet.data.size() > kPetitionTextSize)
        return std::nullopt;
    return detail::decode_with(packet, [](ByteReader& reader) { return reader.cstring(); });
}

std::optional<PetitionCheckoutResult> decode_petition_checkout(const AppPacket& packet) {
    if (packet.opcode != kOpPetitionCheckout || (packet.data.size() != 4 && packet.data.size() != kCheckoutSize))
        return std::nullopt;
    return detail::decode_with(packet, [&](ByteReader& reader) {
        PetitionDetails row;
        row.number = reader.le<std::uint32_t>();
        if (row.number == std::numeric_limits<std::uint32_t>::max()) return PetitionCheckoutResult{};
        if (!row.number || packet.data.size() != kCheckoutSize) throw std::out_of_range("petition checkout");
        row.urgency = reader.le<std::uint32_t>();
        row.account = reader.fixed_string(32);
        row.guide = reader.fixed_string(32);
        reader.skip(4); // Zone id.
        row.character = reader.fixed_string(64);
        reader.skip(20); // Level, class, race, reserved, and checkout count.
        row.unavailable = reader.le<std::uint32_t>();
        row.sent_at = reader.le<std::uint32_t>();
        reader.skip(4);
        row.text = reader.fixed_string(kPetitionTextSize);
        row.guide_note = reader.fixed_string(kPetitionTextSize);
        if (row.urgency > 2 || row.account.empty() || row.character.empty() ||
            row.unavailable > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
            throw std::out_of_range("petition details");
        return PetitionCheckoutResult{std::move(row)};
    });
}

std::optional<AppPacket> encode_petition_action(PetitionAction action, std::uint32_t number, std::uint32_t urgency,
                                                std::uint32_t unavailable, std::string_view note) {
    if (number == 0 || number == std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
    std::uint16_t opcode = 0;
    bool includes_note = false;
    switch (action) {
    case PetitionAction::Checkout: opcode = kOpPetitionCheckout; break;
    case PetitionAction::CheckIn: opcode = kOpPetitionCheckIn; includes_note = true; break;
    case PetitionAction::Uncheckout: opcode = kOpPetitionUncheckout; break;
    case PetitionAction::Delete: opcode = kOpPetitionDelete; break;
    case PetitionAction::Resolve: opcode = kOpPetitionResolve; break;
    case PetitionAction::LogBug: opcode = kOpPetitionBug; includes_note = true; break;
    case PetitionAction::LogFeedback: opcode = kOpPetitionFeedback; includes_note = true; break;
    case PetitionAction::LogGuideEvent: opcode = kOpPetitionGuide; includes_note = true; break;
    }
    if (!opcode) return std::nullopt;
    ByteWriter writer;
    writer.le(number);
    if (includes_note) {
        if (urgency > 2 || unavailable > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) ||
            note.size() >= kPetitionTextSize || note.find('\0') != std::string_view::npos)
            return std::nullopt;
        writer.le(urgency);
        writer.zeros(kUnavailableOffset - 8);
        writer.le(unavailable);
        writer.zeros(kGuideNoteOffset - kUnavailableOffset - 4);
        writer.fixed_string(note, kPetitionTextSize);
    }
    return AppPacket(opcode, writer.take());
}

} // namespace hailstone::net
