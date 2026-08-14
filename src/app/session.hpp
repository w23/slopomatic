#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "agent/event.hpp"
#include "agent/render_control.hpp"
#include "app/event_sink.hpp"
#include "render/renderer.hpp"
#include "shader/store.hpp"
#include "util/cancel.hpp"
#include "util/image.hpp"

namespace slop {

// The bridge between the render thread and the agent thread, and the only
// place where the two meet.
//
// The agent never calls into the renderer. It publishes at most one request and
// waits; the render thread notices it, serves it, and hands back the reply.
// There is exactly one caller and never more than one request outstanding, so
// this is a single slot rather than a queue -- no type erasure, no futures, and
// no broken-promise exception to catch when the renderer goes away.
//
// Every method is marked with the thread it belongs to. Getting that wrong is
// the only way to misuse this class.
class Session : public RenderControl, public AgentObserver {
public:
    // `capture` is the one thing the two binaries cannot share: slopomatic
    // reads back the back buffer as-is, headslop has to render a frame first.
    // `ask_retry` answers the retry question; it runs on the agent thread, so
    // asking on a terminal does not stall rendering.
    Session(ShaderStore& store, Renderer& renderer, CancelToken& cancel,
            std::function<Image()> capture,
            std::function<bool(std::string_view, int)> ask_retry = {});

    // ---------------------------------------------------------- render thread

    // Startup compile, before any agent exists.
    CompileResult compile_here(std::string_view fragment_source);

    // Serves at most one request and drains pending events. Non-blocking:
    // for slopomatic's render loop, once per frame.
    void pump(AgentEventSink& sink);

    // Blocks until there is something to do. Returns false once stopped and
    // drained: for headslop, `while (session.pump_blocking(sink)) {}`.
    bool pump_blocking(AgentEventSink& sink);

    // Cancels the agent (including any HTTP request in flight) and releases
    // anyone waiting on a reply. Safe to call more than once.
    void stop();

    ShaderStore& store() { return store_; }

    // ----------------------------------------------------------- agent thread

    CompileResult compile_and_swap(std::string_view fragment_source) override;
    Image capture() override;
    void post(AgentEvent event) override;
    bool ask_retry(std::string_view reason, int attempts) override;

private:
    struct Request {
        enum class Kind { None, Compile, Capture } kind = Kind::None;
        std::string source;  // Compile only
    };
    struct Reply {
        bool served = false;  // false means the renderer stopped before answering
        CompileResult compile;
        Image image;
    };

    Reply submit(Request request);                                  // agent thread
    void serve(std::unique_lock<std::mutex>& lock);                 // render thread
    std::vector<AgentEvent> take_events(std::unique_lock<std::mutex>& lock);

    CompileResult build_swap_save(std::string_view fragment_source);

    ShaderStore& store_;
    Renderer& renderer_;
    CancelToken& cancel_;
    std::function<Image()> capture_;
    std::function<bool(std::string_view, int)> ask_retry_;

    mutable std::mutex mutex_;
    std::condition_variable work_cv_;   // render thread waits for work
    std::condition_variable reply_cv_;  // agent thread waits for its reply
    std::vector<AgentEvent> events_;
    Request pending_;
    Reply reply_;
    bool reply_ready_ = false;
    bool stopped_ = false;
};

}  // namespace slop
