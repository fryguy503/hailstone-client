#pragma once

// A headless box's end of the stream link (net/box_link.h; docs/research/headless-boxes.md, "Transport", step 2d):
// its publisher, whose port and epoch go in the box's status file, and its subscription to the display's publisher,
// whose port the display writes in display.stream (core/box_status.h). The box's stream goes to the display, and
// the display's messages to BoxLogin::stream_request. With no display running, the stream goes nowhere and the
// box's watch is none; a display gone or replaced is a watch of none until the new one says otherwise.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "net/box_stream.h"

namespace hailstone::net::box { class LinkSocket; }

namespace hailstone::app {

class BoxLogin;

class BoxStreamLink {
public:
    // The socket opened (on box.wake(), so a display's message wakes the box's loop) and the box's stream sink set
    // to it, under a new epoch; nullptr (and `error`) when it cannot open. Made before box.start(); it goes before
    // the box does.
    static std::unique_ptr<BoxStreamLink> open(BoxLogin& box, std::string& error);
    ~BoxStreamLink();
    BoxStreamLink(const BoxStreamLink&) = delete;
    BoxStreamLink& operator=(const BoxStreamLink&) = delete;

    std::uint16_t port() const;
    const net::box::Epoch& epoch() const { return epoch_; }
    // The display's port as last read (nullopt: none runs): connected to, or the one gone left.
    void set_display(std::optional<std::uint16_t> port);
    std::optional<std::uint16_t> display() const;
    // Once a pass, before the box's update: what the display sent, to the box.
    void update();
    // Tests: waits up to wait_ms for a message from the display.
    void wait(int wait_ms);

private:
    struct Shared;
    BoxStreamLink(BoxLogin& box, std::shared_ptr<Shared> shared, net::box::Epoch epoch)
        : box_(box), shared_(std::move(shared)), epoch_(epoch) {}

    BoxLogin& box_;
    std::shared_ptr<Shared> shared_; // (the stream sink holds it too)
    net::box::Epoch epoch_{};
};

} // namespace hailstone::app
