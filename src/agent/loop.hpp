#pragma once

#include <string>
#include <vector>

#include "agent/chat.hpp"
#include "agent/http.hpp"
#include "agent/observer.hpp"
#include "agent/render_control.hpp"
#include "shader/store.hpp"
#include "util/error.hpp"

namespace slop {

struct AgentOptions {
    std::string base_url;
    std::string api_key;  // may legitimately be empty for local endpoints
    std::string model;
    bool vision = true;

    // Not a designed policy yet, just a stop so that a model looping on tool
    // calls cannot spin forever in a batch run. Raise or remove when the loop
    // grows real controls.
    int max_iterations = 32;

    // Consecutive failures tolerated per request, after which the user is asked
    // whether to keep going (AgentObserver::on_retry_exhausted). The budget is
    // per request and resets on every success, so a long turn survives repeated
    // isolated hiccups. 0 means fail on the first error.
    int max_retries = 5;
    int retry_delay_seconds = 5;
};

// Runs on the agent thread. Never touches GL: everything goes through
// RenderControl.
class Agent {
public:
    Agent(AgentOptions options, ShaderStore& store, RenderControl& render,
          AgentObserver& observer, HttpTransport& transport);

    // One user message, run to completion including all tool calls.
    Status run_turn(std::string user_text);

    // One chat history for the whole process lifetime.
    const std::vector<Message>& history() const { return history_; }

private:
    Result<Reply> request_completion();
    void strip_images();

    AgentOptions options_;
    std::string endpoint_;
    ShaderStore& store_;
    RenderControl& render_;
    AgentObserver& observer_;
    HttpTransport& transport_;
    std::vector<Message> history_;
    std::vector<ToolSpec> tools_;
};

}  // namespace slop
