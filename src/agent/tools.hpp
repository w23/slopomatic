#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "agent/chat.hpp"
#include "agent/render_control.hpp"
#include "shader/store.hpp"
#include "util/image.hpp"

namespace slop {

// Which of the five tools the model is told about. A tool that is not
// advertised is not merely hidden: calling it anyway is refused, with the
// reason, so a model working from memory of another session is corrected
// rather than silently obeyed.
struct ToolOptions {
    bool screenshot = true;  // withheld by --no-vision
    // Whole-shader rewrite. Off unless asked for: given the choice, models
    // rewrite the entire file to change two lines, and lose things they had no
    // reason to touch on the way. See DESIGN.md.
    bool write = false;
};

// Five tools, dispatched by a switch on the name. No registry, no plugins.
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
