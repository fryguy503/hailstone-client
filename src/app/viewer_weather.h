#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <random>
#include <utility>

#include "assets/zone.h"
#include "core/game_dir.h"
#include "game/collision.h"
#include "game/precipitation.h"
#include "game/sky_clock.h"
#include "game/sky_colours.h"
#include "game/weather.h"
#include "render/camera.h"
#include "render/weather_look.h"
#include "render/precipitation_style.h"

namespace hailstone::app {

// Both viewer paths use the same OP_Weather simulation, camera-relative particles,
// ground tests and deterministic warmup for --weather-age and --weather-stopped.
class ViewerWeather {
public:
    template<class Renderer>
    void load(Renderer& renderer, const GameDir& game, const assets::Zone& zone, const render::FlyCamera& camera,
              std::pair<int, int> message, float age, float stopped, float time_hour, bool modern) {
        modern_ = modern;
        if (auto defs = game::PrecipitationDefinitions::load(game)) {
            renderer.load_textures(game, *defs);
            weather_.set_precipitation_definitions(std::move(*defs));
        }
        ground_ = game::CollisionMesh::build(zone);
        sky_ = game::SkyState(game::SkyDefinitions::load(game));
        sky_.set_sky(zone.name);
        const float hour = time_hour <= 0.0f ? time_hour + 24.0f : time_hour;
        sky_.set_time_of_day(std::clamp(hour / 24.0f, 0.0f, 1.0f));
        const int h = static_cast<int>(hour);
        clock_.set(h, static_cast<int>((hour - static_cast<float>(h)) * 60.0f), 0.0);
        weather_.handle_message(message.first, message.second);
        const double began = age >= 0.0f ? age : 600.0;
        start_ = began + std::max(stopped, 0.0f);
        for (double s = 0.0; s < start_; s += 0.1) {
            if (stopped >= 0.0f && s >= began && s - 0.1 < began) weather_.handle_message(0xff, 0);
            weather_.update(s, true, steady);
            look_.update(weather_, 0.1f);
            sky_.update(100.0f, weather_.precipitation(), 0xff000000u);
            if (s > start_ - 30.0) update_particles(camera);
        }
        look_.flash = 0.0f;
        look_.strike_age = 10.0f;
    }

    // Called only on counted frames. Even a zero-dt particle update consumes random numbers.
    void update(double seconds, float dt, const render::FlyCamera& camera) {
        weather_.update(start_ + seconds, true, steady);
        look_.update(weather_, dt);
        sky_.set_time_of_day(std::clamp(clock_.hour(seconds) / 24.0f, 0.0f, 1.0f));
        sky_.update(dt * 1000.0f, weather_.precipitation(), 0xff000000u);
        update_particles(camera);
    }

    const game::PrecipitationField& particles() const { return weather_.particles(); }
    const render::WeatherLook& look() const { return look_; }

private:
    static std::int32_t steady() { return 0x4000; }

    void update_particles(const render::FlyCamera& camera) {
        game::PrecipitationField::Frame f;
        if (modern_) f.eased_intensity = look_.precipitation * render::kModernPrecipitation.density;
        f.camera = camera.position;
        f.heading = std::fmod(camera.yaw * (512.0f / (2.0f * std::numbers::pi_v<float>)) + 512.0f, 512.0f);
        const auto kind = weather_.particles().kind();
        if (const auto& map = sky_.current_map(); map && kind >= 0 && kind < 12)
            f.colours = {game::colour_cell(*map, 4 + 2 * kind), game::colour_cell(*map, 5 + 2 * kind)};
        f.random = [this] { return std::uniform_int_distribution<std::int32_t>(0, 0x7fff)(random_); };
        f.ground = [this](const glm::vec3& a, const glm::vec3& b,
                          bool back_faces) -> std::optional<game::PrecipitationHit> {
            auto hit = ground_->first_hit(a, b, back_faces);
            if (!hit) return std::nullopt;
            return game::PrecipitationHit{hit->t, hit->normal.z};
        };
        weather_.update_particles(f);
    }

    game::Weather weather_;
    render::WeatherLook look_;
    std::optional<game::CollisionMesh> ground_;
    game::SkyState sky_;
    game::SkyClock clock_;
    std::minstd_rand random_{0x5eed};
    double start_ = 0.0;
    bool modern_ = false;
};

} // namespace hailstone::app
