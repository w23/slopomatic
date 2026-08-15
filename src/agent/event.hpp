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
        AssistantDelta,   // streamed text; text
        ReasoningDelta,   // streamed thinking, when the model emits any
        ToolCallDelta,    // a call being typed: name, and a fragment of its raw
                          // arguments in text; index says which call
        ToolCall,         // name + full arguments in text; the call is happening
        ToolResult,       // name + full result in text, ok set
        StreamReset,      // the response being streamed was thrown away, so any
                          // call shown for it is never going to be made
        Waiting,          // transient "still nothing back yet, 42s"; replaces the
                          // previous one rather than accumulating
        Notice,           // something worth saying that is not a failure; text
        Error,            // text
        TurnEnd,
    };

    Kind kind = Kind::AssistantDelta;
    std::string name;
    std::string text;
    bool ok = true;

    // Which tool call of the response this is, so a display can match a finished
    // call against the fragments it already showed. -1 for everything else,
    // including a call the agent made on its own behalf rather than the model's.
    int index = -1;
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
