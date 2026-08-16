#include "agent/tools.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>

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

Result<int> required_int(const json& args, const char* key) {
    auto found = args.find(key);
    if (found == args.end()) return fail("missing required line number '{}'", key);
    if (found->is_number_integer()) return found->get<int>();

    // Models quote their numbers often enough that accepting "12" is cheaper
    // than the round trip spent explaining that it should not have.
    if (found->is_string()) {
        const auto& text = found->get_ref<const std::string&>();
        int value = 0;
        const auto* end = text.data() + text.size();
        if (auto [stop, ec] = std::from_chars(text.data(), end, value);
            ec == std::errc{} && stop == end)
            return value;
    }
    return fail("'{}' must be a whole line number", key);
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

ToolOutcome run_edit(const json& args, ShaderStore& store, int max_edit_size) {
    auto old_text = required_string(args, "old_string");
    if (!old_text) return failure(old_text.error().message);
    auto new_text = required_string(args, "new_string");
    if (!new_text) return failure(new_text.error().message);

    // Checked before anything is replaced, so a refused edit leaves the shader
    // untouched. The size of one edit is the taller of its two sides -- turning
    // one line into ten is a ten-line change, and so is the reverse -- and the
    // number of occurrences does not enter into it: replace_all over thirty
    // one-line matches is a one-line idea repeated, not a thirty-line rewrite.
    if (const int span = std::max({count_lines(*old_text), count_lines(*new_text), 1});
        max_edit_size > 0 && span > max_edit_size)
        return failure(std::format(
            "this edit would change {} lines at once, and the limit is {}. Nothing was "
            "changed. Split it into steps that each stay under the limit, and compile "
            "between them -- that is also how you find out which step broke the shader. "
            "To move code rather than rewrite it, use move.",
            span, max_edit_size));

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

ToolOutcome run_move(const json& args, ShaderStore& store) {
    auto first = required_int(args, "first");
    if (!first) return failure(first.error().message);
    auto last = required_int(args, "last");
    if (!last) return failure(last.error().message);
    auto before = required_int(args, "before");
    if (!before) return failure(before.error().message);

    auto moved = store.move_lines(*first, *last, *before);
    if (!moved) return failure(moved.error().message);

    // lines_changed stays 0 on purpose: moving code writes nothing new, so
    // there is nothing for the compiler to have an opinion about that it did
    // not already have. It does not spend the edit budget.
    return success(std::format("moved {} line(s); the shader still has {} lines, in a new "
                               "order -- read it again before the next line number you use. "
                               "Nothing is on screen until you call compile.",
                               *moved, count_lines(store.source())));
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

    // The size limit is stated here, in the tool the model reads before it
    // calls anything, because the alternative is teaching it by refusal: a
    // whole round trip spent on an edit that was never going to be applied.
    std::string edit_description =
        "Replace an exact string in the shader. old_string must appear exactly once "
        "unless replace_all is true. Edits are not visible until you call compile.";
    if (options.max_edit_size > 0)
        edit_description += std::format(
            " One call may change at most {} lines -- the count is the taller of old_string "
            "and new_string, however many occurrences it replaces -- and a bigger edit is "
            "refused without changing anything. Work in steps under that size.",
            options.max_edit_size);

    specs.push_back(
        {"edit", std::move(edit_description),
         R"({"type":"object","properties":{
              "old_string":{"type":"string","description":"exact text to replace"},
              "new_string":{"type":"string","description":"replacement text"},
              "replace_all":{"type":"boolean","description":"replace every occurrence"}},
            "required":["old_string","new_string"]})"});

    specs.push_back(
        {"move",
         "Move a block of lines somewhere else without retyping it. Lines first..last "
         "(inclusive, numbered as read shows them) are cut and reinserted in front of "
         "line `before`; use one past the last line to move a block to the end. Prefer "
         "this to deleting code in one edit and typing it back in another. Line numbers "
         "change afterwards. Not visible until you call compile.",
         R"({"type":"object","properties":{
              "first":{"type":"integer","description":"first line of the block, 1-based"},
              "last":{"type":"integer","description":"last line of the block, inclusive"},
              "before":{"type":"integer","description":"the line the block should end up in front of"}},
            "required":["first","last","before"]})"});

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
    if (name == "edit") return run_edit(args, store, options.max_edit_size);
    if (name == "move") return run_move(args, store);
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
