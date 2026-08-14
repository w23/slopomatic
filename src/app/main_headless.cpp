#include <cstdio>

#include "app/session.hpp"
#include "config.hpp"
#include "platform/egl_headless.hpp"
#include "render/offscreen.hpp"
#include "render/png.hpp"
#include "render/readback.hpp"
#include "render/renderer.hpp"
#include "shader/store.hpp"
#include "util/log.hpp"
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
        log::error("{} failed to compile; writing no image", config.shader.string());
        return 1;
    }

    if (config.prompt) log::warn("--prompt is not wired up yet (phase two)");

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
