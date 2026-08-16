#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "agent/chat.hpp"
#include "agent/render_control.hpp"
#include "shader/store.hpp"
#include "util/image.hpp"

namespace slop {

// Which of the tools the model is told about. A tool that is not
// advertised is not merely hidden: calling it anyway is refused, with the
// reason, so a model working from memory of another session is corrected
// rather than silently obeyed.
struct ToolOptions {
    bool screenshot = true;  // withheld by --no-vision
    // Whole-shader rewrite. Off unless asked for: given the choice, models
    // rewrite the entire file to change two lines, and lose things they had no
    // reason to touch on the way. See DESIGN.md.
    bool write = false;

    // The most lines one `edit` call may write, counted from `new_string`
    // alone. Over that the call is refused outright and the shader is left
    // exactly as it was -- unlike the compile budget in AgentOptions, which
    // lets the edit through and compiles after it. The number is written into
    // the tool's own description, so the model is told the rule before it can
    // break it rather than only after. 0 removes the limit.
    //
    // Only the new side is counted because the old side is not work: replacing
    // forty lines with three is a three-line edit and a good one, and charging
    // it for the forty made tidying up impossible under any limit worth having.
    //
    // `write` is deliberately exempt: it exists to replace the whole shader,
    // and a length limit on it would mean refusing every call it was enabled
    // for. It is off by default for that same reason.
    int max_edit_size = 20;

    // Strict mode. Every change is applied provisionally and has to earn its
    // place: within `max_edit_size` lines, no over-long new line, and the
    // shader compiles with the change in it. Fail any of the three and the
    // shader is put back exactly as it was and the model is told why.
    //
    // That makes `compile` redundant -- an accepted change is already compiled,
    // saved and on screen -- so it is not offered, and `write` is refused
    // whatever `write` above says: a whole-shader rewrite is the one thing this
    // mode exists to prevent. An accepted change comes back with a screenshot
    // of its result when vision is on, which is the other round trip removed.
    bool strict = false;

    // Strict mode only: the longest line a change may introduce. Lines already
    // in the shader are not judged -- otherwise one long line in a shader
    // written by hand would refuse every edit that ever touched the file, which
    // is a lock rather than a limit. 0 removes the limit.
    int max_line_length = 120;
};

// Six tools, dispatched by a switch on the name. No registry, no plugins.
std::vector<ToolSpec> tool_specs(const ToolOptions& options);

struct ToolOutcome {
    bool ok = false;
    std::string text;
    Image image;  // screenshot only; empty otherwise

    // Lines of the shader this call changed, which is what the turn loop
    // spends its edit budget on. Zero for anything that did not touch the
    // source -- including `move`, which rearranges lines it does not rewrite.
    int lines_changed = 0;
};

ToolOutcome dispatch_tool(std::string_view name, std::string_view arguments_json,
                          ShaderStore& store, RenderControl& render,
                          const ToolOptions& options = {});

}  // namespace slop
