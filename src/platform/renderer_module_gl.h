#pragma once

// OpenGL modules use the host's SDL window. Look up every function on the newly
// created context, including after recovery, so no addresses survive a driver change.

#include <bit>
#include <stdexcept>
#include <string>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_video.h>

#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <SDL3/SDL_opengl.h>

namespace hailstone::platform {

class RendererGLContext {
public:
    RendererGLContext(void* window, bool vsync) : window_(static_cast<SDL_Window*>(window)) {
        if (!window_) throw std::runtime_error("OpenGL requires an SDL window");
        context_ = SDL_GL_CreateContext(window_);
        if (!context_) throw std::runtime_error(SDL_GetError());
        // Some window systems control presentation themselves and reject interval changes.
        SDL_GL_SetSwapInterval(vsync ? 1 : 0);
    }
    ~RendererGLContext() { SDL_GL_DestroyContext(context_); }
    RendererGLContext(const RendererGLContext&) = delete;
    RendererGLContext& operator=(const RendererGLContext&) = delete;

    bool current() const {
        return SDL_GL_GetCurrentContext() == context_ || SDL_GL_MakeCurrent(window_, context_);
    }
    bool size(int& width, int& height) const {
        if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) {
            width = height = 0;
            return true;
        }
        return SDL_GetWindowSizeInPixels(window_, &width, &height);
    }
    bool present() const { return SDL_GL_SwapWindow(window_); }
    static const char* error() { return SDL_GetError(); }

    template <typename Function>
    static Function procedure(const char* name) {
        auto fn = SDL_GL_GetProcAddress(name);
        if (!fn) throw std::runtime_error(std::string("Missing OpenGL function ") + name);
        return std::bit_cast<Function>(fn);
    }

private:
    SDL_Window* window_;
    SDL_GLContext context_{};
};

} // namespace hailstone::platform
