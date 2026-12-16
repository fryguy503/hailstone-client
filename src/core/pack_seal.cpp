#include "core/pack_seal.h"

#include <cstring>
#include <limits>

#include <monocypher.h>
#include <zlib.h>

#include "core/byte_io.h"
#include "core/ed25519.h"

namespace hailstone {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic{'H', 'S', 'G', 'L', 'B', 0, 1, 0};

std::optional<std::vector<std::byte>> fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return std::nullopt;
}

// What is authenticated beside the text: the magic and size, then the model's code.
std::vector<std::uint8_t> associated(const std::uint8_t* head, std::string_view code) {
    std::vector<std::uint8_t> ad(head, head + 16);
    ad.insert(ad.end(), code.begin(), code.end());
    return ad;
}

} // namespace

bool valid_animation_filename(std::string_view name) {
    if (name == "pack.ini") return true;
    const auto dot = name.rfind('.');
    if (dot == 0 || dot == name.npos) return false;
    const auto ext = name.substr(dot);
    return (ext == ".glb" || ext == kSealedPackExtension || ext == ".ini") &&
           name.substr(0, dot).find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == name.npos;
}

std::optional<PackKey> parse_pack_key(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    return hex_decode<32>(text);
}

std::string pack_key_hex(const PackKey& key) { return hex_encode(key); }

bool is_sealed_pack(std::span<const std::byte> bytes) {
    return bytes.size() >= kMagic.size() && std::memcmp(bytes.data(), kMagic.data(), 6) == 0;
}

std::vector<std::byte> seal_pack_file(std::span<const std::byte> plain, const PackKey& key, std::string_view code,
                                      const PackNonce& nonce) {
    if (plain.size() > std::numeric_limits<uLong>::max()) return {};
    uLongf packed_size = compressBound(static_cast<uLong>(plain.size()));
    std::vector<std::uint8_t> packed(packed_size);
    if (compress2(packed.data(), &packed_size, reinterpret_cast<const Bytef*>(plain.data()),
                  static_cast<uLong>(plain.size()), 9) != Z_OK)
        return {};
    packed.resize(packed_size);

    ByteWriter header;
    header.bytes(std::as_bytes(std::span{kMagic}));
    header.le<std::uint64_t>(plain.size());
    header.bytes(std::as_bytes(std::span{nonce}));
    auto out = header.take();
    out.resize(kSealedPackHeader + packed.size());
    auto* o = reinterpret_cast<std::uint8_t*>(out.data());
    const auto ad = associated(o, code);
    crypto_aead_lock(o + kSealedPackHeader, o + 40, key.data(), nonce.data(), ad.data(), ad.size(), packed.data(),
                     packed.size());
    crypto_wipe(packed.data(), packed.size());
    return out;
}

std::optional<std::vector<std::byte>> open_pack_file(std::span<const std::byte> sealed, const PackKey& key,
                                                     std::string_view code, std::uint64_t max_size,
                                                     std::string* error) {
    if (sealed.size() < kSealedPackHeader || !is_sealed_pack(sealed)) return fail(error, "not a sealed pack file");
    const auto* s = reinterpret_cast<const std::uint8_t*>(sealed.data());
    if (s[6] != kMagic[6] || s[7] != kMagic[7])
        return fail(error, "a sealed pack file of version " + std::to_string(s[6]) + ": a newer Hailstone reads it");
    ByteReader reader(sealed);
    reader.skip(kMagic.size());
    const auto size = reader.le<std::uint64_t>();
    if (size > max_size || size > std::numeric_limits<uLong>::max()) return fail(error, "too large");

    const std::size_t text_size = sealed.size() - kSealedPackHeader;
    std::vector<std::uint8_t> packed(text_size);
    const auto ad = associated(s, code);
    if (crypto_aead_unlock(packed.data(), s + 40, key.data(), s + 16, ad.data(), ad.size(), s + kSealedPackHeader,
                           text_size) != 0)
        return fail(error, "does not open: the wrong key, another model's file, or damaged");

    std::vector<std::byte> out(static_cast<std::size_t>(size));
    uLongf out_size = static_cast<uLongf>(size);
    const int r = uncompress(reinterpret_cast<Bytef*>(out.data()), &out_size, packed.data(),
                             static_cast<uLong>(packed.size()));
    crypto_wipe(packed.data(), packed.size());
    if (r != Z_OK || out_size != size) return fail(error, "its contents do not unpack");
    return out;
}

} // namespace hailstone
