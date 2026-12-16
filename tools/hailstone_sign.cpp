// hailstone_sign: the release key and the update manifest's signature (docs/updater.md); also an add-on author's key
// and their add-on manifest's (hailstone-addon.txt, docs/addons.md), the add-on index's (hailstone-addon-index.txt,
// core/addon_index.h) and the server index's (hailstone-server-index.txt, core/server_index.h), both signed with the
// release key, told apart by the file's first line.
//
//   hailstone_sign keygen <secret-key-file>            makes a release key; prints its public half (update-key.pub)
//   hailstone_sign public <secret-key-file>            prints the public half of a key
//   hailstone_sign sign <secret-key-file> <manifest>   signs the manifest in place (an old signature is replaced; an
//                                                      add-on's gets the key's line too; lines after an old
//                                                      signature stop it)
//   hailstone_sign verify <public-key> <manifest>      checks it and lists what it holds; the key is hex or a file
//   hailstone_sign try <public-key> <feed> <folder> <version> [<platform>]
//                                                      a release's dry run: the client's updater, as version, takes
//                                                      the feed's update into folder (a copy of an install)
//   hailstone_sign pack-key <pack-key-file>            makes an animation pack's key (docs/addons.md "Animation
//                                                      packs"); prints its manifest line, pack_key <hex>
//   hailstone_sign seal-pack <pack-key-file> <pack> <out>
//                                                      seals a pack's <CODE>.glb files into out/<CODE>.hsglb
//                                                      (core/pack_seal.h) and copies its .ini files and notices
//
// A pack key file is 64 hex digits. It is no secret from players (the add-on's manifest carries it), but keep it
// with the pack's sources so each release of the pack is sealed with the same one.
//
// The secret key file is 128 hex digits (Monocypher's 64-byte Ed25519 secret key). Keep it out of the repository
// and every build machine but the one that signs; whoever has it can make every Hailstone install run their code.

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <span>
#include <string>
#include <vector>

#include "app/addon_install.h"
#include "app/update_install.h"
#include "app/updater.h"
#include "core/addon_index.h"
#include "core/addon_manifest.h"
#include "core/atomic_file.h"
#include "core/ed25519.h"
#include "core/game_dir.h"
#include "core/pack_seal.h"
#include "core/path_utf8.h"
#include "core/server_index.h"
#include "core/update_manifest.h"
#include "platform/http_get.h"
#include "platform/private_file.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {

int usage() {
    std::fputs("usage: hailstone_sign keygen <secret-key-file>\n"
               "       hailstone_sign public <secret-key-file>\n"
               "       hailstone_sign sign <secret-key-file> <manifest>\n"
               "       hailstone_sign verify <public-key-hex-or-file> <manifest>\n"
               "       hailstone_sign try <public-key-hex-or-file> <feed-url> <folder> <version> [<platform>]\n"
               "       hailstone_sign pack-key <pack-key-file>\n"
               "       hailstone_sign seal-pack <pack-key-file> <pack-folder> <out-folder>\n",
               stderr);
    return 2;
}

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

std::optional<Ed25519SecretKey> read_secret(const fs::path& path) {
    auto text = read_text_file(path);
    if (!text) {
        std::fprintf(stderr, "cannot read %s\n", path.string().c_str());
        return std::nullopt;
    }
    auto key = hex_decode<64>(trimmed(*text));
    if (!key) std::fprintf(stderr, "%s is not a secret key (128 hex digits)\n", path.string().c_str());
    return key;
}

Ed25519PublicKey public_of(const Ed25519SecretKey& secret) {
    Ed25519PublicKey pub{};
    std::copy(secret.begin() + 32, secret.end(), pub.begin()); // Monocypher keeps the public half in the secret
    return pub;
}

