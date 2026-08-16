#include "agent/tools.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <unordered_set>
#include <utility>

#include "shader/diagnostics.hpp"

namespace slop {
namespace {

using json = nlohmann::json;

// The model sees a downscaled screenshot: images dominate token cost.
constexpr int kScreenshotMaxDim = 768;

// How many over-long lines a strict refusal names before it stops counting.
// The model needs to know which line and by how much, not a transcript of its
// own edit read back to it.
constexpr size_t kMaxNamedLongLines = 3;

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

// The same count, minus the lines that are nothing but a `//` comment. What
// the size limit is really rationing is code the compiler will see and the
// next step has to reason about, and a comment is neither -- charging an edit
// for explaining itself taxes the one habit worth encouraging. Only whole-line
// comments: a trailing `// ...` rides on a line of code and is not free.
//
// `/* */` is deliberately not understood. Recognising it means tracking
// whether the edit began inside a block that started outside it, which is a
// parser, and a wrong guess here silently changes what the limit means.
int count_written_lines(std::string_view text) {
    if (text.empty()) return 0;

    int written = 0;
    for (const auto line : split_lines(text)) {
        const auto first = line.find_first_not_of(" \t\r");
        // A blank line still counts: it is formatting the next reader sees,
        // and it costs nothing to leave in the budget.
        if (first != std::string_view::npos && line.substr(first).starts_with("//")) continue;
        ++written;
    }
    return written;
}

Image screenshot_of(RenderControl& render) {
    Image frame = render.capture();
    if (frame.empty()) return {};
    return downscale(frame, kScreenshotMaxDim);
}

// Lines the change brought in that are longer than the limit, described one
// per entry. A line that was already in the shader is not this change's fault
// and is left alone, so an edit can touch a file it would never have written.
std::vector<std::string> lines_too_long(std::string_view before, std::string_view after,
                                        int limit) {
    if (limit <= 0) return {};
    const auto cap = static_cast<size_t>(limit);

    std::unordered_set<std::string_view> tolerated;
    for (const auto line : split_lines(before))
        if (line.size() > cap) tolerated.insert(line);

    std::vector<std::string> complaints;
    int number = 0;
    for (const auto line : split_lines(after)) {
        ++number;
        if (line.size() > cap && !tolerated.contains(line))
            complaints.push_back(std::format("line {} is {} characters", number, line.size()));
    }
    return complaints;
}

// A change has to be applied before it can be judged -- the compiler is the
// judge -- so this is what stands between "applied" and "kept". It either
// returns the refusal to hand the model, with the shader back exactly as it
// was and nothing new on screen, or the change is live and the outcome carries
// what the compiler and the camera had to say about it.
ToolOutcome strict_finish(ShaderStore& store, RenderControl& render, const ToolOptions& options,
                          ShaderStore::Snapshot before, std::string note) {
    if (auto complaints = lines_too_long(before.source, store.source(), options.max_line_length);
        !complaints.empty()) {
        std::string named;
        for (size_t at = 0; at < complaints.size() && at < kMaxNamedLongLines; ++at)
            named += (at == 0 ? "" : ", ") + complaints[at];
        if (complaints.size() > kMaxNamedLongLines)
            named += std::format(", and {} more", complaints.size() - kMaxNamedLongLines);

        store.restore(std::move(before));
        return failure(std::format(
            "REFUSED: this change writes lines longer than the {}-character limit ({}). "
            "Nothing was changed. Break the statement across several lines, or give the "
            "intermediate value a name, and send it again.",
            options.max_line_length, named));
    }

    const CompileResult result = render.compile_and_swap(store.source());
    if (!result.ok) {
        // Quoted before the shader goes back, because the line numbers in the
        // log belong to the version that is about to stop existing.
        const std::string quoted = excerpt_around(store.source(), error_lines(result.log));
        store.restore(std::move(before));

        return failure(std::format(
            "REFUSED: the shader does not compile with this change, so nothing was changed "
            "and what is on screen is still what you started from. The compiler said:\n{}{}",
            result.log.empty() ? "(no log from the driver)" : result.log,
            quoted.empty() ? std::string{}
                           : "\n\nThe rejected version around those lines -- these numbers are "
                             "its own, not the current shader's:\n" +
                                 quoted));
    }

    ToolOutcome outcome = success(note + " Compiled, saved, and live on screen.");
    if (!result.log.empty()) outcome.text += "\nDriver warnings:\n" + result.log;

    if (options.screenshot) {
        Image shot = screenshot_of(render);
        if (shot.empty()) {
            // Not a failure of the change: it is live either way, and saying so
            // is better than a refusal the model would try to undo.
            outcome.text += "\n(the change is live, but the screen could not be captured)";
        } else {
            outcome.text += std::format("\nA screenshot of the result follows ({}x{}).",
                                        shot.width, shot.height);
            outcome.image = std::move(shot);
        }
    }
    return outcome;
}

ToolOutcome run_read(ShaderStore& store) {
    return success(store.numbered());
}

ToolOutcome run_edit(const json& args, ShaderStore& store, RenderControl& render,
                     const ToolOptions& options) {
    auto old_text = required_string(args, "old_string");
    if (!old_text) return failure(old_text.error().message);
    auto new_text = required_string(args, "new_string");
    if (!new_text) return failure(new_text.error().message);

    // Checked before anything is replaced, so a refused edit leaves the shader
    // untouched. The size of one edit is the code it writes -- `new_string`,
    // minus its whole-line comments -- and neither the text it replaces nor the
    // number of occurrences enters into it: replacing forty lines with three is
    // a three-line edit and a good one, and replace_all over thirty one-line
    // matches is a one-line idea repeated rather than a thirty-line rewrite.
    if (const int span = count_written_lines(*new_text);
        options.max_edit_size > 0 && span > options.max_edit_size)
        return failure(std::format(
            "this edit would write {} lines of code at once, and the limit is {} "
            "(whole-line comments are free and were not counted). Nothing was changed. "
            "Split it into steps that each stay under the limit{}. To move code rather "
            "than rewrite it, use move.",
            span, options.max_edit_size,
            options.strict ? " -- each one is compiled as you make it, which is how you "
                             "find out which step breaks the shader"
                           : ", and compile between them -- that is also how you find out "
                             "which step broke the shader"));

    const bool all = args.value("replace_all", false);
    auto before = store.snapshot();
    auto replaced = store.replace(*old_text, *new_text, all);
    if (!replaced) return failure(replaced.error().message);

    // What was written, once per occurrence, on the same terms as the limit
    // above. A deletion -- or an edit that only adds comments -- writes nothing
    // and still counts for one: it is an edit, and the budget counts edits it
    // has not seen compiled.
    const int touched = *replaced * std::max(count_written_lines(*new_text), 1);

    std::string note = std::format("replaced {} occurrence(s); the shader now has {} lines.",
                                   *replaced, count_lines(store.source()));

    if (options.strict) {
        ToolOutcome outcome =
            strict_finish(store, render, options, std::move(before), std::move(note));
        if (outcome.ok) outcome.lines_changed = touched;
        return outcome;
    }

    ToolOutcome outcome = success(note + " Nothing is on screen until you call compile.");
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

ToolOutcome run_move(const json& args, ShaderStore& store, RenderControl& render,
                     const ToolOptions& options) {
    auto first = required_int(args, "first");
    if (!first) return failure(first.error().message);
    auto last = required_int(args, "last");
    if (!last) return failure(last.error().message);
    auto insert_before = required_int(args, "before");
    if (!insert_before) return failure(insert_before.error().message);

    auto snapshot = store.snapshot();
    auto moved = store.move_lines(*first, *last, *insert_before);
    if (!moved) return failure(moved.error().message);

    std::string note = std::format("moved {} line(s); the shader still has {} lines, in a new "
                                   "order -- read it again before the next line number you use.",
                                   *moved, count_lines(store.source()));

    // The line-length check has nothing to say here -- every line is one the
    // shader already had -- but the compiler does: a move can put a use above
    // its declaration, and that is exactly the mistake worth catching.
    //
    // lines_changed stays 0 either way: moving code writes nothing new, so it
    // does not spend the edit budget.
    if (options.strict)
        return strict_finish(store, render, options, std::move(snapshot), std::move(note));

    return success(note + " Nothing is on screen until you call compile.");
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

// ---------------------------------------------------------- tool descriptions

std::string edit_description(const ToolOptions& options) {
    std::string text = "Replace an exact string in the shader. old_string must appear exactly "
                       "once unless replace_all is true.";

    // Stated here, in the tool the model reads before it calls anything,
    // because the alternative is teaching it by refusal: a whole round trip
    // spent on a call that was never going to be applied.
    if (!options.strict) {
        text += " Edits are not visible until you call compile.";
        if (options.max_edit_size > 0)
            text += std::format(" One call may write at most {} lines of code -- counted from "
                                "new_string, however many occurrences it replaces, and lines "
                                "that are nothing but a // comment do not count at all -- and "
                                "a bigger edit is refused without changing anything. Work in "
                                "steps under that size.",
                                options.max_edit_size);
        return text;
    }

    text += " Every call is checked before it is kept, and all of this must hold:";
    if (options.max_edit_size > 0)
        text += std::format(" new_string is at most {} lines of code, not counting lines that "
                            "are nothing but a // comment;",
                            options.max_edit_size);
    if (options.max_line_length > 0)
        text += std::format(" no line it writes is longer than {} characters;",
                            options.max_line_length);
    text += " and the shader compiles with the change in place. If any of it fails, nothing "
            "is changed at all: you get the reason back and the shader you started from, and "
            "it is on you to send a smaller or better change. A call that passes is compiled, "
            "saved and on screen before it returns";
    text += options.screenshot ? ", and a screenshot of the result comes back with it."
                              : ".";
    text += " There is no separate compile step.";
    return text;
}

std::string move_description(const ToolOptions& options) {
    std::string text =
        "Move a block of lines somewhere else without retyping it. Lines first..last "
        "(inclusive, numbered as read shows them) are cut and reinserted in front of "
        "line `before`; use one past the last line to move a block to the end. Prefer "
        "this to deleting code in one edit and typing it back in another. Line numbers "
        "change afterwards.";
    text += options.strict ? " The shader must still compile with the block in its new place, "
                             "or the move is undone and nothing changes."
                           : " Not visible until you call compile.";
    return text;
}

std::string screenshot_description(const ToolOptions& options) {
    if (!options.strict)
        return "Capture what is on screen right now and look at it. "
               "Use it after a successful compile to check your work.";
    return "Capture what is on screen right now and look at it. Every accepted change "
           "already comes back with one, so this is for looking again: at a later moment "
           "of an animation, or after an edit that painted something for you to read.";
}

}  // namespace

std::vector<ToolSpec> tool_specs(const ToolOptions& options) {
    std::vector<ToolSpec> specs;

    specs.push_back({"read",
                     "Read the current GLSL fragment shader, with line numbers.",
                     R"({"type":"object","properties":{},"required":[]})"});

    specs.push_back(
        {"edit", edit_description(options),
         R"({"type":"object","properties":{
              "old_string":{"type":"string","description":"exact text to replace"},
              "new_string":{"type":"string","description":"replacement text"},
              "replace_all":{"type":"boolean","description":"replace every occurrence"}},
            "required":["old_string","new_string"]})"});

    specs.push_back(
        {"move", move_description(options),
         R"({"type":"object","properties":{
              "first":{"type":"integer","description":"first line of the block, 1-based"},
              "last":{"type":"integer","description":"last line of the block, inclusive"},
              "before":{"type":"integer","description":"the line the block should end up in front of"}},
            "required":["first","last","before"]})"});

