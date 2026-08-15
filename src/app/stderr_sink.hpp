#pragma once

#include <string_view>
#include <vector>

#include "app/event_sink.hpp"
#include "util/cancel.hpp"

namespace slop {

// Phase-2 presentation: assistant text streams to stderr as it arrives, tool
// activity is logged. Runs on the render thread, like every sink.
class StderrSink : public AgentEventSink {
public:
    void render(const AgentEvent& event) override;

private:
    // Ends whatever line is open, tool-call echo included.
    void end_line();

    bool mid_line_ = false;
    bool reasoning_ = false;  // currently inside a run of thinking
    int echoing_ = -1;        // the tool call whose arguments are being echoed
    std::vector<int> echoed_;  // calls shown while they streamed, awaiting their
                               // finished form -- at most a handful, so a vector
};

// Answers the retry question on the terminal. Runs on the *agent* thread, so a
// question left on screen never stalls rendering. Declines without asking when
// stdin is not a tty -- in a pipe or a CI job there is nobody to answer, and a
// blocked read there would hang the run.
bool ask_retry_on_terminal(const CancelToken& cancel, std::string_view reason, int attempts);

}  // namespace slop
