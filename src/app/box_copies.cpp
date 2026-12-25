#include "app/box_copies.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#include "core/log.h"
#include "core/loop_wake.h"
#include "core/ui_revision.h"
#include "net/box_link.h"
#include "platform/thread_name.h"

namespace hailstone::app {

namespace {

// The worker wakes at least this often when nothing comes: a resync to ask again, the watches to repeat.
constexpr auto kWorkerTick = std::chrono::milliseconds(100);

} // namespace

BoxCopy::BoxCopy(const GameDir& game, net::ConnectionOptions options, std::string character)
    : game_(game), options_(std::move(options)), character_(std::move(character)) {
    options_.presentation = false; // (not drawn)
}

std::optional<std::vector<std::byte>> BoxCopy::receive(std::span<const std::byte> bytes, Clock::time_point now) {
    // Not drawn: what it changes is no HUD's.
    const core::ui_revision::Mute mute(!drawn_);
    auto r = receiver_.receive(bytes, now);
    if (r.reset) {
        world_feed_ = std::make_shared<net::MirrorSession::Feed>();
        zone_feed_ = std::make_shared<net::MirrorSession::Feed>();
        conn_ = std::make_shared<net::GameConnection>(game_, options_);
        conn_->start_observe(std::make_unique<net::MirrorSession>(world_feed_),
                             std::make_unique<net::MirrorSession>(zone_feed_), character_);
        ++builds_;
    } else if (conn_ && r.zone_changed) {
        conn_->observe_zone_change();
    }
    if (conn_) {
        for (auto& p : r.packets)
            (p.stream == net::box::Stream::World ? world_feed_ : zone_feed_)->in.push_back(std::move(p.packet));
        conn_->update();
        if (r.own) conn_->apply_own_state(*r.own);
        if (r.possessions) conn_->apply_own_possessions(*r.possessions);
        // The copy's own chat is never shown: the box's lines are (3c).
        while (conn_->poll_chat()) {
        }
        if (!drawn_) drop_requests();
    }
    // The box's windows, drawn only: what a catch-up follows may have lost a texture's part or a frame.
    if (r.reset) remote_ui_.reset();
    if (drawn_) {
        if (!r.ui_names.empty()) remote_ui_.names(r.ui_names);
        if (r.ui_texture) remote_ui_.texture(*r.ui_texture);
        if (r.ui_frame) remote_ui_.frame(*r.ui_frame);
    }
    if (r.chat_layout) {
        chat_layout_ = std::move(*r.chat_layout);
        ++chat_layouts_;
    }
    if (r.ui_settings) {
        if (r.ui_settings_whole) {
            ui_settings_.clear();
            ui_settings_whole_ = true;
        }
        for (auto& e : *r.ui_settings) ui_settings_.push_back(std::move(e));
    }
    // (taken each frame while attached; kept to a bound should nobody take them. One dropped is never asked again by
    // the box, which sent it: a 64 limit lost most of the Options window's Game page, its rows left out)
    if (r.display_request) {
        if (display_requests_.size() < kDisplayRequestsKept) {
            display_requests_.push_back(std::move(*r.display_request));
        } else if (display_requests_dropped_++ == 0) {
            log::warn("box: more than {} of its requests waiting for the display: dropped", kDisplayRequestsKept);
        }
    }
    for (auto& line : r.chat) chat_.push_back(std::move(line));
    if (chat_.size() > kChatKept) chat_.erase(chat_.begin(), chat_.end() - static_cast<std::ptrdiff_t>(kChatKept));
    return std::move(r.resync);
}

void BoxCopy::set_drawn(bool on) {
    if (on == drawn_) return;
    drawn_ = on;
    options_.presentation = on; // (a connection built again by a resync)
    if (conn_) conn_->set_presentation(on);
    if (on) {
        if (conn_) conn_->observe_show(); // (its zone to load again: the window loads it)
        core::ui_revision::bump_game();
    } else {
        chat_.clear();
        remote_ui_.reset();
        if (conn_) drop_requests();
    }
}

void BoxCopy::drop_requests() {
    // What the window or its stock windows take from a connection, which a copy not drawn has none of: the journal's
    // lines, the server's window requests, links and tips, and the zone to load. (Its chat goes whether drawn or not.)
    (void)conn_->take_journal_lines();
    (void)conn_->take_server_window_requests();
    (void)conn_->take_web_links();
    (void)conn_->take_context_tips();
    (void)conn_->take_zone_to_load();
}

namespace detail {

struct BoxCopiesWorker {
    using Box = BoxCopies::Box;
    using Clock = BoxCopies::Clock;

