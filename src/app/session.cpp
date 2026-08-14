#include "app/session.hpp"

#include <utility>

#include "util/log.hpp"

namespace slop {

Session::Session(ShaderStore& store, Renderer& renderer, TaskQueue& queue,
                 std::function<Image()> capture)
    : store_(store), renderer_(renderer), queue_(queue), capture_(std::move(capture)) {}

CompileResult Session::build_swap_save(std::string_view fragment_source) {
    auto built = renderer_.build(fragment_source);
    if (!built.result.ok) return built.result;  // the live program stays untouched

    renderer_.swap_live(std::move(built.program));
    store_.mark_clean();
    if (auto saved = store_.save(); !saved)
        log::warn("compiled, but could not save: {}", saved.error().message);

    return built.result;
}

CompileResult Session::compile_here(std::string_view fragment_source) {
    return build_swap_save(fragment_source);
}

CompileResult Session::compile_and_swap(std::string_view fragment_source) {
    // Copy: the caller's buffer must stay alive until the render thread runs this.
    std::string source(fragment_source);
    return queue_.post([this, source = std::move(source)] { return build_swap_save(source); }).get();
}

Image Session::capture() {
    return queue_.post([this] { return capture_(); }).get();
}

}  // namespace slop
