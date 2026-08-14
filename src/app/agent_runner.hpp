#pragma once

#include "agent/event.hpp"
#include "agent/render_control.hpp"
#include "config.hpp"
#include "shader/store.hpp"
#include "util/cancel.hpp"
#include "util/error.hpp"

namespace slop {

// Runs one --prompt to completion on the calling thread, which must not be the
// render thread. Both binaries call this from a worker.
//
// Setting `cancel` stops the turn, including any HTTP request in flight, and
// makes this return a failure reading exactly Agent::kCancelled.
Status run_single_prompt(const Config& config, ShaderStore& store, RenderControl& render,
                         AgentObserver& observer, const CancelToken& cancel);

}  // namespace slop
