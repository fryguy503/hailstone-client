#include "app/login_scene.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "assets/actor_model_hooks.h"
#include "core/log.h"
#include "net/server_files.h"
#include "platform/crash_log.h"
#include "platform/thread_name.h"
#include "render/actor_model.h"

namespace hailstone::app {

namespace {
using Clock = std::chrono::steady_clock;
long long ms(Clock::duration d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); }
constexpr double kPrepareDelay = 0.25; // the option must stay wanted this long before preparing

bool has_files(const std::filesystem::path& dir) {
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code type_ec;
        if (it->is_regular_file(type_ec)) return true;
    }
    return false;
}

// The server's rules, links and folder over the game's files, as apply_server_profile sets them.
LoginSceneFiles read_files(const LoginSceneRequest& in) {
    LoginSceneFiles out;
    std::vector<GameDir::OverlayLink> links;
    if (in.overlay) links = net::asset_folder_links(in.overlay->parent_path());
    out.any = !links.empty() || (in.overlay && has_files(*in.overlay));
    out.changed = in.game.overlay() != in.overlay;
    if (!out.changed) return out;
    if (in.overlay) out.only = net::server_asset_only(in.overlay->parent_path());
    out.game = in.game;
    if (out.only)
        out.game.set_overlay_filter([only = *out.only](std::string_view name) { return net::asset_counts(only, name); });
    else out.game.set_overlay_filter({});
    out.game.set_overlay_links(std::move(links));
    out.game.set_overlay(in.overlay);
    return out;
}

// The archives with the scene's library in them, the picked character's model built there and dressed: what the frame
// that shows it would otherwise wait for.
assets::CharacterArchiveCache prepare_characters(const LoginSceneRequest& in, bool changed,
                                                 const std::shared_ptr<const game::HeightTables>& heights) {
    assets::CharacterArchiveCache cache = in.characters && !changed ? *in.characters
                                                                    : assets::CharacterArchiveCache(in.luclin);
    const auto library = cache.prepare(in.game, in.zone);
    if (!library) return cache;
    if (in.armor_filter) library->set_new_armor_filter(*in.armor_filter); // first: it decides the look
    // An extension's model (assets/actor_model_hooks.h) is made where it is drawn.
    if (assets::has_extra_actor_model(in.model.race)) return cache;
    render::ActorModelQueue models;
    if (const auto choice = models.lookup(library, heights, in.model.race, in.model.gender, false);
        choice && choice->model)
        library->dress(*choice->model, in.model.appearance);
    return cache;
}
} // namespace

struct LoginScenePrep::Job {
    LoginSceneRequest request; // the thread's alone
    const Clock::time_point began = Clock::now();
    std::atomic<bool> dropped{false}; // set under the mutex
    std::atomic<bool> idle{false};    // the thread is about to end, with nothing left to free
    std::mutex mutex; // guards everything below
    std::optional<LoginSceneFiles> files;
    Result result;
    bool done = false;
    Clock::time_point ended;
};

LoginScenePrep::~LoginScenePrep() { wait_ended(); }

