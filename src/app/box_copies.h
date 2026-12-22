#pragma once

// The display's copies of the headless boxes (docs/research/headless-boxes.md, "The display's copies", step 2e).
//
// BoxCopy is one box's copy: the stream's receiver (net/box_receiver.h) and an observer GameConnection over mirror
// sessions fed what the stream gives, built from the box's character. A copy not drawn (the worker's) applies the
// stream under a ui_revision::Mute, bumping no HUD revision; its connection keeps no presentation cues
// (ConnectionOptions::presentation off), and it lets go of what the window's UI would take (the chat, the server's
// requests, the zone to load). A drawn copy (the attached box's, on the frame: set_drawn) keeps them all for the window
// and bumps revisions as a window's own connection does.
//
// Chat (step 3c): a copy's own chat, made from the packets it decodes, is always let go; what the window shows is the
// box's lines (net::box::ChatLine), which carry what the box's scripts and plugins write too. The box sends them while
// attached, its ring first; the copy holds them (at most kChatKept) for BoxCopies, which gives the frame each line
// once (take_chat).
//
// BoxCopies is the display's set: the stream link's display end (net/box_link.h) and the copies, on a worker thread
// of their own, so a catch-up is decoded off the frame's thread. It keeps every box's latest own state (a box list
// with vitals, zone and target needs no more) and one copy: the box kept (keep(), the box last attached), watched as
// a kept copy. Every other box is watched as none, and its copy, if it had one, is dropped. The frame gives it the
// boxes from their status files and reads what it gathered; the kept copy itself only under with_copy's lock, which
// the worker holds while it applies a batch.
//
// Attached (attach(), step 3b; "Attaching"), the box is watched as attached and its copy, once valid, is handed to the
// frame: from then on the frame owns it and applies that box's messages itself, in update() between frames (the
// worker passes them on unapplied), so nothing the renderer or UI reads changes under it and no lock is held while
// it is read. Detached, the copy goes back to the worker as the kept one, with the messages the frame had not taken
// yet applied first.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/box_status.h"
#include "net/box_receiver.h"
#include "app/box_remote_ui.h"
#include "net/box_stream.h"
#include "net/game_connection.h"
#include "net/mirror_session.h"


namespace hailstone::app {

class BoxCopy {
public:
    using Clock = net::box::StreamReceiver::Clock;

    BoxCopy(const GameDir& game, net::ConnectionOptions options, std::string character);

    // One message of the box's stream: the copy built again, moved to another zone or followed. A message for the
    // box (a resync) when the stream needs one. Called on the thread that owns the copy (the worker's, or the frame's
    // while it is drawn).
    std::optional<std::vector<std::byte>> receive(std::span<const std::byte> bytes, Clock::time_point now);
    // A resync asked again when the last went unanswered.
    std::optional<std::vector<std::byte>> tick(Clock::time_point now) { return receiver_.tick(now); }
    // The box sends its catch-up unasked (a watch from none): none is asked for meanwhile (StreamReceiver).
    void expect_catchup(Clock::time_point now) { receiver_.expect_catchup(now); }

    // The copy follows the box's stream (a catch-up applied, no gap since).
    bool valid() const { return receiver_.valid(); }
    // The box's chat lines as they came, since the last call; dropped when it stops being drawn.
    std::vector<net::box::ChatLine> take_chat() { return std::exchange(chat_, {}); }
    static constexpr std::size_t kChatKept = 2000;
    // The box's requests kept until the display takes them (each frame while attached). An Options page asks to watch
    // every option it shows at once (net::box::DisplayRequest WatchOption): well past a frame's few. The display
    // watches at most DisplayOptionsFeed::kMaxWatched (1024), each with its choices too.
    static constexpr std::size_t kDisplayRequestsKept = 4096;

    // Drawn (the attached box's, on the frame): its connection keeps the presentation cues and what the window takes
    // (chat, the server's requests, the zone to load), and applying the stream bumps UI revisions; turning it on
    // bumps every game revision once, so no cached window keeps what it read of another character. Not drawn: none
    // of that (the default).
    void set_drawn(bool on);
    bool drawn() const { return drawn_; }

