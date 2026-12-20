#include "net/select_message_packets.h"

#include <string_view>

#include "core/byte_io.h"
#include "net/packet_io.h"

namespace hailstone::net {

using detail::decode_with;

namespace {

// The length of the well-formed UTF-8 character at s[i] (no overlong form, no surrogate, nothing past U+10FFFF), or 0.
std::size_t utf8_char(std::string_view s, std::size_t i) {
    const auto c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) return 1;
    std::size_t more = 0;
    std::uint32_t cp = 0;
    if (c >= 0xc2 && c <= 0xdf) { more = 1; cp = c & 0x1fu; }
    else if (c >= 0xe0 && c <= 0xef) { more = 2; cp = c & 0x0fu; }
    else if (c >= 0xf0 && c <= 0xf4) { more = 3; cp = c & 0x07u; }
    else return 0;
    if (s.size() - i <= more) return 0;
    for (std::size_t k = 1; k <= more; ++k) {
        const auto d = static_cast<unsigned char>(s[i + k]);
        if ((d & 0xc0u) != 0x80u) return 0;
        cp = (cp << 6) | (d & 0x3fu);
    }
    if ((more == 2 && cp < 0x800) || (more == 3 && (cp < 0x10000 || cp > 0x10ffff)) || (cp >= 0xd800 && cp <= 0xdfff))
        return 0;
    return more + 1;
}

// The text as the character select shows it: what is not well-formed UTF-8 becomes '?', a C0 control character or
// DEL a space (a NUL too: the text is not NUL-terminated), and it ends at kSelectMessageTextMax bytes.
std::string shown_text(std::string_view s) {
    std::string out;
    out.reserve(s.size() < kSelectMessageTextMax ? s.size() : kSelectMessageTextMax);
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t n = utf8_char(s, i);
        const std::size_t room = kSelectMessageTextMax - out.size();
        if (n == 0) {
            if (room < 1) break;
            out.push_back('?');
            ++i;
            continue;
        }
        if (n > room) break;
        if (n == 1) {
            const auto c = static_cast<unsigned char>(s[i]);
            out.push_back(c < 0x20 || c == 0x7f ? ' ' : s[i]);
        } else {
            out.append(s.substr(i, n));
        }
        i += n;
    }
    return out;
}

} // namespace

std::optional<SelectMessage> decode_select_message(const AppPacket& p) {
    if (p.opcode != kOpHailstoneSelectMessage || p.data.size() < kSelectMessageHeaderSize) return std::nullopt;
    auto got = decode_with(p, [](ByteReader& r) -> std::optional<SelectMessage> {
        SelectMessage v;
        if (r.le<std::uint32_t>() != kSelectMessageMagic) return std::nullopt;
        v.format = r.le<std::uint16_t>();
        if (v.format == 0) return std::nullopt;
        v.reason = r.le<std::uint16_t>();
        v.flags = r.le<std::uint16_t>();
        const std::size_t size = r.le<std::uint16_t>();
        if (size > r.remaining()) return std::nullopt;
        const auto raw = r.bytes(size);
        v.text = shown_text(std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()));
        return v;
    });
    return got ? *got : std::nullopt;
}

AppPacket encode(const SelectMessage& v) {
    ByteWriter w;
    w.le(kSelectMessageMagic);
    w.le(v.format);
    w.le(v.reason);
    w.le(v.flags);
    w.le(static_cast<std::uint16_t>(v.text.size()));
    w.fixed_string(v.text, v.text.size());
    return AppPacket(kOpHailstoneSelectMessage, w.take());
}

std::string select_message_text(const SelectMessage& v) {
    if (!v.text.empty()) return v.text;
    // Hailstorm's own wording for reason 1 (hs::warm::kRefusalText), which its world sends as the text today.
    if (v.reason == kSelectReasonStillOnline) return "This character is still logged in elsewhere. Try again in a few seconds.";
    return "The server did not let this character enter the world.";
}

} // namespace hailstone::net
