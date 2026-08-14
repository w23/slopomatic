#pragma once

#include "agent/event.hpp"

namespace slop {

// Renders agent events. Always called on the render thread, which is what makes
// it safe to implement this against the overlay's UI state.
struct AgentEventSink {
    virtual ~AgentEventSink() = default;
    virtual void render(const AgentEvent& event) = 0;
};

// Feeds two sinks from one stream, so the windowed binary can keep a complete
// log on stderr while the overlay shows whatever it currently wants to.
class TeeSink : public AgentEventSink {
public:
    TeeSink(AgentEventSink& first, AgentEventSink& second) : first_(first), second_(second) {}

    void render(const AgentEvent& event) override {
        first_.render(event);
        second_.render(event);
    }

private:
    AgentEventSink& first_;
    AgentEventSink& second_;
};

}  // namespace slop
