#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "util/error.hpp"

namespace slop {

// The in-memory shader buffer is the single source of truth. The file is read
// once at startup and written back only after a successful compile -- which is
// coordinated by Session, since the store itself knows nothing about GL.
class ShaderStore {
public:
    static Result<ShaderStore> load(std::filesystem::path path);

    const std::string& source() const { return source_; }
    const std::filesystem::path& path() const { return path_; }

    // True when the buffer has edits that have not been compiled+saved yet.
    bool dirty() const { return dirty_; }
    void mark_clean() { dirty_ = false; }

    // Backs the `write` tool.
    void set_source(std::string source);

    // Backs the `edit` tool: exact string replacement. Fails if `old_text` is
    // absent, or occurs more than once while `all` is false.
    Result<int> replace(std::string_view old_text, std::string_view new_text, bool all);

    // Backs the `read` tool: `cat -n` style, 1-based.
    std::string numbered() const;

    Status save() const;

private:
    ShaderStore(std::filesystem::path path, std::string source)
        : path_(std::move(path)), source_(std::move(source)) {}

    std::filesystem::path path_;
    std::string source_;
    bool dirty_ = false;
};

}  // namespace slop
