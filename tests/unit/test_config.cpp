#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "config.hpp"

using namespace slop;

namespace {

Result<CliResult> parse(Mode mode, std::vector<std::string> args) {
    std::vector<char*> argv;
    std::string program = "slopomatic";
    argv.push_back(program.data());
    for (auto& arg : args) argv.push_back(arg.data());
    return parse_args(mode, static_cast<int>(argv.size()), argv.data());
}

void clear_env() {
    for (const char* name : {"SLOPOMATIC_API_URL", "SLOPOMATIC_API_KEY", "SLOPOMATIC_MODEL",
                             "SLOPOMATIC_FONT", "OPENAI_BASE_URL", "OPENAI_API_BASE",
                             "OPENAI_API_KEY", "OPENAI_MODEL"})
        ::unsetenv(name);
}

}  // namespace

TEST_CASE("defaults differ per binary") {
    clear_env();

    auto headless = parse(Mode::Headless, {});
    REQUIRE(headless.has_value());
    CHECK(headless->config.width == 1920);
    CHECK(headless->config.height == 1080);
    CHECK(headless->config.shader == "shader.glsl");
    CHECK(headless->config.vision);
    CHECK(headless->config.retries == 5);
    CHECK(headless->config.max_iterations == 256);

    auto windowed = parse(Mode::Windowed, {});
    REQUIRE(windowed.has_value());
    CHECK(windowed->config.width == 1280);
    CHECK(windowed->config.height == 720);
}

TEST_CASE("--size parsing") {
    clear_env();
    SUBCASE("valid") {
        auto parsed = parse(Mode::Headless, {"--size", "640x360"});
        REQUIRE(parsed.has_value());
        CHECK(parsed->config.width == 640);
        CHECK(parsed->config.height == 360);
    }
    SUBCASE("rejects junk") {
        CHECK_FALSE(parse(Mode::Headless, {"--size", "640"}).has_value());
        CHECK_FALSE(parse(Mode::Headless, {"--size", "640x"}).has_value());
        CHECK_FALSE(parse(Mode::Headless, {"--size", "0x10"}).has_value());
        CHECK_FALSE(parse(Mode::Headless, {"--size", "-4x10"}).has_value());
        CHECK_FALSE(parse(Mode::Headless, {"--size", "12x34junk"}).has_value());
    }
    SUBCASE("needs a value") {
        CHECK_FALSE(parse(Mode::Headless, {"--size"}).has_value());
    }
}

