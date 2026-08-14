#include "render/renderer.hpp"

#include <utility>

namespace slop {
namespace {

// Shown when there is no valid live program: at startup if the shader on disk
// does not compile, so the window always opens.
constexpr const char* kFallbackSource = R"(#version 330 core
uniform float fTime;
uniform vec2 v2Resolution;
layout(location = 0) out vec4 v4FragColor;
void main() {
    vec2 uv = gl_FragCoord.xy / v2Resolution;
    float blink = 0.35 + 0.15 * sin(fTime * 3.0);
    float checker = mod(floor(uv.x * 16.0) + floor(uv.y * 9.0), 2.0);
    v4FragColor = vec4(vec3(1.0, 0.0, 1.0) * (blink + 0.25 * checker), 1.0);
}
)";

}  // namespace

Renderer::~Renderer() {
    if (vao_ != 0) glDeleteVertexArrays(1, &vao_);
}

Status Renderer::init() {
    // Core profile requires a bound VAO even when the draw sources no attributes.
    glGenVertexArrays(1, &vao_);
    if (vao_ == 0) return fail("failed to create a vertex array object");
    glBindVertexArray(vao_);

    auto built = build_program(kFallbackSource);
    if (!built.result.ok) return fail("built-in fallback shader failed to build:\n{}", built.result.log);
    fallback_ = std::move(built.program);

    return {};
}

BuildResult Renderer::build(std::string_view fragment_source) const {
    return build_program(fragment_source);
}

void Renderer::swap_live(Program program) {
    live_ = std::move(program);
}

void Renderer::draw(const FrameParams& params) {
    const Program& program = live_ ? live_ : fallback_;

    glViewport(0, 0, params.width, params.height);
    glUseProgram(program.id());
    if (program.time_location >= 0) glUniform1f(program.time_location, params.time);
    if (program.resolution_location >= 0)
        glUniform2f(program.resolution_location, static_cast<float>(params.width),
                    static_cast<float>(params.height));

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

}  // namespace slop