    BoxCopiesWorker(const GameDir& g, net::ConnectionOptions o) : game(g), options(std::move(o)) {}

    const GameDir& game;
    net::ConnectionOptions options; // (its game files loaded on the worker with the first copy, when none were given)
    core::LoopWake wake; // (before the link, which notifies it)
    std::unique_ptr<net::box::DisplayLink> link; // the worker's alone, but for its port
    std::thread thread;

    // Between the threads.
    mutable std::mutex mutex;
    std::optional<std::vector<Box>> boxes_in;
    std::optional<std::optional<net::box::Epoch>> keep_in;
    bool stop = false;
    std::map<net::box::Epoch, net::box::OwnState> own;
    std::optional<BoxCopies::CopyState> state;
    std::optional<net::box::Epoch> attach_request;
    // Attaching (step 3b): the box shown, as the frame last said; the attached copy handed over and not taken yet;
    // the box's messages for the copy the frame holds; a copy the frame gave back; what the frame asks of the box.
    std::optional<std::optional<net::box::Epoch>> attach_in;
    std::unique_ptr<BoxCopy> handover;
    net::box::Epoch handover_epoch{};
    std::vector<std::vector<std::byte>> to_frame;
    std::unique_ptr<BoxCopy> returned;
    bool dropped = false; // the frame dropped the copy it had rather than give it back (the window held it)
    std::vector<std::pair<net::box::Epoch, std::vector<std::byte>>> from_frame;

    // The copy, under its own lock: the worker holds it while it applies a batch, with_copy while it reads.
    mutable std::mutex copy_mutex;
    std::unique_ptr<BoxCopy> copy;
    net::box::Epoch copy_epoch{};

    // The worker's own.
    std::map<net::box::Epoch, Box> boxes;
    std::optional<net::box::Epoch> kept;
    std::optional<net::box::Epoch> attached;
    bool lent = false; // the kept copy is the frame's (handed over, or waiting to be)
    BoxCopies::CopyState lent_state;
    std::vector<std::vector<std::byte>> to_box; // the copy's resyncs, sent at the end of the pass

    net::box::Watch watch_of(const net::box::Epoch& epoch) const {
        return attached == epoch ? net::box::Watch::Attached : net::box::Watch::Copy;
    }

