#pragma once

// Private to the OpenGL renderer module, which draws in the host's SDL window. Every function is looked up on the newly
// created context, after a lost device too, so that no address outlives a driver change.

#include <bit>
#include <stdexcept>
#include <string>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_video.h>

#if defined(__EMSCRIPTEN__)
#include <GLES3/gl3.h>
#include <emscripten/html5_webgl.h>

#include "platform/web/web_canvas.h"
#else
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <SDL3/SDL_opengl.h>
#endif

namespace hailstone::platform {

#if defined(__EMSCRIPTEN__)
// The same few calls on the browser's canvas (platform/web/web_canvas.h). The SDL window only gives its size.
class OpenGLContext {
public:
    OpenGLContext(void* window, bool) : window_(static_cast<SDL_Window*>(window)) {
        int width = 0, height = 0;
        if (!window_ || !size(width, height)) throw std::runtime_error("WebGL requires an SDL window");
        context_ = create_web_context(width, height);
        if (!context_) throw std::runtime_error("This browser gives no WebGL 2 context");
        // Drawing to float targets (the HDR scene) is an extension that has to be asked for.
        if (!emscripten_webgl_enable_extension(context_, "EXT_color_buffer_float")) {
            destroy_web_context(context_);
            throw std::runtime_error("This browser's WebGL 2 has no float render targets");
        }
    }
    ~OpenGLContext() { destroy_web_context(context_); }
    OpenGLContext(const OpenGLContext&) = delete;
    OpenGLContext& operator=(const OpenGLContext&) = delete;

    bool current() const { return make_web_context_current(context_); }
    bool size(int& width, int& height) const {
        if (!SDL_GetWindowSizeInPixels(window_, &width, &height)) return false;
        if (context_ && width > 0 && height > 0) resize_web_canvas(context_, width, height);
        return true;
    }
    bool present() const {
        present_web_frame(context_);
        return true;
    }
    // Extensions are off until asked for, and go without the GL_ here. For the context that is current.
    static bool extension(const char* name) {
        return emscripten_webgl_enable_extension(emscripten_webgl_get_current_context(), name + 3);
    }
    static const char* error() { return SDL_GetError(); }

private:
    SDL_Window* window_;
    int context_ = 0;
};
#else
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
#endif

} // namespace hailstone::platform
