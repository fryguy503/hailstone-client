#pragma once

#include "platform/gpu_ipc_internal.h"

#include <cerrno>
#include <climits>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace hailstone::platform::gpu_ipc_detail {

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;

// An abstract socket has no filesystem entry to race or leave behind.
struct Address {
    sockaddr_un name{};
    socklen_t size;
    explicit Address(const std::string& endpoint) {
        if (endpoint.empty() || endpoint.size() > sizeof(name.sun_path)) transport_failure();
        name.sun_family = AF_UNIX;
        std::memcpy(name.sun_path + 1, endpoint.data() + 1, endpoint.size() - 1);
        size = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + endpoint.size());
    }
    const sockaddr* ptr() const { return reinterpret_cast<const sockaddr*>(&name); }
};

struct Fd {
    int fd;
    explicit Fd(int value) : fd(value) { if (value < 0) transport_failure(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    void close() noexcept {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
    ~Fd() { close(); }
};

inline std::uint32_t peer_pid(int fd) {
    ucred peer{};
    socklen_t length = sizeof(peer);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof(peer) ||
        peer.uid != ::geteuid() || peer.pid <= 0) transport_failure();
    return static_cast<std::uint32_t>(peer.pid);
}

struct Channel {
    Fd socket{::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)};
    Fd cancel{::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
    void stop() const noexcept {
        const std::uint64_t one = 1;
        while (::write(cancel.fd, &one, sizeof(one)) < 0 && errno == EINTR) {}
    }
    void wait(int fd, short events, Deadline deadline) const {
        pollfd fds[] = {{fd, events, 0}, {cancel.fd, POLLIN, 0}};
        for (;;) {
            int timeout = -1;
            if (deadline != Deadline::max()) {
                auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
                if (left <= 0) transport_failure();
                timeout = left > INT_MAX ? INT_MAX : static_cast<int>(left);
            }
            int n = ::poll(fds, 2, timeout);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0 || fds[1].revents || !(fds[0].revents & events)) transport_failure();
            return;
        }
    }

    void send(int fd, std::span<const std::byte> bytes, Deadline deadline) const {
        while (!bytes.empty()) {
            wait(fd, POLLOUT, deadline);
            auto n = ::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) transport_failure();
            bytes = bytes.subspan(static_cast<std::size_t>(n));
        }
    }

    void read(int fd, std::span<std::byte> bytes, Deadline deadline) const {
        while (!bytes.empty()) {
            wait(fd, POLLIN, deadline);
            auto n = ::recv(fd, bytes.data(), bytes.size(), 0);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) transport_failure();
            bytes = bytes.subspan(static_cast<std::size_t>(n));
        }
    }

    gpu_ipc_wire::Header header(int fd, Deadline deadline) const {
        std::array<std::byte, gpu_ipc_wire::kHeaderSize> bytes{};
        read(fd, bytes, deadline);
        return gpu_ipc_wire::decode_header(bytes);
    }

    // Keep the ancillary message on its own byte after the header. SCM_RIGHTS
    // installs a new descriptor in the receiver, never a caller-chosen number.
    TypedGpuIpcHandle rights(int fd, Deadline deadline, void* borrowed = nullptr) const {
        char tag = 'F';
        iovec data{&tag, 1};
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
        msghdr msg{};
        msg.msg_iov = &data;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof(control);
        if (borrowed) {
            const auto value = reinterpret_cast<std::uintptr_t>(borrowed) - 1;
            if (value > INT_MAX) invalid_frame();
            int descriptor = static_cast<int>(value);
            auto* c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(c), &descriptor, sizeof(descriptor));
        }
        for (;;) {
            wait(fd, borrowed ? POLLOUT : POLLIN, deadline);
            auto n = borrowed ? ::sendmsg(fd, &msg, MSG_NOSIGNAL) : ::recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n != 1) transport_failure();
            break;
        }
        if (borrowed) return {};
        TypedGpuIpcHandle handle;
        unsigned total = 0;
        for (auto* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
            for (std::size_t i = 0; CMSG_LEN(i + sizeof(int)) <= c->cmsg_len; i += sizeof(int)) {
                int received = -1;
                std::memcpy(&received, CMSG_DATA(c) + i, sizeof(received));
                handle = TypedGpuIpcHandle::adopt(reinterpret_cast<void*>(static_cast<std::uintptr_t>(received) + 1));
                ++total;
            }
        }
        if (tag != 'F' || total != 1 || (msg.msg_flags & MSG_CTRUNC)) invalid_frame();
        return handle;
    }
};

} // namespace hailstone::platform::gpu_ipc_detail
