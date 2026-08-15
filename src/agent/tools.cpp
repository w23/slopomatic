#include "agent/tools.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>

namespace slop {
namespace {

using json = nlohmann::json;

// The model sees a downscaled screenshot: images dominate token cost.
constexpr int kScreenshotMaxDim = 768;

ToolOutcome failure(std::string text) {
    return ToolOutcome{false, std::move(text), {}};
}
ToolOutcome success(std::string text) {
    return ToolOutcome{true, std::move(text), {}};
}

Result<std::string> required_string(const json& args, const char* key) {
    auto found = args.find(key);
    if (found == args.end() || !found->is_string()) return fail("missing required string '{}'", key);
    return found->get<std::string>();
}

int count_lines(std::string_view text) {
    if (text.empty()) return 0;
    auto lines = static_cast<int>(std::count(text.begin(), text.end(), '\n'));
    if (text.back() != '\n') ++lines;
    return lines;
}

ToolOutcome run_read(ShaderStore& store) {
    return success(store.numbered());
}

ToolOutcome run_edit(const json& args, ShaderStore& store) {
    auto old_text = required_string(args, "old_string");
    if (!old_text) return failure(old_text.error().message);
    auto new_text = required_string(args, "new_string");
    if (!new_text) return failure(new_text.error().message);

    const bool all = args.value("replace_all", false);
    auto replaced = store.replace(*old_text, *new_text, all);
    if (!replaced) return failure(replaced.error().message);

    // The bigger of the two sides, once per occurrence: replacing one line
    // with ten is a ten-line change, and so is the reverse.
    const int touched =
        *replaced * std::max({count_lines(*old_text), count_lines(*new_text), 1});

    ToolOutcome outcome = success(std::format(
        "replaced {} occurrence(s); the shader now has {} lines. "
        "Nothing is on screen until you call compile.",
        *replaced, count_lines(store.source())));
    outcome.lines_changed = touched;
    return outcome;
}

ToolOutcome run_write(const json& args, ShaderStore& store) {
    auto content = required_string(args, "content");
    if (!content) return failure(content.error().message);

    store.set_source(*content);
    ToolOutcome outcome = success(std::format("shader replaced ({} lines). "
                                              "Nothing is on screen until you call compile.",
                                              count_lines(store.source())));
    // A rewrite changes everything, by definition, so it spends the whole
    // budget and is compiled straight away.
    outcome.lines_changed = std::max(count_lines(store.source()), 1);
    return outcome;
}

ToolOutcome run_compile(ShaderStore& store, RenderControl& render) {
    const CompileResult result = render.compile_and_swap(store.source());

    if (!result.ok)
        return failure(std::format("compilation FAILED, the previous shader is still running:\n{}",
                                   result.log.empty() ? "(no log from the driver)" : result.log));

    if (result.log.empty()) return success("compiled and now live on screen.");
    return success(std::format("compiled and now live on screen. Driver warnings:\n{}", result.log));
}

ToolOutcome run_screenshot(RenderControl& render) {
    Image frame = render.capture();
    if (frame.empty()) return failure("could not capture a frame");

    Image scaled = downscale(frame, kScreenshotMaxDim);
    const std::string note =
        std::format("screenshot captured ({}x{}, shown below at {}x{})", frame.width, frame.height,
                    scaled.width, scaled.height);
    return ToolOutcome{true, note, std::move(scaled)};
}

}  // namespace

std::vector<ToolSpec> tool_specs(const ToolOptions& options) {
    std::vector<ToolSpec> specs;

    specs.push_back({"read",
                     "Read the current GLSL fragment shader, with line numbers.",
                     R"({"type":"object","properties":{},"required":[]})"});

    specs.push_back(
        {"edit",
         "Replace an exact string in the shader. old_string must appear exactly once "
         "unless replace_all is true. Edits are not visible until you call compile.",
         R"({"type":"object","properties":{
              "old_string":{"type":"string","description":"exact text to replace"},
              "new_string":{"type":"string","description":"replacement text"},
              "replace_all":{"type":"boolean","description":"replace every occurrence"}},
            "required":["old_string","new_string"]})"});

    if (options.write)
        specs.push_back({"write",
                         "Replace the whole shader source. Only for a rewrite from scratch; "
                         "use edit for anything you can express as a change. "
                         "Not visible until you call compile.",
                         R"({"type":"object","properties":{
                              "content":{"type":"string","description":"the complete new shader"}},
                            "required":["content"]})"});

    specs.push_back({"compile",
                     "Compile the shader and, if it succeeds, put it on screen and save it. "
                     "Returns compiler errors and warnings. You must call this to finish.",
                     R"({"type":"object","properties":{},"required":[]})"});

    if (options.screenshot)
        specs.push_back({"screenshot",
                         "Capture what is on screen right now and look at it. "
                         "Use it after a successful compile to check your work.",
                         R"({"type":"object","properties":{},"required":[]})"});

    return specs;
}

ToolOutcome dispatch_tool(std::string_view name, std::string_view arguments_json,
                          ShaderStore& store, RenderControl& render,
                          const ToolOptions& options) {
    json args = json::object();
    if (!arguments_json.empty()) {
        args = json::parse(arguments_json, nullptr, false);
        if (args.is_discarded())
            return failure(std::format("arguments were not valid JSON: {}",
                                       arguments_json.substr(0, 200)));
        if (!args.is_object()) return failure("arguments must be a JSON object");
    }

    if (name == "read") return run_read(store);
    if (name == "edit") return run_edit(args, store);
    if (name == "write") {
        // Called despite not being offered: say why, rather than letting a
        // model that remembers the tool from elsewhere think it succeeded.
        if (!options.write)
            return failure("the write tool is not available. Use edit: change the lines "
                           "you mean to change, and leave the rest of the shader alone.");
        return run_write(args, store);
    }
    if (name == "compile") return run_compile(store, render);
    if (name == "screenshot") {
        if (!options.screenshot)
            return failure("the screenshot tool is not available: this run has vision off.");
        return run_screenshot(render);
    }

    return failure(std::format("unknown tool '{}'", name));
}

}  // namespace slop
