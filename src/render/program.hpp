#pragma once

#include <string>
#include <string_view>

#include "render/gl.hpp"

namespace slop {

// `log` carries driver warnings even when ok is true.
struct CompileResult {
    bool ok = false;
    std::string log;
};

class Program {
public:
    Program() = default;
    explicit Program(GLuint id) : id_(id) {}
    ~Program();

    Program(Program&& other) noexcept;
    Program& operator=(Program&& other) noexcept;
    Program(const Program&) = delete;
    Program& operator=(const Program&) = delete;

    GLuint id() const { return id_; }
    explicit operator bool() const { return id_ != 0; }

    // Resolved once at link time. -1 means the shader does not reference the
    // uniform, which is legal -- and also what happens when the compiler
    // optimises an unused one away.
    GLint time_location = -1;
    GLint resolution_location = -1;

private:
    GLuint id_ = 0;
};

struct BuildResult {
    Program program;
    CompileResult result;
};

// Compiles the caller's fragment source against the fixed internal vertex
// shader and links. Never touches global GL state beyond what it creates.
BuildResult build_program(std::string_view fragment_source);

}  // namespace slop