TEST_CASE("--time is headless-only") {
    clear_env();
    auto headless = parse(Mode::Headless, {"--time", "2.5"});
    REQUIRE(headless.has_value());
    CHECK(headless->config.time == doctest::Approx(2.5));

    CHECK_FALSE(parse(Mode::Windowed, {"--time", "2.5"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--time", "later"}).has_value());
}

TEST_CASE("--retries must be non-negative") {
    clear_env();
    auto parsed = parse(Mode::Headless, {"--retries", "0"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.retries == 0);
    CHECK_FALSE(parse(Mode::Headless, {"--retries", "-3"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--retries", "many"}).has_value());
}

TEST_CASE("--max-iterations takes a non-negative integer, 0 meaning no limit") {
    clear_env();
    auto parsed = parse(Mode::Headless, {"--max-iterations", "1000"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.max_iterations == 1000);

    auto unlimited = parse(Mode::Windowed, {"--max-iterations", "0"});
    REQUIRE(unlimited.has_value());
    CHECK(unlimited->config.max_iterations == 0);

    CHECK_FALSE(parse(Mode::Headless, {"--max-iterations", "-1"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-iterations", "lots"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-iterations"}).has_value());
}

TEST_CASE("--max-edits and --max-edit-lines bound editing between compiles") {
    clear_env();
    auto bare = parse(Mode::Headless, {});
    REQUIRE(bare.has_value());
    CHECK(bare->config.max_edits_between_compiles == 3);
    CHECK(bare->config.max_edit_lines_between_compiles == 50);

    auto parsed = parse(Mode::Windowed, {"--max-edits", "1", "--max-edit-lines", "5"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.max_edits_between_compiles == 1);
    CHECK(parsed->config.max_edit_lines_between_compiles == 5);

    // 0 removes that half of the budget rather than forbidding edits.
    auto unlimited = parse(Mode::Headless, {"--max-edits", "0", "--max-edit-lines", "0"});
    REQUIRE(unlimited.has_value());
    CHECK(unlimited->config.max_edits_between_compiles == 0);
    CHECK(unlimited->config.max_edit_lines_between_compiles == 0);

    CHECK_FALSE(parse(Mode::Headless, {"--max-edits", "-1"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-edits", "some"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-edit-lines"}).has_value());
}

TEST_CASE("--max-edit-size caps one edit rather than the run of them") {
    clear_env();
    auto bare = parse(Mode::Headless, {});
    REQUIRE(bare.has_value());
    CHECK(bare->config.max_edit_size == 20);

    auto parsed = parse(Mode::Windowed, {"--max-edit-size", "6"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.max_edit_size == 6);

    // 0 is "no limit", not "no edits" -- the same spelling as the budget flags.
    auto unlimited = parse(Mode::Headless, {"--max-edit-size", "0"});
    REQUIRE(unlimited.has_value());
    CHECK(unlimited->config.max_edit_size == 0);

    CHECK_FALSE(parse(Mode::Headless, {"--max-edit-size", "-1"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-edit-size", "twenty"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-edit-size"}).has_value());
}

TEST_CASE("--strict and what goes with it") {
    clear_env();
    auto bare = parse(Mode::Headless, {});
    REQUIRE(bare.has_value());
    CHECK_FALSE(bare->config.strict);
    CHECK(bare->config.max_line_length == 120);
    CHECK_FALSE(bare->config.drop_old_screenshots);

    auto parsed = parse(Mode::Windowed,
                        {"--strict", "--max-line-length", "80", "--drop-old-screenshots"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.strict);
    CHECK(parsed->config.max_line_length == 80);
    CHECK(parsed->config.drop_old_screenshots);

    // 0 is "no limit", the same spelling as every other cap here.
    auto unlimited = parse(Mode::Headless, {"--max-line-length", "0"});
    REQUIRE(unlimited.has_value());
    CHECK(unlimited->config.max_line_length == 0);

    CHECK_FALSE(parse(Mode::Headless, {"--max-line-length", "-1"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-line-length"}).has_value());
}

TEST_CASE("--stall-timeout and --connect-timeout take non-negative seconds") {
    clear_env();
    auto bare = parse(Mode::Headless, {});
    REQUIRE(bare.has_value());
    CHECK(bare->config.stall_timeout_seconds == 300);
    CHECK(bare->config.connect_timeout_seconds == 10);

    auto parsed = parse(Mode::Windowed, {"--stall-timeout", "900", "--connect-timeout", "2"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.stall_timeout_seconds == 900);
    CHECK(parsed->config.connect_timeout_seconds == 2);

    // 0 is meaningful: wait forever rather than "fail at once".
    auto forever = parse(Mode::Headless, {"--stall-timeout", "0"});
    REQUIRE(forever.has_value());
    CHECK(forever->config.stall_timeout_seconds == 0);

    CHECK_FALSE(parse(Mode::Headless, {"--stall-timeout", "-1"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--stall-timeout", "soon"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--stall-timeout"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--connect-timeout", "-1"}).has_value());
}

TEST_CASE("--max-thinking-seconds is off unless asked for") {
    clear_env();
    auto bare = parse(Mode::Headless, {});
    REQUIRE(bare.has_value());
    CHECK(bare->config.max_thinking_seconds == 0);

    auto parsed = parse(Mode::Windowed, {"--max-thinking-seconds", "45"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.max_thinking_seconds == 45);

    CHECK_FALSE(parse(Mode::Headless, {"--max-thinking-seconds", "-1"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-thinking-seconds", "forever"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--max-thinking-seconds"}).has_value());
}

TEST_CASE("--font and --font-size are windowed-only") {
    clear_env();

    auto parsed = parse(Mode::Windowed, {"--font", "/fonts/DejaVuSans.ttf", "--font-size", "22.5"});
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->config.font.has_value());
    CHECK(*parsed->config.font == std::filesystem::path("/fonts/DejaVuSans.ttf"));
    CHECK(parsed->config.font_size == doctest::Approx(22.5));

    // Nothing asked for: the overlay searches, and may end up with the
    // built-in font. That is not the same as a font that failed to load.
    auto bare = parse(Mode::Windowed, {});
    REQUIRE(bare.has_value());
    CHECK_FALSE(bare->config.font.has_value());
    CHECK(bare->config.font_size == doctest::Approx(16.0));

    CHECK_FALSE(parse(Mode::Headless, {"--font", "/fonts/DejaVuSans.ttf"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--font-size", "22"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--font"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--font", ""}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--font-size", "0"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--font-size", "-3"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--font-size", "big"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--font-size", "inf"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--font-size", "nan"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--font-size", "4096"}).has_value());
}

TEST_CASE("--overlay-alpha takes a fraction, and only in the windowed binary") {
    clear_env();

    auto bare = parse(Mode::Windowed, {});
    REQUIRE(bare.has_value());
    CHECK(bare->config.overlay_alpha == doctest::Approx(0.28));

    auto parsed = parse(Mode::Windowed, {"--overlay-alpha", "0.75"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.overlay_alpha == doctest::Approx(0.75));

    // Both ends are meaningful: 0 is text floating on the shader, 1 hides it.
    CHECK(parse(Mode::Windowed, {"--overlay-alpha", "0"}).has_value());
    CHECK(parse(Mode::Windowed, {"--overlay-alpha", "1"}).has_value());

    CHECK_FALSE(parse(Mode::Headless, {"--overlay-alpha", "0.5"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--overlay-alpha"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--overlay-alpha", "-0.1"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--overlay-alpha", "1.5"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--overlay-alpha", "half"}).has_value());
    CHECK_FALSE(parse(Mode::Windowed, {"--overlay-alpha", "nan"}).has_value());
}

TEST_CASE("SLOPOMATIC_FONT is the environment's way to say --font") {
    clear_env();
    ::setenv("SLOPOMATIC_FONT", "/fonts/env.ttf", 1);

    auto windowed = parse(Mode::Windowed, {});
    REQUIRE(windowed.has_value());
    REQUIRE(windowed->config.font.has_value());
    CHECK(*windowed->config.font == std::filesystem::path("/fonts/env.ttf"));

    SUBCASE("the flag wins") {
        auto flagged = parse(Mode::Windowed, {"--font", "/fonts/flag.ttf"});
        REQUIRE(flagged.has_value());
        CHECK(*flagged->config.font == std::filesystem::path("/fonts/flag.ttf"));
    }

    SUBCASE("headslop ignores it -- it has no overlay to draw with") {
        auto headless = parse(Mode::Headless, {});
        REQUIRE(headless.has_value());
        CHECK_FALSE(headless->config.font.has_value());
    }

    clear_env();
}

TEST_CASE("--params and --params-file collect in the order they were given") {
    clear_env();

    auto inline_only = parse(Mode::Headless, {"--params", R"({"temperature":0.7})"});
    REQUIRE(inline_only.has_value());
    REQUIRE(inline_only->config.request_params.size() == 1);
    CHECK(inline_only->config.request_params[0] == R"({"temperature":0.7})");

    // Order is what decides which wins, so it has to be the order typed --
    // not files first and flags after.
    const auto directory = std::filesystem::temp_directory_path() / "slop-params-test";
    std::filesystem::create_directories(directory);
    const auto path = directory / "params.json";
    { std::ofstream(path) << R"({"top_p":0.9})"; }

    auto mixed = parse(Mode::Windowed, {"--params", R"({"a":1})", "--params-file", path.string(),
                                        "--params", R"({"b":2})"});
    REQUIRE(mixed.has_value());
    REQUIRE(mixed->config.request_params.size() == 3);
    CHECK(mixed->config.request_params[0] == R"({"a":1})");
    CHECK(mixed->config.request_params[1] == R"({"top_p":0.9})");
    CHECK(mixed->config.request_params[2] == R"({"b":2})");

    // The contents are not judged here -- that is check_request_params, so the
    // error names the right thing -- but an unreadable file is this layer's.
    CHECK_FALSE(parse(Mode::Headless, {"--params-file", (directory / "absent.json").string()})
                    .has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--params"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--params-file"}).has_value());

    std::filesystem::remove_all(directory);
}

TEST_CASE("positional shader path, and -- stops option parsing") {
    clear_env();

    auto one = parse(Mode::Headless, {"my.glsl"});
    REQUIRE(one.has_value());
    CHECK(one->config.shader == "my.glsl");

    CHECK_FALSE(parse(Mode::Headless, {"a.glsl", "b.glsl"}).has_value());
    CHECK_FALSE(parse(Mode::Headless, {"--bogus"}).has_value());

    // A file whose name begins with a dash is reachable only after --.
    auto dashed = parse(Mode::Headless, {"--", "--weird.glsl"});
    REQUIRE(dashed.has_value());
    CHECK(dashed->config.shader == "--weird.glsl");
}

TEST_CASE("--help short-circuits without erroring") {
    clear_env();
    auto parsed = parse(Mode::Headless, {"--help", "--bogus-would-fail"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->help_requested);
    CHECK_FALSE(usage(Mode::Headless).empty());
    CHECK(usage(Mode::Headless).find("--time") != std::string::npos);
    CHECK(usage(Mode::Windowed).find("--time") == std::string::npos);
    CHECK(usage(Mode::Windowed).find("--font") != std::string::npos);
    CHECK(usage(Mode::Headless).find("--font") == std::string::npos);
}

TEST_CASE("--no-vision and --prompt") {
    clear_env();
    auto parsed = parse(Mode::Headless, {"--no-vision", "--prompt", "make it red"});
    REQUIRE(parsed.has_value());
    CHECK_FALSE(parsed->config.vision);
    REQUIRE(parsed->config.prompt.has_value());
    CHECK(*parsed->config.prompt == "make it red");
    CHECK_FALSE(parse(Mode::Headless, {"--prompt"}).has_value());
}

TEST_CASE("SLOPOMATIC_* wins over the OPENAI_* fallbacks") {
    clear_env();
    ::setenv("OPENAI_BASE_URL", "http://fallback/v1", 1);
    ::setenv("OPENAI_API_KEY", "fallback-key", 1);
    ::setenv("OPENAI_MODEL", "fallback-model", 1);

    SUBCASE("fallback used when the preferred name is unset") {
        auto parsed = parse(Mode::Headless, {});
        REQUIRE(parsed.has_value());
        CHECK(parsed->config.api.url == "http://fallback/v1");
        CHECK(parsed->config.api.key == "fallback-key");
        CHECK(parsed->config.api.model == "fallback-model");
    }

    SUBCASE("preferred name wins") {
        ::setenv("SLOPOMATIC_API_URL", "http://preferred/v1", 1);
        ::setenv("SLOPOMATIC_MODEL", "preferred-model", 1);
        auto parsed = parse(Mode::Headless, {});
        REQUIRE(parsed.has_value());
        CHECK(parsed->config.api.url == "http://preferred/v1");
        CHECK(parsed->config.api.model == "preferred-model");
    }

    clear_env();
}

TEST_CASE("png_path swaps the extension") {
    clear_env();
    auto parsed = parse(Mode::Headless, {"/tmp/dir/tunnel.glsl"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->config.png_path() == std::filesystem::path("/tmp/dir/tunnel.png"));

    auto bare = parse(Mode::Headless, {"noext"});
    REQUIRE(bare.has_value());
    CHECK(bare->config.png_path() == std::filesystem::path("noext.png"));
}
