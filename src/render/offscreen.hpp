#pragma once

#include "render/gl.hpp"
#include "util/error.hpp"

namespace slop {

// An RGBA8 framebuffer object. Only headslop uses one: surfaceless EGL has no
// default framebuffer at all, so this is mandatory there rather than a choice.
// It is bound once at init and never rebound.
class Offscreen {
public:
    Offscreen() = default;
    ~Offscreen();
    Offscreen(const Offscreen&) = delete;
    Offscreen& operator=(const Offscreen&) = delete;

    Status init(int width, int height);

private:
    GLuint fbo_ = 0;
    GLuint color_ = 0;
};

}  // namespace slop
