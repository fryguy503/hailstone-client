#pragma once

// What the glTF writers share (assets/gltf_mesh.h write_glb, assets/gltf_character.h write_character_glb): JSON
// strings, URIs and numbers as the files spell them, and the binary container around the JSON and the buffer.

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/byte_io.h"

namespace hailstone::assets::gltf_write {

// `s` as a JSON string, quotes included.
inline void json_string(std::string& out, std::string_view s) {
    out += '"';
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
            out += buf;
        } else {
            out += c;
        }
    }
    out += '"';
}

// A relative URI for a file name: letters, digits, '.', '_' and '-' as they are, every other byte %-escaped.
inline std::string uri_encode(std::string_view s) {
    std::string out;
    for (char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '.' || c == '_' || c == '-') {
            out += c;
        } else {
            char buf[4];
            std::snprintf(buf, sizeof buf, "%%%02X", static_cast<unsigned>(u));
            out += buf;
        }
    }
    return out;
}

// A float as JSON: enough digits to read back the same float; a value that is not finite as 0.
inline std::string num(float f) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.9g", static_cast<double>(std::isfinite(f) ? f : 0.0f));
    return buf;
}

// The .glb container: the header, the JSON chunk (padded with spaces) and the BIN chunk (padded with zeros).
inline std::vector<std::byte> glb(std::string json, std::vector<std::byte> body) {
    while (json.size() % 4) json += ' ';
    while (body.size() % 4) body.push_back(std::byte{0});
    ByteWriter out;
    out.le(std::uint32_t{0x46546c67}); // "glTF"
    out.le(std::uint32_t{2});
    out.le(static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + body.size()));
    out.le(static_cast<std::uint32_t>(json.size()));
    out.le(std::uint32_t{0x4e4f534a}); // "JSON"
    out.bytes({reinterpret_cast<const std::byte*>(json.data()), json.size()});
    out.le(static_cast<std::uint32_t>(body.size()));
    out.le(std::uint32_t{0x004e4942}); // "BIN\0"
    out.bytes(body);
    return out.take();
}

} // namespace hailstone::assets::gltf_write
