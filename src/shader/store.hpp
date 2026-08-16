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
    // A missing file is not an error: the buffer starts from the built-in
    // default instead, and the path is remembered for the first save. Anything
    // else that goes wrong while reading -- permissions, a directory, an I/O
    // failure -- still fails, because those are mistakes worth reporting.
    static Result<ShaderStore> load(std::filesystem::path path);

    const std::string& source() const { return source_; }
    const std::filesystem::path& path() const { return path_; }

    // True when there was no file and the built-in shader was used.
    bool from_default() const { return from_default_; }

    // True when the buffer has edits that have not been compiled+saved yet.
    bool dirty() const { return dirty_; }
    void mark_clean() { dirty_ = false; }

    // Backs the `write` tool.
    void set_source(std::string source);

    // Backs the `edit` tool: exact string replacement. Fails if `old_text` is
    // absent, or occurs more than once while `all` is false.
    Result<int> replace(std::string_view old_text, std::string_view new_text, bool all);

    // Backs the `move` tool: cuts lines [first, last] (1-based, inclusive) and
    // reinserts them in front of line `before`, numbered as the source reads
    // now. `before` may be one past the last line, meaning the end. Returns the
    // number of lines moved. Rearranging is the one refactor that string
    // replacement is bad at: the block has to be retyped twice to do it with
    // `edit`, which is exactly where models corrupt code.
    Result<int> move_lines(int first, int last, int before);

    // Backs the `read` tool: `cat -n` style, 1-based.
    std::string numbered() const;

    // Everything a tool call can change, kept so that a change which turns out
    // not to hold up can be undone. Strict mode needs it: the compiler is the
    // judge, and the only way to ask it is to apply the change first, so this
    // is what makes "nothing was changed" true afterwards. The dirty flag
    // travels with the source, or an undone edit would leave the shader
    // looking unsaved when it is exactly what was last compiled.
    struct Snapshot {
        std::string source;
        bool dirty = false;
    };
    Snapshot snapshot() const { return Snapshot{source_, dirty_}; }
    void restore(Snapshot state) {
        source_ = std::move(state.source);
        dirty_ = state.dirty;
    }

    Status save() const;

private:
    ShaderStore(std::filesystem::path path, std::string source, bool from_default)
        : path_(std::move(path)), source_(std::move(source)), from_default_(from_default) {}

    std::filesystem::path path_;
    std::string source_;
    bool dirty_ = false;
    bool from_default_ = false;
};

}  // namespace slop
