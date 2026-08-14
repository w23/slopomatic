#include "render/offscreen.hpp"

namespace slop {

Offscreen::~Offscreen() {
    if (fbo_ != 0) glDeleteFramebuffers(1, &fbo_);
    if (color_ != 0) glDeleteRenderbuffers(1, &color_);
}

Status Offscreen::init(int width, int height) {
    if (width <= 0 || height <= 0) return fail("bad offscreen size {}x{}", width, height);

    glGenRenderbuffers(1, &color_);
    glBindRenderbuffer(GL_RENDERBUFFER, color_);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, width, height);

    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color_);

    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
        return fail("offscreen framebuffer incomplete (0x{:x})", static_cast<unsigned>(status));

    return {};
}

}  // namespace slop
