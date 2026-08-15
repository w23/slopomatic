#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

#include "agent/chat.hpp"

using namespace slop;
using json = nlohmann::json;

namespace {

std::string chunk(const json& delta, const char* finish = nullptr) {
    json choice{{"index", 0}, {"delta", delta}};
    choice["finish_reason"] = finish ? json(finish) : json(nullptr);
    return json{{"choices", json::array({choice})}}.dump();
}

}  // namespace

TEST_CASE("extra request parameters are merged in, and may replace anything") {
    std::vector<Message> history{{Role::User, "hi", {}, {}, {}}};
    std::vector<ToolSpec> tools{
        {"compile", "compile it", R"({"type":"object","properties":{},"required":[]})"}};

    SUBCASE("fields this tool has no opinion about") {
        const auto request = json::parse(build_request_json(
            "m1", history, tools, {R"({"temperature":0.7,"reasoning":{"effort":"high"}})"}));
        CHECK(request["temperature"] == 0.7);
        CHECK(request["reasoning"]["effort"] == "high");
        CHECK(request["model"] == "m1");  // everything else is untouched
        CHECK(request["messages"].size() == 1);
    }

    SUBCASE("later ones win, and top-level keys are replaced whole") {
        const auto request = json::parse(
            build_request_json("m1", history, tools,
                               {R"({"reasoning":{"effort":"high","exclude":true}})",
                                R"({"reasoning":{"effort":"low"}})"}));
        CHECK(request["reasoning"]["effort"] == "low");
        CHECK_FALSE(request["reasoning"].contains("exclude"));  // replaced, not merged
    }

    SUBCASE("nothing is protected, including what the agent set itself") {
        const auto request = json::parse(build_request_json(
            "m1", history, tools, {R"({"model":"other","stream":false,"tools":[]})"}));
        CHECK(request["model"] == "other");
        CHECK(request["stream"] == false);
        CHECK(request["tools"].empty());
    }
}

TEST_CASE("check_request_params refuses what would only fail later") {
    CHECK(check_request_params(R"({"temperature":0.7})").has_value());
    CHECK(check_request_params("{}").has_value());

    CHECK_FALSE(check_request_params("{not json").has_value());
    CHECK_FALSE(check_request_params("[1,2]").has_value());   // an array is not a body
    CHECK_FALSE(check_request_params("\"text\"").has_value());
    CHECK_FALSE(check_request_params("").has_value());
}

TEST_CASE("build_request_json produces the expected wire shape") {
    std::vector<Message> history{
        {Role::System, "be brief", {}, {}, {}},
        {Role::User, "make it red", {}, {}, {}},
    };
    std::vector<ToolSpec> tools{
        {"compile", "compile it", R"({"type":"object","properties":{},"required":[]})"}};

    const auto request = json::parse(build_request_json("m1", history, tools));

    CHECK(request["model"] == "m1");
    CHECK(request["stream"] == true);
    CHECK(request["tool_choice"] == "auto");
    REQUIRE(request["messages"].size() == 2);
    CHECK(request["messages"][0]["role"] == "system");
    CHECK(request["messages"][1]["content"] == "make it red");
    REQUIRE(request["tools"].size() == 1);
    CHECK(request["tools"][0]["type"] == "function");
    CHECK(request["tools"][0]["function"]["name"] == "compile");
    // The schema must be embedded as an object, not as a string.
    CHECK(request["tools"][0]["function"]["parameters"].is_object());
}

TEST_CASE("tool calls and tool results serialise the way the API expects") {
    std::vector<Message> history{
        {Role::Assistant, "", {{"call_1", "edit", R"({"old_string":"a"})"}}, {}, {}},
        {Role::Tool, "replaced 1", {}, "call_1", {}},
    };
    const auto request = json::parse(build_request_json("m", history, {}));

    const auto& assistant = request["messages"][0];
    REQUIRE(assistant["tool_calls"].size() == 1);
    CHECK(assistant["tool_calls"][0]["id"] == "call_1");
    CHECK(assistant["tool_calls"][0]["function"]["name"] == "edit");
    // Arguments travel as a JSON *string*, not as a nested object.
    CHECK(assistant["tool_calls"][0]["function"]["arguments"].is_string());
    // Some servers reject a null content next to tool_calls.
    CHECK(assistant["content"].is_string());

    const auto& tool = request["messages"][1];
    CHECK(tool["role"] == "tool");
    CHECK(tool["tool_call_id"] == "call_1");
    CHECK(tool["content"] == "replaced 1");

    // No tools advertised means the key is absent entirely.
    CHECK(request.find("tools") == request.end());
}

TEST_CASE("an image rides on a user message as content parts") {
    std::vector<Message> history{{Role::User, "have a look", {}, {}, "QUJD"}};
    const auto request = json::parse(build_request_json("m", history, {}));

    const auto& content = request["messages"][0]["content"];
    REQUIRE(content.is_array());
    REQUIRE(content.size() == 2);
    CHECK(content[0]["type"] == "text");
    CHECK(content[1]["type"] == "image_url");
    CHECK(content[1]["image_url"]["url"] == "data:image/png;base64,QUJD");
}

