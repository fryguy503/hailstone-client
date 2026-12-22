#include "app/box_stream_link.h"

#include <utility>
#include <vector>

#include "app/box_app.h"
#include "core/log.h"
#include "net/box_link.h"

namespace hailstone::app {

struct BoxStreamLink::Shared {
    std::unique_ptr<net::box::LinkSocket> socket;
    std::optional<std::uint16_t> display; // the display's port, connected to
};

std::unique_ptr<BoxStreamLink> BoxStreamLink::open(BoxLogin& box, std::string& error) {
    const net::box::Epoch epoch = net::box::new_epoch();
    auto socket = net::box::LinkSocket::open(net::box::box_topic(epoch), &box.wake(), error);
    if (!socket) return nullptr;
    auto shared = std::make_shared<Shared>();
    shared->socket = std::move(socket);
    // The stream: to the display, when one runs; otherwise nowhere. (The sink keeps the socket while the box's
    // streamer has it, after this link has gone.)
    box.set_stream_sink(
        [shared](std::vector<std::byte> message) {
            if (shared->display) shared->socket->publish(std::string(net::box::kStreamTopic), std::move(message));
        },
        epoch);
    return std::unique_ptr<BoxStreamLink>(new BoxStreamLink(box, std::move(shared), epoch));
}

BoxStreamLink::~BoxStreamLink() {
    if (shared_->display) shared_->socket->disconnect(*shared_->display);
    shared_->display.reset();
}

std::uint16_t BoxStreamLink::port() const { return shared_->socket->port(); }

std::optional<std::uint16_t> BoxStreamLink::display() const { return shared_->display; }

void BoxStreamLink::set_display(std::optional<std::uint16_t> port) {
    if (port == shared_->display) return;
    if (shared_->display) {
        shared_->socket->disconnect(*shared_->display);
        // What the old display watched is nothing to the new one (or to none): it says what it wants.
        box_.display_changed();
    }
    shared_->display = port;
    box_.set_display_present(port.has_value());
    if (port) {
        log::info("box: the display's stream link is on port {}", *port);
        shared_->socket->connect(*port);
    }
}

void BoxStreamLink::update() {
    for (auto& m : shared_->socket->receive()) {
        if (!shared_->display) continue; // (from a display gone)
        box_.stream_request(m.body);
    }
}

void BoxStreamLink::wait(int wait_ms) { shared_->socket->wait(wait_ms); }

} // namespace hailstone::app
