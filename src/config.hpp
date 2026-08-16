#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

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
    // Offer the model the `write` tool, which replaces the whole shader in one
    // call. Off by default because models reach for it constantly: asked to
    // change two lines they rewrite the file, and quietly lose whatever else
    // was in it. Editing is the normal way to change a shader.
    bool allow_write = false;
    bool verbose = false;

    // Overlay font, windowed only. A value here was asked for by name (--font
    // or SLOPOMATIC_FONT) and is therefore mandatory: failing to load it stops
    // the program instead of quietly showing something else. Empty means "find
    // a system font, and settle for the built-in one if there is none".
    std::optional<std::filesystem::path> font;
    // Reference size in points, multiplied by the display scale at load time.
    float font_size = 16.0f;

    // Opacity of the chat panel's background, windowed only. The point of the
    // overlay is to read the chat *and* watch the shader; the panel used to be
    // opaque enough that the shader behind it was guesswork. 0 leaves only the
    // text floating over the render, 1 hides the shader completely.
    float overlay_alpha = 0.28f;

    // Consecutive failures tolerated per API request before asking whether to
    // keep going. Resets on every success. 0 fails on the first error.
    int retries = 5;

    // Seconds without a single byte from the server before the request is
    // abandoned. Silence is normal, not a symptom: a server processing the
    // prompt -- above all a screenshot -- sends nothing at all until the first
    // token, and that can take minutes. 0 waits forever.
    int stall_timeout_seconds = 300;
    // Seconds to establish the connection. 0 leaves it to the resolver and the
    // kernel. A machine that is not there fails fast either way.
    int connect_timeout_seconds = 10;

    // Seconds the model may think before saying anything at all. When it runs
    // out the request is dropped and re-issued with an instruction to act,
    // because nothing here can end a generation's thinking from the client
    // side -- only the server can. 0 leaves it to think. Prefer a server-side
    // budget through --params where the endpoint offers one.
    int max_thinking_seconds = 0;

    // How much editing may accumulate before the shader is compiled anyway.
    // Not a punishment: a model that edits five times and then compiles has
    // written five changes it has never seen the consequences of, and when the
    // compile finally fails it has no idea which one did it. Whichever limit
    // is reached first triggers the compile, and its errors come back with the
    // edit that spent the budget. 0 on either removes that half.
    //
    // The line half is deliberately several edits' worth of the per-edit cap
    // below: at 20 it was the same number, so two ordinary edits ended the
    // budget and --max-edits could never be what stopped anything.
    int max_edits_between_compiles = 3;
    int max_edit_lines_between_compiles = 50;

    // The most lines a single `edit` call may write. A separate thing from the
    // budget above: that one lets a large edit through and compiles it, this
    // one refuses it and leaves the shader alone. A model asked for one small
    // change that answers with a fifty-line replacement has stopped working in
    // steps, and the cheapest way to say so is to not apply it. Counted from
    // `new_string` alone, so replacing forty lines with three is a three-line
    // edit -- charging it for the forty made tidying up impossible. 0 = no
    // limit.
    int max_edit_size = 20;

    // Strict mode: nothing is applied that has not been checked. Every change
    // is made provisionally, must fit `max_edit_size` lines, must not write a
    // line longer than `max_line_length`, and must compile -- and unless all
    // three hold the shader is put back exactly as it was. It removes the
    // compile step rather than adding to it: an accepted change is already
    // compiled, saved, on screen, and (with vision) screenshotted for the
    // model, so a round trip that used to be three calls is one.
    bool strict = false;
    int max_line_length = 120;  // strict only; 0 for no limit

    // Keep only the newest screenshot in the chat history. Off by default
    // because rewriting the history invalidates the endpoint's prompt cache
    // from the changed message onwards, and re-reading a long conversation on
    // every request can cost more than the stale images do. Worth having when
    // the context is tight -- strict mode returns an image per accepted change.
    bool drop_old_screenshots = false;

    // Model turns (one API request plus its tool calls) allowed per prompt
    // before the turn is abandoned. Only a runaway stop, so it is set high
    // enough that an honest long task never meets it. 0 means no limit.
    int max_iterations = 256;

    // JSON objects merged into every request body, in the order the flags were
    // given (`--params`, `--params-file`). This is the escape hatch for
    // everything the wire format has that this tool has no opinion about --
    // temperature, a provider's thinking controls, sampler settings.
    std::vector<std::string> request_params;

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
