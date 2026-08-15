#include "shader/store.hpp"

#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>
#include <vector>

#include "shader/default_shader.hpp"

namespace slop {

Result<ShaderStore> ShaderStore::load(std::filesystem::path path) {
    // Absent is a legitimate starting point; anything else is a real problem.
    std::error_code problem;
    const auto status = std::filesystem::status(path, problem);

    if (status.type() == std::filesystem::file_type::not_found)
        return ShaderStore(std::move(path), std::string(kDefaultShader), true);
    if (problem) return fail("cannot look at '{}': {}", path.string(), problem.message());

    // Checked explicitly because opening a directory as a stream quietly
    // succeeds and then reads nothing, which would look like an empty shader.
    if (!std::filesystem::is_regular_file(status))
        return fail("'{}' is not a regular file", path.string());

    std::ifstream file(path, std::ios::binary);
    if (!file) return fail("cannot open shader '{}'", path.string());

    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (file.bad()) return fail("cannot read shader '{}'", path.string());

    return ShaderStore(std::move(path), std::move(buffer).str(), false);
}

void ShaderStore::set_source(std::string source) {
    source_ = std::move(source);
    dirty_ = true;
}

Result<int> ShaderStore::replace(std::string_view old_text, std::string_view new_text, bool all) {
    if (old_text.empty()) return fail("old_text must not be empty");

    const auto first = source_.find(old_text);
    if (first == std::string::npos) return fail("old_text not found in shader source");

    if (!all) {
        if (source_.find(old_text, first + old_text.size()) != std::string::npos)
            return fail("old_text occurs more than once; make it unique or set all=true");
        source_.replace(first, old_text.size(), new_text);
        dirty_ = true;
        return 1;
    }

    int count = 0;
    for (auto at = first; at != std::string::npos; at = source_.find(old_text, at + new_text.size())) {
        source_.replace(at, old_text.size(), new_text);
        ++count;
    }
    dirty_ = true;
    return count;
}

Result<int> ShaderStore::move_lines(int first, int last, int before) {
    if (source_.empty()) return fail("the shader is empty; there is nothing to move");

    // Split into lines without their terminators. Whether the file ended with a
    // newline is remembered and restored, so moving the last line up does not
    // quietly change how the file ends.
    const bool trailing_newline = source_.back() == '\n';
    std::vector<std::string> lines;
    for (size_t at = 0; at <= source_.size();) {
        const auto end = source_.find('\n', at);
        if (end == std::string::npos) {
            lines.push_back(source_.substr(at));
            break;
        }
        lines.push_back(source_.substr(at, end - at));
        at = end + 1;
        if (at == source_.size()) break;  // the trailing newline ends the file
    }

    const int count = static_cast<int>(lines.size());
    if (first < 1 || last < first || last > count)
        return fail("cannot move lines {}..{}: the shader has {} lines", first, last, count);
    if (before < 1 || before > count + 1)
        return fail("cannot move before line {}: the shader has {} lines, so {} is as far "
                    "down as it goes",
                    before, count, count + 1);
    // Landing inside the block, or immediately either side of it, is a no-op --
    // and far more likely to be a miscounted line than an intention.
    if (before >= first && before <= last + 1)
        return fail("moving lines {}..{} to before line {} would leave them exactly where "
                    "they are",
                    first, last, before);

    const auto begin = lines.begin() + (first - 1);
    const auto end = lines.begin() + last;
    std::vector<std::string> block(begin, end);
    lines.erase(begin, end);

    // `before` is numbered in the source the model read, so an insertion point
    // below the block has to come back up by the size of what was removed.
    int at = before - 1;
    if (before > last) at -= static_cast<int>(block.size());
    lines.insert(lines.begin() + at, block.begin(), block.end());

    std::string rebuilt;
    rebuilt.reserve(source_.size());
    for (size_t line = 0; line < lines.size(); ++line) {
        rebuilt += lines[line];
        if (line + 1 < lines.size() || trailing_newline) rebuilt += '\n';
    }
    source_ = std::move(rebuilt);
    dirty_ = true;
    return static_cast<int>(block.size());
}

std::string ShaderStore::numbered() const {
    std::string out;
    out.reserve(source_.size() + source_.size() / 8 + 16);

    int line = 1;
    size_t at = 0;
    while (at <= source_.size()) {
        const auto end = source_.find('\n', at);
        const auto last = (end == std::string::npos);
        out += std::format("{:5}\t{}\n", line, std::string_view(source_).substr(
                                                   at, (last ? source_.size() : end) - at));
        if (last) break;
        at = end + 1;
        ++line;
        // A trailing newline ends the file; do not emit a phantom last line.
        if (at == source_.size()) break;
    }
    return out;
}

Status ShaderStore::save() const {
    std::ofstream file(path_, std::ios::binary | std::ios::trunc);
    if (!file) return fail("cannot open '{}' for writing", path_.string());
    file << source_;
    if (!file) return fail("cannot write '{}'", path_.string());
    return {};
}

}  // namespace slop