bool LoginScenePrep::start(LoginSceneRequest request) {
    drop();
    if (thread_.joinable()) {
        if (!running_->idle) return false;
        thread_.join();
    }
    auto job = std::make_shared<Job>();
    job->request = std::move(request);
    log::info("login scene: preparation begun (characters for {})", job->request.zone);
    thread_ = std::thread([job] {
        const platform::CrashStack crash_stack; // a report even when the stack runs out
        platform::name_thread("login scene");
        LoginSceneRequest& in = job->request;
        Result result;
        // One step after another; a dropped job begins none, so whoever waits for the thread waits for one at most.
        const auto step = [&job](const char* what, auto&& work) {
            if (job->dropped) return false;
            try {
                work();
                return true;
            } catch (const std::exception& e) {
                log::error("login scene: {} failed: {}", what, e.what());
            } catch (...) {
                log::error("login scene: {} failed", what);
            }
            return false;
        };
        bool changed = false;
        const bool ok = step("the server's files", [&] {
            LoginSceneFiles files = read_files(in);
            changed = files.changed;
            if (changed) in.game = files.game;
            std::lock_guard lock(job->mutex);
            job->files = std::move(files);
        }) && step("heights", [&] {
            auto text = [&](std::string_view file) {
                auto bytes = in.game.read(file);
                return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size())
                             : std::string();
            };
            result.heights = std::make_shared<const game::HeightTables>(
                game::parse_height_tables(text("racedata.txt"), text("Resources/moddat.ini")));
        });
        if (ok && (in.objects || changed)) step("the object index", [&] { result.objects = read_object_index(in.game); });
        if (ok && (!step("characters", [&] { result.characters = prepare_characters(in, changed, result.heights); })))
            result.characters.reset();
        in = {}; // here, not with the job, which the main thread may let go last
        Result leftover;
        {
            std::lock_guard lock(job->mutex);
            job->ended = Clock::now();
            if (job->dropped) leftover = std::move(result);
            else job->result = std::move(result);
            job->done = true;
        }
        leftover = {};
        log::info("login scene: preparation done in {} ms", ms(job->ended - job->began));
        job->idle = true;
    });
    running_ = job;
    job_ = std::move(job);
    return true;
}

std::optional<LoginSceneFiles> LoginScenePrep::take_files() {
    if (!job_) return std::nullopt;
    std::lock_guard lock(job_->mutex);
    return std::exchange(job_->files, std::nullopt);
}

bool LoginScenePrep::started() const { return job_ != nullptr; }

bool LoginScenePrep::ready() const {
    if (!job_) return false;
    std::lock_guard lock(job_->mutex);
    return job_->done;
}

LoginScenePrep::Result LoginScenePrep::take() {
    if (!job_) return {};
    Result result;
    {
        std::lock_guard lock(job_->mutex);
        if (!job_->done) return {};
        result = std::move(job_->result);
    }
    job_.reset();
    return result;
}

void LoginScenePrep::drop() {
    const auto job = std::exchange(job_, nullptr);
    if (!job) return;
    log::info("login scene: dropped after {} ms", ms(Clock::now() - job->began));
    Result built;
    std::lock_guard lock(job->mutex);
    job->dropped = true;
    if (job->done) built = std::move(job->result);
}

void LoginScenePrep::wait_ended() {
    drop();
    if (thread_.joinable()) thread_.join();
}

LoginSceneStep LoginSceneGate::step(const LoginSceneWish& wish, bool ready, double now_seconds) {
    if (!wish.on) {
        failed_.reset();
        standing_losses_ = 0;
        timer_armed_ = false;
        loading_ = false;
        if (state_ == State::Off) return LoginSceneStep::None;
        state_ = State::Off;
        return LoginSceneStep::Drop;
    }
    const auto failed_key = std::make_pair(wish.server, wish.scene);
    if (failed_ && failed_key != *failed_) {
        failed_.reset();
        standing_losses_ = 0;
    }
    const bool same = wish.server == server_ && wish.scene == scene_;
    // Preparing does not need the script's free area: only loading and showing do.
    const bool wanted = wish.on && wish.idle && wish.base_files && wish.has_look &&
                        !(failed_ && failed_key == *failed_);
    const bool want = wanted && wish.area;
    switch (state_) {
    case State::Off:
        if (!wanted) {
            timer_armed_ = false;
            return LoginSceneStep::None;
        }
        if (wish.startup) {
            if (!same) standing_losses_ = 0;
            state_ = State::Preparing;
            server_ = wish.server;
            scene_ = wish.scene;
            timer_armed_ = false;
            loading_ = false;
            return LoginSceneStep::Prepare;
        }
        if (!timer_armed_ || timer_server_ != wish.server || timer_scene_ != wish.scene) {
            timer_armed_ = true;
            timer_server_ = wish.server;
            timer_scene_ = wish.scene;
            timer_since_ = now_seconds;
            return LoginSceneStep::None;
        }
        if (now_seconds - timer_since_ < kPrepareDelay) return LoginSceneStep::None;
        if (!same) standing_losses_ = 0;
        state_ = State::Preparing;
        server_ = wish.server;
        scene_ = wish.scene;
        timer_armed_ = false;
        loading_ = false;
        return LoginSceneStep::Prepare;
    case State::Preparing:
        if (!wish.idle || !same) {
            if (!same) standing_losses_ = 0;
            state_ = State::Off;
            loading_ = false;
            timer_armed_ = false;
            return LoginSceneStep::Drop;
        }
        if (loading_) return LoginSceneStep::None;
        if (ready && want) {
            loading_ = true;
            return LoginSceneStep::Load;
        }
        return LoginSceneStep::None;
    case State::Loaded:
        if (!wish.idle || !same) {
            if (!same) standing_losses_ = 0;
            state_ = State::Off;
            loading_ = false;
            timer_armed_ = false;
            return LoginSceneStep::Drop;
        }
        return LoginSceneStep::None;
    }
    return LoginSceneStep::None;
}

