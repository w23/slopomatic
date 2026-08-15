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

    // Overlay font, windowed only. A value here was asked for by name (--font
    // or SLOPOMATIC_FONT) and is therefore mandatory: failing to load it stops
    // the program instead of quietly showing something else. Empty means "find
    // a system font, and settle for the built-in one if there is none".
    std::optional<std::filesystem::path> font;
    // Reference size in points, multiplied by the display scale at load time.
    float font_size = 16.0f;

    // Consecutive failures tolerated per API request before asking whether to
    // keep going. Resets on every success. 0 fails on the first error.
    int retries = 5;

    // Model turns (one API request plus its tool calls) allowed per prompt
    // before the turn is abandoned. Only a runaway stop, so it is set high
    // enough that an honest long task never meets it. 0 means no limit.
    int max_iterations = 256;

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