    // Null until the first catch-up ends. A resync's catch-up builds a new one (builds() counts them).
    const net::GameConnection* connection() const { return conn_.get(); }
    net::GameConnection* connection() { return conn_.get(); }
    // The connection for a window to show (step 3d), shared: the window holds it while it shows the box and lets go of
    // it before the copy goes back to the worker (BoxCopies::attach). How many hold it, this copy among them.
    std::shared_ptr<net::GameConnection> shared_connection() const { return conn_; }
    long connection_holders() const { return conn_.use_count(); }
    const net::box::StreamReceiver& receiver() const { return receiver_; }
    const std::string& character() const { return character_; }
    int builds() const { return builds_; }
    // The box's windows as its stream brings them (step 5, app/box_remote_ui.h): taken only while drawn, forgotten
    // when it stops being drawn or the stream starts again (a catch-up: something may have been lost).
    const BoxRemoteUi& remote_ui() const { return remote_ui_; }
    // The box's chat windows' layout as it last sent it (net/box_stream.h ChatLayout), and how many it sent: the
    // display's chat windows take it while the box is shown.
    const std::vector<std::pair<std::string, std::string>>& chat_layout() const { return chat_layout_; }
    std::uint64_t chat_layouts() const { return chat_layouts_; }
    // The box's character UI settings that came since the last call (net/box_stream.h UiSettings): `whole` when they
    // are all of them (the display's go first), else changes (an empty value: the key gone).
    struct UiSettings {
        bool whole = false;
        std::vector<std::pair<std::string, std::string>> entries;
    };
    UiSettings take_ui_settings() {
        UiSettings out{std::exchange(ui_settings_whole_, false), std::move(ui_settings_)};
        ui_settings_.clear();
        return out;
    }
    // What the box's windows asked of the display since the last call (net/box_stream.h DisplayRequest), in order.
    std::vector<net::box::DisplayRequest> take_display_requests() { return std::exchange(display_requests_, {}); }

private:
    const GameDir& game_;
    net::ConnectionOptions options_;
    std::string character_;
    net::box::StreamReceiver receiver_;
    std::shared_ptr<net::MirrorSession::Feed> world_feed_, zone_feed_;
    std::shared_ptr<net::GameConnection> conn_;
    int builds_ = 0;
    bool drawn_ = false;
    std::vector<net::box::ChatLine> chat_;
    BoxRemoteUi remote_ui_;
    std::vector<std::pair<std::string, std::string>> chat_layout_;
    std::uint64_t chat_layouts_ = 0;
    std::vector<std::pair<std::string, std::string>> ui_settings_;
    bool ui_settings_whole_ = false;
    std::vector<net::box::DisplayRequest> display_requests_;
    std::uint64_t display_requests_dropped_ = 0;

    void drop_requests();
};

namespace detail { struct BoxCopiesWorker; }

class BoxCopies {
public:
    using Clock = std::chrono::steady_clock;

    // A box as its status file says (core/box_status.h).
    struct Box {
        net::box::Epoch epoch{};
        std::uint16_t port = 0;
        std::string character;
        std::string world{};   // its status's (a window showing it finds the character's folder by it)
        std::string account{}; // the set's entry it plays (the caller's: box_from_status leaves it empty)
        bool operator==(const Box&) const = default;
    };
    // The box a status names, when the display may reach it: it says where its link listens, under an epoch, and runs
    // `build` (the display's: core/build_info.h build_version), since both sides decode the same packets. Otherwise
    // nullopt, and `refused` says why when it is the build.
    static std::optional<Box> box_from_status(const BoxStatus& status, std::string_view build,
                                              std::string* refused = nullptr);
    // The kept copy, as the worker last left it.
    struct CopyState {
        net::box::Epoch epoch{};
        bool valid = false;
        int builds = 0;
        std::uint64_t resyncs = 0;
        bool lent = false; // handed to the frame (attached): the rest is as it was then
    };

    // The link opened and the worker started; nullptr (and `error`) when the link cannot open. `game` outlives it.
    // `options.files`: the game files every copy reads (the window's connection's); none: loaded once on the worker.
    static std::unique_ptr<BoxCopies> open(const GameDir& game, net::ConnectionOptions options, std::string& error);
    ~BoxCopies(); // the worker stopped, the copies dropped
    BoxCopies(const BoxCopies&) = delete;
    BoxCopies& operator=(const BoxCopies&) = delete;

    // The port the display's link publishes on (for display.stream).
    std::uint16_t port() const;
    // The boxes as last read: new ones connected to, gone ones left (their own state forgotten, their copy dropped).
    void set_boxes(std::vector<Box> boxes);
    // The box whose copy is built and kept live (none: no copy); any other copy is dropped. Ignored while another box
    // is attached: the attached box is the one kept.
    void keep(std::optional<net::box::Epoch> epoch);

