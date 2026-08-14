#pragma once

#include "agent/observer.hpp"
#include "agent/render_control.hpp"
#include "config.hpp"
#include "shader/store.hpp"
#include "util/error.hpp"

namespace slop {

// Runs one --prompt to completion on the calling thread, which must not be the
// render thread. Both binaries call this from a worker.
Status run_single_prompt(const Config& config, ShaderStore& store, RenderControl& render,
                         AgentObserver& observer);

}  // namespace slop
