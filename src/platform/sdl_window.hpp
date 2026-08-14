#pragma once

#include "util/error.hpp"

namespace slop {

// Window, GL 3.3 core context and event pump. Keeps SDL types out of the
// header so that the SDL dependency stays private to this library and main
// never includes an SDL header.
class SdlWindow {
public:
    struct Events {
        bool quit = false;
    };

    SdlWindow() = default;
    ~SdlWindow();
    SdlWindow(const SdlWindow&) = delete;
    SdlWindow& operator=(const SdlWindow&) = delete;

    // Creates the window with vsync on and loads GL entry points.
    Status init(const char* title, int width, int height);

    // Drains the OS event queue, updating the cached pixel size on resize.
    Events poll();
    void swap();

    // Physical pixels, which is what v2Resolution is defined in.
    int width() const { return width_; }
    int height() const { return height_; }

private:
    void* window_ = nullptr;
    void* context_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

}  // namespace slop
