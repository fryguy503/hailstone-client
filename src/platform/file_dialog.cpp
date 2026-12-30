#include "platform/file_dialog.h"

#include <mutex>
#include <utility>

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_error.h>

#include "core/path_utf8.h"
#include "platform/window.h"

namespace hailstone::platform {

struct FileDialog::Shared {
    std::mutex mutex;
    bool open = false;
    std::optional<Result> result;
    // kept alive while the dialog is up
    std::string kind, extension;
    SDL_DialogFileFilter filters[2] = {};
};

namespace {

// SDL's callback: the list is null on an error, empty on a cancel.
void SDLCALL answered(void* userdata, const char* const* list, int) {
    const std::unique_ptr<std::shared_ptr<FileDialog::Shared>> holder(
        static_cast<std::shared_ptr<FileDialog::Shared>*>(userdata));
    FileDialog::Result r;
    if (!list) r.error = SDL_GetError();
    else if (list[0]) r.file = path_from_utf8(list[0]);
    std::lock_guard lock((*holder)->mutex);
    (*holder)->open = false;
    (*holder)->result = std::move(r);
}

} // namespace

FileDialog::FileDialog() : shared_(std::make_shared<Shared>()) {}
FileDialog::~FileDialog() = default;

void FileDialog::open(Window& window, std::string kind, std::string extension) {
    {
        std::lock_guard lock(shared_->mutex);
        if (shared_->open) return;
        shared_->open = true;
        shared_->result.reset();
        shared_->kind = std::move(kind);
        shared_->extension = std::move(extension);
        shared_->filters[0] = {shared_->kind.c_str(), shared_->extension.c_str()};
        shared_->filters[1] = {"All files", "*"};
    }
    SDL_ShowOpenFileDialog(&answered, new std::shared_ptr<Shared>(shared_), window.sdl_window(), shared_->filters, 2,
                           nullptr, false);
}

std::optional<FileDialog::Result> FileDialog::take() {
    std::lock_guard lock(shared_->mutex);
    return std::exchange(shared_->result, std::nullopt);
}

} // namespace hailstone::platform