template <std::size_t N> std::array<std::uint8_t, N> random_bytes() {
    // std::random_device is the system's random source on the platforms Hailstone is released from (getrandom on
    // Linux, RtlGenRandom with MSVC, arc4random on macOS).
    std::random_device rd;
    std::array<std::uint8_t, N> out{};
    for (std::size_t i = 0; i < N; i += 4) {
        const std::uint32_t v = rd();
        for (std::size_t j = 0; j < 4 && i + j < N; ++j) out[i + j] = static_cast<std::uint8_t>(v >> (8 * j));
    }
    return out;
}

int pack_keygen(const fs::path& path) {
    std::error_code ec;
    if (fs::exists(path, ec)) {
        std::fprintf(stderr, "%s is there already: not overwritten\n", path_utf8(path).c_str());
        return 1;
    }
    const PackKey key = random_bytes<32>();
    if (!platform::write_private_file(path, pack_key_hex(key) + "\n")) {
        std::fprintf(stderr, "cannot write %s\n", path_utf8(path).c_str());
        return 1;
    }
    std::printf("pack_key %s\n", pack_key_hex(key).c_str());
    std::fprintf(stderr, "The pack's key is in %s: seal each release of the pack with it (seal-pack). The line above "
                         "goes in its add-on manifest (make_addon.py --pack-key).\n", path_utf8(path).c_str());
    return 0;
}

bool write_bytes(const fs::path& path, std::span<const std::byte> bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

int seal_pack(const fs::path& key_path, const fs::path& pack, const fs::path& out) {
    auto text = read_text_file(key_path);
    const auto key = text ? parse_pack_key(*text) : std::nullopt;
    if (!key) {
        std::fprintf(stderr, "%s is not a pack key (64 hex digits): make one with pack-key\n", path_utf8(key_path).c_str());
        return 1;
    }
    std::error_code ec;
    if (fs::equivalent(pack, out, ec)) {
        std::fprintf(stderr, "the sealed pack goes in a folder of its own, not the pack's\n");
        return 1;
    }
    fs::create_directories(out, ec);
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(pack, ec))
        if (e.is_regular_file()) files.push_back(e.path());
    if (ec) {
        std::fprintf(stderr, "cannot read %s: %s\n", path_utf8(pack).c_str(), ec.message().c_str());
        return 1;
    }
    std::sort(files.begin(), files.end());
    std::size_t sealed = 0, copied = 0;
    std::uint64_t before = 0, after = 0;
    for (const fs::path& f : files) {
        const std::string name = path_utf8(f.filename());
        std::string ext = path_utf8(f.extension());
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const bool notice = name == "LICENSE" || name == "LICENSE.md" || name == "NOTICE" || name == "NOTICE.md" ||
                            name == "README.md";
        if (ext != ".glb" && ext != ".ini" && !notice) {
            std::fprintf(stderr, "left out: %s (a pack holds .glb, .ini and notices)\n", name.c_str());
            continue;
        }
        if (!notice && !valid_animation_filename(name)) {
            std::fprintf(stderr, "%s: expected an uppercase model code and .glb or .ini, or pack.ini\n", name.c_str());
            return 1;
        }
        const auto bytes = read_file(f);
        if (!bytes) {
            std::fprintf(stderr, "cannot read %s\n", path_utf8(f).c_str());
            return 1;
        }
        if (ext != ".glb") {
            if (!write_bytes(out / f.filename(), *bytes)) {
                std::fprintf(stderr, "cannot write %s\n", path_utf8(out / f.filename()).c_str());
                return 1;
            }
            ++copied;
            continue;
        }
        // The model's code is the file's stem, as the client reads it (DAM.glb -> DAM.hsglb).
        const std::string code = path_utf8(f.stem());
        const auto s = seal_pack_file(*bytes, *key, code, random_bytes<24>());
        const fs::path to = out / (code + std::string(kSealedPackExtension));
        if (s.empty() || !write_bytes(to, s)) {
            std::fprintf(stderr, "cannot seal %s\n", name.c_str());
            return 1;
        }
        before += bytes->size();
        after += s.size();
        ++sealed;
    }
    if (sealed == 0) {
        std::fprintf(stderr, "%s holds no .glb to seal\n", path_utf8(pack).c_str());
        return 1;
    }
    std::fprintf(stderr, "%zu clip files sealed (%.1f MB to %.1f MB), %zu files copied, into %s\n", sealed,
                 static_cast<double>(before) / 1e6, static_cast<double>(after) / 1e6, copied, path_utf8(out).c_str());
    std::printf("pack_key %s\n", pack_key_hex(*key).c_str());
    return 0;
}

