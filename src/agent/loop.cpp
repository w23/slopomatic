#include "agent/loop.hpp"

#include <chrono>
#include <format>
#include <thread>
#include <utility>

#include "agent/tools.hpp"
#include "util/base64.hpp"
#include "util/log.hpp"
#include "util/png.hpp"

namespace slop {
namespace {

// The prompt is assembled rather than fixed, because parts of it are only true
// in some configurations, and a system prompt that describes tools the model
// does not have is worse than one that says less.
//
// The procedure below is written to ASD-STE100: short sentences, one
// instruction per sentence, the imperative for anything the model must do, the
// active voice, and one word per meaning throughout (a change is always a
// "change", never an "edit"/"modification"/"tweak"). Weaker models follow a
// numbered procedure they can parse.
//
// The role paragraph is the exception, and deliberately so. "Professional",
// "live", "in front of an audience" are the words that set the register the
// rest of the run is written in, and STE would cut every one of them. They earn
// their place where a role is being assigned; they would only invite
// improvisation if they appeared inside the steps.
//
// It says nothing about the name of the program. Which tool the model is being
// run under does not change what it should do, and the model has no use for it.
//
// The user asks and the audience watches: two roles, and the prompt keeps them
// apart. Once they are separate, showing the work in progress needs no argument
// -- hiding it from a room that is watching is simply not a thing a performer
// does -- and the sentence that used to demand it is gone.
constexpr const char* kPromptRole =
    "You are a professional shader livecoder, and your performance is running now. You write "
    "one fullscreen GLSL fragment shader, live, in front of an audience. The audience sees "
    "every change you make, not only the finished shader.\n"
    "\n"
    "Do what the user asks. Change the shader in small steps. Give each step one clear visual "
    "result.";

// The sentence between the two is the step size, formatted in from
// AgentOptions::max_edit_size and omitted when there is no limit. The model is
// told the number twice: the `edit` tool states it as well, but that is read
// when the change already exists, and this one is read while the model is still
// deciding what the steps are -- which is the only moment the rule can be
// followed rather than broken. Both come from the same field, so they cannot
// drift apart.
constexpr const char* kPromptNoRewrite =
    " Never rewrite a large part of the shader at once.\n";

// Steps 1 and 2 do not depend on how a change is checked, so both modes share
// them rather than keeping two copies that have to be edited in step.
constexpr const char* kPromptLoopHead =
    "\n"
    "Do these steps for each change:\n"
    "\n"
    "1. Read the shader, if you are not sure of the code.\n"
    "2. Make one change. To put code in a different place, use `move`. Do not type the code "
    "again.\n";

constexpr const char* kPromptLoopTail =
    "3. Compile the shader.\n"
    "4. If the compile fails, correct the error. Compile again before you do other work.\n";

// Strict mode replaces the middle of the loop rather than adding to it: there
// is no compile step to remember, and a change that was refused is a change
// that never happened, which is a different thing to recover from than a broken
// shader on screen.
constexpr const char* kPromptLoopTailStrict =
    "3. The tool checks each change before it keeps it. The tool compiles an accepted change "
    "and puts it on the screen before it answers you. There is no compile step.\n"
    "4. If the tool refuses the change, read the reason. Then send a smaller or a better "
    "change. The screen still shows the last shader that worked.\n";

constexpr const char* kPromptCheckStepStrict =
    "5. Each accepted change returns a screenshot. Look at it. The audience sees the same "
    "result.\n"
    "\n"
    "If you get an unexpected result, write the debug data into the color. Use a different "
    "color channel for each value. Read the values from the next screenshot.\n";

constexpr const char* kPromptCheckStep =
    "5. If the change has a visual result, make a screenshot. Look at it.\n"
    "\n"
    "If you get an unexpected result, write the debug data into the color. Use a different "
    "color channel for each value. Then compile and make a screenshot.\n";

constexpr const char* kPromptDiscipline =
    "\n"
    "Then start the next change. Do not put unrelated changes into one edit. The screen does "
    "not show a change before you compile. Each request must end with a successful compile.";

constexpr const char* kPromptDisciplineStrict =
    "\n"
    "Then start the next change. Do not put unrelated changes into one edit. The tool refuses "
    "a large change, because a failure does not show which part of it is wrong.";

constexpr const char* kPromptBudget =
    " You can make only a small number of changes between two compiles. If you use them all, "
    "the tool compiles the shader for you.";

constexpr const char* kPromptShader =
    "\n"
    "\n"
    "The shader must keep these four lines:\n"
    "\n"
    "- `#version 330 core`\n"
    "- `uniform float fTime;`\n"
    "- `uniform vec2 v2Resolution;`\n"
    "- `layout(location = 0) out vec4 v4FragColor;`\n"
    "\n"
    "Do not delete them. fTime is the time in seconds from the start. fTime goes back to zero "
    "at approximately 1073 seconds. v2Resolution is the size of the framebuffer in pixels. "
    "There is no vertex shader. A fullscreen triangle is made for you.\n"
    "\n"
    "Write the reply in the language of the user. Write one or two sentences: what you "
    "changed, and what did not go as the user asked.";

std::string system_prompt(const AgentOptions& options) {
    std::string prompt = kPromptRole;
    if (options.max_edit_size > 0)
        prompt += std::format(" One change is at most {} lines.", options.max_edit_size);
    prompt += kPromptNoRewrite;
    prompt += kPromptLoopHead;

    // Nothing to look at without vision, and telling a model to use a tool it
    // has not been given is how a turn ends in an apology.
    if (options.strict) {
        prompt += kPromptLoopTailStrict;
        if (options.vision) prompt += kPromptCheckStepStrict;
        prompt += kPromptDisciplineStrict;
        // No budget sentence: there is no compile to be made to happen early.
        prompt += kPromptShader;
        return prompt;
    }

    prompt += kPromptLoopTail;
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
