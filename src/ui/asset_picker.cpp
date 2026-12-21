#include "ui/asset_picker.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <span>
#include <system_error>
#include <thread>

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_error.h>
#include <glm/vec4.hpp>
#include <imgui.h>
#include <imgui_stdlib.h>

#include "core/asset_folder_choice.h"
#include "core/file_writer.h"
#include "core/jpeg_write.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/png_write.h"
#include "platform/open_folder_dialog.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/renderer.h"
#include "render/vk_context.h"
#include "ui/imgui_layer.h"

namespace hailstone::ui {

namespace {

constexpr ImGuiWindowFlags kDialogFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_AlwaysAutoResize;

const ImVec4 kErrorColor{1.0f, 0.42f, 0.38f, 1.0f};
const ImVec4 kDimColor{0.62f, 0.64f, 0.68f, 1.0f};
const ImVec4 kGoodColor{0.45f, 0.85f, 0.45f, 1.0f};

// A heading and the files under it, as one wrapped line.
void files_line(const char* heading, const std::vector<std::string>& files, const ImVec4& color) {
    std::string text = heading;
    for (std::size_t i = 0; i < files.size(); ++i) text += (i ? ", " : " ") + files[i];
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

bool is_folder(const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec);
}

} // namespace

bool recent_folder_gone(AssetPickerView& view, const std::string& path, std::chrono::steady_clock::time_point now) {
    auto find = [&] {
        return std::find_if(view.recent_gone.begin(), view.recent_gone.end(), [&](const auto& g) { return g.first == path; });
    };
    auto it = find();
    if (it == view.recent_gone.end() || now - view.recent_checked >= std::chrono::seconds(1)) {
        view.recent_gone.clear();
        for (const std::string& r : view.recent) view.recent_gone.emplace_back(r, !is_folder(r));
        view.recent_checked = now;
        it = find();
        if (it == view.recent_gone.end()) return !is_folder(path); // not in the list: looked at as asked
    }
    return it->second;
}

// ---- FolderDialog -----------------------------------------------------------

struct FolderDialog::State {
    std::mutex mutex;
    bool open = false;
    std::optional<Result> result;
};

FolderDialog::FolderDialog() : state_(std::make_shared<State>()) {}

void FolderDialog::open(SDL_Window* window, const std::string& start) {
    {
        std::lock_guard lock(state_->mutex);
        if (state_->open) return;
        state_->open = true;
        state_->result.reset();
    }
    // The callback owns a reference, so it may come after this dialog object is gone.
    auto* keep = new std::shared_ptr<State>(state_);
    auto callback = [](void* userdata, const char* const* files, int) {
        std::unique_ptr<std::shared_ptr<State>> owned(static_cast<std::shared_ptr<State>*>(userdata));
        State& s = **owned;
        Result r;
        if (!files) r.error = SDL_GetError();
        else if (files[0]) r.folder = files[0];
        std::lock_guard lock(s.mutex);
        s.open = false;
        s.result = std::move(r);
    };
    platform::show_open_folder_dialog(callback, keep, window, start.empty() ? nullptr : start.c_str());
}

bool FolderDialog::is_open() const {
    std::lock_guard lock(state_->mutex);
    return state_->open;
}

std::optional<FolderDialog::Result> FolderDialog::take() {
    std::lock_guard lock(state_->mutex);
    std::optional<Result> r = std::move(state_->result);
    state_->result.reset();
    return r;
}

// ---- The picker screen --------------------------------------------------------

void set_picker_folder(AssetPickerView& view, std::string folder) {
    view.folder = std::move(folder);
    view.error.clear();
    view.conflict.clear();
    if (view.folder.empty()) view.check.reset();
    else view.check = validate_asset_folder(view.folder);
    if (view.check && view.check->ok) view.conflict = data_folder_conflict(view.folder, view.data_folder);
}

void AssetBrowser::open(std::filesystem::path path) {
    directory = std::move(path);
    listing = {};
    pending = core::file_writer().read([dir = directory] {
        namespace fs = std::filesystem;
        Listing result;
        std::error_code ec;
        if (dir.empty()) {
            if (auto home = platform::home_dir(); !home.empty()) result.folders.emplace_back("Home", home);
            result.folders.emplace_back("Hailstone folder", platform::install_dir());
#if defined(_WIN32)
            for (char drive = 'A'; drive <= 'Z'; ++drive) {
                const std::string root = std::string(1, drive) + ":/";
                if (fs::is_directory(root, ec)) result.folders.emplace_back(root, root);
            }
#else
            result.folders.emplace_back("/", "/");
#endif
        } else {
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code entry_error;
                if (it->is_directory(entry_error))
                    result.folders.emplace_back(path_utf8(it->path().filename()), it->path());
            }
            if (ec) result.error = "Could not list this folder.";
            std::sort(result.folders.begin(), result.folders.end());
        }
        return result;
    });
}

