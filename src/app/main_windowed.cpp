#include <cstdio>
#include <thread>

#include "agent/observer.hpp"
#include "app/agent_runner.hpp"
#include "app/session.hpp"
#include "config.hpp"
#include "platform/sdl_window.hpp"
#include "render/readback.hpp"
#include "render/renderer.hpp"
#include "shader/store.hpp"
#include "util/clock.hpp"
#include "util/log.hpp"
#include "util/task_queue.hpp"

using namespace slop;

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

    TaskQueue queue;
    // The back buffer holds the frame about to be shown, so this is literally
    // what the user sees -- provided it runs between draw and swap. See below.
    Session session(*store, renderer, queue,
                    [&window] { return readback(window.width(), window.height()); });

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
    StderrObserver observer;
    std::thread agent_thread;
    if (config.prompt) {
        agent_thread = std::thread([&] {
            if (auto result = run_single_prompt(config, *store, session, observer); !result)
                log::error("{}", result.error().message);
        });
    }

    const ShaderClock clock;
    for (;;) {
        if (window.poll().quit) break;

        const FrameParams frame{clock.seconds(), window.width(), window.height()};
        renderer.draw(frame);

        // Order matters: queued GL work (compile, screenshot) runs after the
        // draw and before the swap, which is what makes a screenshot the frame
        // the user is about to see. Do not move this.
        queue.drain();

        window.swap();
    }

    // Closing the queue makes any GL work the agent is waiting on fail fast, so
    // its turn unwinds instead of blocking here forever. There is still no way
    // to cancel an HTTP request in flight, so quitting mid-generation waits for
    // the response; cancellation is phase 3's problem.
    queue.shutdown();
    if (agent_thread.joinable()) agent_thread.join();
    return 0;
}
