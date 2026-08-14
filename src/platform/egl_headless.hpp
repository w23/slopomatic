#pragma once

#include "util/error.hpp"

namespace slop {

// Display-server-less GL 3.3 core context via surfaceless EGL, so headslop runs
// on a CI box with no X11 and no Wayland. Linux/Mesa only.
//
// Deliberately keeps EGL types out of this header: the EGL dependency is
// PRIVATE to this library and must not leak into anything that includes it.
class EglHeadless {
public:
    EglHeadless() = default;
    ~EglHeadless();
    EglHeadless(const EglHeadless&) = delete;
    EglHeadless& operator=(const EglHeadless&) = delete;

    // Creates the context, makes it current, and loads GL entry points.
    // There is no surface: rendering goes to an Offscreen framebuffer.
    Status init();

private:
    void* display_ = nullptr;
    void* context_ = nullptr;
};

}  // namespace slop
