#pragma once

// The system's picker of one file to open (SDL_ShowOpenFileDialog: the portal or zenity on Linux, the shell's dialog
// on Windows). It answers later, possibly on another thread; take() hands the answer to the caller's thread.

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace hailstone::platform {

class Window;

class FileDialog {
public:
    FileDialog();
    ~FileDialog();
    FileDialog(const FileDialog&) = delete;
    FileDialog& operator=(const FileDialog&) = delete;

    // Opens the picker over `window`, listing files of `extension` ("db") under the name `kind`, or all files. Nothing
    // when one is open already. On the main thread.
    void open(Window& window, std::string kind, std::string extension);
    struct Result {
        std::optional<std::filesystem::path> file; // nullopt: cancelled, or it failed (error says why)
        std::string error;
    };
    // The dialog's answer, once, after it closed.
    std::optional<Result> take();

    struct Shared; // held by the dialog's callback too, so a late answer finds it

private:
    std::shared_ptr<Shared> shared_;
};

} // namespace hailstone::platform