    // The frame's side of attaching (step 3b). The box shown (none: detached): watched as attached, kept, and its copy
    // handed to the frame once it is valid. Detaching or attaching another gives the frame's copy back to the worker
    // (not drawn) as the kept one; attaching another drops it there. A box gone from set_boxes() detaches, its copy
    // dropped.
    void attach(std::optional<net::box::Epoch> epoch);
    std::optional<net::box::Epoch> attached_box() const { return attached_box_; }
    // The attached box's copy, the frame's and drawn: null until the worker hands it over.
    BoxCopy* attached() { return attached_.get(); }
    const BoxCopy* attached() const { return attached_.get(); }
    // Its connection, for the window to show in place of its own (step 3d): null until the hand-over. The window holds
    // it while it shows the box and lets go of it before it detaches or attaches another; a copy whose connection the
    // window still holds then is dropped rather than given back (the worker would apply the stream to it under the
    // window's reads) and the kept copy is built again.
    std::shared_ptr<net::GameConnection> shown() const {
        return attached_ ? attached_->shared_connection() : nullptr;
    }
    struct Update {
        bool handed_over = false; // the copy arrived on this update
        bool rebuilt = false;     // a resync's catch-up built its connection again (another object)
        // The attached box went (set_boxes no longer has it): detached, its copy dropped. The window lets go of the
        // connection it showed and returns to the login screen.
        bool box_gone = false;
        std::size_t messages = 0; // the box's messages applied on this update (step 3e's frame cost)
        // shown() is another connection than at the last update (arrived, built again, or none): the window takes it.
        bool connection_changed() const { return handed_over || rebuilt || box_gone; }
    };
    // Once a pass on the frame, between frames: takes the copy when it is handed over, applies the box's messages to
    // it, and gives the worker what it asks of the box (a resync). Nothing while no copy is attached.
    Update update(Clock::time_point now);
    // The attached box's chat lines the frame has not had yet, in order: each of a box's lines once, the ring's after
    // a resync or a new attach to it included (by their numbers, kept per box while it runs). At most
    // BoxCopy::kChatKept wait; older ones are dropped.
    std::vector<net::ChatEvent> take_chat() { return std::exchange(chat_, {}); }
    // A command to the attached box (step 4), numbered for it and stamped with the zone its copy is in: the box runs
    // it once, and only in that zone. False (nothing sent) until the copy is handed over.
    bool send_command(net::box::Command command);
    // The body's motion while this window moves it (step 4d) to the attached box, numbered on its own; false with
    // none attached.
    bool send_motion(const net::box::Motion& motion);
    // A management command (4b: quit, camp, enter a character) to any box added, attached or not. False (nothing
    // sent) for a box not in the last set_boxes(), or a gameplay command (a Line: send_command's).
    bool send_management(const net::box::Epoch& epoch, net::box::Command command);
    // The remote windows (step 5): the display's UI, sent to the attached box once its copy is the frame's and again
    // when it changes; then one frame asked for at a time (the next once the last came, or after kUiAskAgain).
    void set_ui_setup(const net::box::UiSetup& setup);
    // The attached box's windows as they came (null until its copy is the frame's).
    const BoxRemoteUi* remote_ui() const { return attached_ ? &attached_->remote_ui() : nullptr; }
    static constexpr std::chrono::milliseconds kUiAskAgain{500};
    // The display's input for the attached box's windows (step 4, app/box_remote_input.h); false (nothing sent) with
    // no copy the frame's.
    bool send_ui_input(std::span<const net::box::UiInputEvent> events);
    // The display's options the attached box's windows watch (net/box_stream.h DisplayOptions).
    bool send_display_options(std::span<const net::box::DisplayOption> options);

    // Every box's latest own state, by epoch.
    std::map<net::box::Epoch, net::box::OwnState> own_states() const;
    std::optional<CopyState> copy_state() const;
    // The latest box that asked to be attached to (/foreground in it, step 3a) since the last call; a request from a
    // box not added (an old run's epoch) is dropped. Only the latest is kept: a broadcast that reaches several boxes
    // ends on the last request to arrive.
    std::optional<net::box::Epoch> take_attach_request();
    // Calls `read` with the kept copy's connection, between the worker's batches; false (not called) when there is
    // no copy, or it has no connection yet.
    bool with_copy(const std::function<void(const net::GameConnection&)>& read) const;

private:
    explicit BoxCopies(std::unique_ptr<detail::BoxCopiesWorker> worker);
    void queue_command(const net::box::Epoch& epoch, std::uint32_t zone_generation, const net::box::Command& command);
    std::unique_ptr<detail::BoxCopiesWorker> worker_;
    // The frame's own.
    std::optional<net::box::Epoch> attached_box_;
    std::unique_ptr<BoxCopy> attached_;
    std::map<net::box::Epoch, std::uint64_t> chat_shown_; // the last line's number given to the frame, per box
    std::map<net::box::Epoch, std::uint64_t> commands_sent_; // the last command's sequence, per box
    std::map<net::box::Epoch, std::uint64_t> motions_sent_;  // the last motion's, per box
    std::vector<net::box::Epoch> boxes_;                     // the last set_boxes()'s
    bool box_gone_ = false; // (said at the next update)
    void send_to_attached(std::vector<std::byte> message);
    void update_ui(Clock::time_point now, bool handed_over);
    std::optional<net::box::UiSetup> ui_setup_;
    bool ui_setup_sent_ = false;               // to the attached box since its copy came or the setup changed
    std::optional<Clock::time_point> ui_asked_; // the frame asked for and not yet come
    std::uint64_t ui_answers_ = 0;             // the remote UI's frames and refusals when it was asked
    std::vector<net::ChatEvent> chat_;
};

} // namespace hailstone::app
