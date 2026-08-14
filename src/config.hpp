#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "util/error.hpp"

namespace slop {

enum class Mode { Windowed, Headless };

// Phase 2 fills these from the environment only; there is no config file.
struct ApiConfig {
    std::string url;    // SLOPOMATIC_API_URL
    std::string key;    // SLOPOMATIC_API_KEY  (may legitimately be empty)
    std::string model;  // SLOPOMATIC_MODEL
};

struct Config {
    std::filesystem::path shader{"shader.glsl"};
    int width = 0;   // window size (windowed) / render size (headless)
    int height = 0;
    float time = 1.0f;  // headless only: the frame to render
    std::optional<std::string> prompt;
    bool vision = true;
    bool verbose = false;

    // Consecutive failures tolerated per API request before asking whether to
    // keep going. Resets on every success. 0 fails on the first error.
    int retries = 5;

    ApiConfig api;

    // shader path with the extension replaced by .png
    std::filesystem::path png_path() const;
};

struct CliResult {
    Config config;
    bool help_requested = false;
};

Result<CliResult> parse_args(Mode mode, int argc, char** argv);
std::string usage(Mode mode);

}  // namespace slop
