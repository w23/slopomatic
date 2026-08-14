#pragma once

#include <string_view>

#include "render/program.hpp"
#include "util/error.hpp"

namespace slop {

struct FrameParams {
    float time = 0.0f;
    int width = 0;
    int height = 0;
};

// Draws the fullscreen pass into whatever framebuffer is currently bound. Each
// binary binds its own once at startup and never rebinds, so there is
// deliberately no render-target abstraction here.
class Renderer {
public:
    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    Status init();

    // Compiles without touching what is currently on screen.
    BuildResult build(std::string_view fragment_source) const;

    void swap_live(Program program);
    bool has_live() const { return static_cast<bool>(live_); }

    void draw(const FrameParams& params);

private:
    GLuint vao_ = 0;
    Program live_;
    Program fallback_;
};

}  // namespace slop
