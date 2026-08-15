#include <csignal>
#include <cstdio>
#include <thread>

#include "agent/loop.hpp"
#include "app/agent_runner.hpp"
#include "app/session.hpp"
#include "app/stderr_sink.hpp"
#include "config.hpp"
#include "platform/egl_headless.hpp"
#include "render/offscreen.hpp"
#include "render/readback.hpp"
#include "render/renderer.hpp"
#include "shader/store.hpp"
#include "util/ansi.hpp"
#include "util/cancel.hpp"
#include "util/log.hpp"
#include "util/png.hpp"

using namespace slop;

namespace {

// Ctrl-C during a turn should stop it, not leave the process wedged waiting for
// a generation to finish. CancelToken::cancel() is a plain atomic store, which
// is why it is safe to call from here.
CancelToken* g_cancel = nullptr;

void handle_interrupt(int) {
    if (g_cancel != nullptr) g_cancel->cancel();
}

}  // namespace

int main(int argc, char** argv) {
    // Before anything can log, including a usage error.
    ansi::set_enabled(ansi::stderr_wants_colour());

    auto parsed = parse_args(Mode::Headless, argc, argv);
    if (!parsed) {
        log::error("{}", parsed.error().message);
        std::fputs(usage(Mode::Headless).c_str(), stderr);
        return 2;
    }
    if (parsed->help_requested) {
        std::fputs(usage(Mode::Headless).c_str(), stdout);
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

    EglHeadless egl;
    if (auto status = egl.init(); !status) {
        log::error("{}", status.error().message);
        return 1;
    }

    Renderer renderer;
    if (auto status = renderer.init(); !status) {
        log::error("{}", status.error().message);
        return 1;
    }

    Offscreen offscreen;
    if (auto status = offscreen.init(config.width, config.height); !status) {
        log::error("{}", status.error().message);
        return 1;
    }

    const FrameParams frame{config.time, config.width, config.height};

    CancelToken cancel;
    g_cancel = &cancel;

    // headslop has no frame loop, so a capture has to render one first.
    Session session(
        *store, renderer, cancel,
        [&renderer, &frame] {
            renderer.draw(frame);
            return readback(frame.width, frame.height);
        },
        [&cancel](std::string_view reason, int attempts) {
            return ask_retry_on_terminal(cancel, reason, attempts);
        });

    const CompileResult compiled = session.compile_here(store->source());
    if (!compiled.log.empty()) log::info("shader compiler said:\n{}", compiled.log);
    if (!compiled.ok) {
        // With a prompt this is not fatal: "my shader is broken, fix it" is
        // precisely when the agent is most useful, so let it run and judge the
        // result by what compiles at the end instead.
        if (!config.prompt) {
            log::error("{} failed to compile; writing no image", config.shader.string());
            return 1;
        }
        log::warn("{} does not compile; asking the model to fix it", config.shader.string());
    }

    if (config.prompt) {
        // Same shape as slopomatic: the agent runs on a worker and publishes
        // requests and events back here. With no frame loop to piggyback on,
        // this thread blocks until there is something to serve.
        std::signal(SIGINT, handle_interrupt);
        std::signal(SIGTERM, handle_interrupt);

        StderrSink sink;
        Status result;
        std::thread worker([&] {
            result = run_single_prompt(config, *store, session, session, cancel);
            session.stop();  // wakes the pump loop below
        });
        while (session.pump_blocking(sink)) {
        }
        worker.join();

        std::signal(SIGINT, SIG_DFL);
        std::signal(SIGTERM, SIG_DFL);
        g_cancel = nullptr;

        if (!result) {
            const bool was_cancelled = result.error().message == Agent::kCancelled;
            log::error("{}", was_cancelled ? "interrupted; writing no image"
                                           : result.error().message);
            return was_cancelled ? 130 : 1;
        }
    }

    // Only a successfully compiled shader has ever gone live, so this is the
    // final word on whether there is anything worth writing.
    if (!renderer.has_live()) {
        log::error("{} still does not compile; writing no image", config.shader.string());
        return 1;
    }

    renderer.draw(frame);
    const Image image = readback(config.width, config.height);

    if (auto status = write_png(image, config.png_path()); !status) {
        log::error("{}", status.error().message);
        return 1;
    }
    log::info("wrote {} ({}x{} at fTime={})", config.png_path().string(), config.width,
              config.height, static_cast<double>(config.time));
    return 0;
}
