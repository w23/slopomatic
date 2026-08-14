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
};

// Streams assistant text to stderr as it arrives, and logs tool activity.
class StderrObserver : public AgentObserver {
public:
    void on_assistant_delta(std::string_view text) override;
    void on_tool_call(std::string_view name, std::string_view arguments_json) override;
    void on_tool_result(std::string_view name, bool ok, std::string_view summary) override;
    void on_error(std::string_view message) override;
    void on_turn_end() override;

private:
    void end_line();

    bool mid_line_ = false;
};

}  // namespace slop
