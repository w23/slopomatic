#pragma once

#include <string>
#include <string_view>

namespace slop {

// Everything the agent has to say, as data rather than as a callback that runs
// on the agent thread. Main drains these and decides how to show them, which is
// what lets phase 3 draw them in the overlay without the agent thread ever
// touching UI state.
struct AgentEvent {
    enum class Kind {
        AssistantDelta,  // streamed text; text
        ToolCall,        // name + arguments in text
        ToolResult,      // name + summary in text, ok set
        Error,           // text
        TurnEnd,
    };

    Kind kind = Kind::AssistantDelta;
    std::string name;
    std::string text;
    bool ok = true;
};

// Implemented by Session. Both methods are called on the agent thread: post()
// publishes and returns immediately, ask_retry() blocks for an answer.
struct AgentObserver {
    virtual ~AgentObserver() = default;

    virtual void post(AgentEvent event) = 0;

    // The retry budget ran out. True grants a fresh budget and the turn resumes
    // exactly where it was, since a failed request leaves the history intact.
    virtual bool ask_retry(std::string_view reason, int attempts) = 0;
};

}  // namespace slop
