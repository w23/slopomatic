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

// The prompt is assembled rather than fixed, because two of its sentences are
// only true in some configurations, and a system prompt that describes tools
// the model does not have is worse than one that says less.
constexpr const char* kPromptRole =
    "You are a professional livecoder working in slopomatic, a live shader-coding tool: you "
    "change one fullscreen GLSL fragment shader through the provided tools, on a screen that is live "
    "while you work. Every successful compile is shown, and the intermediate stages are part "
    "of the performance rather than something to hide until it is finished.\n"
    "\n"
    "You are to carefully decompose users requests into a series of small atomic self-sufficient steps with a clear visual result for each of them.\n"
    "You are never to edit the shader in big chunks, or to replace the shader entirely. Only do small atomic edits to reach the goal iteratively.\n"
    "\n"
    "Work in one step at a time, and every step is the same loop:\n"
    "\n"
    "1. read what you are about to touch, unless you are certain of it;\n"
    "2. make one change -- one edit, or one move to relocate code instead of retyping it;\n"
    "3. compile;\n"
    "4. if it failed, fix that error and compile again before doing anything else;\n";

// Strict mode replaces the middle of that loop rather than adding to it: there
// is no compile step to remember, and a change that was refused is a change
// that never happened, which is a different thing to recover from than a broken
// shader on screen.
constexpr const char* kPromptRoleStrict =
    "You are a professional livecoder working in slopomatic, a live shader-coding tool: you "
    "change one fullscreen GLSL fragment shader through the provided tools, on a screen that is live "
    "while you work. Every change that is accepted is shown, and the intermediate stages are part "
    "of the performance rather than something to hide until it is finished.\n"
    "\n"
    "You are to carefully decompose users requests into a series of small atomic self-sufficient steps with a clear visual result for each of them.\n"
    "You are never to edit the shader in big chunks, or to replace the shader entirely. Only do small atomic edits to reach the goal iteratively.\n"
    "\n"
    "Work in one step at a time, and every step is the same loop:\n"
    "\n"
    "1. read what you are about to touch, unless you are certain of it;\n"
    "2. make one change -- one edit, or one move to relocate code instead of retyping it;\n"
    "3. it is checked as it is made: a change that is accepted is compiled and on screen "
    "before the tool answers you, and a change that is refused left the shader exactly as it "
    "was. There is no compile step and nothing to undo;\n"
    "4. if it was refused, read the reason and send a smaller or better change; the shader on "
    "screen is still the last one that worked;\n";

constexpr const char* kPromptCheckStepStrict =
    "5. every accepted change comes back with a screenshot of what it did -- look at it, that "
    "is what the user is seeing.\n"
    "\n"
    "If you get unexpected results, encode the debug information you need into colour (use "
    "different channels for different things, if necessary) and read it off the screenshot "
    "that comes back.\n";

constexpr const char* kPromptCheckStep =
    "5. if the change was meant to alter what is on screen, screenshot it and check.\n"
    "\n"
    "If you get unexpected results, use screenshot tool for debugging. Encode necessary debug information into color (use different color channels for different things, if necessary), and then compile and screenshot the result.n\n";

    ;

constexpr const char* kPromptDiscipline =
    "\n"
    "Only then start the next change. Never batch unrelated changes into one edit. Edits do "
    "nothing until you compile, and every request ends with a compile that succeeded.";

constexpr const char* kPromptDisciplineStrict =
    "\n"
    "Only then start the next change. Never batch unrelated changes into one edit: a big "
    "change is not refused because it is ambitious, it is refused because when it fails "
    "nothing tells you which part of it was wrong.";

constexpr const char* kPromptBudget =
    " You have only a few edits between compiles; spend them and the shader is compiled for "
    "you anyway.";

constexpr const char* kPromptShader =
    "\n"
    "\n"
    "The shader keeps its `#version 330 core` line, its `uniform float fTime;` and `uniform "
    "vec2 v2Resolution;` declarations, and its `layout(location = 0) out vec4 v4FragColor;` "
    "output. Never delete them. fTime is seconds since start and wraps at about 1073; "
    "v2Resolution is the framebuffer size in pixels. There is no vertex shader: a fullscreen "
    "triangle is generated for you.\n"
    "\n"
    "Reply in the language the user wrote in. A sentence or two: what you changed, and "
    "anything that did not go as asked.";

