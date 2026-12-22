#pragma once

// Private to the OpenGL renderer module, which draws in the host's SDL window. Every function is looked up on the newly
// created context, after a lost device too, so that no address outlives a driver change.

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

class OpenGLContext {
public:
    OpenGLContext(void* window, bool vsync) : window_(static_cast<SDL_Window*>(window)) {
        if (!window_) throw std::runtime_error("OpenGL requires an SDL window");
        // Without this a driver reset goes unreported, or ends the program. Not every driver has it.
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_RESET_NOTIFICATION, SDL_GL_CONTEXT_RESET_LOSE_CONTEXT);
        context_ = SDL_GL_CreateContext(window_);
        if (!context_) {
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_RESET_NOTIFICATION, SDL_GL_CONTEXT_RESET_NO_NOTIFICATION);
            context_ = SDL_GL_CreateContext(window_);
        }
        if (!context_) throw std::runtime_error(SDL_GetError());
        // Some window systems control presentation themselves and reject interval changes.
        SDL_GL_SetSwapInterval(vsync ? 1 : 0);
    }
    ~OpenGLContext() { SDL_GL_DestroyContext(context_); }
    OpenGLContext(const OpenGLContext&) = delete;
    OpenGLContext& operator=(const OpenGLContext&) = delete;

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
    static bool extension(const char* name) { return SDL_GL_ExtensionSupported(name); }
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
