#pragma once

#include <string>
#include <vector>

#include "agent/chat.hpp"
#include "agent/event.hpp"
#include "agent/http.hpp"
#include "agent/render_control.hpp"
#include "agent/tools.hpp"
#include "shader/store.hpp"
#include "util/cancel.hpp"
#include "util/error.hpp"

namespace slop {

struct AgentOptions {
    std::string base_url;
    std::string api_key;  // may legitimately be empty for local endpoints
    std::string model;
    bool vision = true;
    bool allow_write = false;  // offer the whole-shader rewrite tool

    // JSON objects merged over every request body, in order. Validated by the
    // caller (check_request_params) so a typo fails at startup.
    std::vector<std::string> request_params;

    // A stop so that a model looping on tool calls cannot spin forever in a
    // batch run. The default is deliberately generous: a hard task is a long
    // sequence of edit/compile/screenshot rounds, and cutting it short throws
    // away the work done so far. 0 (or less) means no limit at all -- fine
    // interactively, where the user can cancel, and a way to hang a batch run.
    int max_iterations = 256;

    // How much editing may pile up before the shader is compiled. Whichever
    // limit is reached first, the compile happens there and then and its output
    // -- errors included -- comes back as part of the edit's own result. The
    // model is not blocked from editing: it is stopped from editing blind.
    // 0 on either removes that half of the budget.
    int max_edits_between_compiles = 3;
    int max_edit_lines_between_compiles = 50;

    // The hard limit on one edit, handed to the tools and stated in the edit
    // tool's description. Refuses rather than compiles; see ToolOptions. 0 = no
    // limit.
    int max_edit_size = 20;

    // Strict mode: every change is compiled as part of making it, and undone
    // unless it passes. See ToolOptions, which is where it is enforced -- the
    // loop only has to know that the edit budget has nothing left to do, and
    // that the prompt describes a different cycle.
    bool strict = false;
    int max_line_length = 120;  // strict only; see ToolOptions

    // Keep only the newest screenshot in the history, replacing older ones with
    // a placeholder as they are superseded. Off by default, and deliberately:
    // rewriting the history invalidates the prompt cache from the first changed
    // message onwards, and re-reading a long conversation on every request can
    // cost more time than the stale images cost tokens. Worth turning on when
    // the images are large or the context is tight -- above all in strict mode,
    // which produces one per accepted change.
    bool drop_old_screenshots = false;

    // Consecutive failures tolerated per request, after which the user is asked
    // whether to keep going (AgentObserver::on_retry_exhausted). The budget is
    // per request and resets on every success, so a long turn survives repeated
    // isolated hiccups. 0 means fail on the first error.
    int max_retries = 5;
    int retry_delay_seconds = 5;

    // Handed straight to the transport. See Config for why the silence budget
    // is measured in minutes.
    int stall_timeout_seconds = 300;
    int connect_timeout_seconds = 10;

    // Seconds the model may spend thinking before it has said anything at all.
    // 0 leaves it alone. See Config for what happens when it is exceeded.
    int max_thinking_seconds = 0;
};

// Runs on the agent thread. Never touches GL: everything goes through
// RenderControl.
class Agent {
public:
    Agent(AgentOptions options, ShaderStore& store, RenderControl& render,
          AgentObserver& observer, HttpTransport& transport, const CancelToken* cancel = nullptr);

    // One user message, run to completion including all tool calls. Returns a
    // failure whose message is exactly "cancelled" when the token was set, so
    // callers can tell a deliberate stop from a real error.
    Status run_turn(std::string user_text);

    static constexpr const char* kCancelled = "cancelled";
    // Internal to one turn: request_completion reports it, run_turn answers it
    // by asking again with a nudge. It never reaches a caller.
    static constexpr const char* kThoughtTooLong = "thought for too long";

    // One chat history for the whole process lifetime.
    const std::vector<Message>& history() const { return history_; }

private:
    Result<Reply> request_completion();
    // Replaces every image in the history with a note that one was there.
    // Called at the end of a turn, and -- under drop_old_screenshots -- before
    // a new image is appended, so that only the newest one is ever in flight.
    void strip_images();

    // Charges one finished tool call to the edit budget -- a compile refills
    // it, an edit spends it -- and returns the sentence about what is left, or
    // nothing when there is nothing to say.
    std::string note_budget(const ToolCall& call, const ToolOutcome& outcome);
    bool budget_spent() const;
    // Compiles because the budget ran out rather than because the model asked.
    // Publishes the call and its result like any other, and returns the text
    // to fold into the tool result that triggered it.
    std::string force_compile();
    bool cancelled() const { return cancel_ != nullptr && cancel_->cancelled(); }

    AgentOptions options_;
    std::string endpoint_;
    ShaderStore& store_;
    RenderControl& render_;
    AgentObserver& observer_;
    HttpTransport& transport_;
    const CancelToken* cancel_ = nullptr;
    std::vector<Message> history_;
    ToolOptions tool_options_;  // declared before tools_, which is built from it
    std::vector<ToolSpec> tools_;
    int edits_since_compile_ = 0;  // the budget, spent by edits and cleared by compiles
    int lines_since_compile_ = 0;
};

}  // namespace slop
