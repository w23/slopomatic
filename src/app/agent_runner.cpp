#include "app/agent_runner.hpp"

#include "agent/http.hpp"
#include "agent/loop.hpp"
#include "util/log.hpp"

namespace slop {

Status run_single_prompt(const Config& config, ShaderStore& store, RenderControl& render,
                         AgentObserver& observer, const CancelToken& cancel) {
    if (!config.prompt) return fail("no prompt given");
    if (config.api.url.empty())
        return fail("no API endpoint: set SLOPOMATIC_API_URL (or OPENAI_BASE_URL)");
    if (config.api.model.empty())
        return fail("no model: set SLOPOMATIC_MODEL (or OPENAI_MODEL)");

    AgentOptions options;
    options.base_url = config.api.url;
    options.api_key = config.api.key;
    options.model = config.api.model;
    options.vision = config.vision;
    options.max_retries = config.retries;

    log::info("model {} at {}{}", options.model, options.base_url,
              options.vision ? "" : " (vision off)");

    CurlTransport transport(&cancel);
    Agent agent(std::move(options), store, render, observer, transport, &cancel);
    return agent.run_turn(*config.prompt);
}

}  // namespace slop
