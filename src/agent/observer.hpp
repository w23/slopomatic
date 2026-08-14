#pragma once

#include <string_view>

namespace slop {

// The seam phase 3 plugs into: StderrObserver now, an overlay implementation
// later, with nothing else changing.
struct AgentObserver {
    virtual ~AgentObserver() = default;

    virtual void on_assistant_delta(std::string_view /*text*/) {}
    virtual void on_tool_call(std::string_view /*name*/, std::string_view /*arguments_json*/) {}
    virtual void on_tool_result(std::string_view /*name*/, bool /*ok*/, std::string_view /*summary*/) {}
    virtual void on_error(std::string_view /*message*/) {}
    virtual void on_turn_end() {}

    // The retry budget for one request ran out. Returning true grants a fresh
    // budget and the turn continues exactly where it was -- a failed request
    // leaves the history untouched, so nothing is lost by asking. Returning
    // false ends the turn with an error.
    //
    // Called on the agent thread, and allowed to block: phase 3 will answer it
    // with a dialog, and until then StderrObserver asks on the terminal.
    virtual bool on_retry_exhausted(std::string_view /*reason*/, int /*attempts*/) { return false; }
};

// Streams assistant text to stderr as it arrives, and logs tool activity.
class StderrObserver : public AgentObserver {
public:
    void on_assistant_delta(std::string_view text) override;
    void on_tool_call(std::string_view name, std::string_view arguments_json) override;
    void on_tool_result(std::string_view name, bool ok, std::string_view summary) override;
    void on_error(std::string_view message) override;
    void on_turn_end() override;

    // Asks on the terminal when stdin is one. In a pipe or a CI job there is
    // nobody to ask, so it declines and the run fails instead of hanging.
    bool on_retry_exhausted(std::string_view reason, int attempts) override;

private:
    void end_line();

    bool mid_line_ = false;
};

}  // namespace slop
