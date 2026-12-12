#include "app/model_batch.h"

#include <chrono>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <system_error>
#include <vector>

#include "app/model_batch_spells.h"
#include "app/window_icon.h"
#include "assets/actor_model_hooks.h"
#include "assets/character.h"
#include "assets/item_model_hooks.h"
#include "assets/item_stand_in.h"
#include "assets/look_jobs.h"
#include "assets/texture_overrides.h"
#include "core/asset_folder.h"
#include "core/vp8_encode.h"
#include "core/webm_write.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "game/appearance.h"
#include "game/coords.h"
#include "game/view_distance.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/actor_renderer.h"
#include "render/camera.h"
#include "render/temporal.h"
#include "render/vk_context.h"

namespace hailstone::app {

namespace {

// The backdrop: a neutral grey a creature or item of any colour stands out from (index.html's, #4a4d52).
constexpr glm::vec3 kBackdrop(0.29f, 0.302f, 0.322f);
// Frames drawn before a picture is taken, at the least and at the most: until the renderer has dressed and put up
// the look (ActorRenderStats::undressed) for two frames running.
constexpr int kMinFrames = 3;
// A spell picture's: its effects' textures are put up a frame or more after they are asked for
// (render::ParticleRenderer::prepare), so it waits longer before the picture.
constexpr int kMinSpellFrames = 10;
// A spell video's later frames: each drawn this many times at its moment before it is taken (the temporal upscaler's
// history catching up with what moved).
constexpr int kFramesPerVideoStep = 3;
// The spell videos' quantizer index (core/vp8_encode.h: 0 finest, 127 coarsest).
constexpr int kVideoQuality = 20;
constexpr int kMaxFrames = 120;
// Every so many looks the batch lets go of what it has made: the pack's models (a new texture_overrides generation)
// and the renderer, made anew. The renderer frees a look's meshes and textures only as live spawns' looks go idle
// (ActorRenderer::evict_idle_looks), never for the batch's own draws, so a run over thousands of creatures would
// otherwise hold every one on the GPU: six runs at once filled a 20 GB card in some 2,400 looks each.
constexpr std::size_t kLooksBetweenTrims = 100;

} // namespace

int run_model_batch(const ModelBatchOptions& opts) {
    if (opts.game_dir.empty()) throw std::runtime_error("--model-batch needs --game-dir or EQ_GAME_DIR");
    std::ifstream in(opts.jobs, std::ios::binary);
    if (!in) throw std::runtime_error("--model-batch: " + path_utf8(opts.jobs) + " cannot be read");
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::string> problems;
    const std::vector<assets::LookJob> all = assets::parse_look_jobs(text, &problems);
    for (const std::string& p : problems) log::warn("{}: {}", path_utf8(opts.jobs), p);
    const std::filesystem::path folder = opts.jobs.parent_path();
    std::vector<assets::LookJob> jobs;
    std::error_code ec;
    std::size_t share = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (!batch_part_takes(i, opts.part, opts.parts)) continue;
        ++share;
        std::filesystem::path picture = folder / std::filesystem::path(all[i].file);
        bool there = std::filesystem::exists(picture, ec);
        if (there && all[i].kind == assets::LookKind::Spell) // and its video beside it
            there = std::filesystem::exists(picture.replace_extension(".webm"), ec);
        if (opts.redo || !there) jobs.push_back(all[i]);
    }
    if (opts.parts > 1)
        log::info("--model-batch: share {} of {}: {} looks of {} in {}, {} to draw", opts.part, opts.parts, share,
                  all.size(), path_utf8(opts.jobs), jobs.size());
    else
        log::info("--model-batch: {} looks in {}, {} to draw", all.size(), path_utf8(opts.jobs), jobs.size());
    if (jobs.empty()) return 0;
    if (assets::texture_overrides().folder().empty())
        log::warn("--model-batch: no texture pack (--textures): an extension's looks come from its pack");

    // A spell list's pictures are strips (app/model_batch_spells.h), three times as wide, on a Luclin figure.
    const bool spells = std::any_of(jobs.begin(), jobs.end(),
                                    [](const assets::LookJob& j) { return j.kind == assets::LookKind::Spell; });
    GameDir game = open_game_dir(opts.game_dir, opts.classic_dir);
    auto library = std::make_shared<assets::CharacterLibrary>(assets::CharacterLibrary::load(game, {}, spells));

