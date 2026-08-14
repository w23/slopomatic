#include "platform/sdl_window.hpp"

#include <SDL3/SDL.h>

#include "render/gl.hpp"
#include "util/log.hpp"

namespace slop {

SdlWindow::~SdlWindow() {
    if (context_ != nullptr) SDL_GL_DestroyContext(static_cast<SDL_GLContext>(context_));
    if (window_ != nullptr) SDL_DestroyWindow(static_cast<SDL_Window*>(window_));
    SDL_Quit();
}

Status SdlWindow::init(const char* title, int width, int height) {
    if (!SDL_Init(SDL_INIT_VIDEO)) return fail("SDL_Init failed: {}", SDL_GetError());

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    SDL_Window* window =
        SDL_CreateWindow(title, width, height, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    if (window == nullptr) return fail("SDL_CreateWindow failed: {}", SDL_GetError());
    window_ = window;

    SDL_GLContext context = SDL_GL_CreateContext(window);
    if (context == nullptr) return fail("no GL 3.3 core context: {}", SDL_GetError());
    context_ = context;

    if (!SDL_GL_SetSwapInterval(1)) log::warn("vsync unavailable: {}", SDL_GetError());

    SDL_GetWindowSizeInPixels(window, &width_, &height_);

    return gl::load(reinterpret_cast<GLADloadfunc>(SDL_GL_GetProcAddress));
}

SdlWindow::Events SdlWindow::poll(SdlEventHook* hook, bool keyboard_captured) {
    Events events;
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        // The overlay sees everything, including events we then act on.
        if (hook != nullptr) hook->on_event(&event);

        switch (event.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                events.quit = true;
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                width_ = event.window.data1;
                height_ = event.window.data2;
                break;
            case SDL_EVENT_KEY_DOWN: {
                const bool ctrl = (event.key.mod & SDL_KMOD_CTRL) != 0;
                if (event.key.key == SDLK_Q && ctrl) {
                    events.quit = true;  // always available, even while typing
                    break;
                }
                // Everything else is a shortcut only when the overlay is not
                // eating the keyboard, so backtick can be typed into the input.
                if (keyboard_captured) break;
                if (event.key.key == SDLK_ESCAPE) events.quit = true;
                if (event.key.key == SDLK_GRAVE) events.toggle_overlay = true;
                if (event.key.key == SDLK_F11) events.toggle_fullscreen = true;
                break;
            }
            default:
                break;
        }
    }
    return events;
}

void SdlWindow::set_fullscreen(bool on) {
    if (window_ == nullptr) return;
    SDL_SetWindowFullscreen(static_cast<SDL_Window*>(window_), on);
    fullscreen_ = on;
}

void SdlWindow::swap() {
    SDL_GL_SwapWindow(static_cast<SDL_Window*>(window_));
}

}  // namespace slop
