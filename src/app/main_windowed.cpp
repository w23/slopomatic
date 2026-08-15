#include <atomic>
#include <csignal>
#include <cstdio>
#include <thread>

#include "agent/loop.hpp"
#include "app/agent_runner.hpp"
#include "app/session.hpp"
#include "app/stderr_sink.hpp"
#include "app/transcript.hpp"
#include "config.hpp"
#include "platform/sdl_window.hpp"
#include "render/readback.hpp"
#include "render/renderer.hpp"
#include "shader/store.hpp"
#include "ui/overlay.hpp"
#include "util/ansi.hpp"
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
    // Before anything can log, including a usage error.
    ansi::set_enabled(ansi::stderr_wants_colour());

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
    // Say which file is missing: a typo should not look like a fresh start.
    if (store->from_default())
        log::warn("no {}; starting from the built-in shader, and writing nothing until "
                  "an edit compiles",
                  config.shader.string());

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

    Overlay overlay;
    const FontOptions font{config.font, config.font_size};
    if (auto status = overlay.init(window.native_window(), window.native_context(), font);
        !status) {
        log::error("{}", status.error().message);
        return 1;
    }
    overlay.set_background_alpha(config.overlay_alpha);

    CancelToken cancel;
    // The back buffer holds the frame about to be shown, so this is literally
    // what the user sees -- provided it runs between draw and swap. See below.
    // No retry question in the window: there is nowhere to ask, and the next
    // prompt starts a fresh connection anyway.
    Session session(*store, renderer, cancel,
                    [&window] { return readback(window.width(), window.height()); });

    const CompileResult compiled = session.compile_here(store->source());
    if (!compiled.log.empty()) log::info("shader compiler said:\n{}", compiled.log);

    // The overlay shows what it is asked to; stderr always gets everything, so
    // a session can be reconstructed from the log after the fact.
    Transcript transcript;
    StderrSink stderr_sink;
    TeeSink sink(transcript, stderr_sink);

    if (!compiled.ok) {
        // The window always opens: show the fallback and let the model fix it.
        log::error("{} failed to compile; showing the fallback shader", config.shader.string());
        transcript.add_error(config.shader.string() + " does not compile; ask me to fix it");
    }
    // Say so now rather than letting the first prompt discover it.
    if (auto usable = check_api_config(config); !usable) {
        log::error("{}", usable.error().message);
        transcript.add_error(usable.error().message);
    }

    g_cancel = &cancel;
    std::signal(SIGINT, handle_interrupt);
    std::signal(SIGTERM, handle_interrupt);

    // One agent for the whole process, so the chat history spans every turn.
    // It blocks on Session for prompts and publishes events back.
    std::thread agent_thread([&] {
        auto result = run_agent_session(config, *store, session, session, cancel,
                                        [&] { return session.next_prompt(); });
        if (!result && result.error().message != Agent::kCancelled)
            log::error("{}", result.error().message);
        log::debug("agent session finished");
    });

    if (config.prompt) {
        transcript.add_user(*config.prompt);
        if (session.submit_prompt(*config.prompt)) transcript.mark_busy();
    }

    const ShaderClock clock;
    for (;;) {
        const auto events = window.poll(&overlay, overlay.wants_keyboard());
        if (events.quit || g_interrupted.load(std::memory_order_relaxed)) break;
        if (events.toggle_overlay) overlay.toggle();
        if (events.toggle_verbose) overlay.toggle_verbose();
        if (events.toggle_fullscreen) window.set_fullscreen(!window.fullscreen());

        const FrameParams frame{clock.seconds(), window.width(), window.height()};
        renderer.draw(frame);

        // Order matters: the agent's GL work (compile, screenshot) runs after
        // the draw and before the swap, which is what makes a screenshot the
        // frame the user is about to see, without the overlay on top of it.
        // Do not move this below the overlay.
        session.pump(sink);

        const std::string prompt =
            overlay.draw(transcript, transcript.busy(), window.width(), window.height());
        if (!prompt.empty()) {
            transcript.add_user(prompt);
            // Only claim to be busy if the agent actually took it, or the UI
            // would wait for a TurnEnd that is never coming.
            if (session.submit_prompt(prompt)) transcript.mark_busy();
        }

        window.swap();
    }

    // stop() cancels first, so the HTTP request the agent is most likely
    // blocked on is aborted rather than waited out: while a response is
    // streaming no timeout ever fires, and the join below would otherwise sit
    // through the entire generation. It also releases the agent from waiting
    // for its next prompt.
    log::debug("quit requested; stopping the agent");
    session.stop();
    if (agent_thread.joinable()) agent_thread.join();
    log::debug("agent joined; tearing down the window");
    return 0;
}
