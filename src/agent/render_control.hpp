#pragma once

#include <string_view>

#include "util/compile_result.hpp"
#include "util/image.hpp"

namespace slop {

// The only thing the agent knows about the GPU. Deliberately domain-level
// rather than a generic "run this on the render thread", so that the thread
// marshaling stays an implementation detail of Session and this interface can
// be faked in a few lines.
//
// Both methods are called from the agent thread and block.
struct RenderControl {
    virtual ~RenderControl() = default;

    // On success the new program goes live and the shader is saved to disk.
    // On failure the previously running program is left untouched.
    virtual CompileResult compile_and_swap(std::string_view fragment_source) = 0;

    // Exactly what is on screen now.
    virtual Image capture() = 0;
};

}  // namespace slop
