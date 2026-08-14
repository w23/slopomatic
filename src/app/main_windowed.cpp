#include <atomic>
#include <csignal>
#include <cstdio>
#include <thread>

#include "agent/loop.hpp"
#include "app/agent_runner.hpp"
#include "app/session.hpp"
#include "app/stderr_sink.hpp"
#include "config.hpp"
#include "platform/sdl_window.hpp"
#include "render/readback.hpp"
#include "render/renderer.hpp"
#include "shader/store.hpp"
#include "util/cancel.hpp"
#include "util/clock.hpp"
#include "util/log.hpp"

using namespace slop;

namespace {

// SDL installs its own SIGINT/SIGTERM handlers that post a quit event, but only
// when the signal is not already ignored -- and a shell hands background jobs
// an inherited SIG_IGN for SIGINT. Installing our own makes Ctrl-C behave the
// same way everywhere, and lets the handler abort an HTTP request immediately
// rather than waiting for the render loop to come round.
//
// Both operations are plain atomic stores, which is what makes them legal here.
std::atomic<bool> g_interrupted{false};
CancelToken* g_cancel = nullptr;

void handle_interrupt(int) {
    g_interrupted.store(true, std::memory_order_relaxed);
    if (g_cancel != nullptr) g_cancel->cancel();
}

}  // namespace

int main(int argc, char** argv) {
    auto parsed = parse_args(Mode::Windowed, argc, argv);
    if (!parsed) {
        log::error("{}", parsed.error().message);
        std::fputs(usage(Mode::Windowed).c_str(), stderr);
        return 2;
    }
    if (parsed->help_requested) {
        std::fputs(usage(Mode::Windowed).c_str(), stdout);
        return 0;
    }

    const Config& config = parsed->config;
    if (config.verbose) log::set_min_level(log::Level::Debug);

    auto store = ShaderStore::load(config.shader);
    if (!store) {
        log::error("{}", store.error().message);
        return 1;
    }

    SdlWindow window;
    if (auto status = window.init("slopomatic", config.width, config.height); !status) {
        log::error("{}", status.error().message);
        return 1;
    }

    Renderer renderer;
    if (auto status = renderer.init(); !status) {
        log::error("{}", status.error().message);
        return 1;
    }

    CancelToken cancel;
    // The back buffer holds the frame about to be shown, so this is literally
    // what the user sees -- provided it runs between draw and swap. See below.
    Session session(
        *store, renderer, cancel,
        [&window] { return readback(window.width(), window.height()); },
        [&cancel](std::string_view reason, int attempts) {
            return ask_retry_on_terminal(cancel, reason, attempts);
        });

    const CompileResult compiled = session.compile_here(store->source());
    if (!compiled.log.empty()) log::info("shader compiler said:\n{}", compiled.log);
    if (!compiled.ok) {
        // The window always opens: show the fallback and let the user (or, in
        // phase 2, the model) fix the shader from here.
        log::error("{} failed to compile; showing the fallback shader",
                   config.shader.string());
    }

    // The agent runs alongside the render loop, which keeps animating at vsync
    // while a turn is in flight. Phase 3 replaces this single shot with the
    // interactive overlay.
    g_cancel = &cancel;
    std::signal(SIGINT, handle_interrupt);
    std::signal(SIGTERM, handle_interrupt);

    StderrSink sink;
    std::thread agent_thread;
    if (config.prompt) {
        agent_thread = std::thread([&] {
            auto result = run_single_prompt(config, *store, session, session, cancel);
            if (!result && result.error().message != Agent::kCancelled)
                log::error("{}", result.error().message);
            log::debug("agent turn finished");
        });
    }

    const ShaderClock clock;
    for (;;) {
        if (window.poll().quit || g_interrupted.load(std::memory_order_relaxed)) break;

        const FrameParams frame{clock.seconds(), window.width(), window.height()};
        renderer.draw(frame);

        // Order matters: the agent's GL work (compile, screenshot) runs after
        // the draw and before the swap, which is what makes a screenshot the
        // frame the user is about to see. Do not move this.
        session.pump(sink);

        window.swap();
    }

    // Order matters. Cancel first: it aborts the HTTP request the agent is
    // most likely blocked on, which a closed queue alone cannot do -- while a
    // response is still streaming, no timeout ever fires and the join below
    // would wait out the entire generation.
    // stop() cancels first, so the HTTP request the agent is most likely
    // blocked on is aborted rather than waited out: while a response is
    // streaming no timeout ever fires, and the join below would otherwise sit
    // through the entire generation.
    log::debug("quit requested; cancelling the agent");
    session.stop();
    if (agent_thread.joinable()) agent_thread.join();
    log::debug("agent joined; tearing down the window");
    return 0;
}
