#pragma once

// A tiny WebSocket server for tests (RFC 6455; plain ws:// on the loopback), on platform::TcpListener: it records the
// upgrade request, answers it with 101 (or a status that refuses it; or holds the answer back), and speaks frames:
// binary (whole or in fragments, with a ping between them if asked), text, ping, close, and an abrupt drop; it
// records the client's binary messages, pongs and close code. One connection at a time. Driven by pump() from the test's own
// thread, so it needs no locks.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/sha1.h"
#include "platform/tcp_socket.h"

namespace ws_test {

inline std::string base64(std::span<const std::uint8_t> in) {
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < in.size(); i += 3) {
        const std::uint32_t b0 = in[i];
        const std::uint32_t b1 = i + 1 < in.size() ? in[i + 1] : 0u;
        const std::uint32_t b2 = i + 2 < in.size() ? in[i + 2] : 0u;
        const std::uint32_t v = (b0 << 16) | (b1 << 8) | b2;
        out += kDigits[(v >> 18) & 63];
        out += kDigits[(v >> 12) & 63];
        out += i + 1 < in.size() ? kDigits[(v >> 6) & 63] : '=';
        out += i + 2 < in.size() ? kDigits[v & 63] : '=';
    }
    return out;
}

// Sec-WebSocket-Accept for a request's Sec-WebSocket-Key (RFC 6455 4.2.2).
inline std::string accept_key(std::string_view key) {
    const auto digest = hailstone::sha1(std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return base64(digest);
}

inline std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

class Server {
public:
    bool listen(std::string& error) {
        return listener_.listen(hailstone::platform::Endpoint::v4(127, 0, 0, 1, 0), error);
    }
    std::uint16_t port() const { return listener_.local_endpoint()->port; }
    std::string url(std::string_view path = "/socket") const {
        return "ws://127.0.0.1:" + std::to_string(port()) + std::string(path);
    }

    // Answer the upgrade with this status (and an empty body) instead of 101.
    int refuse_with = 0;
    // Read the upgrade request but hold the answer back while this is set (true for good: never answer).
    bool hold_answer = false;
    // Take nothing from the socket (a peer that stopped reading).
    bool reading = true;

    // What the client's upgrade request said: its first line, and its headers with lower-case names.
    std::string request_line;
    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<std::string> header(std::string_view name) const {
        for (const auto& [n, v] : headers)
            if (n == lower(name)) return v;
        return std::nullopt;
    }

    // What the client sent after the upgrade.
    std::vector<std::byte> binary;  // every binary message's payload, in order
    std::size_t binary_messages = 0;
    int close_code = -1;            // the code of the client's close frame, -1 before one
    bool got_text = false;
    std::vector<std::string> pongs; // each pong's payload, in order
    bool has_pong(std::string_view payload) const {
        return std::find(pongs.begin(), pongs.end(), payload) != pongs.end();
    }

    bool accepted() const { return socket_.has_value(); }
    bool request_read() const { return parsed_; }
    bool upgraded() const { return upgraded_; }
    bool closed() const { return closed_; }
    std::size_t output_waiting() const { return out_.size() - out_at_; }

    // Accepts, reads what came, answers it, and hands the system what waits to be sent.
    void pump() {
        if (!socket_ && !closed_) {
            socket_ = listener_.accept();
            if (!socket_) return;
        }
        if (!socket_) return;
        bool gone = false;
        if (reading) {
            std::byte buf[16384];
            for (;;) {
                const auto n = socket_->recv(buf);
                if (!n) {
                    gone = true; // what came before the end is still read below
                    break;
                }
                if (*n == 0) break;
                in_.insert(in_.end(), buf, buf + *n);
            }
            if (!parsed_) handshake();
            if (parsed_ && !answered_ && !hold_answer) answer();
            if (upgraded_) frames();
        }
        if (gone) {
            end();
            return;
        }
        flush();
    }

    // `fragment` > 0: in frames of that size; `ping` not empty: a ping with that payload after the first fragment
    // (a control frame may come between a message's fragments, RFC 6455 5.4).
    void send_binary(std::span<const std::byte> data, std::size_t fragment = 0, std::string_view ping = {}) {
        if (fragment == 0 || data.size() <= fragment) {
            frame(true, 2, data);
            return;
        }
        for (std::size_t at = 0; at < data.size(); at += fragment) {
            const std::size_t n = std::min(fragment, data.size() - at);
            frame(at + n == data.size(), at == 0 ? 2 : 0, data.subspan(at, n));
            if (at == 0 && !ping.empty()) send_ping(ping);
        }
    }
    void send_binary(std::string_view s) { send_binary(bytes(s)); }
    void send_text(std::string_view s) { frame(true, 1, bytes(s)); }
    void send_ping(std::string_view s) { frame(true, 9, bytes(s)); }
    void send_pong(std::string_view s) { frame(true, 10, bytes(s)); } // unsolicited: a heartbeat
    void send_close(std::uint16_t code, std::string_view reason) {
        std::vector<std::byte> payload{std::byte(code >> 8), std::byte(code & 0xff)};
        for (const char c : reason) payload.push_back(static_cast<std::byte>(c));
        frame(true, 8, payload);
    }
    // Closes the TCP connection without a close frame.
    void drop() {
        if (socket_) socket_->close();
        socket_.reset();
        closed_ = true;
    }

private:
    static std::span<const std::byte> bytes(std::string_view s) {
        return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
    }

    void end() {
        socket_.reset();
        closed_ = true;
    }

    void handshake() {
        const std::string text(reinterpret_cast<const char*>(in_.data()), in_.size());
        const std::size_t end_of_head = text.find("\r\n\r\n");
        if (end_of_head == std::string::npos) return;
        std::size_t at = text.find("\r\n");
        request_line = text.substr(0, at);
        while (at < end_of_head) {
            const std::size_t next = text.find("\r\n", at + 2);
            const std::string line = text.substr(at + 2, next - at - 2);
            at = next;
            const std::size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string value = line.substr(colon + 1);
            while (!value.empty() && value.front() == ' ') value.erase(value.begin());
            headers.emplace_back(lower(line.substr(0, colon)), value);
        }
        in_.erase(in_.begin(), in_.begin() + static_cast<std::ptrdiff_t>(end_of_head + 4));
        parsed_ = true;
    }

    void answer() {
        answered_ = true;
        std::string text;
        if (refuse_with) {
            text = "HTTP/1.1 " + std::to_string(refuse_with) + " Refused\r\nContent-Length: 0\r\n\r\n";
        } else {
            text = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                   "Sec-WebSocket-Accept: " +
                   accept_key(header("sec-websocket-key").value_or("")) + "\r\n\r\n";
            upgraded_ = true;
        }
        const auto* p = reinterpret_cast<const std::byte*>(text.data());
        out_.insert(out_.end(), p, p + text.size());
    }

    // The client's frames: always masked (RFC 6455 5.3). Read from an offset, and what was read let go once.
    void frames() {
        std::size_t pos = 0;
        auto at_byte = [&](std::size_t i) { return std::to_integer<std::uint64_t>(in_[pos + i]); };
        for (;;) {
            const std::size_t left = in_.size() - pos;
            if (left < 2) break;
            const auto b0 = static_cast<unsigned>(at_byte(0));
            const auto b1 = static_cast<unsigned>(at_byte(1));
            std::size_t head = 2;
            std::uint64_t len = b1 & 0x7f;
            if (len == 126) {
                if (left < 4) break;
                len = (at_byte(2) << 8) | at_byte(3);
                head = 4;
            } else if (len == 127) {
                if (left < 10) break;
                len = 0;
                for (std::size_t i = 0; i < 8; ++i) len = (len << 8) | at_byte(2 + i);
                head = 10;
            }
            const bool masked = (b1 & 0x80) != 0;
            std::byte mask[4] = {};
            if (masked) {
                if (left < head + 4) break;
                std::copy_n(in_.begin() + static_cast<std::ptrdiff_t>(pos + head), 4, mask);
                head += 4;
            }
            if (left < head + len) break;
            const auto first = in_.begin() + static_cast<std::ptrdiff_t>(pos + head);
            std::vector<std::byte> payload(first, first + static_cast<std::ptrdiff_t>(len));
            for (std::size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i % 4];
            pos += head + static_cast<std::size_t>(len);
            const unsigned opcode = b0 & 0x0f;
            const bool fin = (b0 & 0x80) != 0;
            if (opcode == 2 || (opcode == 0 && message_opcode_ == 2)) {
                binary.insert(binary.end(), payload.begin(), payload.end());
                message_opcode_ = fin ? 0 : 2;
                if (fin) ++binary_messages;
            } else if (opcode == 1 || (opcode == 0 && message_opcode_ == 1)) {
                got_text = true;
                message_opcode_ = fin ? 0 : 1;
            } else if (opcode == 8) {
                close_code = payload.size() >= 2
                                 ? static_cast<int>((std::to_integer<unsigned>(payload[0]) << 8) |
                                                    std::to_integer<unsigned>(payload[1]))
                                 : 1005;
                frame(true, 8, std::span<const std::byte>(payload).first(std::min<std::size_t>(payload.size(), 2)));
            } else if (opcode == 9) {
                frame(true, 10, payload);
            } else if (opcode == 10) {
                pongs.emplace_back(reinterpret_cast<const char*>(payload.data()), payload.size());
            }
        }
        in_.erase(in_.begin(), in_.begin() + static_cast<std::ptrdiff_t>(pos));
    }

    // A server's frames are never masked.
    void frame(bool fin, unsigned opcode, std::span<const std::byte> payload) {
        out_.push_back(static_cast<std::byte>((fin ? 0x80u : 0u) | opcode));
        const std::uint64_t len = payload.size();
        if (len < 126) {
            out_.push_back(static_cast<std::byte>(len));
        } else if (len <= 0xffff) {
            out_.push_back(std::byte{126});
            out_.push_back(static_cast<std::byte>(len >> 8));
            out_.push_back(static_cast<std::byte>(len & 0xff));
        } else {
            out_.push_back(std::byte{127});
            for (int shift = 56; shift >= 0; shift -= 8) out_.push_back(static_cast<std::byte>((len >> shift) & 0xff));
        }
        out_.insert(out_.end(), payload.begin(), payload.end());
    }

    void flush() {
        while (socket_ && out_at_ < out_.size()) {
            const auto n = socket_->send(std::span<const std::byte>(out_).subspan(out_at_));
            if (!n) {
                end();
                return;
            }
            if (*n == 0) break;
            out_at_ += *n;
        }
        if (out_at_ == out_.size()) {
            out_.clear();
            out_at_ = 0;
        } else if (out_at_ >= out_.size() / 2) {
            out_.erase(out_.begin(), out_.begin() + static_cast<std::ptrdiff_t>(out_at_));
            out_at_ = 0;
        }
    }

    hailstone::platform::TcpListener listener_;
    std::optional<hailstone::platform::TcpSocket> socket_;
    std::vector<std::byte> in_;
    std::vector<std::byte> out_;
    std::size_t out_at_ = 0;
    bool parsed_ = false, answered_ = false, upgraded_ = false, closed_ = false;
    unsigned message_opcode_ = 0; // the fragmented message under way: 1 text, 2 binary, 0 none
};

} // namespace ws_test
