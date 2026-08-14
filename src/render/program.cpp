#include "render/program.hpp"

#include <utility>
#include <vector>

namespace slop {
namespace {

// Fixed, internal, never shown to the user or the model: one triangle covering
// the screen, generated from gl_VertexID with no vertex buffer at all.
constexpr const char* kVertexSource = R"(#version 330 core
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

std::string shader_log(GLuint shader) {
    GLint length = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) return {};
    std::vector<char> buffer(static_cast<size_t>(length));
    glGetShaderInfoLog(shader, length, nullptr, buffer.data());
    return std::string(buffer.data());
}

std::string program_log(GLuint program) {
    GLint length = 0;
    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) return {};
    std::vector<char> buffer(static_cast<size_t>(length));
    glGetProgramInfoLog(program, length, nullptr, buffer.data());
    return std::string(buffer.data());
}

void append_section(std::string& out, std::string_view title, std::string_view text) {
    if (text.empty()) return;
    if (!out.empty() && out.back() != '\n') out += '\n';
    out += title;
    out += ":\n";
    out += text;
    if (out.back() != '\n') out += '\n';
}

// Returns 0 on failure; `log` always receives whatever the driver said.
GLuint compile_stage(GLenum type, std::string_view source, std::string& log) {
    const GLuint shader = glCreateShader(type);
    const auto* text = source.data();
    const auto length = static_cast<GLint>(source.size());
    glShaderSource(shader, 1, &text, &length);
    glCompileShader(shader);

    log = shader_log(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok == GL_TRUE) return shader;

    glDeleteShader(shader);
    return 0;
}

}  // namespace

Program::~Program() {
    if (id_ != 0) glDeleteProgram(id_);
}

Program::Program(Program&& other) noexcept
    : time_location(other.time_location),
      resolution_location(other.resolution_location),
      id_(std::exchange(other.id_, 0)) {}

Program& Program::operator=(Program&& other) noexcept {
    if (this != &other) {
        if (id_ != 0) glDeleteProgram(id_);
        id_ = std::exchange(other.id_, 0);
        time_location = other.time_location;
        resolution_location = other.resolution_location;
    }
    return *this;
}

BuildResult build_program(std::string_view fragment_source) {
    BuildResult out;
    std::string& log = out.result.log;

    std::string stage_log;
    const GLuint vertex = compile_stage(GL_VERTEX_SHADER, kVertexSource, stage_log);
    // The vertex shader is ours, so anything here is a bug in slopomatic, not
    // in the user's shader -- but report it rather than swallowing it.
    append_section(log, "internal vertex shader", stage_log);
    if (vertex == 0) return out;

    const GLuint fragment = compile_stage(GL_FRAGMENT_SHADER, fragment_source, stage_log);
    append_section(log, "fragment shader", stage_log);
    if (fragment == 0) {
        glDeleteShader(vertex);
        return out;
    }

    const GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDetachShader(program, vertex);
    glDetachShader(program, fragment);
    glDeleteShader(vertex);
    glDeleteShader(fragment);

    append_section(log, "link", program_log(program));

    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        glDeleteProgram(program);
        return out;
    }

    out.program = Program(program);
    out.program.time_location = glGetUniformLocation(program, "fTime");
    out.program.resolution_location = glGetUniformLocation(program, "v2Resolution");
    out.result.ok = true;
    return out;
}

}  // namespace slop
