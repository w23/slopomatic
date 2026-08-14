#include "config.hpp"

#include <charconv>
#include <cstdlib>
#include <string_view>

namespace slop {
namespace {

const char* env_or_empty(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

bool parse_int(std::string_view text, int& out) {
    const auto* end = text.data() + text.size();
    auto [stop, ec] = std::from_chars(text.data(), end, out);
    return ec == std::errc{} && stop == end;
}

// "1920x1080"
bool parse_size(std::string_view text, int& width, int& height) {
    const auto x = text.find('x');
    if (x == std::string_view::npos) return false;
    return parse_int(text.substr(0, x), width) && parse_int(text.substr(x + 1), height) &&
           width > 0 && height > 0;
}

}  // namespace

std::filesystem::path Config::png_path() const {
    auto png = shader;
    png.replace_extension(".png");
    return png;
}

std::string usage(Mode mode) {
    const bool headless = mode == Mode::Headless;
    return std::format(
        "usage: {} [options] [shader.glsl]\n"
        "\n"
        "  --size WxH        {}\n"
        "{}"
        "  --prompt TEXT     run one AI prompt against the shader (phase 2)\n"
        "  --no-vision       do not send screenshots to the model\n"
        "  -v, --verbose     debug logging\n"
        "  -h, --help        this text\n"
        "\n"
        "environment:\n"
        "  SLOPOMATIC_API_URL, SLOPOMATIC_API_KEY, SLOPOMATIC_MODEL\n",
        headless ? "headslop" : "slopomatic",
        headless ? "render size (default 1920x1080)" : "initial window size (default 1280x720)",
        headless ? "  --time SECONDS    value of fTime for the rendered frame (default 1.0)\n" : "");
}

Result<CliResult> parse_args(Mode mode, int argc, char** argv) {
    CliResult result;
    Config& config = result.config;

    if (mode == Mode::Headless) {
        config.width = 1920;
        config.height = 1080;
    } else {
        config.width = 1280;
        config.height = 720;
    }

    config.api.url = env_or_empty("SLOPOMATIC_API_URL");
    config.api.key = env_or_empty("SLOPOMATIC_API_KEY");
    config.api.model = env_or_empty("SLOPOMATIC_MODEL");

    bool have_shader = false;
    bool no_more_options = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];

        auto value_for = [&](std::string_view name) -> Result<std::string_view> {
            if (i + 1 >= argc) return fail("{} needs a value", name);
            return std::string_view(argv[++i]);
        };

        if (!no_more_options && arg == "--") {
            no_more_options = true;
        } else if (!no_more_options && (arg == "-h" || arg == "--help")) {
            result.help_requested = true;
            return result;
        } else if (!no_more_options && (arg == "-v" || arg == "--verbose")) {
            config.verbose = true;
        } else if (!no_more_options && arg == "--no-vision") {
            config.vision = false;
        } else if (!no_more_options && arg == "--size") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_size(*value, config.width, config.height))
                return fail("bad --size '{}', expected WxH with positive integers", *value);
        } else if (!no_more_options && arg == "--time") {
            if (mode != Mode::Headless) return fail("--time is only available in headslop");
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            const std::string text(*value);
            char* end = nullptr;
            config.time = std::strtof(text.c_str(), &end);
            if (end == text.c_str() || *end != '\0') return fail("bad --time '{}'", text);
        } else if (!no_more_options && arg == "--prompt") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            config.prompt = std::string(*value);
        } else if (!no_more_options && arg.starts_with('-') && arg.size() > 1) {
            return fail("unknown option '{}'", arg);
        } else {
            if (have_shader) return fail("unexpected extra argument '{}'", arg);
            config.shader = std::filesystem::path(arg);
            have_shader = true;
        }
    }

    return result;
}

}  // namespace slop