std::string system_prompt(const AgentOptions& options) {
    // Nothing to look at without vision, and telling a model to use a tool it
    // has not been given is how a turn ends in an apology.
    if (options.strict) {
        std::string prompt = kPromptRoleStrict;
        if (options.vision) prompt += kPromptCheckStepStrict;
        prompt += kPromptDisciplineStrict;
        // No budget sentence: there is no compile to be made to happen early.
        prompt += kPromptShader;
        return prompt;
    }

    std::string prompt = kPromptRole;
    if (options.vision) prompt += kPromptCheckStep;
    prompt += kPromptDiscipline;
    if (options.max_edits_between_compiles > 0 || options.max_edit_lines_between_compiles > 0)
        prompt += kPromptBudget;
    prompt += kPromptShader;
    return prompt;
}

// How often to say that the server has still not made a sound. Often enough
// that a stuck run is obvious, rarely enough that a slow one is not spammed.
constexpr int kSilenceNoticeSeconds = 30;

// How many times one turn may be interrupted for thinking too long before the
// turn is given up on. A model that ignores three escalating demands to act is
// not going to answer the fourth, and each attempt costs a full prompt.
constexpr int kMaxThinkingInterruptions = 3;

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
      tool_options_(ToolOptions{.screenshot = options_.vision,
                                .write = options_.allow_write,
                                .max_edit_size = options_.max_edit_size,
                                .strict = options_.strict,
                                .max_line_length = options_.max_line_length}),
      tools_(tool_specs(tool_options_)) {
    history_.push_back(Message{Role::System, system_prompt(options_), {}, {}, {}});
}

