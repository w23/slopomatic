#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "agent/chat.hpp"
#include "agent/render_control.hpp"
#include "shader/store.hpp"
#include "util/image.hpp"

namespace slop {

// Five tools, dispatched by a switch on the name. No registry, no plugins.
// The screenshot tool is simply not advertised when vision is off.
std::vector<ToolSpec> tool_specs(bool include_screenshot);

struct ToolOutcome {
    bool ok = false;
    std::string text;
    Image image;  // screenshot only; empty otherwise
};

ToolOutcome dispatch_tool(std::string_view name, std::string_view arguments_json,
                          ShaderStore& store, RenderControl& render);

}  // namespace slop
