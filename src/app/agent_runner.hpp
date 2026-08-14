#pragma once

#include <functional>
#include <optional>
#include <string>

#include "agent/event.hpp"
#include "agent/render_control.hpp"
#include "config.hpp"
#include "shader/store.hpp"
#include "util/cancel.hpp"
#include "util/error.hpp"

namespace slop {

// True when the environment holds enough to talk to a model at all. Callers
// check this up front so a misconfiguration is visible before the first prompt.
Status check_api_config(const Config& config);

// Blocks until the next user message; nullopt ends the session.
using PromptSource = std::function<std::optional<std::string>()>;

// Runs turns until the source dries up, on the calling thread, which must not
// be the render thread. One Agent for the whole session, so the chat history
// spans every turn.
//
// A failed turn is reported as an error event and does not end the session --
// the next prompt simply starts a fresh request. The returned Status is the
// last turn's, which is what headslop's exit code is built from.
//
// Setting `cancel` stops everything, including an HTTP request in flight, and
// makes this return a failure reading exactly Agent::kCancelled.
Status run_agent_session(const Config& config, ShaderStore& store, RenderControl& render,
                         AgentObserver& observer, const CancelToken& cancel,
                         const PromptSource& next_prompt);

// Convenience for a single --prompt with no interactive loop.
Status run_single_prompt(const Config& config, ShaderStore& store, RenderControl& render,
                         AgentObserver& observer, const CancelToken& cancel);

}  // namespace slop
