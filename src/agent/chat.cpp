#include "agent/chat.hpp"

#include <nlohmann/json.hpp>

#include <utility>

namespace slop {
namespace {

using json = nlohmann::json;

const char* role_name(Role role) {
    switch (role) {
        case Role::System: return "system";
        case Role::User: return "user";
        case Role::Assistant: return "assistant";
        case Role::Tool: return "tool";
    }
    return "user";
}

json encode_message(const Message& message) {
    json out;
    out["role"] = role_name(message.role);

    if (message.role == Role::Tool) {
        out["tool_call_id"] = message.tool_call_id;
        out["content"] = message.text;
        return out;
    }

    if (!message.image_png_base64.empty()) {
        // Multimodal content parts; only user messages may carry them.
        json parts = json::array();
        if (!message.text.empty()) parts.push_back({{"type", "text"}, {"text", message.text}});
        parts.push_back({{"type", "image_url"},
                         {"image_url",
                          {{"url", "data:image/png;base64," + message.image_png_base64}}}});
        out["content"] = std::move(parts);
    } else {
        out["content"] = message.text;
    }

    if (!message.tool_calls.empty()) {
        json calls = json::array();
        for (const auto& call : message.tool_calls)
            calls.push_back({{"id", call.id},
                             {"type", "function"},
                             {"function", {{"name", call.name}, {"arguments", call.arguments}}}});
        out["tool_calls"] = std::move(calls);
        // Some servers reject a null content alongside tool_calls.
        if (message.text.empty()) out["content"] = "";
    }
    return out;
}

// Where a `message` or `delta` object is unpacked to: the reply being built,
// plus the callbacks that let a caller watch it arrive. The callbacks are all
// absent on the non-streaming path, where there is nothing to watch.
struct Absorber {
    Reply& reply;
    std::vector<ToolCall>& partial;
    std::vector<char>* announced = nullptr;  // per call: its name has been reported
    const StreamParser::TextDelta* on_text = nullptr;
    const StreamParser::TextDelta* on_reasoning = nullptr;
    const StreamParser::ToolDelta* on_tool = nullptr;
};

// Appends one string-valued field, if present and non-empty, notifying as it goes.
void absorb_text(const json& source, const char* key, std::string& into,
                 const StreamParser::TextDelta* on_delta) {
    auto found = source.find(key);
    if (found == source.end() || !found->is_string()) return;

    const auto& text = found->get_ref<const std::string&>();
    if (text.empty()) return;

    into += text;
    if (on_delta != nullptr && *on_delta) (*on_delta)(text);
}

// Reports the piece of one tool call that has just arrived. A call is held back
// until its name is known, and then announced with everything accumulated so
// far: see StreamParser::ToolDelta.
void notify_tool(Absorber& into, size_t index, const ToolCall& call, size_t arguments_before) {
    if (into.on_tool == nullptr || !*into.on_tool || into.announced == nullptr) return;
    if (call.name.empty()) return;

    if (into.announced->size() <= index) into.announced->resize(index + 1, 0);
    if ((*into.announced)[index] == 0) {
        (*into.announced)[index] = 1;
        (*into.on_tool)(index, call.name, call.arguments);
        return;
    }

    const std::string_view fragment = std::string_view(call.arguments).substr(arguments_before);
    if (fragment.empty()) return;  // a chunk that only repeated the id
    (*into.on_tool)(index, call.name, fragment);
}

// Pulls text, reasoning and tool calls out of a `message` or `delta` object.
void absorb(const json& source, Absorber into) {
    absorb_text(source, "content", into.reply.text, into.on_text);

    // Two spellings in the wild; a server sends one or the other, never both.
    absorb_text(source, "reasoning_content", into.reply.reasoning, into.on_reasoning);
    absorb_text(source, "reasoning", into.reply.reasoning, into.on_reasoning);

    auto calls = source.find("tool_calls");
    if (calls == source.end() || !calls->is_array()) return;

    for (const auto& call : *calls) {
        // Streamed fragments carry an index; complete messages may not.
        const size_t index = call.value("index", into.partial.size());
        if (into.partial.size() <= index) into.partial.resize(index + 1);
        ToolCall& target = into.partial[index];
        const size_t arguments_before = target.arguments.size();

        if (auto id = call.find("id"); id != call.end() && id->is_string())
            target.id = id->get<std::string>();

        auto function = call.find("function");
        if (function == call.end()) continue;
        if (auto name = function->find("name");
            name != function->end() && name->is_string() && !name->get<std::string>().empty())
            target.name = name->get<std::string>();
        if (auto args = function->find("arguments");
            args != function->end() && args->is_string())
            target.arguments += args->get_ref<const std::string&>();

        notify_tool(into, index, target, arguments_before);
    }
}

Result<json> parse_json(std::string_view text) {
    auto parsed = json::parse(text, nullptr, false);
    if (parsed.is_discarded()) return fail("malformed JSON from the API: {}", text.substr(0, 200));
    return parsed;
}

// Both streaming and non-streaming bodies can carry this instead of a completion.
Status check_api_error(const json& document) {
    auto error = document.find("error");
    if (error == document.end()) return {};
    if (error->is_string()) return fail("API error: {}", error->get<std::string>());
    if (error->is_object()) {
        const auto message = error->value("message", std::string("unspecified"));
        const auto type = error->value("type", std::string());
        return fail("API error{}{}: {}", type.empty() ? "" : " ", type, message);
    }
    return fail("API error: {}", error->dump().substr(0, 200));
}

}  // namespace

Status check_request_params(std::string_view json_text) {
    auto parsed = json::parse(json_text, nullptr, false);
    if (parsed.is_discarded())
        return fail("request parameters are not valid JSON: {}", json_text.substr(0, 200));
    if (!parsed.is_object())
        return fail("request parameters must be a JSON object, e.g. {{\"temperature\":0.7}}");
    return {};
}

std::string build_request_json(const std::string& model, const std::vector<Message>& messages,
                               const std::vector<ToolSpec>& tools,
                               const std::vector<std::string>& extra) {
    json request;
    request["model"] = model;
    request["stream"] = true;

    json encoded = json::array();
    for (const auto& message : messages) encoded.push_back(encode_message(message));
    request["messages"] = std::move(encoded);

    if (!tools.empty()) {
        json specs = json::array();
        for (const auto& tool : tools) {
            auto parameters = json::parse(tool.parameters_json, nullptr, false);
            if (parameters.is_discarded()) parameters = json::object();
            specs.push_back({{"type", "function"},
                             {"function",
                              {{"name", tool.name},
                               {"description", tool.description},
                               {"parameters", std::move(parameters)}}}});
        }
        request["tools"] = std::move(specs);
        request["tool_choice"] = "auto";
    }

    // Last, and over the top of everything: the caller asked for these fields
    // by name, and second-guessing which of them are ours to keep would only
    // stand between a user and an endpoint they know better than we do.
    for (const auto& text : extra) {
        auto parsed = json::parse(text, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object()) continue;  // checked at startup
        for (const auto& field : parsed.items()) request[field.key()] = field.value();
    }

    return request.dump();
}

StreamParser::StreamParser(TextDelta on_text_delta, TextDelta on_reasoning_delta,
                           ToolDelta on_tool_delta)
    : on_text_delta_(std::move(on_text_delta)),
      on_reasoning_delta_(std::move(on_reasoning_delta)),
      on_tool_delta_(std::move(on_tool_delta)) {}

Status StreamParser::feed(std::string_view payload) {
    if (payload == "[DONE]") {
        done_ = true;
        return {};
    }

    auto document = parse_json(payload);
    if (!document) return std::unexpected(document.error());
    if (auto status = check_api_error(*document); !status) return status;

    auto choices = document->find("choices");
    if (choices == document->end() || !choices->is_array() || choices->empty()) return {};

    const auto& choice = choices->front();
    if (auto delta = choice.find("delta"); delta != choice.end())
        absorb(*delta, Absorber{reply_, partial_, &announced_, &on_text_delta_,
                                &on_reasoning_delta_, &on_tool_delta_});

    if (auto reason = choice.find("finish_reason");
        reason != choice.end() && reason->is_string())
        reply_.finish_reason = reason->get<std::string>();

    return {};
}

Reply StreamParser::take() {
    for (auto& call : partial_)
        if (!call.name.empty()) reply_.tool_calls.push_back(std::move(call));
    partial_.clear();
    announced_.clear();
    return std::move(reply_);
}

Result<Reply> parse_non_streaming(std::string_view body) {
    auto document = parse_json(body);
    if (!document) return std::unexpected(document.error());
    if (auto status = check_api_error(*document); !status)
        return std::unexpected(status.error());

    auto choices = document->find("choices");
    if (choices == document->end() || !choices->is_array() || choices->empty())
        return fail("response has no choices: {}", body.substr(0, 200));

    const auto& choice = choices->front();
    auto message = choice.find("message");
    if (message == choice.end()) return fail("response choice has no message");

    Reply reply;
    std::vector<ToolCall> partial;
    absorb(*message, Absorber{reply, partial});
    for (auto& call : partial)
        if (!call.name.empty()) reply.tool_calls.push_back(std::move(call));

    if (auto reason = choice.find("finish_reason"); reason != choice.end() && reason->is_string())
        reply.finish_reason = reason->get<std::string>();
    return reply;
}

}  // namespace slop
