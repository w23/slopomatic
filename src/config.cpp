#include "config.hpp"

#include <charconv>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string_view>
#include <utility>

namespace slop {
namespace {

// SLOPOMATIC_* wins; the OPENAI_* names are accepted because that is what most
// tooling already exports.
const char* env_first(std::initializer_list<const char*> names) {
    for (const char* name : names) {
        const char* value = std::getenv(name);
        if (value != nullptr && *value != '\0') return value;
    }
    return "";
}

bool parse_int(std::string_view text, int& out) {
    const auto* end = text.data() + text.size();
    auto [stop, ec] = std::from_chars(text.data(), end, out);
    return ec == std::errc{} && stop == end;
}

// from_chars for floats is missing from libstdc++'s older shipping versions, so
// this stays on strtof -- which needs the NUL-terminated copy.
bool parse_float(std::string_view text, float& out) {
    const std::string copy(text);
    char* end = nullptr;
    out = std::strtof(copy.c_str(), &end);
    return end != copy.c_str() && *end == '\0';
}

Result<std::string> read_file(std::string_view path) {
    std::ifstream file{std::filesystem::path(path), std::ios::binary};
    if (!file) return fail("cannot open '{}'", path);
    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (file.bad()) return fail("cannot read '{}'", path);
    return std::move(buffer).str();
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
        "{}"
        "  --prompt TEXT     run one AI prompt against the shader\n"
        // {{ and }} because this whole block is a std::format string.
        "  --params JSON     a JSON object merged into every request body, e.g.\n"
        "                    '{{\"temperature\":0.7,\"reasoning\":{{\"effort\":\"high\"}}}}'.\n"
        "                    Repeatable, applied in order, and nothing is protected:\n"
        "                    model, messages, tools and stream can all be replaced.\n"
        "                    Top-level keys are replaced whole, not merged into.\n"
        "  --params-file PATH\n"
        "                    the same, read from a file. Order among --params is the\n"
        "                    order the flags appear in.\n"
        "  --no-vision       do not send screenshots to the model\n"
        "  --enable-write    offer the model the `write` tool, which replaces the\n"
        "                    whole shader at once. Off by default: given it, models\n"
        "                    rewrite the file to change two lines, and lose the rest\n"
        "                    on the way. Without it they have to edit.\n"
        "  --retries N       consecutive failures per request before asking\n"
        "                    whether to keep going (default 5; 0 fails at once).\n"
        "                    Asks on the terminal; in a pipe or CI it just fails.\n"
        "  --strict          nothing is applied that has not been checked: every edit\n"
        "                    and move must fit --max-edit-size lines, write no line\n"
        "                    longer than --max-line-length, and compile. Fail any of\n"
        "                    those and the shader is left exactly as it was and the\n"
        "                    model is told why. There is no compile tool in this mode:\n"
        "                    an accepted change is compiled, saved and on screen when\n"
        "                    the tool returns, with a screenshot of the result unless\n"
        "                    --no-vision. `write` is refused. --max-edits and\n"
        "                    --max-edit-lines have nothing left to do and are ignored.\n"
        "  --max-line-length N\n"
        "                    longest line a change may write under --strict (default\n"
        "                    120; 0 for no limit). Lines the shader already had are\n"
        "                    not judged, so a long line in a hand-written shader does\n"
        "                    not lock every edit that touches the file.\n"
        "  --drop-old-screenshots\n"
        "                    keep only the newest screenshot in the history. Off by\n"
        "                    default: rewriting the history invalidates the prompt\n"
        "                    cache, and re-reading a long conversation every request\n"
        "                    can cost more than the stale images do. Worth it when the\n"
        "                    context is tight -- --strict returns one image per change.\n"
        "  --max-edits N     edits allowed between compiles (default 3; 0 for no\n"
        "                    limit). Reaching the limit compiles the shader and hands\n"
        "                    the model the result, errors and all.\n"
        "  --max-edit-lines N\n"
        "                    changed lines allowed between compiles (default 50;\n"
        "                    0 for no limit). The other half of the same budget.\n"
        "  --max-edit-size N lines a single edit may write (default 20; 0 for no\n"
        "                    limit), counted from new_string alone -- replacing forty\n"
        "                    lines with three is a three-line edit. Not a budget: a\n"
        "                    bigger edit is refused outright and the shader is left as\n"
        "                    it was. The model is told the number in the tool\n"
        "                    description. `write` is not affected.\n"
        "  --max-iterations N\n"
        "                    model turns per prompt before giving up (default 256).\n"
        "                    Only a stop for a runaway model; 0 means no limit.\n"
        "  --stall-timeout SEC\n"
        "                    give up on a request after SEC seconds without a single\n"
        "                    byte from the server (default 300; 0 waits forever).\n"
        "                    A server digesting the prompt -- a screenshot above all\n"
        "                    -- says nothing until the first token, so this is\n"
        "                    minutes rather than seconds. Silence is reported every\n"
        "                    30s while it lasts.\n"
        "  --connect-timeout SEC\n"
        "                    seconds to establish the connection (default 10; 0 waits)\n"
        "  --max-thinking-seconds SEC\n"
        "                    drop the request if the model thinks this long without\n"
        "                    saying anything, and ask again telling it to act\n"
        "                    (default 0, meaning let it think). Only until the first\n"
        "                    word of an answer: a model already answering is never\n"
        "                    interrupted. If your endpoint has a thinking budget of\n"
        "                    its own, --params is the better way to ask for it.\n"
        "  -v, --verbose     debug logging\n"
        "  -h, --help        this text\n"
        "\n"
        "environment (SLOPOMATIC_* wins, OPENAI_* accepted as a fallback):\n"
        "  SLOPOMATIC_API_URL / OPENAI_BASE_URL    base URL, /chat/completions is appended\n"
        "  SLOPOMATIC_API_KEY / OPENAI_API_KEY     bearer token, may be empty\n"
        "  SLOPOMATIC_MODEL   / OPENAI_MODEL       model name\n",
        headless ? "headslop" : "slopomatic",
        headless ? "render size (default 1920x1080)" : "initial window size (default 1280x720)",
        headless ? "  --time SECONDS    value of fTime for the rendered frame (default 1.0)\n" : "",
        headless ? ""
                 : "  --font PATH       TTF/OTF font for the overlay, and the way to get glyphs\n"
                   "                    beyond ASCII. Named explicitly, it must load or the\n"
                   "                    program stops. SLOPOMATIC_FONT sets the same thing.\n"
                   "                    Default: a system font, else the built-in ASCII one.\n"
                   "  --font-size N     overlay font size in points (default 16), multiplied by\n"
                   "                    the display scale\n"
                   "  --overlay-alpha A opacity of the chat panel's background, 0..1\n"
                   "                    (default 0.28). The text stays fully opaque; this is\n"
                   "                    only how much of the shader shows through behind it.\n");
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

