#include "app/session.hpp"

#include <utility>

#include "util/log.hpp"

namespace slop {

Session::Session(ShaderStore& store, Renderer& renderer, CancelToken& cancel,
                 std::function<Image()> capture,
                 std::function<bool(std::string_view, int)> ask_retry)
    : store_(store),
      renderer_(renderer),
      cancel_(cancel),
      capture_(std::move(capture)),
      ask_retry_(std::move(ask_retry)) {}

// ------------------------------------------------------------- shared helpers

CompileResult Session::build_swap_save(std::string_view fragment_source) {
    auto built = renderer_.build(fragment_source);
    if (!built.result.ok) return built.result;  // the live program stays untouched

    // Only write when there is something new to write. That keeps the startup
    // compile from rewriting an untouched file, and it is what stops the
    // built-in default from creating a file just by being displayed: it reaches
    // disk on the first compiled edit, not before.
    const bool unsaved_changes = store_.dirty();

    renderer_.swap_live(std::move(built.program));
    store_.mark_clean();

    if (unsaved_changes)
        if (auto saved = store_.save(); !saved)
            log::warn("compiled, but could not save: {}", saved.error().message);

    return built.result;
}

// -------------------------------------------------------------- render thread

CompileResult Session::compile_here(std::string_view fragment_source) {
    return build_swap_save(fragment_source);
}

std::vector<AgentEvent> Session::take_events(std::unique_lock<std::mutex>& lock) {
    (void)lock;  // held by the caller
    return std::exchange(events_, {});
}

void Session::serve(std::unique_lock<std::mutex>& lock) {
    if (pending_.kind == Request::Kind::None) return;

    Request request = std::move(pending_);
    pending_ = Request{};

    // Run the GL work without the lock: it is the slow part, and holding the
    // lock across it would block the agent from publishing events.
    lock.unlock();
    Reply reply;
    switch (request.kind) {
        case Request::Kind::Compile:
            reply.compile = build_swap_save(request.source);
            break;
        case Request::Kind::Capture:
            reply.image = capture_ ? capture_() : Image{};
            break;
        case Request::Kind::None:
            break;
    }
    lock.lock();

    reply.served = true;
    reply_ = std::move(reply);
    reply_ready_ = true;
    reply_cv_.notify_one();
}

void Session::pump(AgentEventSink& sink) {
    std::unique_lock lock(mutex_);
    auto events = take_events(lock);

    lock.unlock();
    for (const auto& event : events) sink.render(event);
    lock.lock();

    serve(lock);
}

bool Session::pump_blocking(AgentEventSink& sink) {
    std::unique_lock lock(mutex_);
    work_cv_.wait(lock, [this] {
        return stopped_ || !events_.empty() || pending_.kind != Request::Kind::None;
    });
    if (stopped_ && events_.empty() && pending_.kind == Request::Kind::None) return false;

    auto events = take_events(lock);
    lock.unlock();
    for (const auto& event : events) sink.render(event);
    lock.lock();

    serve(lock);
    return true;
}

bool Session::submit_prompt(std::string text) {
    {
        std::lock_guard lock(mutex_);
        if (stopped_ || turn_in_flight_ || prompt_.has_value()) return false;
        prompt_ = std::move(text);
        turn_in_flight_ = true;
    }
    prompt_cv_.notify_one();
    return true;
}

bool Session::turn_in_flight() const {
    std::lock_guard lock(mutex_);
    return turn_in_flight_;
}

void Session::stop() {
    // Cancel first so an HTTP request in flight is aborted rather than waited
    // out, then release everyone: a reply waiter, and the agent parked waiting
    // for its next prompt.
    cancel_.cancel();
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
    }
    work_cv_.notify_all();
    reply_cv_.notify_all();
    prompt_cv_.notify_all();
}

// --------------------------------------------------------------- agent thread

Session::Reply Session::submit(Request request) {
    std::unique_lock lock(mutex_);
    if (stopped_) return {};

    pending_ = std::move(request);
    reply_ready_ = false;
    work_cv_.notify_one();

    reply_cv_.wait(lock, [this] { return reply_ready_ || stopped_; });
    if (!reply_ready_) return {};  // stopped while waiting; the caller unwinds

    reply_ready_ = false;
    return std::move(reply_);
}

CompileResult Session::compile_and_swap(std::string_view fragment_source) {
    Request request;
    request.kind = Request::Kind::Compile;
    request.source = std::string(fragment_source);

    Reply reply = submit(std::move(request));
    if (!reply.served) return CompileResult{false, "the renderer is shutting down"};
    return reply.compile;
}

Image Session::capture() {
    Request request;
    request.kind = Request::Kind::Capture;
    return submit(std::move(request)).image;
}

void Session::post(AgentEvent event) {
    {
        std::lock_guard lock(mutex_);
        if (stopped_) return;
        events_.push_back(std::move(event));
    }
    work_cv_.notify_one();
}

bool Session::ask_retry(std::string_view reason, int attempts) {
    if (cancel_.cancelled() || !ask_retry_) return false;
    return ask_retry_(reason, attempts);
}

std::optional<std::string> Session::next_prompt() {
    std::unique_lock lock(mutex_);

    // A turn just ended, whether it succeeded or not.
    turn_in_flight_ = false;

    prompt_cv_.wait(lock, [this] { return stopped_ || prompt_.has_value(); });
    if (stopped_) return std::nullopt;

    turn_in_flight_ = true;
    return std::exchange(prompt_, std::nullopt);
}

}  // namespace slop