int keygen(const fs::path& path) {
    std::error_code ec;
    if (fs::exists(path, ec)) {
        std::fprintf(stderr, "%s is there already: not overwritten\n", path.string().c_str());
        return 1;
    }
    // std::random_device is the system's random source on the platforms Hailstone is released from (getrandom on
    // Linux, RtlGenRandom with MSVC, arc4random on macOS).
    std::random_device rd;
    std::array<std::uint8_t, 32> seed{};
    for (std::size_t i = 0; i < seed.size(); i += 4) {
        const std::uint32_t v = rd();
        for (std::size_t j = 0; j < 4; ++j) seed[i + j] = static_cast<std::uint8_t>(v >> (8 * j));
    }
    Ed25519SecretKey secret{};
    Ed25519PublicKey pub{};
    ed25519_key_pair(seed, secret, pub);
    seed.fill(0);
    // Made owner-only from the start (0600 on POSIX), not chmodded after the umask's mode was already on it.
    if (!platform::write_private_file(path, hex_encode(secret) + "\n")) {
        std::fprintf(stderr, "cannot write %s\n", path.string().c_str());
        return 1;
    }
    std::printf("%s\n", hex_encode(pub).c_str());
    std::fprintf(stderr, "The secret key is in %s. For Hailstone's own releases the line above goes in update-key.pub; "
                         "an add-on's manifest gets it when signed.\n", path.string().c_str());
    return 0;
}

int sign(const fs::path& key_path, const fs::path& manifest) {
    auto secret = read_secret(key_path);
    if (!secret) return 1;
    auto text = read_text_file(manifest);
    if (!text) {
        std::fprintf(stderr, "cannot read %s\n", manifest.string().c_str());
        return 1;
    }
    // The old signature line is replaced; anything after it (a line added below it by hand) would be dropped
    // unseen, so it stops the signing instead.
    if (update_manifest_after_signature(*text).find_first_not_of(" \t\r\n") != std::string_view::npos) {
        std::fprintf(stderr, "%s: there are lines after its signature line; move them above it (or remove the old "
                             "signature line) and sign again\n", manifest.string().c_str());
        return 1;
    }
    std::string body(update_manifest_signed_part(*text));
    if (!body.empty() && body.back() != '\n') body += '\n';
    const bool addon = body.starts_with("hailstone-addon ");
    const bool addon_index = body.starts_with("hailstone-addon-index ");
    const bool server_index = body.starts_with("hailstone-server-index ");
    const bool index = addon_index || server_index;
    if (addon) {
        // An add-on's manifest carries the key it is signed with: its line is replaced with this key's.
        std::istringstream in(body);
        std::string kept;
        for (std::string line; std::getline(in, line);)
            if (!line.starts_with("key ")) kept += line + "\n";
        body = kept + "key " + hex_encode(public_of(*secret)) + "\n";
    }
    if (index) {
        // The serial the client holds a fetched index to (core/addon_index.h addon_index_older, for both indexes): the
        // time it is
        // signed, and always past the one it had, so a clock set back never makes a newer index look older.
        std::uint64_t serial = 0, old = 0;
        std::istringstream in(body);
        std::string kept, header;
        for (std::string line; std::getline(in, line);) {
            if (header.empty()) {
                header = line + "\n";
                continue;
            }
            if (line.starts_with("serial ")) {
                std::from_chars(line.data() + 7, line.data() + line.size(), old);
                continue;
            }
            kept += line + "\n";
        }
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch()).count();
        serial = std::max<std::uint64_t>(old + 1, now > 0 ? static_cast<std::uint64_t>(now) : 0);
        body = header + "serial " + std::to_string(serial) + "\n" + kept;
    }
    const std::string out = body + "signature " + hex_encode(ed25519_sign(*secret, body)) + "\n";
    std::string error;
    if (addon   ? !parse_addon_manifest(out, &error)
        : addon_index  ? !parse_addon_index(out, public_of(*secret), &error)
        : server_index ? !parse_server_index(out, public_of(*secret), &error)
                       : !parse_update_manifest(out, public_of(*secret), &error)) {
        std::fprintf(stderr, "%s: %s\n", manifest.string().c_str(), error.c_str());
        return 1;
    }
    if (!write_file_atomic(manifest, out)) return 1;
    std::printf("signed %s\n", manifest.string().c_str());
    return 0;
}

