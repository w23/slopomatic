#include "agent/loop.hpp"

#include <chrono>
#include <thread>
#include <utility>

#include "agent/tools.hpp"
#include "util/base64.hpp"
#include "util/log.hpp"
#include "util/png.hpp"

namespace slop {
namespace {

constexpr const char* kSystemPrompt =
    "You are the shader engine of slopomatic, a live shader-coding tool. You edit one GLSL "
    "fragment shader in response to user requests, using the provided tools.\n"
    "\n"
    "The shader file is complete and self-contained. It must always keep its `#version 330 core` "
    "line, the `uniform float fTime;` and `uniform vec2 v2Resolution;` declarations, and the "
    "`layout(location = 0) out vec4 v4FragColor;` output. Never delete them. fTime is seconds "
    "since start and wraps at about 1073 seconds; v2Resolution is the framebuffer size in pixels. "
    "There is no vertex shader to write: a fullscreen triangle is generated for you.\n"
    "\n"
    "Edits do nothing until you call compile. You must finish every request by calling compile, "
    "and if it reports errors you must fix them and compile again. After a successful compile you "
    "are encouraged to call screenshot to check that the result matches the request.\n"
    "\n"
    "Do not explain at length. A sentence or two about what you changed is enough.";

// How often to say that the server has still not made a sound. Often enough
// that a stuck run is obvious, rarely enough that a slow one is not spammed.
constexpr int kSilenceNoticeSeconds = 30;

std::string join_endpoint(std::string base) {
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (base.ends_with("/chat/completions")) return base;
    return base + "/chat/completions";
}

}  // namespace

Agent::Agent(AgentOptions options, ShaderStore& store, RenderControl& render,
             AgentObserver& observer, HttpTransport& transport, const CancelToken* cancel)
    : options_(std::move(options)),
      endpoint_(join_endpoint(options_.base_url)),
      store_(store),
      render_(render),
      observer_(observer),
      transport_(transport),
      cancel_(cancel),
      tool_options_(ToolOptions{options_.vision, options_.allow_write}),
      tools_(tool_specs(tool_options_)) {
    history_.push_back(Message{Role::System, kSystemPrompt, {}, {}, {}});
}

Result<Reply> Agent::request_completion() {
    const std::string body = build_request_json(options_.model, history_, tools_);

    HttpRequest request;
    request.url = endpoint_;
    request.body = body;
    request.headers.push_back("Content-Type: application/json");
    request.headers.push_back("Accept: text/event-stream");
    if (!options_.api_key.empty())
        request.headers.push_back("Authorization: Bearer " + options_.api_key);
    request.stall_timeout_seconds = options_.stall_timeout_seconds;
    request.connect_timeout_seconds = options_.connect_timeout_seconds;

    // Reset for every attempt, and only ever touched by the progress callback,
    // which runs on this thread inside post_sse.
    long long received = 0;
    double last_data_at = 0.0;
    int silence_notices = 0;   // 30s milestones already reported
    int waiting_reported = -1;  // last whole second published as a status
    request.on_progress = [&](double elapsed, long long bytes) {
        if (bytes > received) {
            if (received == 0)
                log::debug("first byte after {:.1f}s, {} bytes so far", elapsed, bytes);
            received = bytes;
            last_data_at = elapsed;
            silence_notices = 0;
            return;  // from here on the stream itself is the status
        }

        const double silent_for = elapsed - last_data_at;
        if (const int milestone = static_cast<int>(silent_for) / kSilenceNoticeSeconds;
            milestone > silence_notices) {
            silence_notices = milestone;
            observer_.post(
                {AgentEvent::Kind::Notice, {},
                 options_.stall_timeout_seconds > 0
                     ? std::format("nothing from the server for {}s (giving up at {}s)",
                                   milestone * kSilenceNoticeSeconds,
                                   options_.stall_timeout_seconds)
                     : std::format("nothing from the server for {}s",
                                   milestone * kSilenceNoticeSeconds)});
        }

        // Only until the first byte: after that the model is answering, and
        // saying "waiting" over the top of its own words would be a lie.
        if (received > 0) return;
        if (const int whole = static_cast<int>(elapsed); whole != waiting_reported) {
            waiting_reported = whole;
            observer_.post({AgentEvent::Kind::Waiting, {},
                            std::format("waiting for the model, {}s", whole)});
        }
    };

    int attempts = 0;
    for (;;) {
        received = 0;
        last_data_at = 0.0;
        silence_notices = 0;
        waiting_reported = -1;
        StreamParser parser(
            [this](std::string_view delta) {
                observer_.post({AgentEvent::Kind::AssistantDelta, {}, std::string(delta)});
            },
            [this](std::string_view delta) {
                observer_.post({AgentEvent::Kind::ReasoningDelta, {}, std::string(delta)});
            });
        Status stream_status;

        ++attempts;
        auto response = transport_.post_sse(request, [&](std::string_view payload) {
            if (!stream_status) return;  // already failed; drain the rest quietly
            stream_status = parser.feed(payload);
        });

        if (!response) {
            const auto& error = response.error();
            // A cancelled transfer looks like a transport failure; without this
            // it would be retried, and quitting would never take effect.
            if (error.cancelled || cancelled()) return fail("{}", kCancelled);
            if (!error.retryable())
                return fail("HTTP {}: {}", error.status, error.message);

            const std::string what =
                std::format("{}: {}",
                            error.status == 0 ? std::string("transport") : std::to_string(error.status),
                            error.message);

            // A failed request leaves the history untouched, so asking the user
            // costs nothing: answering yes resumes this very request.
            if (attempts > options_.max_retries && !observer_.ask_retry(what, attempts)) {
                if (cancelled()) return fail("{}", kCancelled);
                return fail("gave up after {} attempt(s) ({}). Re-run the same command to "
                            "resume; the shader file still holds the last version that compiled.",
                            attempts, what);
            }
            if (attempts > options_.max_retries) attempts = 0;  // fresh budget

            observer_.post({AgentEvent::Kind::Error, {},
                            std::format("request failed ({}), retrying in {}s", what,
                                        options_.retry_delay_seconds)});
            if (cancel_ != nullptr) {
                if (cancel_->sleep_or_cancel(std::chrono::seconds(options_.retry_delay_seconds)))
                    return fail("{}", kCancelled);
            } else {
                std::this_thread::sleep_for(std::chrono::seconds(options_.retry_delay_seconds));
            }
            continue;
        }

        if (!stream_status) return std::unexpected(stream_status.error());

        // Some "OpenAI-like" endpoints ignore stream:true and answer with a
        // single JSON body; fall back to parsing it whole.
        if (response->sse_events == 0) {
            auto reply = parse_non_streaming(response->body);
            if (reply && !reply->reasoning.empty())
                observer_.post({AgentEvent::Kind::ReasoningDelta, {}, reply->reasoning});
            if (reply && !reply->text.empty())
                observer_.post({AgentEvent::Kind::AssistantDelta, {}, reply->text});
            return reply;
        }

        return parser.take();
    }
}

Status Agent::run_turn(std::string user_text) {
    history_.push_back(Message{Role::User, std::move(user_text), {}, {}, {}});

    bool finished = false;
    const bool unlimited = options_.max_iterations <= 0;
    for (long long iteration = 0; unlimited || iteration < options_.max_iterations; ++iteration) {
        if (cancelled()) {
            observer_.post({AgentEvent::Kind::TurnEnd, {}, {}});
            return fail("{}", kCancelled);
        }

        auto reply = request_completion();
        if (!reply) {
            observer_.post({AgentEvent::Kind::TurnEnd, {}, {}});
            return std::unexpected(reply.error());
        }

        history_.push_back(Message{Role::Assistant, reply->text, reply->tool_calls, {}, {}});

        if (reply->tool_calls.empty()) {
            // The model must not stop with edits that were never compiled. A
            // synthetic user message, not a fabricated assistant tool_call:
            // strict endpoints reject the latter.
            if (store_.dirty()) {
                history_.push_back(Message{
                    Role::User,
                    "You have edited the shader but not compiled it, so nothing changed on "
                    "screen. Call compile now, and fix any errors it reports.",
                    {},
                    {},
                    {}});
                continue;
            }
            finished = true;
            break;
        }

        for (const auto& call : reply->tool_calls) {
            if (cancelled()) break;  // the render thread is going away; do no more GL work
            observer_.post({AgentEvent::Kind::ToolCall, call.name, call.arguments});
            ToolOutcome outcome =
                dispatch_tool(call.name, call.arguments, store_, render_, tool_options_);
            observer_.post({AgentEvent::Kind::ToolResult, call.name, outcome.text, outcome.ok});

            history_.push_back(Message{Role::Tool, outcome.text, {}, call.id, {}});

            if (outcome.image.empty()) continue;

            // The API has nowhere to hang an image off a tool result, so it
            // rides on a following user message.
            auto encoded = encode_png(outcome.image);
            if (!encoded) {
                observer_.post({AgentEvent::Kind::Error, {}, encoded.error().message});
                continue;
            }
            history_.push_back(Message{Role::User,
                                       "Here is the screenshot you requested.",
                                       {},
                                       {},
                                       base64_encode(*encoded)});
        }
    }

    strip_images();
    observer_.post({AgentEvent::Kind::TurnEnd, {}, {}});

    if (!finished)
        return fail("gave up after {} iterations without the model finishing its turn",
                    options_.max_iterations);
    return {};
}

void Agent::strip_images() {
    // Screenshots are ephemeral: they are the dominant token cost and stale
    // ones actively mislead the model on later turns.
    for (auto& message : history_) {
        if (message.image_png_base64.empty()) continue;
        message.image_png_base64.clear();
        message.text = "(a screenshot was shown here earlier)";
    }
}

}  // namespace slop