    void run();
    void take_boxes(std::vector<Box> in, Clock::time_point now);
    void take_keep(std::optional<net::box::Epoch> epoch, Clock::time_point now);
    // The kept box's, when it is known and has none. `watched`: the box's watch is not none, so no catch-up comes unasked
    // (the copy asks for one at its first message).
    void make_copy(Clock::time_point now, bool watched = false);
    void drop_copy();
    void take_attach(std::optional<net::box::Epoch> epoch, Clock::time_point now);
    void take_back(std::unique_ptr<BoxCopy> back, std::vector<std::vector<std::byte>> left, Clock::time_point now);
    void forget_lent(); // the frame's copy dropped there (its box gone)
    void hand_over();
};

void BoxCopiesWorker::drop_copy() {
    std::lock_guard g(copy_mutex);
    copy.reset();
}

void BoxCopiesWorker::forget_lent() {
    lent = false;
    std::lock_guard g(mutex);
    handover.reset();
    to_frame.clear();
    returned.reset();
}

void BoxCopiesWorker::take_back(std::unique_ptr<BoxCopy> back, std::vector<std::vector<std::byte>> left,
                                Clock::time_point now) {
    if (!lent) return; // (its box went meanwhile)
    lent = false;
    // What the frame had not taken yet, in order, before anything newer.
    for (auto& m : left)
        if (auto r = back->receive(m, now)) to_box.push_back(std::move(*r));
    std::lock_guard g(copy_mutex);
    copy = std::move(back);
}

void BoxCopiesWorker::hand_over() {
    if (!attached || lent || kept != attached) return;
    std::unique_ptr<BoxCopy> c;
    {
        std::lock_guard g(copy_mutex);
        if (!copy || copy_epoch != *attached || !copy->valid()) return;
        lent_state = {copy_epoch, true, copy->builds(), copy->receiver().resyncs_asked(), true};
        c = std::move(copy);
    }
    lent = true;
    std::lock_guard g(mutex);
    handover = std::move(c);
    handover_epoch = *attached;
}

void BoxCopiesWorker::take_attach(std::optional<net::box::Epoch> epoch, Clock::time_point now) {
    if (epoch == attached) return;
    const auto was = attached;
    attached = epoch;
    if (epoch) {
        // The box attached is the one kept: another kept copy is dropped, this one built if it has none.
        take_keep(epoch, now);
        if (boxes.contains(*epoch)) link->set_watch(*epoch, net::box::Watch::Attached, now);
    } else if (was && kept == was && boxes.contains(*was)) {
        // Detached: kept, back to the filtered stream.
        link->set_watch(*was, net::box::Watch::Copy, now);
    }
}

void BoxCopiesWorker::make_copy(Clock::time_point now, bool watched) {
    if (!kept || lent) return; // (lent: the frame has it)
    const auto it = boxes.find(*kept);
    if (it == boxes.end()) return; // (made once its status is read)
    // Every copy reads the same game files: the window's connection's when it gave them, else one load here.
    if (!options.files) options.files = net::GameFiles::load(game);
    {
        std::lock_guard g(copy_mutex);
        if (copy && copy_epoch == *kept) return;
        copy = std::make_unique<BoxCopy>(game, options, it->second.character);
        if (!watched) copy->expect_catchup(now);
        copy_epoch = *kept;
    }
    // A watch from none to a copy: the box answers with the catch-up unasked.
    link->set_watch(*kept, watch_of(*kept), now);
}

void BoxCopiesWorker::take_boxes(std::vector<Box> in, Clock::time_point now) {
    std::map<net::box::Epoch, Box> next;
    for (auto& b : in) next[b.epoch] = std::move(b);
    for (const auto& [epoch, b] : boxes) {
        if (next.contains(epoch)) continue;
        link->remove_box(epoch);
        {
            std::lock_guard g(mutex);
            own.erase(epoch);
            if (attach_request == epoch) attach_request.reset();
        }
        if (kept == epoch) drop_copy();
        if (attached == epoch) {
            attached.reset();
            forget_lent();
        }
    }
    for (const auto& [epoch, b] : next) link->add_box(epoch, b.port); // (again for a new port; nothing for the same)
    boxes = std::move(next);
    make_copy(now);
}

void BoxCopiesWorker::take_keep(std::optional<net::box::Epoch> epoch, Clock::time_point now) {
    if (epoch == kept) return;
    if (attached && epoch != attached) return; // (the attached box is the one kept)
    if (kept) {
        // The copy dropped, and the box's stream with it: back to its own state alone.
        if (boxes.contains(*kept)) link->set_watch(*kept, net::box::Watch::None, now);
        drop_copy();
    }
    kept = epoch;
    make_copy(now);
}

void BoxCopiesWorker::run() {
    // Nothing on this thread is drawn: whatever it changes bumps no HUD revision.
    const core::ui_revision::Mute mute;
    for (;;) {
        std::optional<std::vector<Box>> new_boxes;
        std::optional<std::optional<net::box::Epoch>> new_keep, new_attach;
        std::unique_ptr<BoxCopy> back;
        bool was_dropped = false;
        std::vector<std::vector<std::byte>> left;
        std::vector<std::pair<net::box::Epoch, std::vector<std::byte>>> asked;
        {
            std::lock_guard g(mutex);
            if (stop) break;
            new_boxes.swap(boxes_in);
            new_keep.swap(keep_in);
            new_attach.swap(attach_in);
            back = std::move(returned);
            if (std::exchange(dropped, false)) {
                // (its messages for the frame go with it)
                was_dropped = true;
                to_frame.clear();
            }
            // Handed over but never taken: the frame attached elsewhere first (it takes only its own box's).
            if (!back && new_attach && *new_attach != attached && handover) back = std::move(handover);
            if (back) left.swap(to_frame);
            asked.swap(from_frame);
        }
        auto now = Clock::now();
        if (back) take_back(std::move(back), std::move(left), now);
        if (was_dropped) lent = false;
        if (new_boxes) take_boxes(std::move(*new_boxes), now);
        if (new_keep) take_keep(*new_keep, now);
        if (new_attach) take_attach(*new_attach, now);
        if (was_dropped) make_copy(now, true); // (the kept box's again, unless attaching another made one)
        for (auto& [epoch, m] : asked) link->send(epoch, std::move(m));

        auto messages = link->receive();
        now = Clock::now();
        std::vector<std::pair<net::box::Epoch, net::box::OwnState>> owns;
        std::vector<std::vector<std::byte>> for_frame;
        {
            std::lock_guard g(copy_mutex);
            for (auto& in : messages) {
                const auto kind = net::box::message_kind(in.message);
                if (kind == static_cast<std::uint16_t>(net::box::Kind::AttachRequest)) {
                    // (from a box added: DisplayLink drops the rest; not the stream's, so not the copy's)
                    std::lock_guard g2(mutex);
                    attach_request = in.box;
                    continue;
                }
                if (kind == static_cast<std::uint16_t>(net::box::Kind::OwnState))
                    if (auto m = net::box::parse_box_message(in.message); m && m->own) owns.emplace_back(in.box, *m->own);
                if (in.box != copy_epoch) continue;
                if (copy) {
                    if (auto r = copy->receive(in.message, now)) to_box.push_back(std::move(*r));
                } else if (lent) {
                    for_frame.push_back(std::move(in.message)); // (the frame's copy applies it)
                }
            }
            if (copy)
                if (auto r = copy->tick(now)) to_box.push_back(std::move(*r));
            std::optional<BoxCopies::CopyState> s;
            if (copy)
                s = BoxCopies::CopyState{copy_epoch, copy->valid(), copy->builds(), copy->receiver().resyncs_asked(),
                                         false};
            else if (lent) s = lent_state;
            std::lock_guard g2(mutex);
            for (auto& [epoch, o] : owns)
                if (boxes.contains(epoch)) own[epoch] = std::move(o);
            for (auto& m : for_frame) to_frame.push_back(std::move(m));
            state = s;
        }
        for (auto& m : to_box) link->send(copy_epoch, std::move(m));
        to_box.clear();
        // Attached and valid: the copy is the frame's from the next message on.
        hand_over();
        link->tick(now);
        wake.wait_until(Clock::now() + kWorkerTick);
    }
}

} // namespace detail

BoxCopies::BoxCopies(std::unique_ptr<detail::BoxCopiesWorker> worker) : worker_(std::move(worker)) {}

std::unique_ptr<BoxCopies> BoxCopies::open(const GameDir& game, net::ConnectionOptions options, std::string& error) {
    auto w = std::make_unique<detail::BoxCopiesWorker>(game, std::move(options));
    w->link = net::box::DisplayLink::open(&w->wake, error);
    if (!w->link) return nullptr;
    detail::BoxCopiesWorker& worker = *w;
    worker.thread = std::thread([&worker] {
        platform::name_thread("box copies");
        try {
            worker.run();
        } catch (const std::exception& e) {
            log::warn("box copies: the worker stopped: {}", e.what());
        }
    });
    return std::unique_ptr<BoxCopies>(new BoxCopies(std::move(w)));
}

BoxCopies::~BoxCopies() {
    {
        std::lock_guard g(worker_->mutex);
        worker_->stop = true;
    }
    worker_->wake.notify();
    if (worker_->thread.joinable()) worker_->thread.join();
}

std::uint16_t BoxCopies::port() const { return worker_->link->port(); }

void BoxCopies::set_boxes(std::vector<Box> boxes) {
    const auto is_attached = [&](const Box& b) { return b.epoch == *attached_box_; };
    if (attached_box_ && std::none_of(boxes.begin(), boxes.end(), is_attached)) {
        // The attached box gone: its copy with it (the worker forgets its side as it drops the box), and its lines.
        box_gone_ = true;
        chat_.clear();
        attached_.reset();
        attached_box_.reset();
        std::lock_guard g(worker_->mutex);
        worker_->attach_in = std::nullopt;
    }
    const auto gone = [&](const auto& e) {
        return std::none_of(boxes.begin(), boxes.end(), [&](const Box& b) { return b.epoch == e.first; });
    };
    std::erase_if(chat_shown_, gone);
    std::erase_if(commands_sent_, gone);
    boxes_.clear();
    for (const Box& b : boxes) boxes_.push_back(b.epoch);
    {
        std::lock_guard g(worker_->mutex);
        worker_->boxes_in = std::move(boxes);
    }
    worker_->wake.notify();
}

void BoxCopies::attach(std::optional<net::box::Epoch> epoch) {
    if (epoch == attached_box_) return;
    std::unique_ptr<BoxCopy> back = std::move(attached_);
    bool dropped = false;
    if (back && back->connection_holders() > 1) {
        // The window still shows its connection: given back, the worker would apply the stream to it under the
        // window's reads. Dropped instead (the window's hold keeps the connection, no longer fed), and the kept copy
        // built again from a catch-up.
        log::warn("box copies: the window still held the box's connection on detaching; its copy is built again");
        back.reset();
        dropped = true;
    }
    if (back) back->set_drawn(false);
    attached_box_ = epoch;
    // The display's chat starts empty for the box it shows (ClientApp::hide_box clears it): the box's ring, which it
    // sends on attaching, is all given again, not skipped as lines given before (a hide and show emptied the chat).
    if (epoch) chat_shown_.erase(*epoch);
    chat_.clear();
    ui_setup_sent_ = false; // (the next attached box hears the display's UI when its copy comes)
    ui_asked_.reset();
    {
        std::lock_guard g(worker_->mutex);
        worker_->attach_in = epoch;
        if (back) worker_->returned = std::move(back);
        if (dropped) worker_->dropped = true;
    }
    worker_->wake.notify();
}

BoxCopies::Update BoxCopies::update(Clock::time_point now) {
    Update u;
    u.box_gone = std::exchange(box_gone_, false);
    if (!attached_box_) return u;
    std::vector<std::vector<std::byte>> messages;
    {
        std::lock_guard g(worker_->mutex);
        if (!attached_ && worker_->handover && worker_->handover_epoch == *attached_box_) {
            attached_ = std::move(worker_->handover);
            u.handed_over = true;
        }
        if (attached_) messages.swap(worker_->to_frame);
    }
    if (!attached_) return u;
    if (u.handed_over) attached_->set_drawn(true);
    const int builds = attached_->builds();
    u.messages = messages.size();
    std::vector<std::vector<std::byte>> asked;
    for (auto& m : messages)
        if (auto r = attached_->receive(m, now)) asked.push_back(std::move(*r));
    if (auto r = attached_->tick(now)) asked.push_back(std::move(*r));
    u.rebuilt = attached_->builds() != builds;
    std::uint64_t& shown = chat_shown_[*attached_box_];
    for (auto& line : attached_->take_chat()) {
        if (line.number <= shown) continue; // (given already: the ring again)
        shown = line.number;
        chat_.push_back(std::move(line.event));
    }
    if (chat_.size() > BoxCopy::kChatKept)
        chat_.erase(chat_.begin(), chat_.end() - static_cast<std::ptrdiff_t>(BoxCopy::kChatKept));
    if (!asked.empty()) {
        {
            std::lock_guard g(worker_->mutex);
            for (auto& m : asked) worker_->from_frame.emplace_back(*attached_box_, std::move(m));
        }
        worker_->wake.notify();
    }
    update_ui(now, u.handed_over);
    return u;
}

void BoxCopies::send_to_attached(std::vector<std::byte> message) {
    {
        std::lock_guard g(worker_->mutex);
        worker_->from_frame.emplace_back(*attached_box_, std::move(message));
    }
    worker_->wake.notify();
}

void BoxCopies::set_ui_setup(const net::box::UiSetup& setup) {
    if (ui_setup_ == setup) return;
    ui_setup_ = setup;
    ui_setup_sent_ = false;
}

void BoxCopies::update_ui(Clock::time_point now, bool handed_over) {
    if (!attached_box_ || !attached_ || !ui_setup_) return;
    if (handed_over) ui_setup_sent_ = false; // (a new attach: the box hears the display's UI again)
    net::box::Header h;
    h.epoch = *attached_box_;
    if (!ui_setup_sent_) {
        send_to_attached(net::box::encode_ui_setup(h, *ui_setup_));
        ui_setup_sent_ = true;
        ui_asked_.reset();
    }
    // One frame at a time: the next is asked once the last came (or was refused), or the ask went unanswered.
    const BoxRemoteUi& remote = attached_->remote_ui();
    const std::uint64_t answers = remote.frames() + remote.dropped();
    if (ui_asked_ && answers == ui_answers_ && now - *ui_asked_ < kUiAskAgain) return;
    ui_asked_ = now;
    ui_answers_ = answers;
    send_to_attached(net::box::encode_ui_request(h, remote.request()));
}

bool BoxCopies::send_ui_input(std::span<const net::box::UiInputEvent> events) {
    if (!attached_box_ || !attached_) return false;
    if (events.empty()) return true;
    net::box::Header h;
    h.epoch = *attached_box_;
    for (std::size_t at = 0; at < events.size(); at += net::box::kMaxUiInputEvents) {
        const std::size_t n = std::min(net::box::kMaxUiInputEvents, events.size() - at);
        send_to_attached(net::box::encode_ui_input(h, events.subspan(at, n)));
    }
    return true;
}

bool BoxCopies::send_display_options(std::span<const net::box::DisplayOption> options) {
    if (!attached_box_ || !attached_) return false;
    net::box::Header h;
    h.epoch = *attached_box_;
    for (std::size_t at = 0; at < options.size(); at += net::box::kMaxDisplayOptions) {
        const std::size_t n = std::min(net::box::kMaxDisplayOptions, options.size() - at);
        send_to_attached(net::box::encode_display_options(h, options.subspan(at, n)));
    }
    return true;
}

bool BoxCopies::send_command(net::box::Command command) {
    if (!attached_box_ || !attached_ || net::box::management_command(command.kind)) return false;
    queue_command(*attached_box_, attached_->receiver().zone_generation(), command);
    return true;
}

bool BoxCopies::send_motion(const net::box::Motion& motion) {
    if (!attached_box_ || !attached_) return false;
    net::box::Header h;
    h.epoch = *attached_box_;
    h.sequence = ++motions_sent_[*attached_box_];
    h.zone_generation = attached_->receiver().zone_generation();
    {
        std::lock_guard g(worker_->mutex);
        worker_->from_frame.emplace_back(*attached_box_, net::box::encode_motion(h, motion));
    }
    worker_->wake.notify();
    return true;
}

bool BoxCopies::send_management(const net::box::Epoch& epoch, net::box::Command command) {
    if (!net::box::management_command(command.kind) || std::ranges::find(boxes_, epoch) == boxes_.end()) return false;
    queue_command(epoch, 0, command); // (a management command's zone generation is not read)
    return true;
}

void BoxCopies::queue_command(const net::box::Epoch& epoch, std::uint32_t zone_generation,
                              const net::box::Command& command) {
    net::box::Header h;
    h.epoch = epoch;
    h.sequence = ++commands_sent_[epoch]; // (one sequence per box for both kinds: the box runs each once)
    h.zone_generation = zone_generation;
    {
        std::lock_guard g(worker_->mutex);
        worker_->from_frame.emplace_back(epoch, net::box::encode_command(h, command));
    }
    worker_->wake.notify();
}

void BoxCopies::keep(std::optional<net::box::Epoch> epoch) {
    {
        std::lock_guard g(worker_->mutex);
        worker_->keep_in = epoch;
    }
    worker_->wake.notify();
}

std::map<net::box::Epoch, net::box::OwnState> BoxCopies::own_states() const {
    std::lock_guard g(worker_->mutex);
    return worker_->own;
}

std::optional<net::box::Epoch> BoxCopies::take_attach_request() {
    std::lock_guard g(worker_->mutex);
    return std::exchange(worker_->attach_request, std::nullopt); // (the worker clears one whose box went)
}

std::optional<BoxCopies::Box> BoxCopies::box_from_status(const BoxStatus& status, std::string_view build,
                                                         std::string* refused) {
    if (status.stream_port == 0) return std::nullopt;
    const auto epoch = net::box::epoch_from_uuid(status.epoch);
    if (!epoch) return std::nullopt;
    if (status.build != build) {
        if (refused) *refused = "it runs " + (status.build.empty() ? std::string("an older build") : status.build) +
                                ", the display " + std::string(build);
        return std::nullopt;
    }
    return Box{*epoch, status.stream_port, status.character, status.world};
}

std::optional<BoxCopies::CopyState> BoxCopies::copy_state() const {
    std::lock_guard g(worker_->mutex);
    return worker_->state;
}

bool BoxCopies::with_copy(const std::function<void(const net::GameConnection&)>& read) const {
    std::lock_guard g(worker_->copy_mutex);
    if (!worker_->copy || !worker_->copy->connection()) return false;
    read(*worker_->copy->connection());
    return true;
}

} // namespace hailstone::app