namespace {
bool browse_folders(AssetPickerView& view) {
    AssetBrowser& b = *view.browser;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 36.0f, vp->Size.x * 0.95f), vp->Size.y * 0.85f));
    ImGui::Begin("Browse folders##hailstone", nullptr, kDialogFlags & ~ImGuiWindowFlags_AlwaysAutoResize);
    const bool roots = b.directory.empty();
    ImGui::TextWrapped("%s", roots ? "Choose a starting folder" : path_utf8(b.directory).c_str());
    std::optional<std::filesystem::path> next;
    if (!roots) {
        if (ImGui::Button("Up")) next = b.directory == b.directory.root_path()
            ? std::filesystem::path{} : b.directory.parent_path();
        ImGui::SameLine();
        if (ImGui::Button("Starting folders")) next.emplace();
    }
    const bool loaded = b.pending.valid() && b.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    if (loaded) b.listing = b.pending.get();
    const float reserve = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("##directories", ImVec2(0.0f, -reserve))) {
        if (loaded) ImGui::SetScrollY(0.0f);
        if (b.pending.valid()) ImGui::TextDisabled("Reading folders...");
        else if (!b.listing.error.empty()) ImGui::TextColored(kErrorColor, "%s", b.listing.error.c_str());
        else if (b.listing.folders.empty()) ImGui::TextDisabled("No subfolders");
        int i = 0;
        for (const auto& [name, path] : b.listing.folders) {
            ImGui::PushID(i++);
            if (loaded && i == 1) ImGui::SetKeyboardFocusHere();
            if (ImGui::Selectable(name.c_str())) next = path;
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::BeginDisabled(roots);
    const bool choose = ImGui::Button("Use this folder");
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)
        || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    ImGui::End();
    if (cancel) return false;
    if (choose) {
        set_picker_folder(view, path_utf8(b.directory));
        return false;
    }
    if (next) b.open(std::move(*next));
    return true;
}
} // namespace

