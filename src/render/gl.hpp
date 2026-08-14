#pragma once

#include <glad/gl.h>

#include "util/error.hpp"

namespace slop::gl {

// Takes the proc-address getter as a parameter so that render/ does not depend
// on platform/: each backend passes its own SDL_GL_GetProcAddress / eglGetProcAddress.
Status load(GLADloadfunc loader);

}  // namespace slop::gl
