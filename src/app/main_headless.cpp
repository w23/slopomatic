#include <cstdio>
#include <thread>

#include "agent/observer.hpp"
#include "app/agent_runner.hpp"
#include "app/session.hpp"
#include "config.hpp"
#include "platform/egl_headless.hpp"
#include "render/offscreen.hpp"
#include "render/readback.hpp"
#include "render/renderer.hpp"
#include "shader/store.hpp"
#include "util/log.hpp"
#include "util/png.hpp"
#include "util/task_queue.hpp"

using namespace slop;

int main(int argc, char** argv) {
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

    // headslop has no frame loop, so a capture has to render one first.
    TaskQueue queue;
    Session session(*store, renderer, queue, [&renderer, &frame] {
        renderer.draw(frame);
        return readback(frame.width, frame.height);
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
        // Same threading model as slopomatic: the agent always runs on a
        // worker and marshals GL work back here. There is no frame loop to
        // drain from, so this thread blocks on the queue until the turn ends.
        StderrObserver observer;
        Status result;
        std::thread worker([&] {
            result = run_single_prompt(config, *store, session, observer);
            queue.shutdown();
        });
        while (queue.wait_and_drain()) {
        }
        worker.join();

        if (!result) {
            log::error("{}", result.error().message);
            return 1;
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
