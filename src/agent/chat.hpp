#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "util/error.hpp"

// Wire format: the maximally compatible /chat/completions flavour with native
// tools / tool_calls. JSON stays out of this header so that nlohmann remains a
// private dependency of slop_agent.
namespace slop {

enum class Role { System, User, Assistant, Tool };

struct ToolCall {
    std::string id;
    std::string name;
    std::string arguments;  // raw JSON text, as the model emitted it
};

struct Message {
    Role role = Role::User;
    std::string text;
    std::vector<ToolCall> tool_calls;  // assistant turns only
    std::string tool_call_id;          // Role::Tool only

    // Base64 PNG carried on a *user* message: the API has nowhere to put an
    // image on a tool result. Stripped once the turn ends -- screenshots are
    // ephemeral.
    std::string image_png_base64;
};

struct ToolSpec {
    std::string name;
    std::string description;
    std::string parameters_json;  // JSON Schema object
};

// `extra` holds JSON object texts merged over the finished request body in
// order, so a later one wins and nothing is protected: temperature, a
// provider's thinking controls, or `messages` itself. Top-level keys are
// replaced whole rather than merged into.
std::string build_request_json(const std::string& model, const std::vector<Message>& messages,
                               const std::vector<ToolSpec>& tools,
                               const std::vector<std::string>& extra = {});

// Whether one such text is usable, so a typo is caught at startup rather than
// on the first request. Keeps JSON out of the header, which is the point of
// asking here rather than parsing at the call site.
Status check_request_params(std::string_view json_text);

struct Reply {
    std::string text;
    std::string reasoning;  // display only; never sent back to the model
    std::vector<ToolCall> tool_calls;
    std::string finish_reason;
};

// Accumulates streamed chunks. Tool calls arrive as index-keyed fragments whose
// `arguments` are split across chunks, so they have to be stitched back together.
class StreamParser {
public:
    using TextDelta = std::function<void(std::string_view)>;

    // A tool call as it is being typed: the wire's index for the call, its name,
    // and the piece of `arguments` that just arrived. Nothing is reported until
    // the name is known -- a fragment of arguments with no idea which tool they
    // belong to is nothing a display can use -- so the first notification for a
    // call carries whatever arguments had already accumulated, and may be empty
    // when the name arrived on its own. Fragments split wherever the server felt
    // like it: mid-token, mid-escape, mid-character.
    using ToolDelta =
        std::function<void(size_t index, std::string_view name, std::string_view fragment)>;

    // Reasoning arrives under `reasoning_content` (llama.cpp, DeepSeek) or
    // `reasoning` (OpenRouter and friends); both are accepted. It is surfaced
    // for display and deliberately not kept in the history.
    explicit StreamParser(TextDelta on_text_delta, TextDelta on_reasoning_delta = {},
                          ToolDelta on_tool_delta = {});

    // One SSE `data:` payload. Returns an error if the chunk carried an API
    // error object rather than a completion.
    Status feed(std::string_view payload);

    bool done() const { return done_; }

    // True once anything but thinking has arrived -- a word of the answer, or
    // the first fragment of a tool call. Past this point the model is no longer
    // deliberating, which is what a thinking budget is about.
    bool answering() const { return !reply_.text.empty() || !partial_.empty(); }

    Reply take();

private:
    TextDelta on_text_delta_;
    TextDelta on_reasoning_delta_;
    ToolDelta on_tool_delta_;
    Reply reply_;
    std::vector<ToolCall> partial_;  // indexed by the wire's tool_call index
    std::vector<char> announced_;    // ...and whether its name has been reported
    bool done_ = false;
};

// Fallback for endpoints that ignore stream:true and answer with one JSON body.
Result<Reply> parse_non_streaming(std::string_view body);

}  // namespace slop
