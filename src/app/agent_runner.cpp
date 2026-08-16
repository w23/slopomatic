#include "app/agent_runner.hpp"

#include <utility>

#include "agent/http.hpp"
#include "agent/loop.hpp"
#include "util/log.hpp"

namespace slop {
namespace {

Result<AgentOptions> options_from(const Config& config) {
    if (config.api.url.empty())
        return fail("no API endpoint: set SLOPOMATIC_API_URL (or OPENAI_BASE_URL)");
    if (config.api.model.empty())
        return fail("no model: set SLOPOMATIC_MODEL (or OPENAI_MODEL)");

    // Checked here rather than at the first request: a typo in --params should
    // stop the program, not appear as an API error ten seconds into a session.
    for (const auto& params : config.request_params)
        if (auto usable = check_request_params(params); !usable)
            return std::unexpected(usable.error());

    AgentOptions options;
    options.base_url = config.api.url;
    options.api_key = config.api.key;
    options.model = config.api.model;
    options.vision = config.vision;
    options.allow_write = config.allow_write;
    options.request_params = config.request_params;
    options.max_retries = config.retries;
    options.max_iterations = config.max_iterations;
    options.max_edits_between_compiles = config.max_edits_between_compiles;
    options.max_edit_lines_between_compiles = config.max_edit_lines_between_compiles;
    options.max_edit_size = config.max_edit_size;
    options.strict = config.strict;
    options.max_line_length = config.max_line_length;
    options.drop_old_screenshots = config.drop_old_screenshots;
    options.stall_timeout_seconds = config.stall_timeout_seconds;
    options.connect_timeout_seconds = config.connect_timeout_seconds;
    options.max_thinking_seconds = config.max_thinking_seconds;
    return options;
}

}  // namespace

Status check_api_config(const Config& config) {
    auto options = options_from(config);
    if (!options) return std::unexpected(options.error());
    return {};
}

Status run_agent_session(const Config& config, ShaderStore& store, RenderControl& render,
                         AgentObserver& observer, const CancelToken& cancel,
                         const PromptSource& next_prompt) {
    auto options = options_from(config);
    if (!options) {
        // Answer each prompt with the same complaint rather than returning
        // straight away: an interactive caller waits for a TurnEnd per prompt,
        // and would otherwise sit showing "working" forever.
        while (next_prompt()) {
            observer.post({AgentEvent::Kind::Error, {}, options.error().message});
            observer.post({AgentEvent::Kind::TurnEnd, {}, {}});
        }
        return std::unexpected(options.error());
    }

    log::info("model {} at {}{}{}", options->model, options->base_url,
              options->vision ? "" : " (vision off)", options->strict ? " (strict)" : "");

    CurlTransport transport(&cancel);
    Agent agent(std::move(*options), store, render, observer, transport, &cancel);

    Status last;
    for (;;) {
        auto prompt = next_prompt();
        if (!prompt) break;
        if (prompt->empty()) continue;

        last = agent.run_turn(std::move(*prompt));
        if (!last) {
            if (last.error().message == Agent::kCancelled) break;
            // Report and keep the session alive: the next prompt starts a new
            // request, which is the whole recovery story for now.
            observer.post({AgentEvent::Kind::Error, {}, last.error().message});
        }
    }
    return last;
}

Status run_single_prompt(const Config& config, ShaderStore& store, RenderControl& render,
                         AgentObserver& observer, const CancelToken& cancel) {
    if (!config.prompt) return fail("no prompt given");

    bool sent = false;
    return run_agent_session(config, store, render, observer, cancel,
                             [&]() -> std::optional<std::string> {
                                 if (sent) return std::nullopt;
                                 sent = true;
                                 return *config.prompt;
                             });
}

}  // namespace slop
