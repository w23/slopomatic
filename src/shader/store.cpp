#include "shader/store.hpp"

#include <fstream>
#include <sstream>

namespace slop {

Result<ShaderStore> ShaderStore::load(std::filesystem::path path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return fail("cannot open shader '{}'", path.string());

    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (file.bad()) return fail("cannot read shader '{}'", path.string());

    return ShaderStore(std::move(path), std::move(buffer).str());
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
