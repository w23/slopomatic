#include "render/gl.hpp"

#include "util/log.hpp"

namespace slop::gl {
namespace {

const char* string_or(GLenum name, const char* fallback) {
    const auto* value = reinterpret_cast<const char*>(glGetString(name));
    return value ? value : fallback;
}

}  // namespace

Status load(GLADloadfunc loader) {
    const int version = gladLoadGL(loader);
    if (version == 0) return fail("failed to load OpenGL 3.3 core functions");

    log::info("OpenGL {}.{} | {} | {}", GLAD_VERSION_MAJOR(version), GLAD_VERSION_MINOR(version),
              string_or(GL_RENDERER, "unknown renderer"), string_or(GL_VERSION, "unknown version"));
    return {};
}

}  // namespace slop::gl
