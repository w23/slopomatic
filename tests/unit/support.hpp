#pragma once

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

namespace slop::test {

// A throwaway directory that cleans itself up, so tests can exercise the real
// ShaderStore::load / save paths without touching the repository.
class TempDir {
public:
    TempDir() {
        std::random_device entropy;
        path_ = std::filesystem::temp_directory_path() /
                ("slop-test-" + std::to_string(entropy()) + "-" + std::to_string(entropy()));
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    std::filesystem::path file(const std::string& name, std::string_view contents) const {
        const auto full = path_ / name;
        std::ofstream out(full, std::ios::binary);
        out << contents;
        return full;
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

inline std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The minimum a shader needs to satisfy the documented contract.
inline constexpr const char* kMinimalShader = R"(#version 330 core
uniform float fTime;
uniform vec2 v2Resolution;
layout(location = 0) out vec4 v4FragColor;
void main() { v4FragColor = vec4(0.0, 0.0, 0.0, 1.0); }
)";

}  // namespace slop::test