    platform::WindowDesc desc;
    desc.title = opts.parts > 1 ? "Hailstone pictures " + std::to_string(opts.part) + "/" + std::to_string(opts.parts)
                                : std::string("Hailstone pictures");
    desc.height = std::clamp(opts.size, 64, 4096);
    desc.width = spells ? std::min(desc.height * 3, 8192) : desc.height;
    desc.resizable = false;
    platform::Window window(desc);
    apply_window_icon(window);
    render::VkContext vk(window, opts.validation);
    const std::filesystem::path shader_dir = platform::shaders_dir();
    render::SceneOptions scene;
    vk.set_scene_options(scene, shader_dir);
    std::optional<render::ActorRenderer> actors;
    actors.emplace(vk, library, shader_dir);
    // The looks drawn since the renderer was made, kept until it goes: it knows a mesh by its address, which a look
    // freed sooner could hand to the next one's.
    std::vector<std::shared_ptr<const assets::CharacterModel>> kept_models;
    std::vector<std::shared_ptr<const assets::CharacterMesh>> kept_meshes;
    std::optional<SpellStrip> strip;
    if (spells) {
        strip.emplace(vk, game, *library, shader_dir);
        std::string why;
        if (!strip->has_figure(&why)) log::warn("--model-batch: spell pictures: no figure: {}", why);
    }