AssetPickerAction asset_picker_screen(AssetPickerView& view, bool dialog_open) {
    if (view.browser) {
        if (!browse_folders(view)) view.browser.reset();
        return AssetPickerAction::None;
    }
    AssetPickerAction action = AssetPickerAction::None;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    const float width = std::min(em * 36.0f, vp->Size.x * 0.95f);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, vp->Size.y * 0.9f));
    ImGui::Begin("Asset folder##hailstone", nullptr, kDialogFlags);

    ImGui::TextUnformatted("Hailstone");
    ImGui::SameLine();
    ImGui::TextColored(kDimColor, "asset folder");
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextWrapped("Hailstone plays with the files of an EverQuest installation (Rain of Fear 2). "
                       "Choose its folder; Hailstone only reads it and never changes it.");
    if (!view.reason.empty()) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
        ImGui::TextWrapped("%s", view.reason.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();

    // The folder: typed (Enter checks it) or chosen with the system's dialog.
    if (view.gamepad_active && !dialog_open) {
        if (ImGui::Button("Browse folders with controller")) view.browser.emplace().open({});
        if (!view.check || !view.check->ok || !view.conflict.empty()) ImGui::SetItemDefaultFocus();
    }
    const char* browse = "Choose folder...";
    float browse_w = ImGui::CalcTextSize(browse).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - browse_w - ImGui::GetStyle().ItemSpacing.x);
    std::string typed = view.folder;
    if (ImGui::InputTextWithHint("##folder", "Folder of the EverQuest installation (RoF2 or live)", &typed,
                                 ImGuiInputTextFlags_EnterReturnsTrue))
        set_picker_folder(view, typed);
    else if (typed != view.folder) {
        view.folder = typed; // checked on Enter
        view.check.reset();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(dialog_open);
    if (ImGui::Button(browse)) action = AssetPickerAction::Browse;
    ImGui::EndDisabled();
    if (!view.error.empty()) ImGui::TextColored(kErrorColor, "The folder dialog failed: %s", view.error.c_str());

    // What the check found.
    if (view.check) {
        const AssetFolderCheck& c = *view.check;
        if (!c.is_directory) {
            ImGui::TextColored(kErrorColor, "This is not a folder.");
        } else if (c.ok && !view.conflict.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
            ImGui::TextWrapped("%s", view.conflict.c_str());
            ImGui::PopStyleColor();
        } else if (c.ok) {
            if (c.live) {
                ImGui::PushStyleColor(ImGuiCol_Text, kGoodColor);
                ImGui::TextWrapped("This is a current EverQuest folder. A RoF2 server's spells, strings and the old "
                                   "versions of revamped zones then come from that server's assets folder.");
                ImGui::PopStyleColor();
            } else {
                ImGui::TextColored(kGoodColor, "This is a RoF2 asset folder.");
            }
        } else {
            if (!c.missing.empty())
                files_line("Not an EverQuest asset folder. Missing:", c.missing, kErrorColor);
            if (!c.missing_rof2.empty())
                files_line("Not Rain of Fear 2 or a current EverQuest (an older client, or not complete). Missing:", c.missing_rof2, kErrorColor);
        }
        if (c.is_directory && !c.warnings.empty())
            files_line("Not found, but not needed to play:", c.warnings, kDimColor);
    } else if (!view.folder.empty()) {
        ImGui::TextColored(kDimColor, "Press Enter to check this folder.");
    }

    // The folders chosen before.
    if (!view.recent.empty()) {
        ImGui::Spacing();
        ImGui::SeparatorText("Recent folders");
        std::optional<std::size_t> pick, remove;
        float remove_w = ImGui::CalcTextSize("Remove").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        for (std::size_t i = 0; i < view.recent.size(); ++i) {
            const std::string& r = view.recent[i];
            ImGui::PushID(static_cast<int>(i));
            bool here = same_folder(r, view.folder);
            bool gone = recent_folder_gone(view, r, std::chrono::steady_clock::now());
            if (gone) ImGui::PushStyleColor(ImGuiCol_Text, kDimColor);
            if (ImGui::Selectable(r.c_str(), here, 0,
                                  ImVec2(ImGui::GetContentRegionAvail().x - remove_w - ImGui::GetStyle().ItemSpacing.x, 0.0f)))
                pick = i;
            if (gone) {
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("This folder is not there any more.");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove")) remove = i;
            ImGui::PopID();
        }
        if (pick) set_picker_folder(view, view.recent[*pick]);
        else if (remove) view.recent = remove_recent_folder(view.recent, view.recent[*remove]);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    bool ready = view.check && view.check->ok && view.conflict.empty() && !dialog_open;
    ImGui::BeginDisabled(!ready);
    if (ImGui::Button("Continue", ImVec2(em * 7.0f, 0.0f))) action = AssetPickerAction::Continue;
    if (ready && view.gamepad_active) ImGui::SetItemDefaultFocus();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(view.cancel ? "Cancel" : "Quit")) action = AssetPickerAction::Quit;

    ImGui::End();
    return action;
}

namespace {
template <class Present>
std::optional<std::filesystem::path> picker_loop(platform::Window& window, ImGuiLayer& imgui,
                                                 AssetPickerView& view, int max_frames, Present present) {
    FolderDialog dialog;
    view.window_closed = false;
    // Paced, as the main loop is (app/frame_pace.h): with vsync off, or minimised (begin_frame returns nothing before
    // any wait), the loop would otherwise spin a core. A dialog needs no more than this.
    using Clock = std::chrono::steady_clock;
    constexpr auto kShown = std::chrono::microseconds(1'000'000 / 120), kHidden = std::chrono::microseconds(1'000'000 / 30);
    Clock::time_point next = Clock::now();
    auto pace = [&](Clock::duration interval) {
        next += interval;
        const Clock::time_point now = Clock::now();
        if (next < now) next = now; // behind (a stall): no catching up
        else std::this_thread::sleep_until(next);
    };
    for (int frame = 0;; ++frame) {
        if (!window.poll_events() || window.take_close_request()) { // a held close too (the client's, at login)
            view.window_closed = true;
            break;
        }
        if (max_frames > 0 && frame >= max_frames) break;
        if (auto r = dialog.take()) {
            if (r->folder) set_picker_folder(view, *r->folder);
            else if (!r->error.empty()) {
                view.error = r->error;
                log::warn("folder dialog: {}", r->error);
            }
        }
        // The first launch precedes the normal gamepad service. Use the window's SDL pad directly, including
        // hot-plugging and disconnects. The main loop resumes ownership of navigation when the picker closes.
        view.gamepad_active = view.gamepad_enabled && window.input().pad.connected;
        imgui.set_pad_navigation(view.gamepad_active && !dialog.is_open());
        imgui.new_frame();
        switch (asset_picker_screen(view, dialog.is_open())) {
        case AssetPickerAction::Browse: {
            std::string start = is_folder(view.folder) ? view.folder : std::string();
            dialog.open(window.sdl_window(), start);
            break;
        }
        case AssetPickerAction::Continue:
            imgui.end_frame_without_render();
            return std::filesystem::path(view.folder);
        case AssetPickerAction::Quit: imgui.end_frame_without_render(); return std::nullopt;
        case AssetPickerAction::None: break;
        }
        pace(present(max_frames > 0 && frame == max_frames - 1) ? kShown : kHidden);
    }
    return std::nullopt;
}

void save_picker(std::filesystem::path path, std::vector<std::uint8_t> capture, std::uint32_t w, std::uint32_t h) {
    core::file_writer().post(path, [path, capture = std::move(capture), w, h] {
        auto ext = path_utf8(path.extension());
        for (char& c : ext) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        const auto pixels = std::as_bytes(std::span(capture));
        const bool jpeg = ext == ".jpg" || ext == ".jpeg";
        if (jpeg ? write_jpeg_rgba(path, pixels, w, h, 90) : write_png_rgba(path, pixels, w, h))
            log::info("screenshot saved to {}", path_utf8(path));
        else
            log::error("could not write screenshot {}", path_utf8(path));
    });
}
} // namespace

std::optional<std::filesystem::path> run_asset_picker(platform::Window& window, render::VkContext& vk,
                                                      ImGuiLayer& imgui, AssetPickerView& view, int max_frames,
                                                      const std::string& screenshot) {
    return picker_loop(window, imgui, view, max_frames, [&](bool last) {
        if (last && !screenshot.empty()) vk.request_screenshot(screenshot);
        auto f = vk.begin_frame(glm::vec4(0.05f, 0.06f, 0.08f, 1.0f));
        if (!f) {
            imgui.end_frame_without_render();
            return false;
        }
        imgui.render(*f);
        vk.end_frame(*f);
        return true;
    });
}

std::optional<std::filesystem::path> run_asset_picker(platform::Window& window, render::Renderer& renderer,
                                                      ImGuiLayer& imgui, AssetPickerView& view, int max_frames,
                                                      const std::string& screenshot) {
    std::vector<render::rhi::Draw> draws;
    return picker_loop(window, imgui, view, max_frames, [&](bool last) {
        std::uint32_t width = 0, height = 0;
        window.framebuffer_size(width, height);
        if (window.minimized() || !width || !height) {
            imgui.end_frame_without_render();
            return false;
        }
        draws.clear();
        imgui.render(draws);
        std::vector<std::uint8_t> capture;
        if (last && !screenshot.empty()) capture.resize(std::size_t{width} * height * 4);
        constexpr float clear[]{0.05f, 0.06f, 0.08f, 1.0f};
        if (!renderer.present(width, height, draws, clear, capture)) return false;
        if (!capture.empty()) save_picker(std::u8string(screenshot.begin(), screenshot.end()), std::move(capture), width, height);
        return true;
    });
}

} // namespace hailstone::ui
