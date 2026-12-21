#include "app/item_preview_view.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "app/actor_emitters.h"
#include "app/spell_particles.h"
#include "assets/item_stand_in.h"
#include "core/log.h"
#include "game/view_distance.h"
#include "render/actor_renderer.h"
#include "render/vk_util.h"
#include "ui/imgui_vk_textures.h"

namespace hailstone::app {

ItemPreviewView::ItemPreviewView(render::VkContext& vk, const GameDir& game,
                                 std::shared_ptr<const assets::CharacterLibrary> library,
                                 const std::filesystem::path& shader_dir)
    : vk_(vk), game_(game), shader_dir_(shader_dir), library_(std::move(library)) {
    // Its own targets, the colour alone (not the scene's motion and reactive mask).
    actors_ = std::make_unique<render::ActorRenderer>(vk_, library_, shader_dir, nullptr, false);
    emitters_ = std::make_unique<ActorEmitters>(vk_, game, shader_dir, false);
    emitters_->set_texture_reader([library = library_](const std::string& name) { return library->read_file(name); }, true);
    try {
        create_resolve(shader_dir);
    } catch (...) {
        destroy_resolve();
        throw;
    }
}

ItemPreviewView::~ItemPreviewView() {
    vk_.wait_idle();
    for (auto& t : targets_) {
        if (t.set) ui::remove_imgui_texture(t.set);
        destroy_images(t);
    }
    destroy_resolve();
}

void ItemPreviewView::make_target(Target& t, int width, int height) {
    if (vk_.frames_begun() < t.retry_frame) return;
    // A resize must keep the descriptor ImGui has already put on its draw list. Keep the old images usable
    // until all replacement views have been created, including the extra attachment view.
    Target next;
    next.set = t.set;
    next.resolve_set = t.resolve_set;
    try {
        create_target_images(next, width, height);
        if (!next.set) {
            next.set = ui::add_imgui_texture(next.out_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else {
            ui::update_imgui_texture(next.set, next.out_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
    } catch (const render::DeviceLost& e) {
        destroy_images(next);
        vk_.note_device_lost(e.what());
        return;
    } catch (const std::exception& e) {
        destroy_images(next);
        t.retry_frame = vk_.frames_begun() + 60;
        log::warn("3D preview resize deferred: {}", e.what());
        return;
    }
    destroy_images(t);
    t = next;
}

void ItemPreviewView::reset_camera() {
    // 0x576120: the view fitted to the actor again.
    yaw_ = 0.0f;
    pitch_ = glm::radians(10.0f);
    zoom_ = 1.0f;
    pan_ = glm::vec2(0.0f);
    centre_ = glm::vec3(0.0f);
    radius_ = 1.0f;
    if (!model_) return;
    glm::vec3 lo, hi;
    framed_bounds(*model_, mesh_.get(), stand_in_, lo, hi);
    lo *= scale_;
    hi *= scale_;
    centre_ = (lo + hi) * 0.5f + glm::vec3(0.0f, 0.0f, z_offset_);
    radius_ = std::max(glm::length(hi - lo) * 0.5f, 0.5f);
}

const assets::AnimationClip& ItemPreviewView::shown_clip(const assets::CharacterModel& model) {
    return model.first_clip({"P01", "O01"});
}

void ItemPreviewView::framed_bounds(const assets::CharacterModel& model, const assets::CharacterMesh* mesh,
                                    bool stand_in, glm::vec3& lo, glm::vec3& hi) {
    lo = model.bounds_min;
    hi = model.bounds_max;
    // A body-less skeleton has empty bounds of its own: frame the items it holds where its idle (a borrowed one,
    // for IVM the wood elf's) puts them, not where its T-shaped rest pose would.
    if (!stand_in && mesh && assets::bodiless_skeleton(model)) {
        glm::vec3 dressed_lo, dressed_hi;
        if (assets::dressed_bounds(model, *mesh, dressed_lo, dressed_hi, &shown_clip(model))) {
            lo = dressed_lo;
            hi = dressed_hi;
        }
    }
}

void ItemPreviewView::set_subject(std::shared_ptr<const assets::CharacterModel> model,
                                  std::shared_ptr<const assets::CharacterMesh> mesh, float scale, float z_offset,
                                  bool stand_in, SubjectUpdate update) {
    const bool dye = update == SubjectUpdate::ArmorDye;
    const bool reframe = !dye || model != model_ || scale != scale_ || z_offset != z_offset_ || stand_in != stand_in_;
    if (model && !mesh) {
        auto rest = std::make_shared<assets::CharacterMesh>(model->default_mesh());
        assets::add_character_tangents(*model, *rest);
        mesh = std::move(rest);
    }
    // The renderer keys GPU geometry by address. Retire it before the last owner can release that address.
    if (mesh_ && mesh_ != mesh) actors_->forget_preview_mesh(*mesh_);
    model_ = std::move(model);
    stand_in_ = stand_in;
    mesh_ = std::move(mesh);
    scale_ = scale;
    z_offset_ = z_offset;
    emitters_->clear();
    effect_pending_ = 0;
    if (spell_effects_) spell_effects_->clear();
    if (reframe) {
        time_ = 0.0f;
        reset_camera();
    }
}

bool ItemPreviewView::set_item_subject(std::uint32_t number) {
    // A one-bone stand-in for the item (0x577440 shows the item's actor alone): its vertices on bone 0, at rest.
    auto stand_in = assets::item_stand_in(*library_, number);
    if (!stand_in) {
        clear_subject();
        return false;
    }
    set_subject(std::move(stand_in->model), std::move(stand_in->mesh), 1.0f, 0.0f, true);
    return true;
}

void ItemPreviewView::clear_subject() {
    if (mesh_) actors_->forget_preview_mesh(*mesh_);
    model_.reset();
    mesh_.reset();
    emitters_->clear();
    effect_pending_ = 0;
    if (spell_effects_) spell_effects_->clear();
}

void ItemPreviewView::play_spell_effect(std::uint32_t id, float height) {
    effect_pending_ = id;
    effect_height_ = height;
}

void* ItemPreviewView::image(int width, int height) {
    if (!model_ || width < 8 || height < 8) return nullptr;
    want_width_ = std::min(width, 2048);
    want_height_ = std::min(height, 2048);
    want_slot_ = vk_.next_frame_slot();
    Target& t = targets_[want_slot_];
    // The descriptor set must exist now; it is drawn later. When add_imgui_texture found none (out of memory for a
    // pool), nothing is drawn (null) and the set is asked for again on the next call, not the images made again.
    if (!t.set) {
        if (!t.out) make_target(t, want_width_, want_height_);
        else t.set = ui::add_imgui_texture(t.out_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    return t.set;
}

void ItemPreviewView::control(std::string_view what, float x, float y) {
    // NaN passes std::clamp and would reach the camera's matrices (hs.ItemPreviewControl refuses it too). The yaw
    // stays within a turn and the pan within a few views, so repeated calls cannot grow them to an infinity either.
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    if (what == "reset") {
        reset_camera();
    } else if (what == "rotate") {
        yaw_ = std::remainder(yaw_ + x, glm::two_pi<float>());
        pitch_ = std::clamp(pitch_ + y, glm::radians(-85.0f), glm::radians(85.0f));
    } else if (what == "pan") {
        pan_ = glm::clamp(pan_ + glm::vec2(x, y), glm::vec2(-4.0f), glm::vec2(4.0f));
    } else if (what == "zoom") {
        zoom_ = std::clamp(zoom_ * x, 0.2f, 5.0f);
    }
}

void ItemPreviewView::prepare(float dt) {
    if (want_width_ == 0 || !model_) return;
    time_ += dt;
    actors_->set_time(time_);
    render::ActorDraw draw;
    draw.model = model_.get();
    draw.mesh = mesh_.get();
    draw.position = glm::vec3(0.0f, 0.0f, z_offset_);
    draw.scale = scale_;
    draw.clip = &model_->first_clip({"P01", "O01"});
    draw.time = time_;
    if (effect_pending_ != 0) {
        try {
            if (!spell_effects_)
                spell_effects_ = std::make_unique<SpellParticles>(vk_, game_, shader_dir_, nullptr, false);
            spell_effects_->play_preview(effect_pending_, draw, effect_height_);
        } catch (const std::exception& e) {
            log::warn("preview effect unavailable: {}", e.what());
        }
        effect_pending_ = 0;
    }
    if (spell_effects_) spell_effects_->step_preview(draw, dt);
    ActorEmitters::Actor actor{1, mesh_.get(), render::ActorRenderer::standing(draw)};
    emitters_->update(dt, std::span(&actor, 1), [&](std::uint32_t id, int bone, glm::mat4& world) {
        return id == 1 && render::ActorRenderer::bone_world(draw, bone, world);
    }, camera().first, [&](std::uint32_t id, std::string_view code, float& time) {
        return id == 1 && render::ActorRenderer::playing(draw, code, time);
    });
}

std::pair<glm::vec3, glm::vec3> ItemPreviewView::camera() const {
    const float distance = radius_ * 2.4f * zoom_;
    const glm::vec3 dir(std::cos(pitch_) * std::cos(yaw_), std::cos(pitch_) * std::sin(yaw_), std::sin(pitch_));
    const glm::vec3 right = glm::normalize(glm::cross(-dir, glm::vec3(0, 0, 1)));
    const glm::vec3 up = glm::cross(right, -dir);
    const glm::vec3 target = centre_ + (right * pan_.x + up * pan_.y) * radius_ * 2.0f;
    return {target + dir * distance, target};
}

void ItemPreviewView::record(const render::FrameInfo& frame) {
    const int requested_width = want_width_, requested_height = want_height_;
    want_width_ = want_height_ = 0;
    if (requested_width == 0 || !model_ || frame.frame_slot != want_slot_) return;
    Target& t = targets_[frame.frame_slot];
    if (t.width != requested_width || t.height != requested_height || !t.out)
        make_target(t, requested_width, requested_height); // this slot's frame is done
    if (!t.out || !t.set || vk_.device_lost()) return;
    const int width = t.width, height = t.height;
    begin_target(frame.cmd, t);

    // The orbit camera: the model faces +X (yaw 0), seen from in front.
    const float distance = radius_ * 2.4f * zoom_;
    const auto [eye, target] = camera();
    const glm::mat4 view = glm::lookAtRH(eye, target, glm::vec3(0, 0, 1));
    const float n = std::max(distance - radius_ * 4.0f, 0.05f), f = distance + radius_ * 4.0f;
    const float tan_half = std::tan(glm::radians(25.0f));
    glm::mat4 proj(0.0f); // reverse Z, as render::FlyCamera::projection
    proj[0][0] = 1.0f / (tan_half * static_cast<float>(width) / static_cast<float>(height));
    proj[1][1] = 1.0f / tan_half;
    proj[2][2] = n / (f - n);
    proj[2][3] = -1.0f;
    proj[3][2] = f * n / (f - n);

    game::ViewDistance no_fog;
    no_fog.fog_enabled = false;
    no_fog.fog_start = 1e6f;
    no_fog.fog_end = 2e6f;
    no_fog.far_plane = f;
    render::ActorDraw a;
    a.model = model_.get();
    a.mesh = mesh_.get();
    a.position = glm::vec3(0.0f, 0.0f, z_offset_);
    a.scale = scale_;
    a.clip = &shown_clip(*model_); // standing (the preview actor's idle)
    a.time = time_;
    actors_->set_lighting(render::classic_full_bright());
    actors_->draw(frame, proj * view, eye, no_fog, std::span<const render::ActorDraw>(&a, 1));
    emitters_->draw(frame, proj * view, view);
    if (spell_effects_) spell_effects_->draw(frame, proj * view, view);
    resolve_target(frame.cmd, t);
}

} // namespace hailstone::app
