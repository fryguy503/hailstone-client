#include "game/weather.h"

#include <algorithm>
#include <bit>
#include <charconv>

#include "core/ascii_case.h"
#include "game/scene_fog.h"

namespace hailstone::game {

namespace {

// What StartWeather asks of the display, the sound manager and the chat. The fog band goes to CDisplay's fog fields
// (game::SceneFog). StartWeather's own CDisplay_UpdateSkyWeatherAndFog is not run here: the app runs it once a frame
// (ClientApp::scene_fog_frame) with bRain, and it reads and keeps the same fields.
class Effects : public WeatherEffects {
public:
    Effects(const std::function<std::int32_t()>& random, std::int32_t zone_id, SceneFog* fog,
            const WeatherDisplay& display, bool& raining, bool& windy, std::int32_t& thunder, std::uint32_t& message)
        : random_(random), zone_id_(zone_id), fog_(fog), display_(display), raining_(raining), windy_(windy),
          thunder_(thunder), message_(message) {}
    void set_fog(std::uint32_t near_bits, std::uint32_t far_bits) override {
        if (fog_) fog_->set_weather_fog(near_bits, far_bits, display_.raining != 0);
    }
    float fog_near() override { return fog_ ? std::bit_cast<float>(fog_->display_start()) : 0.0f; }
    float fog_far() override { return fog_ ? std::bit_cast<float>(fog_->display_end()) : 0.0f; }
    void update_sky_weather_and_fog() override {}
    void play_wave(std::int32_t id) override { thunder_ = id; }
    void emitter_raining(bool on) override { raining_ = on; }
    void emitter_wind(bool on) override { windy_ = on; }
    void chat(std::uint32_t eqstr) override { message_ = eqstr; }
    std::int32_t zone_id() override { return zone_id_; }
    std::int32_t random() override { return random_(); }
    std::int32_t rand() override { return random_(); }

private:
    const std::function<std::int32_t()>& random_;
    std::int32_t zone_id_;
    SceneFog* fog_;
    const WeatherDisplay& display_;
    bool& raining_;
    bool& windy_;
    std::int32_t& thunder_;
    std::uint32_t& message_;
};

// __EQGetTime is never 0 in the original; ApplyWeatherState's next step time (the frame time - 1) would wrap at 0.
std::uint32_t frame_ms(double now) { return static_cast<std::uint32_t>(now * 1000.0) + 1; }

} // namespace

std::optional<DebugWeather> parse_debug_weather(std::string_view args) {
    auto word = [&args]() {
        const auto start = args.find_first_not_of(" \t");
        if (start == std::string_view::npos) return std::string_view{};
        args.remove_prefix(start);
        const auto end = std::min(args.find_first_of(" \t"), args.size());
        const auto w = args.substr(0, end);
        args.remove_prefix(end);
        return w;
    };
    const auto name = word();
    DebugWeather out;
    if (iequals(name, "off") || iequals(name, "clear")) out.server = true;
    else if (iequals(name, "none")) out = {false, 0xff, 0};
    else if (iequals(name, "rain")) out = {false, 0, 5};
    else if (iequals(name, "storm")) out = {false, 0, 10};
    else if (iequals(name, "snow")) out = {false, 1, 5};
    else if (iequals(name, "blizzard")) out = {false, 1, 10};
    else return std::nullopt;
    const auto level = word();
    if (!level.empty()) {
        if (out.server || out.kind == 0xff) return std::nullopt;
        std::int32_t value = 0;
        const auto parsed = std::from_chars(level.data(), level.data() + level.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != level.data() + level.size() || value < 1 || value > 10)
            return std::nullopt;
        out.intensity = value;
    }
    if (!word().empty()) return std::nullopt;
    return out;
}

void Weather::handle_message(std::int32_t kind, std::int32_t intensity) {
    server_kind_ = kind;
    server_intensity_ = intensity;
    if (!forced_) weather_handle_message(state_, kind, intensity);
}

void Weather::force(std::int32_t kind, std::int32_t intensity) {
    forced_ = true;
    weather_handle_message(state_, kind, intensity);
}

void Weather::release() {
    if (!forced_) return;
    forced_ = false;
    weather_handle_message(state_, server_kind_, server_intensity_);
}

void Weather::reset() {
    state_ = {};
    display_ = {};
    precipitation_.reset();
    raining_ = windy_ = forced_ = false;
    server_kind_ = 0xff;
    server_intensity_ = 0;
    thunder_ = 0;
    message_ = 0;
}

WeatherKind Weather::kind() const {
    return state_.kind == 0xff && precipitation_.target() <= 0.0f && precipitation() <= 0.0f
               ? WeatherKind::None
               : static_cast<WeatherKind>(precipitation_.kind());
}

void Weather::update(double now, bool outdoor, const std::function<std::int32_t()>& random, std::int32_t zone_id,
                     SceneFog* fog) {
    const std::uint32_t ms = frame_ms(now);
    display_.frame_time = ms;
    thunder_ = 0;
    message_ = 0;
    Effects fx(random, zone_id, fog, display_, raining_, windy_, thunder_, message_);

    // RealRender_World (@0x49ca10) clears +9, in zone time types 1, 2 and 5 with bRain set runs StartWeather, and
    // later in the frame Weather_Update: so a message starts at the end of its frame and fades from the next.
    state_.lightning = 0;
    if (outdoor && display_.raining) weather_start(state_, display_, fx);

    // Weather_Update: the pending message, then the precipitation manager's update.
    if (state_.pending) {
        const auto intensity = state_.pending_intensity;
        // Hailstone: a deliberate change to RoF2 (a fixed bug). Weather_StartEffect @0x5a9cf0 takes a zero intensity
        // with the packet's kind: EQEmu's all-zero clear (Zone::weatherSend, #weather 0) during snow turns the
        // weather into fading rain, and the end of the fade (ApplyWeatherState) then stops only the rain emitter,
        // so the wind loop plays on until the zone is left. A repeated clear turns the fade count around again, and
        // the same kind returning while it fades out changes nothing, so the fade still ends with the sound off.
        // Here a zero intensity fades out the active kind, a repeated clear leaves the fade alone, and the same
        // kind returning reverses the fade from its progress (docs/graphics.md "Weather").
        if (intensity != 0 || state_.on) {
            const auto kind = intensity == 0 ? state_.kind : state_.pending_kind;
            if (intensity > 0 && kind == state_.kind && state_.active && !state_.on) {
                // The weather returned before the fade finished. Reverse it from the current progress.
                state_.on = 1;
                state_.fade = std::max(0, 0x100 - state_.fade);
            }
            StartEffectEnv env;
            env.now = ms;
            env.stop_weather = [&](std::int32_t old_kind) { weather_stop(state_, display_, fx, old_kind, false); };
            weather_start_effect(mechanics::Fpu{}, state_, display_, precipitation_, env, kind, intensity);
        }
        state_.pending = 0;
    }
    precipitation_.update(ms);
}

} // namespace hailstone::game