TEST_CASE("StreamParser accumulates text and reports finish_reason") {
    std::string streamed;
    StreamParser parser([&](std::string_view delta) { streamed += delta; });

    REQUIRE(parser.feed(chunk({{"role", "assistant"}, {"content", "Hel"}})).has_value());
    REQUIRE(parser.feed(chunk({{"content", "lo"}}, "stop")).has_value());
    REQUIRE(parser.feed("[DONE]").has_value());

    CHECK(parser.done());
    const Reply reply = parser.take();
    CHECK(reply.text == "Hello");
    CHECK(streamed == "Hello");
    CHECK(reply.finish_reason == "stop");
    CHECK(reply.tool_calls.empty());
}

TEST_CASE("StreamParser stitches tool call arguments split across chunks") {
    StreamParser parser([](std::string_view) {});

    parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                    {"id", "call_a"},
                                                    {"type", "function"},
                                                    {"function", {{"name", "edit"}, {"arguments", ""}}}}})}}));
    parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                    {"function", {{"arguments", R"({"old_st)"}}}}})}}));
    parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                    {"function", {{"arguments", R"(ring":"a"})"}}}}})}}));
    parser.feed(chunk({}, "tool_calls"));

    const Reply reply = parser.take();
    REQUIRE(reply.tool_calls.size() == 1);
    CHECK(reply.tool_calls[0].id == "call_a");
    CHECK(reply.tool_calls[0].name == "edit");
    CHECK(reply.tool_calls[0].arguments == R"({"old_string":"a"})");
    CHECK(reply.finish_reason == "tool_calls");
}

TEST_CASE("StreamParser reports tool call fragments as they arrive") {
    struct Fragment {
        size_t index;
        std::string name;
        std::string text;
    };
    std::vector<Fragment> seen;
    StreamParser parser([](std::string_view) {}, {},
                        [&](size_t index, std::string_view name, std::string_view fragment) {
                            seen.push_back({index, std::string(name), std::string(fragment)});
                        });

    SUBCASE("the name comes first, and then the arguments piece by piece") {
        parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                        {"id", "call_a"},
                                                        {"function", {{"name", "edit"}}}}})}}));
        parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                        {"function", {{"arguments", R"({"old_st)"}}}}})}}));
        parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                        {"function", {{"arguments", R"(ring":"a"})"}}}}})}}));

        REQUIRE(seen.size() == 3);
        // The first says only "it is calling edit", which is the moment a
        // display has been waiting for.
        CHECK(seen[0].name == "edit");
        CHECK(seen[0].text.empty());
        CHECK(seen[1].text == R"({"old_st)");
        CHECK(seen[2].text == R"(ring":"a"})");
    }

    SUBCASE("arguments that arrive before the name are held until it does") {
        parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                        {"function", {{"arguments", R"({"a")"}}}}})}}));
        CHECK(seen.empty());  // nothing a display could label

        parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                        {"function", {{"name", "read"},
                                                                      {"arguments", ":1}"}}}}})}}));
        REQUIRE(seen.size() == 1);
        CHECK(seen[0].name == "read");
        CHECK(seen[0].text == R"({"a":1})");  // everything so far, in one go
    }

    SUBCASE("a chunk repeating only the id says nothing") {
        parser.feed(chunk({{"tool_calls", json::array({{{"index", 0},
                                                        {"function", {{"name", "compile"},
                                                                      {"arguments", "{}"}}}}})}}));
        parser.feed(chunk({{"tool_calls", json::array({{{"index", 0}, {"id", "call_b"}}})}}));
        CHECK(seen.size() == 1);
    }

    SUBCASE("parallel calls stay apart") {
        parser.feed(chunk({{"tool_calls", json::array({
            {{"index", 0}, {"function", {{"name", "read"}, {"arguments", "{}"}}}},
            {{"index", 1}, {"function", {{"name", "compile"}, {"arguments", "{"}}}}})}}));
        parser.feed(chunk({{"tool_calls", json::array({
            {{"index", 1}, {"function", {{"arguments", "}"}}}}})}}));

        REQUIRE(seen.size() == 3);
        CHECK(seen[0].index == 0);
        CHECK(seen[1].index == 1);
        CHECK(seen[2].index == 1);
        CHECK(seen[2].text == "}");
    }
}

TEST_CASE("a whole reply in one body reports no fragments") {
    // The non-streaming fallback has nothing to watch: the display has to cope
    // with a tool call that appears finished, with nothing before it.
    const std::string body =
        json{{"choices",
              json::array({{{"index", 0},
                            {"finish_reason", "tool_calls"},
                            {"message",
                             {{"role", "assistant"},
                              {"content", nullptr},
                              {"tool_calls",
                               json::array({{{"id", "c1"},
                                             {"type", "function"},
                                             {"function", {{"name", "compile"},
                                                           {"arguments", "{}"}}}}})}}}}})}}
            .dump();

    const auto reply = parse_non_streaming(body);
    REQUIRE(reply.has_value());
    REQUIRE(reply->tool_calls.size() == 1);
    CHECK(reply->tool_calls[0].name == "compile");
}

