#pragma once

#include "util/error.hpp"

namespace slop {

// Window, GL 3.3 core context and event pump. Keeps SDL types out of the
// header so that the SDL dependency stays private to this library and main
// never includes an SDL header.
// Lets the overlay see raw SDL events without SDL appearing in any header.
// `sdl_event` is an `SDL_Event*`; only code that already links SDL casts it.
struct SdlEventHook {
    virtual ~SdlEventHook() = default;
    virtual void on_event(const void* sdl_event) = 0;
};

class SdlWindow {
public:
    struct Events {
        bool quit = false;
        bool toggle_overlay = false;
        bool toggle_verbose = false;
        bool toggle_fullscreen = false;
    };

    SdlWindow() = default;
    ~SdlWindow();
    SdlWindow(const SdlWindow&) = delete;
    SdlWindow& operator=(const SdlWindow&) = delete;

    // Creates the window with vsync on and loads GL entry points.
    Status init(const char* title, int width, int height);

    // Drains the OS event queue, updating the cached pixel size on resize.
    // Every event is offered to `hook` first. When `keyboard_captured` is set,
    // typing belongs to the overlay, so only Ctrl-Q is honoured as a shortcut.
    Events poll(SdlEventHook* hook = nullptr, bool keyboard_captured = false);
    void swap();

    void set_fullscreen(bool on);
    bool fullscreen() const { return fullscreen_; }

    // Physical pixels, which is what v2Resolution is defined in.
    int width() const { return width_; }
    int height() const { return height_; }

private:
    void* window_ = nullptr;
    void* context_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    bool fullscreen_ = false;

public:
    // For the UI layer, which needs the real handles to initialise ImGui.
    void* native_window() const { return window_; }
    void* native_context() const { return context_; }
};

}  // namespace slop