    config.api.url = env_first({"SLOPOMATIC_API_URL", "OPENAI_BASE_URL", "OPENAI_API_BASE"});
    config.api.key = env_first({"SLOPOMATIC_API_KEY", "OPENAI_API_KEY"});
    config.api.model = env_first({"SLOPOMATIC_MODEL", "OPENAI_MODEL"});

    // headslop has no overlay, so it must not inherit a font from the
    // environment shared with the windowed binary. --font wins over this.
    if (mode == Mode::Windowed) {
        if (const std::string_view font = env_first({"SLOPOMATIC_FONT"}); !font.empty())
            config.font = std::filesystem::path(font);
    }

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
        } else if (!no_more_options && arg == "--enable-write") {
            config.allow_write = true;
        } else if (!no_more_options && arg == "--strict") {
            config.strict = true;
        } else if (!no_more_options && arg == "--drop-old-screenshots") {
            config.drop_old_screenshots = true;
        } else if (!no_more_options && arg == "--max-line-length") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.max_line_length) || config.max_line_length < 0)
                return fail("bad --max-line-length '{}', expected a non-negative integer", *value);
        } else if (!no_more_options && arg == "--size") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_size(*value, config.width, config.height))
                return fail("bad --size '{}', expected WxH with positive integers", *value);
        } else if (!no_more_options && arg == "--time") {
            if (mode != Mode::Headless) return fail("--time is only available in headslop");
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_float(*value, config.time)) return fail("bad --time '{}'", *value);
        } else if (!no_more_options && arg == "--font") {
            if (mode != Mode::Windowed) return fail("--font is only available in slopomatic");
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (value->empty()) return fail("--font needs a path");
            config.font = std::filesystem::path(*value);
        } else if (!no_more_options && arg == "--font-size") {
            if (mode != Mode::Windowed) return fail("--font-size is only available in slopomatic");
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            // The upper bound is arbitrary, but it is what stops "inf" and a
            // stray zero-count from reaching the atlas as a bake size.
            if (!parse_float(*value, config.font_size) ||
                !(config.font_size > 0.0f && config.font_size <= 256.0f))
                return fail("bad --font-size '{}', expected a number in (0, 256]", *value);
        } else if (!no_more_options && arg == "--overlay-alpha") {
            if (mode != Mode::Windowed)
                return fail("--overlay-alpha is only available in slopomatic");
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_float(*value, config.overlay_alpha) ||
                !(config.overlay_alpha >= 0.0f && config.overlay_alpha <= 1.0f))
                return fail("bad --overlay-alpha '{}', expected a number in [0, 1]", *value);
        } else if (!no_more_options && arg == "--retries") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.retries) || config.retries < 0)
                return fail("bad --retries '{}', expected a non-negative integer", *value);
        } else if (!no_more_options && arg == "--max-iterations") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.max_iterations) || config.max_iterations < 0)
                return fail("bad --max-iterations '{}', expected a non-negative integer", *value);
        } else if (!no_more_options && arg == "--max-edits") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.max_edits_between_compiles) ||
                config.max_edits_between_compiles < 0)
                return fail("bad --max-edits '{}', expected a non-negative integer", *value);
        } else if (!no_more_options && arg == "--max-edit-lines") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.max_edit_lines_between_compiles) ||
                config.max_edit_lines_between_compiles < 0)
                return fail("bad --max-edit-lines '{}', expected a non-negative integer", *value);
        } else if (!no_more_options && arg == "--max-edit-size") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.max_edit_size) || config.max_edit_size < 0)
                return fail("bad --max-edit-size '{}', expected a non-negative integer", *value);
        } else if (!no_more_options && arg == "--stall-timeout") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.stall_timeout_seconds) ||
                config.stall_timeout_seconds < 0)
                return fail("bad --stall-timeout '{}', expected a non-negative integer", *value);
        } else if (!no_more_options && arg == "--connect-timeout") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.connect_timeout_seconds) ||
                config.connect_timeout_seconds < 0)
                return fail("bad --connect-timeout '{}', expected a non-negative integer", *value);
        } else if (!no_more_options && arg == "--max-thinking-seconds") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            if (!parse_int(*value, config.max_thinking_seconds) ||
                config.max_thinking_seconds < 0)
                return fail("bad --max-thinking-seconds '{}', expected a non-negative integer",
                            *value);
        } else if (!no_more_options && arg == "--params") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            config.request_params.emplace_back(*value);
        } else if (!no_more_options && arg == "--params-file") {
            auto value = value_for(arg);
            if (!value) return std::unexpected(value.error());
            auto text = read_file(*value);
            if (!text) return std::unexpected(text.error());
            config.request_params.push_back(std::move(*text));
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