TEST_CASE("StreamParser keeps parallel tool calls apart by index") {
    StreamParser parser([](std::string_view) {});
    parser.feed(chunk({{"tool_calls", json::array({
        {{"index", 0}, {"id", "a"}, {"function", {{"name", "read"}, {"arguments", "{}"}}}},
        {{"index", 1}, {"id", "b"}, {"function", {{"name", "compile"}, {"arguments", "{"}}}}})}}));
    parser.feed(chunk({{"tool_calls", json::array({
        {{"index", 1}, {"function", {{"arguments", "}"}}}}})}}));

    const Reply reply = parser.take();
    REQUIRE(reply.tool_calls.size() == 2);
    CHECK(reply.tool_calls[0].name == "read");
    CHECK(reply.tool_calls[1].name == "compile");
    CHECK(reply.tool_calls[1].arguments == "{}");
}

TEST_CASE("StreamParser surfaces an API error object as a failure") {
    StreamParser parser([](std::string_view) {});
    const auto status =
        parser.feed(R"({"error":{"message":"context length exceeded","type":"invalid_request"}})");
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().message.find("context length exceeded") != std::string::npos);
}

TEST_CASE("StreamParser rejects malformed JSON instead of ignoring it") {
    StreamParser parser([](std::string_view) {});
    CHECK_FALSE(parser.feed("{not json").has_value());
}

TEST_CASE("StreamParser tolerates chunks with no choices") {
    StreamParser parser([](std::string_view) {});
    CHECK(parser.feed(R"({"choices":[]})").has_value());
    CHECK(parser.feed(R"({"id":"x","object":"chat.completion.chunk"})").has_value());
}

TEST_CASE("parse_non_streaming reads a whole-body response") {
    const std::string body = json{{"choices", json::array({{
        {"index", 0},
        {"finish_reason", "tool_calls"},
        {"message", {{"role", "assistant"},
                     {"content", "on it"},
                     {"tool_calls", json::array({{{"id", "c1"},
                                                  {"type", "function"},
                                                  {"function", {{"name", "compile"},
                                                                {"arguments", "{}"}}}}})}}}}})}}
                                 .dump();

    auto reply = parse_non_streaming(body);
    REQUIRE(reply.has_value());
    CHECK(reply->text == "on it");
    CHECK(reply->finish_reason == "tool_calls");
    REQUIRE(reply->tool_calls.size() == 1);
    CHECK(reply->tool_calls[0].name == "compile");
}

TEST_CASE("parse_non_streaming reports errors rather than returning an empty reply") {
    CHECK_FALSE(parse_non_streaming(R"({"error":{"message":"nope"}})").has_value());
    CHECK_FALSE(parse_non_streaming(R"({"choices":[]})").has_value());
    CHECK_FALSE(parse_non_streaming("garbage").has_value());
}

TEST_CASE("reasoning is captured under either spelling and kept out of the reply text") {
    SUBCASE("reasoning_content, as llama.cpp and DeepSeek emit it") {
        std::string thoughts;
        StreamParser parser([](std::string_view) {},
                            [&](std::string_view delta) { thoughts += delta; });
        parser.feed(chunk({{"reasoning_content", "first I "}}));
        parser.feed(chunk({{"reasoning_content", "consider"}}));
        parser.feed(chunk({{"content", "the answer"}}, "stop"));

        const Reply reply = parser.take();
        CHECK(reply.reasoning == "first I consider");
        CHECK(thoughts == "first I consider");
        CHECK(reply.text == "the answer");  // thinking never leaks into the text
    }

    SUBCASE("reasoning, as OpenRouter emits it") {
        StreamParser parser([](std::string_view) {});
        parser.feed(chunk({{"reasoning", "hmm"}}));
        CHECK(parser.take().reasoning == "hmm");
    }

    SUBCASE("a non-streaming body carries it too") {
        const std::string body =
            json{{"choices", json::array({{{"index", 0},
                                           {"finish_reason", "stop"},
                                           {"message", {{"role", "assistant"},
                                                        {"reasoning_content", "pondering"},
                                                        {"content", "done"}}}}})}}
                .dump();
        auto reply = parse_non_streaming(body);
        REQUIRE(reply.has_value());
        CHECK(reply->reasoning == "pondering");
        CHECK(reply->text == "done");
    }
}

TEST_CASE("reasoning is never sent back to the model") {
    // It is display-only: Message has nowhere to put it, so a round trip cannot
    // accidentally include it.
    std::vector<Message> history{{Role::Assistant, "the answer", {}, {}, {}}};
    const auto request = json::parse(build_request_json("m", history, {}));
    const std::string dumped = request.dump();
    CHECK(dumped.find("reasoning") == std::string::npos);
}