    // Not in strict mode, whatever --enable-write says: a whole-shader rewrite
    // is precisely what that mode exists to prevent, and there is no size it
    // could be held to that it would ever pass.
    if (options.write && !options.strict)
        specs.push_back({"write",
                         "Replace the whole shader source. Only for a rewrite from scratch; "
                         "use edit for anything you can express as a change. "
                         "Not visible until you call compile.",
                         R"({"type":"object","properties":{
                              "content":{"type":"string","description":"the complete new shader"}},
                            "required":["content"]})"});

    // Strict mode has nothing for it to do: a change that was kept is already
    // compiled, and one that was not compiled was not kept.
    if (!options.strict)
        specs.push_back({"compile",
                         "Compile the shader and, if it succeeds, put it on screen and save it. "
                         "Returns compiler errors and warnings. You must call this to finish.",
                         R"({"type":"object","properties":{},"required":[]})"});

    if (options.screenshot)
        specs.push_back({"screenshot", screenshot_description(options),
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
    if (name == "edit") return run_edit(args, store, render, options);
    if (name == "move") return run_move(args, store, render, options);
    if (name == "write") {
        // Called despite not being offered: say why, rather than letting a
        // model that remembers the tool from elsewhere think it succeeded.
        if (options.strict)
            return failure("the write tool is not available: every change here has to be "
                           "small enough to check, and a whole-shader rewrite is not. Use "
                           "edit, one step at a time.");
        if (!options.write)
            return failure("the write tool is not available. Use edit: change the lines "
                           "you mean to change, and leave the rest of the shader alone.");
        return run_write(args, store);
    }
    if (name == "compile") {
        // Not a failure: nothing is wrong, there is simply nothing to do. A
        // refusal here would read as a problem with the shader and invite the
        // model to go looking for one.
        if (options.strict)
            return success("there is no separate compile step: a change that was accepted is "
                           "already compiled, saved and on screen, and one that was refused "
                           "changed nothing. Carry on with the next change, or finish.");
        return run_compile(store, render);
    }
    if (name == "screenshot") {
        if (!options.screenshot)
            return failure("the screenshot tool is not available: this run has vision off.");
        return run_screenshot(render);
    }

    return failure(std::format("unknown tool '{}'", name));
}

}  // namespace slop
