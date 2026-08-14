#pragma once

#include "agent/event.hpp"

namespace slop {

// Renders agent events. Always called on the render thread, which is what makes
// it safe for phase 3 to implement this against the overlay's UI state.
struct AgentEventSink {
    virtual ~AgentEventSink() = default;
    virtual void render(const AgentEvent& event) = 0;
};

}  // namespace slop
