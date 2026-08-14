#pragma once

#include <functional>
#include <string_view>

#include "agent/render_control.hpp"
#include "render/renderer.hpp"
#include "shader/store.hpp"
#include "util/image.hpp"
#include "util/task_queue.hpp"

namespace slop {

// Joins the store (text), the renderer (GL) and the task queue (threading),
// and is what the agent sees as RenderControl.
//
// `capture` is the one thing the two binaries cannot share: slopomatic reads
// back the back buffer as-is, headslop has to render a frame first. It always
// runs on the render thread.
class Session : public RenderControl {
public:
    Session(ShaderStore& store, Renderer& renderer, TaskQueue& queue,
            std::function<Image()> capture);

    // Must be called ON the render thread (startup, before the agent exists).
    CompileResult compile_here(std::string_view fragment_source);

    // Callable from any other thread; marshals onto the render thread and waits.
    CompileResult compile_and_swap(std::string_view fragment_source) override;
    Image capture() override;

    ShaderStore& store() { return store_; }

private:
    CompileResult build_swap_save(std::string_view fragment_source);

    ShaderStore& store_;
    Renderer& renderer_;
    TaskQueue& queue_;
    std::function<Image()> capture_;
};

}  // namespace slop