void LoginSceneGate::loaded(bool ok) {
    loading_ = false;
    if (ok) {
        if (state_ != State::Off) state_ = State::Loaded;
        return;
    }
    if (state_ == State::Preparing || state_ == State::Loaded) failed_ = std::make_pair(server_, scene_);
    state_ = State::Off;
    timer_armed_ = false;
}

bool LoginSceneGate::device_lost(bool restart_requested, bool while_loading, bool retained) {
    if (state_ == State::Off) return true;
    const bool stands = retained && state_ == State::Loaded && !while_loading;
    loading_ = false;
    timer_armed_ = false;
    if (restart_requested) {
        if (stands) return false;
        state_ = State::Off;
        return true;
    }
    if (while_loading) {
        failed_ = std::make_pair(server_, scene_);
        standing_losses_ = 0;
        state_ = State::Off;
        return true;
    }
    if (state_ == State::Preparing) {
        state_ = State::Off;
        return true;
    }
    ++standing_losses_;
    if (standing_losses_ >= 2) failed_ = std::make_pair(server_, scene_);
    else if (stands) return false;
    state_ = State::Off;
    return true;
}

void LoginSceneGate::gone() {
    state_ = State::Off;
    loading_ = false;
    timer_armed_ = false;
}

bool LoginSceneGate::shown(const LoginSceneWish& wish) const {
    return state_ == State::Loaded && wish.on && wish.idle && wish.has_look && wish.area;
}

bool LoginSceneGate::side(const LoginSceneWish& wish) const {
    if (!wish.on || !wish.picked || wish.setup) return false;
    if (!wish.has_look) return true;
    if (!wish.base_files) return false;
    return !failed(wish);
}

bool LoginSceneGate::failed(const LoginSceneWish& wish) const {
    return failed_ && failed_->first == wish.server && failed_->second == wish.scene;
}

bool LoginSceneGate::note(const LoginSceneWish& wish) {
    return wish.on && wish.idle && wish.picked && !wish.has_look;
}

bool LoginHoldGate::holding(const LoginHoldWish& wish, double since_start) {
    if (release_ != LoginHoldRelease::None) return false;
    const auto release = [&](LoginHoldRelease why) {
        release_ = why;
        return false;
    };
    if (!login_hold_start(wish.normal_start, wish.option_on, wish.has_look, wish.setup))
        return release(LoginHoldRelease::NotWanted);
    if (wish.scene_shown) return release(LoginHoldRelease::SceneShown);
    if (wish.scene_failed) return release(LoginHoldRelease::SceneFailed);
    if (wish.device_lost) return release(LoginHoldRelease::DeviceLost);
    if (since_start >= timeout_) return release(LoginHoldRelease::Timeout);
    return true;
}

} // namespace hailstone::app
