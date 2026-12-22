#pragma once

// The actors' network (net/actor_bus.h) between the Hailstone clients on one machine, peer to peer: no client is a
// hub, so one that ends or crashes takes only itself away.
//
// Each client publishes on a ZeroMQ socket bound to a free loopback port (platform/zmq_pubsub.h) and says so in a
// presence file, <dir>/<uuid>.peer (its uuid, process, port, account, server and character), written when it starts
// and again when one of those changes. While it runs it holds <dir>/<uuid>.lock (platform::HeldLock), which the
// system lets go when the process ends, a crash included: a .peer whose .lock no one holds is a client gone, and the
// first client to see it removes both. Every client reads the others' files (scan_every) and subscribes to their
// publishers. A message to one client goes on the topic "u<uuid>", to all on "a"; each client subscribes to both of
// its own.
//
// All of it, the sockets and the files, runs on the network's own thread. The main thread only queues: send() and
// announce() hand their work over and wake the thread, receive() takes what it queued, peers() copies its list.
//
// Loopback only: other machines cannot connect (docs/plugins.md "Actors"). Any program of the same user can read the
// presence files and listen in, as it can read the rest of Hailstone's folder.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "net/actor_bus.h"

namespace hailstone::core { class LoopWake; }

namespace hailstone::net::actors {

struct MeshOptions {
    std::filesystem::path dir;                     // the presence files (platform::data_dir() / "actors")
    std::string host = "127.0.0.1";                // where the publisher binds and the others are reached
    std::chrono::milliseconds scan_every{1000};    // how often the others' files are read
    // Hailstone's: notified (from the network thread) when messages are queued for receive(), so the owner's loop can
    // wait on it (core/loop_wake.h; the headless box). Null: none. It must outlive the network.
    core::LoopWake* wake = nullptr;
};

// What a presence file says.
struct Presence {
    Identity id;
    std::uint16_t port = 0;
    bool operator==(const Presence&) const = default;
};
std::string presence_text(const Presence& p);
// nullopt for text that is not a presence file (no uuid or port, or not the format's first line).
std::optional<Presence> parse_presence(std::string_view text);

class MeshNetwork final : public Network {
public:
    // The folder made, the publisher bound and the thread started; nullptr (and `error`) when any fails.
    static std::unique_ptr<MeshNetwork> open(MeshOptions options, std::string& error);
    ~MeshNetwork() override; // the thread removes this client's files and ends

    void announce(const Identity& self) override;
    void tick() override {} // (the thread keeps the network up)
    std::vector<Identity> peers() const override;
    void send(const std::string& uuid, std::vector<std::byte> bytes) override;
    std::vector<std::vector<std::byte>> receive() override;

    std::uint16_t port() const;
    // Tests: waits up to wait_ms for something to receive(); has the thread scan the folder now and waits for it
    // (false: not within wait_ms).
    void wait(int wait_ms);
    bool scan_now(int wait_ms = 5000);

private:
    struct State;
    MeshNetwork();
    std::unique_ptr<State> state_;
};

} // namespace hailstone::net::actors
