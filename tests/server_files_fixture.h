#pragma once

// The server's client files (net/server_files.h) as Hailstone's server script serves them, in memory, and the wiring
// that answers a connection's requests from the mock server's zone stream.

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/sha256.h"
#include "mock_server/harness.h"
#include "net/server_files_packets.h"

namespace hailstone::test {

// The server script's side, in memory: pages of `page` entries, pieces as asked.
struct FakeServerFiles {
    std::map<std::string, std::string> files;
    std::uint32_t list_id = 7;
    std::uint32_t page = 2;
    bool answer = true;
    bool damage = false; // flips a byte of each piece
    bool twice = false;  // sends each piece two times
    bool stray = false;  // also sends a piece at an offset nobody asked for
    std::set<std::size_t> drop; // piece requests (1, 2 ... in the order they come) left unanswered
    std::string never;          // a file whose pieces are never sent
    std::deque<net::AppPacket> replies;
    std::size_t pieces = 0;
    std::size_t requests = 0;

    std::vector<net::ServerFileEntry> list() const {
        std::vector<net::ServerFileEntry> out;
        for (const auto& [path, data] : files)
            out.push_back({static_cast<std::uint32_t>(data.size()), sha256(data), path});
        return out;
    }

    void receive(const net::AppPacket& p) {
        if (!answer) return;
        REQUIRE(p.opcode == net::kOpHsFilesRequest);
        auto u16 = [&](std::size_t at) { return std::to_integer<std::uint16_t>(p.data[at]) | std::to_integer<std::uint16_t>(p.data[at + 1]) << 8; };
        auto u32 = [&](std::size_t at) { return std::uint32_t(u16(at)) | std::uint32_t(u16(at + 2)) << 16; };
        auto all = list();
        if (u16(6) == net::kServerFilesList) {
            net::ServerFilesPage v;
            v.list_id = list_id;
            v.total = static_cast<std::uint32_t>(all.size());
            v.first = u32(8);
            for (std::uint32_t i = v.first; i < all.size() && i < v.first + page; ++i) v.entries.push_back(all[i]);
            replies.push_back(net::encode(v));
            return;
        }
        std::uint32_t id = u32(8), index = u32(12), offset = u32(16), length = u32(20);
        if (id != list_id) {
            replies.push_back(net::encode(net::ServerFilesError{id, index, net::kServerFilesStale}));
            return;
        }
        ++requests;
        if (drop.contains(requests) || all.at(index).path == never) return;
        net::ServerFilesChunk c{id, index, offset, {}};
        const std::string& data = files.at(all.at(index).path);
        for (std::uint32_t i = offset; i < offset + length && i < data.size(); ++i)
            c.data.push_back(static_cast<std::byte>(data[i]));
        if (damage && !c.data.empty()) c.data[0] ^= std::byte{1};
        ++pieces;
        replies.push_back(net::encode(c));
        if (twice) replies.push_back(net::encode(c));
        if (stray && offset == 0 && data.size() > 1) {
            net::ServerFilesChunk odd{id, index, 1, {}};
            for (std::uint32_t i = 1; i < 1 + length && i < data.size(); ++i)
                odd.data.push_back(static_cast<std::byte>(data[i]));
            replies.push_front(net::encode(odd));
        }
    }
};

// Answers the zone's file requests in `log` from `next` on, and sends the answers on the zone stream.
inline void serve_files_step(MockEqServer& server, FakeServerFiles& files, std::size_t& next) {
    const auto& log = server.zone_log;
    while (next < log.size()) {
        const auto& request = log[next++];
        if (request.opcode == net::kOpHsFilesRequest) files.receive(request);
    }
    while (!files.replies.empty()) {
        server.zone.send_reliable(files.replies.front());
        files.replies.pop_front();
    }
}

inline void serve_files(Rig& rig, FakeServerFiles& files) {
    rig.on_step = [&rig, &files, next = std::size_t{0}]() mutable { serve_files_step(rig.server, files, next); };
}

} // namespace hailstone::test
