// Hailstone layouts use only the ordinary placement handshake. Stock EQEmu has no housing. The original's
// separate bulk exchange is not verified (docs/unknowns.md), so wait for both the result and the actual placed
// object before asking about the next item. Never create local actors or infer success from a timeout.
#include "net/game_connection.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <memory>

#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "core/ui_revision.h"
#include "game/option_commands.h"

namespace hailstone::net {

namespace {
using Layouts = game::HousingLayouts;
using namespace std::chrono_literals;
} // namespace

void GameConnection::load_housing_layouts() {
    if (re_layouts_ || re_layout_read_.valid()) return;
    const auto file = own_files().housing_layouts();
    if (file.empty()) return;
    re_layout_read_ = core::file_writer().read([file]() -> std::optional<Layouts> {
        core::file_writer().settle(file);
        std::error_code error;
        if (!std::filesystem::exists(file, error) && !error) return Layouts{};
        if (std::filesystem::file_size(file, error) > 4 * 1024 * 1024 || error) return {};
        const auto data = read_text_file(file);
        return data ? Layouts::parse(*data) : std::nullopt;
    });
}

void GameConnection::write_housing_layouts(Layouts layouts) {
    const auto file = own_files().housing_layouts();
    // A tracked write lets a new zone's read settle it even if we leave before the save finishes.
    auto job = std::make_shared<std::packaged_task<std::optional<Layouts>()>>(
        [file, layouts = std::move(layouts)]() mutable -> std::optional<Layouts> {
            if (file.empty() || !core::file_writer().replace_now(file, layouts.serialize())) return {};
            return std::move(layouts);
        });
    re_layout_write_ = job->get_future();
    core::file_writer().post(file, [job] { (*job)(); });
}

std::optional<game::HousingScope> GameConnection::housing_scope() const {
    if (!in_zone_before_exit() || zone_change_pending_ || pstatus_.dead || character_.empty()) return {};
    const auto& occ = real_estate_.occupancy();
    const auto* plot = real_estate_.record(occ.yard);
    const auto* room = real_estate_.record(occ.current);
    if (!plot || !room || occ.root == game::kReNone ||
        (occ.current != occ.yard && occ.current != occ.house)) return {};
    const auto type = real_estate_.record_type(occ.yard);
    if (!game::re_is_owner_type(type)) return {};
    if (type == ReType::GuildPlot &&
        (!guild_.in_guild() || static_cast<std::uint32_t>(plot->guild_id) != guild_.guild_id)) return {};
    bool allowed = game::same_no_case(plot->owner, character_);
    // As for /outputfile guildhall, with Move Item specifically. Do not infer extra permissions from a guild rank.
    if (!allowed) {
        if (const auto* access = real_estate_.access(occ.yard)) {
            std::uint32_t group = 0;
            for (const auto& member : access->members)
                if (game::same_no_case(member.name, character_)) group = member.group;
            for (const auto& entry : access->groups)
                if (entry.group == group && (entry.bits & kReAccessMoveItem)) allowed = true;
        }
    }
    if (!allowed) return {};
    return game::HousingScope{occ.yard, occ.current, room->definition};
}

void GameConnection::save_housing_layout(const std::string& name, game::HousingScope scope) {
    if (!re_layouts_ || housing_busy() || real_estate_.pending() || placement_.active() || housing_scope() != scope)
        return;
    if (!Layouts::valid_name(name))
        return chat(ChatEvent::Kind::System, "Use 1 to 32 letters, numbers, spaces, hyphens or underscores.");
    if (re_layouts_->named.contains(name))
        return chat(ChatEvent::Kind::System, "That layout name is already in use.");
    if (re_layouts_->named.size() >= Layouts::max_layouts)
        return chat(ChatEvent::Kind::System, "Delete an old layout before saving another.");
    auto layout = game::capture_housing(real_estate_, scope);
    if (layout.poses.empty())
        return chat(ChatEvent::Kind::System, "No movable, placed items with matching housing records here.");
    auto next = *re_layouts_;
    next.named.emplace(name, std::move(layout));
    write_housing_layouts(std::move(next));
}

void GameConnection::delete_housing_layout(const std::string& name, const game::HousingLayout& expected) {
    if (!re_layouts_ || housing_busy()) return;
    const auto entry = re_layouts_->named.find(name);
    if (entry == re_layouts_->named.end() || entry->second != expected) return;
    auto next = *re_layouts_;
    next.named.erase(name);
    write_housing_layouts(std::move(next));
}

game::HousingPlan GameConnection::plan_housing_restore(const std::string& name) const {
    const auto scope = housing_scope();
    if (!scope || !re_layouts_ || housing_busy() || real_estate_.pending() || placement_.active()) return {};
    return re_layouts_->plan(name, game::capture_housing(real_estate_, *scope));
}

void GameConnection::restore_housing_layout(const std::string& name, const game::HousingPlan& expected) {
    if (expected.after.poses.empty())
        return chat(ChatEvent::Kind::System, "No matching items here need moving.");
    if (plan_housing_restore(name) != expected)
        return chat(ChatEvent::Kind::System, "The layout or estate changed. Review the layout again.");
    auto& job = re_restore_.emplace();
    job.plan = expected;
    job.context = zone_action_context();
    if (!name.empty()) {
        auto next = *re_layouts_;
        next.undo = expected;
        job.step = HousingRestore::Step::SaveUndo;
        write_housing_layouts(std::move(next));
    }
}

void GameConnection::cancel_housing_restore() { stop_housing_restore("Canceled"); }

void GameConnection::stop_housing_restore(std::string_view reason) {
    if (!re_restore_) return;
    const auto completed = re_restore_->index;
    const auto count = re_restore_->plan.after.poses.size();
    if (re_restore_->step == HousingRestore::Step::Preview || re_restore_->step == HousingRestore::Step::Commit)
        placement_.stop();
    re_restore_.reset();
    chat(ChatEvent::Kind::System, std::format("Housing layout. {}. Confirmed {} of {} moves.", reason, completed, count));
    core::ui_revision::bump_game();
}

bool GameConnection::housing_step_current() const {
    if (!re_restore_ || !re_ui_.items_open || zone_action_context() != re_restore_->context ||
        housing_scope() != re_restore_->plan.before.scope) return false;
    const auto& job = *re_restore_;
    return game::housing_pose_current(real_estate_, job.plan.before.scope, job.plan.before.poses[job.index]);
}

void GameConnection::housing_tick() {
    if (re_layout_read_.valid() && re_layout_read_.wait_for(0s) == std::future_status::ready) {
        re_layouts_ = re_layout_read_.get();
        if (!re_layouts_) chat(ChatEvent::Kind::System, "Housing layouts could not be read. The file was left unchanged.");
        core::ui_revision::bump_game();
    }
    if (re_layout_write_.valid() && re_layout_write_.wait_for(0s) == std::future_status::ready) {
        auto saved = re_layout_write_.get();
        if (!saved) {
            chat(ChatEvent::Kind::System, "Could not save the housing layouts.");
            return stop_housing_restore("Undo could not be saved");
        }
        re_layouts_ = std::move(saved);
        if (re_restore_) re_restore_->step = HousingRestore::Step::Next;
        else chat(ChatEvent::Kind::System, "Housing layouts saved.");
        core::ui_revision::bump_game();
    }
    if (!re_restore_) return;
    auto& job = *re_restore_;
    using Step = HousingRestore::Step;
    if (!re_ui_.items_open || job.context != zone_action_context() || housing_scope() != job.plan.before.scope)
        return stop_housing_restore("The estate or your access changed");
    if (job.step == Step::SaveUndo) return;
    if (job.step != Step::Next && session_now_ms() >= job.deadline)
        return stop_housing_restore("Timed out waiting for placement");
    if (job.step == Step::Commit && job.published && job.result) {
        if (!game::housing_pose_current(real_estate_, job.plan.after.scope, job.plan.after.poses[job.index]))
            return stop_housing_restore("The placed item changed");
        if (++job.index == job.plan.after.poses.size()) return stop_housing_restore("Finished");
        job.step = Step::Next;
    }
    if (job.step != Step::Next) return;
    if (real_estate_.pending() || placement_.active() || !housing_step_current())
        return stop_housing_restore("The next item changed or is busy");
    const auto& target = job.plan.after.poses[job.index];
    RePlaceRequest request;
    request.re = job.plan.after.scope.estate;
    request.item = target.item;
    request.key = target.serial;
    job.step = Step::Request;
    job.result = job.published = false;
    job.deadline = session_now_ms() + 5000;
    const auto current = [this] {
        return housing_step_current() && re_restore_->step == HousingRestore::Step::Request && !real_estate_.pending();
    };
    if (!send_zone(encode(request), true, current)) return stop_housing_restore("Could not request placement");
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
}

void GameConnection::housing_reply(const RePlaceReply& reply) {
    auto& job = *re_restore_;
    if (job.step != HousingRestore::Step::Request || !housing_step_current() ||
        reply.item.re != job.plan.after.scope.estate || !job.plan.before.poses[job.index].matches(reply.item)) {
        placement_.stop();
        return stop_housing_restore("The placement reply did not match the requested item");
    }
    job.step = HousingRestore::Step::Preview;
    job.deadline = session_now_ms() + 5000;
    if (!placement_.apply_saved_pose(job.plan.after.poses[job.index])) stop_housing_restore("Cannot place this item");
}

void GameConnection::validate_housing_restore(const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& feet) {
    using Step = HousingRestore::Step;
    if (!re_restore_ || re_restore_->step != Step::Preview) return;
    auto& job = *re_restore_;
    const auto& ghost = placement_.ghost();
    if (!housing_step_current() || !placement_.active() || !job.plan.after.poses[job.index].matches(ghost) ||
        ghost.re != job.plan.after.scope.estate || real_estate_.pending() ||
        !glm::all(glm::lessThanEqual(lo, hi))) return stop_housing_restore("The preview changed");
    const auto inverse = glm::inverse(game::placed_transform(ghost));
    const auto overlaps = [&](const glm::vec3& position) {
        const auto local = glm::vec3(inverse * glm::vec4(position, 1.0f));
        return glm::all(glm::greaterThanEqual(local, lo)) && glm::all(glm::lessThanEqual(local, hi));
    };
    if (overlaps(feet)) return stop_housing_restore("Move out of the way first");
    for (const auto& [id, spawn] : world_.spawns)
        if (id != world_.player_id && !spawn.is_npc && !spawn.is_corpse && !spawn.removal_pending &&
            overlaps(spawn.display_valid ? spawn.display_position : spawn.position))
            return stop_housing_restore("Another player is in the way");
    placement_.validate(real_estate_.areas(), real_estate_.occupancy().root, lo, hi);
    const auto bounds = game::placement_bounds(ghost, lo, hi);
    const auto packet = placement_.confirm(bounds.second, bounds.first);
    if (!packet) return stop_housing_restore("The saved position is outside the allowed area");
    job.step = Step::Commit;
    job.deadline = session_now_ms() + 5000;
    const auto current = [this] {
        return housing_step_current() && re_restore_->step == Step::Commit && placement_.active() &&
               re_restore_->plan.after.poses[re_restore_->index].matches(placement_.ghost());
    };
    if (!send_zone(*packet, true, current)) return stop_housing_restore("Could not confirm placement");
    real_estate_.set_pending(static_cast<std::uint32_t>(now_ms()));
}

} // namespace hailstone::net