int verify(const std::string& key_arg, const fs::path& manifest) {
    std::string hex = key_arg;
    if (auto file = read_text_file(key_arg)) hex = trimmed(*file);
    auto key = hex_decode<32>(hex);
    if (!key) {
        std::fprintf(stderr, "%s is not a public key (64 hex digits)\n", key_arg.c_str());
        return 1;
    }
    auto text = read_text_file(manifest);
    if (!text) {
        std::fprintf(stderr, "cannot read %s\n", manifest.string().c_str());
        return 1;
    }
    std::string error;
    if (text->starts_with("hailstone-addon ")) {
        auto a = parse_addon_manifest(*text, &error);
        if (a && (!a->key || *a->key != *key)) error = a->key ? "signed with another key" : "not signed";
        if (!a || !error.empty()) {
            std::fprintf(stderr, "%s: %s\n", manifest.string().c_str(), error.c_str());
            return 1;
        }
        const std::string kind(app::addon_kind_word(a->kind));
        std::printf("add-on %s %s (%s), caps", a->name.c_str(), a->version_text.c_str(), kind.c_str());
        for (const auto& c : a->caps) std::printf(" %s", c.c_str());
        if (a->caps.empty()) std::printf(" none");
        std::printf("\n");
        for (const auto& p : a->packages)
            std::printf("  %s: %s, %llu bytes\n", p.platform.c_str(), p.file.c_str(),
                        static_cast<unsigned long long>(p.size));
        return 0;
    }
    if (text->starts_with("hailstone-server-index ")) {
        auto index = parse_server_index(*text, *key, &error);
        if (!index) {
            std::fprintf(stderr, "%s: %s\n", manifest.string().c_str(), error.c_str());
            return 1;
        }
        if (index->serial) std::printf("serial %llu\n", static_cast<unsigned long long>(*index->serial));
        std::printf("%zu servers\n", index->servers.size());
        for (const auto& sv : index->servers) {
            std::printf("server %s: %s at %s:%d\n", sv.id.c_str(), sv.name.c_str(), sv.host.c_str(), sv.port);
            for (const auto& a : sv.addons)
                std::printf("  %s %s\n", a.required ? "requires" : "recommends", a.name.c_str());
        }
        return 0;
    }
    if (text->starts_with("hailstone-addon-index ")) {
        auto index = parse_addon_index(*text, *key, &error);
        if (!index) {
            std::fprintf(stderr, "%s: %s\n", manifest.string().c_str(), error.c_str());
            return 1;
        }
        if (index->serial) std::printf("serial %llu\n", static_cast<unsigned long long>(*index->serial));
        else std::printf("no serial (signed by an older hailstone_sign)\n");
        for (const auto& a : index->addons) {
            std::printf("add-on %s from %s, key %s\n", a.name.c_str(), a.source.c_str(), hex_encode(a.key).c_str());
            for (const auto& w : index->worlds)
                if (w.addon == a.name)
                    std::printf("  world \"%s\" on %s\n", w.world.c_str(),
                                w.login.empty() ? "any login server" : w.login.c_str());
        }
        return 0;
    }
    auto m = parse_update_manifest(*text, *key, &error);
    if (!m) {
        std::fprintf(stderr, "%s: %s\n", manifest.string().c_str(), error.c_str());
        return 1;
    }
    std::printf("version %s%s%s\n", m->version_text.c_str(), m->notes.empty() ? "" : ", notes ", m->notes.c_str());
    for (const auto& p : m->packages)
        std::printf("  %s %s: %s, %llu bytes%s%s\n", p.platform.c_str(), p.component.c_str(), p.file.c_str(),
                    static_cast<unsigned long long>(p.size), p.needs.empty() ? "" : ", for ", p.needs.c_str());
    return 0;
}