Result<Reply> Agent::request_completion() {
    const std::string body =
        build_request_json(options_.model, history_, tools_, options_.request_params);

    HttpRequest request;
    request.url = endpoint_;
    request.body = body;
    request.headers.push_back("Content-Type: application/json");
    request.headers.push_back("Accept: text/event-stream");
    if (!options_.api_key.empty())
        request.headers.push_back("Authorization: Bearer " + options_.api_key);
    request.stall_timeout_seconds = options_.stall_timeout_seconds;
    request.connect_timeout_seconds = options_.connect_timeout_seconds;

    // Reset for every attempt, and only ever touched from inside post_sse,
    // which runs on this thread.
    long long received = 0;
    double last_data_at = 0.0;
    int silence_notices = 0;    // 30s milestones already reported
    int waiting_reported = -1;  // last whole second published as a status
    bool thinking = false;      // reasoning has started
    bool answering = false;     // ...and something other than reasoning has too
    double thinking_since = -1.0;  // request time when the thinking was noticed
    bool thought_too_long = false;

    request.on_progress = [&](double elapsed, long long bytes) {
        // The budget is spent only on deliberation with nothing to show for it:
        // once a word of the answer or the first tool call arrives, the model
        // is committed and interrupting it would throw that away.
        if (options_.max_thinking_seconds > 0 && thinking && !answering) {
            if (thinking_since < 0.0) thinking_since = elapsed;
            if (elapsed - thinking_since > options_.max_thinking_seconds) {
                thought_too_long = true;
                return false;  // abandons the request; run_turn asks again
            }
        }

        if (bytes > received) {
            if (received == 0)
                log::debug("first byte after {:.1f}s, {} bytes so far", elapsed, bytes);
            received = bytes;
            last_data_at = elapsed;
            silence_notices = 0;
            return true;  // from here on the stream itself is the status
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
        if (received > 0) return true;
        if (const int whole = static_cast<int>(elapsed); whole != waiting_reported) {
            waiting_reported = whole;
            observer_.post({AgentEvent::Kind::Waiting, {},
                            std::format("waiting for the model, {}s", whole)});
        }
        return true;
    };

    int attempts = 0;
    for (;;) {
        received = 0;
        last_data_at = 0.0;
        silence_notices = 0;
        waiting_reported = -1;
        thinking = false;
        answering = false;
        thinking_since = -1.0;
        thought_too_long = false;
        StreamParser parser(
            [this](std::string_view delta) {
                observer_.post({AgentEvent::Kind::AssistantDelta, {}, std::string(delta)});
            },
            [this, &thinking](std::string_view delta) {
                thinking = true;
                observer_.post({AgentEvent::Kind::ReasoningDelta, {}, std::string(delta)});
            },
            [this](size_t index, std::string_view name, std::string_view fragment) {
                // Published as it arrives, and nothing is done with it: the call
                // is dispatched from the finished reply, below. A display that
                // shows this is showing something that may still be abandoned,
                // which is what StreamReset is for.
                observer_.post({AgentEvent::Kind::ToolCallDelta, std::string(name),
                                std::string(fragment), true, static_cast<int>(index)});
            });
        Status stream_status;

        ++attempts;
        auto response = transport_.post_sse(request, [&](std::string_view payload) {
            if (!stream_status) return;  // already failed; drain the rest quietly
            stream_status = parser.feed(payload);
            if (parser.answering()) answering = true;
        });

        if (!response) {
            const auto& error = response.error();
            // Asked for by this very function, so it is not a failure of the
            // endpoint and must not be retried as one.
            if (thought_too_long) return fail("{}", kThoughtTooLong);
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

            // This attempt is being thrown away and asked again from the top, so
            // whatever it had begun to stream is not going to happen -- and, if
            // the next attempt goes better, will arrive a second time.
            observer_.post({AgentEvent::Kind::StreamReset, {}, {}});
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
    int interruptions = 0;  // thinking budgets spent in this turn
    const bool unlimited = options_.max_iterations <= 0;
    for (long long iteration = 0; unlimited || iteration < options_.max_iterations; ++iteration) {
        if (cancelled()) {
            observer_.post({AgentEvent::Kind::TurnEnd, {}, {}});
            return fail("{}", kCancelled);
        }

        auto reply = request_completion();
        if (!reply && reply.error().message == kThoughtTooLong &&
            interruptions < kMaxThinkingInterruptions) {
            // The API has no way to end a generation's thinking from here --
            // only the server can put the closing token in -- so the honest
            // move is to drop the response and ask again, saying so. What was
            // thought is lost either way: reasoning never enters the history.
            ++interruptions;
            // Interrupting is only allowed while nothing but thinking has
            // arrived, so there should be no half-typed call to drop -- but the
            // response is being abandoned, and saying so costs one event.
            observer_.post({AgentEvent::Kind::StreamReset, {}, {}});
            observer_.post(
                {AgentEvent::Kind::Notice, {},
                 std::format("thought for over {}s without answering; asking again",
                             options_.max_thinking_seconds)});
            history_.push_back(Message{
                Role::User,
                std::format("You spent more than {} seconds thinking without answering, and "
                            "the request was interrupted. Do not deliberate again: take the "
                            "smallest useful step now -- one read or one edit -- and compile.",
                            options_.max_thinking_seconds),
                {},
                {},
                {}});
            continue;
        }
        if (!reply) {
            observer_.post({AgentEvent::Kind::TurnEnd, {}, {}});
            if (reply.error().message == kThoughtTooLong)
                return fail("the model spent every attempt thinking rather than answering; "
                            "raise --max-thinking-seconds, or drop it and let it think");
            return std::unexpected(reply.error());
        }

        history_.push_back(Message{Role::Assistant, reply->text, reply->tool_calls, {}, {}});

        if (reply->tool_calls.empty()) {
            // The model must not stop with edits that were never compiled. A
            // synthetic user message, not a fabricated assistant tool_call:
            // strict endpoints reject the latter. Strict mode cannot get here
            // with anything uncompiled -- a change is compiled as it is made or
            // it is undone -- and has no compile tool to be sent to anyway.
            if (store_.dirty() && !options_.strict) {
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

        for (size_t at = 0; at < reply->tool_calls.size(); ++at) {
            const ToolCall& call = reply->tool_calls[at];
            if (cancelled()) break;  // the render thread is going away; do no more GL work
            // The index is how a display pairs this with the fragments it has
            // already shown. It is the position in the finished reply rather
            // than the wire's own index, which differ only if the model sent a
            // call with arguments and no name -- one that is dropped here, and
            // was never announced while it streamed either.
            observer_.post({AgentEvent::Kind::ToolCall, call.name, call.arguments, true,
                            static_cast<int>(at)});
            ToolOutcome outcome =
                dispatch_tool(call.name, call.arguments, store_, render_, tool_options_);

            // How much editing is left before a compile happens by itself.
            // Part of the result the model reads, and of the line the user
            // sees, because both need to know why the compile is coming.
            if (const std::string note = note_budget(call, outcome); !note.empty())
                outcome.text += "\n" + note;
            observer_.post({AgentEvent::Kind::ToolResult, call.name, outcome.text, outcome.ok});

            std::string content = outcome.text;
            // The forced compile is a tool call in its own right to everyone
            // watching, so it posts its own events; the text is folded into
            // this result because the API allows exactly one tool message per
            // tool_call_id and there is no id to hang a second one from.
            if (budget_spent() && !cancelled()) content += "\n" + force_compile();

            history_.push_back(Message{Role::Tool, std::move(content), {}, call.id, {}});

            if (outcome.image.empty()) continue;

            // The API has nowhere to hang an image off a tool result, so it
            // rides on a following user message. The wording covers both the
            // screenshot that was asked for and the one strict mode returns
            // with a change that was accepted.
            auto encoded = encode_png(outcome.image);
            if (!encoded) {
                observer_.post({AgentEvent::Kind::Error, {}, encoded.error().message});
                continue;
            }
            // Only ever the newest image is worth its tokens, but rewriting the
            // history costs the prompt cache from that point on, so it is asked
            // for rather than assumed.
            if (options_.drop_old_screenshots) strip_images();
            history_.push_back(Message{Role::User,
                                       "Here is what the shader looks like now.",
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

bool Agent::budget_spent() const {
    // Nothing to spend: strict mode compiles every change as it makes it, so a
    // budget for editing without compiling has no subject.
    if (options_.strict) return false;
    const int max_edits = options_.max_edits_between_compiles;
    const int max_lines = options_.max_edit_lines_between_compiles;
    return (max_edits > 0 && edits_since_compile_ >= max_edits) ||
           (max_lines > 0 && lines_since_compile_ >= max_lines);
}

std::string Agent::note_budget(const ToolCall& call, const ToolOutcome& outcome) {
    if (options_.strict) return {};  // see budget_spent
    // A compile is a compile whether or not it succeeded: the point of the
    // budget is that the model sees compiler output before it edits further,
    // and a failed compile is exactly that.
    if (call.name == "compile") {
        edits_since_compile_ = 0;
        lines_since_compile_ = 0;
        return {};
    }
    if (outcome.lines_changed <= 0) return {};  // read, screenshot, move, a failed edit

    ++edits_since_compile_;
    lines_since_compile_ += outcome.lines_changed;
    if (budget_spent()) return {};  // the compile that follows says it better

    const int max_edits = options_.max_edits_between_compiles;
    const int max_lines = options_.max_edit_lines_between_compiles;
    if (max_edits <= 0 && max_lines <= 0) return {};

    // Both halves are named even when only one is capped, so that "which of
    // these am I about to hit" never needs guessing.
    std::string left = "Before this shader compiles by itself:";
    if (max_edits > 0)
        left += std::format(" {} more edit(s)", max_edits - edits_since_compile_);
    if (max_edits > 0 && max_lines > 0) left += " or";
    if (max_lines > 0)
        left += std::format(" {} more changed line(s)", max_lines - lines_since_compile_);
    return left + ". Compiling early is always allowed, and cheaper than guessing.";
}

std::string Agent::force_compile() {
    const std::string reason =
        std::format("{} edit(s) and {} changed line(s) since the last compile, which is the "
                    "budget, so the shader was compiled for you:",
                    edits_since_compile_, lines_since_compile_);

    observer_.post({AgentEvent::Kind::ToolCall, "compile", "(automatic: the edit budget)"});
    const ToolOutcome outcome = dispatch_tool("compile", "{}", store_, render_, tool_options_);
    observer_.post({AgentEvent::Kind::ToolResult, "compile", outcome.text, outcome.ok});

    edits_since_compile_ = 0;
    lines_since_compile_ = 0;
    return reason + "\n" + outcome.text;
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