    const float facing = game::heading_to_yaw(opts.heading);
    std::size_t drawn = 0, failed = 0, since_trim = 0;
    const auto started = std::chrono::steady_clock::now();
    for (std::size_t n = 0; n < jobs.size(); ++n) {
        const assets::LookJob& job = jobs[n];
        if (since_trim >= kLooksBetweenTrims) {
            actors.reset(); // waits for the GPU, then frees every mesh and texture it put up
            kept_meshes.clear();
            kept_models.clear();
            actors.emplace(vk, library, shader_dir);
            if (strip) strip->renew_renderer();
            assets::texture_overrides().set_folder(assets::texture_overrides().folder());
            since_trim = 0;
        }
        ++since_trim;
        const bool item = job.kind == assets::LookKind::Item;
        const bool spell = job.kind == assets::LookKind::Spell;
        const char* const what = item ? "item" : spell ? "spell look" : "look";
        std::string why;
        std::shared_ptr<const assets::CharacterModel> model;
        std::shared_ptr<const assets::CharacterMesh> mesh;
        if (spell) {
            // The look's stages on the figures, run to the moment (app/model_batch_spells.h).
            if (!strip->start(job.look, &why)) {
                log::warn("--model-batch: {} {}: not drawn: {}", what, job.look, why);
                ++failed;
                continue;
            }
        } else if (item) {
            // Its Item.dbc row as the pack draws it (item_visuals.txt, else the archive folder's tables), alone on a
            // stand-in as the item preview shows it; its glows are not drawn.
            const std::uint32_t number =
                assets::try_extra_item_look("itemdbc = " + std::to_string(job.look) + "\n", &why);
            if (auto stand_in = number ? assets::item_stand_in(*library, number) : std::nullopt) {
                model = std::move(stand_in->model);
                mesh = std::move(stand_in->mesh);
            } else if (number) {
                why = "nothing to draw";
            }
        } else if ((model = assets::find_extra_actor_look(job.look, {}, 0, {}, &why))) {
            mesh = library->dress(*model, game::Appearance{});
            if (!mesh || mesh->indices.empty()) why = "nothing to draw";
        }
        if (!spell && (!model || !mesh || mesh->indices.empty())) {
            log::warn("--model-batch: {} {}: not drawn: {}", what, job.look, why);
            ++failed;
            continue;
        }
        render::ActorDraw a;
        glm::vec3 middle(0.0f), toward(1.0f, 0.0f, 0.0f);
        float radius = 1.0f;
        render::FlyCamera camera;
        if (!spell) {
            kept_models.push_back(model);
            kept_meshes.push_back(mesh);
            a.model = model.get();
            a.mesh = mesh.get();
            a.position = glm::vec3(0.0f);
            a.yaw = facing;
            a.scale = 1.0f;
            a.clip = model->clip("P01") ? model->clip("P01") : model->clip("");
            a.time = a.upper_time = 0.0f;
            a.motion_key = n + 1;

            // The rest bounds' sphere, turned as the model is, the camera fitted round it.
            const glm::vec3 lo = model->bounds_min, hi = model->bounds_max;
            const glm::vec3 local_middle = (lo + hi) * 0.5f;
            radius = std::max(glm::length(hi - lo) * 0.5f, 0.01f);
            const float c = std::cos(facing), s = std::sin(facing);
            middle = glm::vec3(local_middle.x * c - local_middle.y * s, local_middle.x * s + local_middle.y * c,
                               local_middle.z);
            toward = batch_view_direction(facing);
            camera.yaw = std::atan2(-toward.y, -toward.x);
            camera.pitch = -std::asin(toward.z);
        }
        const std::span<const render::ActorDraw> draws = spell ? strip->draws() : std::span(&a, 1);

        // A spell look plays as a video: its frames at --batch-fps, each drawn a few times at its moment (the
        // temporal upscaler settling) before it is taken, and a still a moment after it lands. Anything else is one
        // picture.
        const int steps = spell ? static_cast<int>(std::ceil(strip->duration() * static_cast<float>(opts.fps))) + 1 : 1;
        std::optional<Vp8Encoder> encoder;
        std::vector<WebmFrame> video;
        bool still_taken = false;
        bool saved = true;
        float spell_far = 0.0f; // set as the strip's camera is fitted, on the first frame drawn
        for (int step = 0; step < steps && saved; ++step) {
            const float t = static_cast<float>(step) / static_cast<float>(opts.fps);
            if (spell) strip->advance_to(t);
            // What this step takes once it has settled: the picture (a spell's still, when its moment has come), then
            // a spell's video frame.
            enum class Take { Picture, VideoFrame };
            std::vector<Take> takes;
            if (!spell) {
                takes.push_back(Take::Picture);
            } else {
                if (!still_taken && t + 1e-4f >= strip->still_time()) {
                    takes.push_back(Take::Picture);
                    still_taken = true;
                }
                takes.push_back(Take::VideoFrame);
            }
            const int settle = step == 0 ? (spell ? kMinSpellFrames : kMinFrames) : kFramesPerVideoStep;
            int settled = 0;
            std::size_t taken = 0;
            saved = false;
            for (int frame = 0; frame < kMaxFrames && taken < takes.size(); ++frame) {
                if (!window.poll_events()) return 1;
                if (spell) strip->prepare(); // the effects' layers, and their textures (read a frame or more later)
                auto f = vk.begin_frame_commands();
                if (!f) continue;
                const int width = static_cast<int>(f->extent.width), height = static_cast<int>(f->extent.height);
                const auto fov = game::camera_fov(camera.view_fov_units(), width, height);
                game::ViewDistance view;
                view.fog_enabled = false;
                view.fog_color = kBackdrop;
                if (spell) {
                    if (spell_far <= 0.0f) strip->fit(camera, fov.tan_half_x, fov.tan_half_y, spell_far);
                    view.far_plane = spell_far;
                } else {
                    const float distance = fit_distance(radius, fov.tan_half_x, fov.tan_half_y);
                    camera.position = middle + toward * distance;
                    camera.near_plane = std::max(0.01f, (distance - radius) * 0.5f);
                    view.far_plane = distance + radius * 2.0f;
                }
                view.fog_start = view.fog_end = view.far_plane;
                // The first frame drawn for each step settles the dressing (step 0) and the temporal history.
                const bool ready = settled >= (step == 0 ? 2 : 0) && frame + 1 >= settle;
                if (ready) {
                    bool asked = false;
                    if (takes[taken] == Take::Picture) {
                        asked = vk.request_screenshot(folder / std::filesystem::path(job.file), 0, job.comment);
                    } else {
                        asked = vk.request_frame([&](std::vector<std::byte> rgba, std::uint32_t w, std::uint32_t h) {
                            if (!encoder) encoder.emplace(w, h, kVideoQuality);
                            if (encoder->width() != w || encoder->height() != h) return; // the window changed size
                            bool key = false;
                            auto data = encoder->encode(rgba, &key);
                            if (!data.empty()) video.push_back(WebmFrame{std::move(data), key});
                        });
                    }
                    if (!asked) {
                        log::error("--model-batch: this display's frames cannot be saved: no pictures can be drawn");
                        return 1;
                    }
                }
                const glm::mat4 plain_proj = camera.projection(width, height, view.far_plane);
                vk.set_temporal_view(camera.view(), plain_proj);
                vk.begin_scene(*f, glm::vec4(kBackdrop, 1.0f));
                const glm::mat4 vp = render::jittered(plain_proj, vk.projection_jitter()) * camera.view();
                actors->set_time(spell ? static_cast<double>(t) : 0.0);
                actors->draw(*f, vp, camera.position, view, draws);
                if (spell) strip->draw(*f, vp, camera.view());
                vk.end_frame(*f);
                settled = actors->stats().undressed == 0 ? settled + 1 : 0;
                if (ready) ++taken;
            }
            saved = taken == takes.size();
        }
        if (spell) {
            strip->finish();
            // The video beside the still: images/<n>.webm for images/<n>.jpg.
            std::filesystem::path webm = folder / std::filesystem::path(job.file);
            webm.replace_extension(".webm");
            if (saved && encoder &&
                !write_webm_vp8(webm, video, encoder->width(), encoder->height(), opts.fps, job.comment)) {
                log::warn("--model-batch: {} {}: its video cannot be written to {}", what, job.look, path_utf8(webm));
                saved = false;
            }
        }
        if (!saved) {
            log::warn("--model-batch: {} {}: not drawn: still being dressed after {} frames", what, job.look,
                      kMaxFrames);
            ++failed;
            continue;
        }
        ++drawn;
        if ((n + 1) % 50 == 0 || n + 1 == jobs.size())
            log::info("--model-batch: {} of {} ({} drawn, {} not)", n + 1, jobs.size(), drawn, failed);
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    log::info("--model-batch: {} pictures drawn, {} not, in {:.0f} s, into {}", drawn, failed, seconds,
              path_utf8(folder));
    return failed && !drawn ? 1 : 0;
}

} // namespace hailstone::app
