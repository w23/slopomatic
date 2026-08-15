#pragma once

#include <string>
#include <utility>
#include <vector>

#include "agent/event.hpp"
#include "agent/http.hpp"
#include "agent/render_control.hpp"
#include "shader/store.hpp"
#include "util/image.hpp"

namespace slop::test {

// Stands in for Session. It also clears the store's dirty flag on a successful
// compile, because that is part of Session's contract even though it is not
// visible in the RenderControl signature -- without it the agent would keep
// being told it has uncompiled edits.
struct FakeRender : RenderControl {
    // Not an aggregate (it has a vtable), so the constructor has to be spelled out.
    FakeRender() = default;
    explicit FakeRender(ShaderStore* owner) : store(owner) {}

    ShaderStore* store = nullptr;
    bool compile_ok = true;
    std::string compile_log;
    int compiles = 0;
    int captures = 0;
    std::string last_compiled_source;
    Image next_capture{4, 4, 3, std::vector<uint8_t>(48, 128)};

    CompileResult compile_and_swap(std::string_view source) override {
        ++compiles;
        last_compiled_source = std::string(source);
        if (compile_ok && store != nullptr) store->mark_clean();
        return CompileResult{compile_ok, compile_log};
    }

    Image capture() override {
        ++captures;
        return next_capture;
    }
};

// Replays a canned script of responses and records every request body, so tests
// can assert on what the agent actually put on the wire.
struct ScriptedTransport : HttpTransport {
    struct Step {
        std::vector<std::string> events;  // SSE `data:` payloads
        long status = 200;                // >=400 produces an HttpError
        bool transport_failure = false;   // status 0, retryable
        bool as_whole_body = false;       // ignore stream:true, answer in one body
        std::string body;

        // Progress ticks replayed before the step is served: {seconds since
        // the request went out, bytes received so far}. Lets a test sit
        // silently for two minutes without taking two minutes.
        std::vector<std::pair<double, long long>> progress;

        // Chained onto any of the constructors below:
        //   Step::stream({chunk}).stalling({{30.0, 0}, {61.0, 0}})
        Step& stalling(std::vector<std::pair<double, long long>> ticks) {
            progress = std::move(ticks);
            return *this;
        }

        static Step stream(std::vector<std::string> events) {
            Step step;
            step.events = std::move(events);
            return step;
        }
        static Step http_error(long status) {
            Step step;
            step.status = status;
            return step;
        }
        static Step dropped() {
            Step step;
            step.transport_failure = true;
            return step;
        }
        static Step whole_body(std::string body) {
            Step step;
            step.as_whole_body = true;
            step.body = std::move(body);
            return step;
        }
    };

    ScriptedTransport() = default;
    explicit ScriptedTransport(std::vector<Step> script) : steps(std::move(script)) {}

    std::vector<Step> steps;
    std::vector<std::string> requests;
    int stall_timeout_seen = -1;    // what the last request asked the transport for
    int connect_timeout_seen = -1;
    size_t served = 0;

    HttpResult post_sse(const HttpRequest& request, const SseCallback& on_event) override {
        requests.push_back(request.body);
        stall_timeout_seen = request.stall_timeout_seconds;
        connect_timeout_seen = request.connect_timeout_seconds;
        if (served >= steps.size())
            return std::unexpected(HttpError{0, "script exhausted", false});

        const Step& step = steps[served++];

        HttpResponse response;
        response.status = 200;
        const bool answers = !step.transport_failure && step.status < 400;
        if (answers && step.as_whole_body) {
            response.body = step.body;  // sse_events stays 0, forcing the fallback
        } else if (answers) {
            for (const auto& event : step.events) {
                on_event(event);
                ++response.sse_events;
            }
        }

        // After the events, because a progress tick is what the caller sees
        // while a response is arriving -- by then some of it has.
        if (request.on_progress)
            for (const auto& [elapsed, bytes] : step.progress)
                if (!request.on_progress(elapsed, bytes))
                    return std::unexpected(HttpError{0, "abandoned by the caller", false});

        if (step.transport_failure)
            return std::unexpected(HttpError{0, "connection refused", false});
        if (step.status >= 400)
            return std::unexpected(HttpError{step.status, "server said no", false});
        return response;
    }
};

struct RecordingObserver : AgentObserver {
    std::vector<AgentEvent> events;
    bool retry_answer = false;
    int retry_asks = 0;

    void post(AgentEvent event) override { events.push_back(std::move(event)); }
    bool ask_retry(std::string_view, int) override {
        ++retry_asks;
        return retry_answer;
    }

    int count(AgentEvent::Kind kind) const {
        int total = 0;
        for (const auto& event : events)
            if (event.kind == kind) ++total;
        return total;
    }
    std::string text() const {
        std::string all;
        for (const auto& event : events)
            if (event.kind == AgentEvent::Kind::AssistantDelta) all += event.text;
        return all;
    }
    // Every text published under one kind, in order.
    std::vector<std::string> texts(AgentEvent::Kind kind) const {
        std::vector<std::string> found;
        for (const auto& event : events)
            if (event.kind == kind) found.push_back(event.text);
        return found;
    }
};

}  // namespace slop::test