int try_update(const std::string& key_arg, const std::string& feed, const fs::path& folder, const std::string& version,
               const std::string& platform) {
    std::string hex = key_arg;
    if (auto file = read_text_file(key_arg)) hex = trimmed(*file);
    auto key = hex_decode<32>(hex);
    if (!key) {
        std::fprintf(stderr, "%s is not a public key (64 hex digits)\n", key_arg.c_str());
        return 1;
    }
    std::string why;
    if (!platform::http_available(&why)) {
        std::fprintf(stderr, "no HTTP: %s\n", why.c_str());
        return 1;
    }
    app::UpdaterEnv env;
    env.install_dir = folder;
    env.feed = feed;
    env.version = version;
    env.platform = platform;
    env.key = *key;
    env.fetch = [](const std::string& url, const std::function<bool(std::span<const std::byte>)>& sink,
                   const std::function<bool(std::uint64_t, std::uint64_t)>& progress,
                   const std::function<bool()>& cancelled) {
        platform::HttpGetOptions options;
        options.user_agent = "hailstone_sign";
        options.cancelled = cancelled;
        return platform::http_get(url, options, sink, progress);
    };
    app::Updater updater(env);
    updater.check();
    updater.wait();
    // As the login screen's Download: the client downloads only when the player asks (update.download is off).
    if (updater.status().state == app::UpdateState::Available) {
        updater.download();
        updater.wait();
    }
    const app::UpdateStatus s = updater.status();
    if (s.state != app::UpdateState::Ready) {
        std::fprintf(stderr, "not ready (state %d): %s\n", static_cast<int>(s.state), s.error.c_str());
        return 1;
    }
    std::printf("downloaded %s (%llu bytes)\n", s.version.c_str(), static_cast<unsigned long long>(s.total));
    const app::InstallResult r = app::install_staged_update(folder, version);
    if (!r.ok) {
        std::fprintf(stderr, "not installed: %s\n", r.error.c_str());
        return 1;
    }
    app::update_at_start(folder, r.version);
    app::update_started_fine(folder, r.version);
    std::printf("installed %s into %s\n", r.version.c_str(), folder.string().c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string cmd = argv[1];
    if (cmd == "keygen" && argc == 3) return keygen(argv[2]);
    if (cmd == "public" && argc == 3) {
        auto secret = read_secret(argv[2]);
        if (!secret) return 1;
        std::printf("%s\n", hex_encode(public_of(*secret)).c_str());
        return 0;
    }
    if (cmd == "sign" && argc == 4) return sign(argv[2], argv[3]);
    if (cmd == "verify" && argc == 4) return verify(argv[2], argv[3]);
    if (cmd == "try" && (argc == 6 || argc == 7))
        return try_update(argv[2], argv[3], argv[4], argv[5], argc == 7 ? argv[6] : std::string(update_platform()));
    if (cmd == "pack-key" && argc == 3) return pack_keygen(argv[2]);
    if (cmd == "seal-pack" && argc == 5) return seal_pack(argv[2], argv[3], argv[4]);
    return usage();
}
