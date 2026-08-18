#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>

#include "agent/loop.hpp"
#include "app/agent_runner.hpp"
#include "fakes.hpp"
#include "support.hpp"

using namespace slop;
using json = nlohmann::json;
using slop::test::FakeRender;
using slop::test::RecordingObserver;
using slop::test::ScriptedTransport;
using Step = slop::test::ScriptedTransport::Step;
using slop::test::TempDir;

namespace {

std::string text_chunk(const std::string& content, const char* finish = "stop") {
    return json{{"choices", json::array({{{"index", 0},
                                          {"delta", {{"content", content}}},
                                          {"finish_reason", finish}}})}}
        .dump();
}

std::string call_chunk(const std::string& id, const std::string& name,
                       const std::string& arguments) {
    return json{{"choices", json::array({{{"index", 0},
                                          {"delta", {{"tool_calls", json::array({
                                              {{"index", 0},
                                               {"id", id},
                                               {"type", "function"},
                                               {"function", {{"name", name},
                                                             {"arguments", arguments}}}}})}}},
                                          {"finish_reason", "tool_calls"}}})}}
        .dump();
}

AgentOptions fast_options() {
    AgentOptions options;
    options.base_url = "http://test.invalid/v1";
    options.model = "test-model";
    options.retry_delay_seconds = 0;  // tests must not sleep
    return options;
}

// Every request body the agent sent, parsed.
std::vector<json> sent(const ScriptedTransport& transport) {
    std::vector<json> parsed;
    for (const auto& body : transport.requests) parsed.push_back(json::parse(body));
    return parsed;
}

}  // namespace

TEST_CASE("a plain answer with no tool calls ends the turn") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{Step::stream({text_chunk("nothing to do")})}};

    Agent agent(fast_options(), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hello").has_value());

    CHECK(transport.requests.size() == 1);
    CHECK(observer.text() == "nothing to do");
    CHECK(observer.count(AgentEvent::Kind::TurnEnd) == 1);
    CHECK(render.compiles == 0);

    // System prompt first, then the user message.
    const auto messages = sent(transport)[0]["messages"];
    CHECK(messages[0]["role"] == "system");
    CHECK(messages[1]["content"] == "hello");
}

TEST_CASE("the system prompt describes the run it is actually in") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());

    auto prompt_for = [&](const AgentOptions& options) {
        FakeRender render{&*store};
        RecordingObserver observer;
        ScriptedTransport transport;
        Agent agent(options, *store, render, observer, transport);
        REQUIRE_FALSE(agent.history().empty());
        CHECK(agent.history()[0].role == Role::System);
        return agent.history()[0].text;
    };

    const std::string ordinary = prompt_for(fast_options());
    CHECK(ordinary.find("make a screenshot") != std::string::npos);
    CHECK(ordinary.find("changes between two compiles") != std::string::npos);
    // The step size is stated as the number the edit tool will actually
    // enforce, so the model plans in steps that can be accepted.
    CHECK(ordinary.find("at most 20 lines") != std::string::npos);
    // The invariants a shader stops working without.
    CHECK(ordinary.find("#version 330 core") != std::string::npos);
    CHECK(ordinary.find("v4FragColor") != std::string::npos);

    SUBCASE("no vision, no instruction to look") {
        auto options = fast_options();
        options.vision = false;
        CHECK(prompt_for(options).find("screenshot") == std::string::npos);
    }

    SUBCASE("strict mode describes a loop with no compile in it") {
        auto options = fast_options();
        options.strict = true;
        const std::string prompt = prompt_for(options);
        CHECK(prompt.find("There is no compile step") != std::string::npos);
        CHECK(prompt.find("puts it on the screen before it answers you") != std::string::npos);
        // The budget sentence would be about a compile that cannot happen.
        CHECK(prompt.find("compiles the shader for you") == std::string::npos);
        CHECK(prompt.find("#version 330 core") != std::string::npos);  // the rest stands
    }

    SUBCASE("the step size follows the option, in either mode") {
        auto options = fast_options();
        options.max_edit_size = 7;
        CHECK(prompt_for(options).find("at most 7 lines") != std::string::npos);
        options.strict = true;
        CHECK(prompt_for(options).find("at most 7 lines") != std::string::npos);
    }

    SUBCASE("no size limit, no number to promise") {
        auto options = fast_options();
        options.max_edit_size = 0;
        const std::string prompt = prompt_for(options);
        CHECK(prompt.find("at most") == std::string::npos);
        // The rule the number was qualifying stands on its own.
        CHECK(prompt.find("Never rewrite a large part") != std::string::npos);
    }

    SUBCASE("no budget, no claim that there is one") {
        auto options = fast_options();
        options.max_edits_between_compiles = 0;
        options.max_edit_lines_between_compiles = 0;
        const std::string prompt = prompt_for(options);
        CHECK(prompt.find("compiles the shader for you") == std::string::npos);
        CHECK(prompt.find("Do these steps for each change") != std::string::npos);  // the rest stands
    }
}

TEST_CASE("tool calls are dispatched and their results fed back") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "colour = RED;\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    ScriptedTransport transport{{
        Step::stream({call_chunk("c1", "edit", R"({"old_string":"RED","new_string":"GREEN"})")}),
        Step::stream({call_chunk("c2", "compile", "{}")}),
        Step::stream({text_chunk("done")}),
    }};

    Agent agent(fast_options(), *store, render, observer, transport);
    REQUIRE(agent.run_turn("make it green").has_value());

    CHECK(store->source() == "colour = GREEN;\n");
    CHECK(render.compiles == 1);
    CHECK(observer.count(AgentEvent::Kind::ToolCall) == 2);
    CHECK(observer.count(AgentEvent::Kind::ToolResult) == 2);

    // The tool result must come back attached to the id the model used.
    const auto second = sent(transport)[1]["messages"];
    const auto& tool_message = second[second.size() - 1];
    CHECK(tool_message["role"] == "tool");
    CHECK(tool_message["tool_call_id"] == "c1");
}

TEST_CASE("stopping with uncompiled edits earns a synthetic user nudge") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "colour = RED;\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    ScriptedTransport transport{{
        Step::stream({call_chunk("c1", "edit", R"({"old_string":"RED","new_string":"BLUE"})")}),
        Step::stream({text_chunk("all done!")}),   // stops without compiling
        Step::stream({call_chunk("c2", "compile", "{}")}),
        Step::stream({text_chunk("now really done")}),
    }};

    Agent agent(fast_options(), *store, render, observer, transport);
    REQUIRE(agent.run_turn("make it blue").has_value());

    CHECK(render.compiles == 1);
    const auto third = sent(transport)[2]["messages"];
    const auto& nudge = third[third.size() - 1];
    CHECK(nudge["role"] == "user");  // never a fabricated assistant tool_call
    CHECK(std::string(nudge["content"]).find("not compiled it") != std::string::npos);
}

TEST_CASE("no nudge when the model made no edits") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{
        Step::stream({call_chunk("c1", "read", "{}")}),
        Step::stream({text_chunk("it is a tunnel")}),
    }};

    Agent agent(fast_options(), *store, render, observer, transport);
    REQUIRE(agent.run_turn("what is it?").has_value());
    CHECK(transport.requests.size() == 2);  // no extra round trip
}

namespace {

// The text of the last tool message in the n-th request the agent sent.
std::string last_tool_message(const ScriptedTransport& transport, size_t request) {
    const auto bodies = sent(transport);
    REQUIRE(bodies.size() > request);
    std::string found;
    for (const auto& message : bodies[request]["messages"])
        if (message["role"] == "tool") found = message["content"].get<std::string>();
    return found;
}

std::string edit_call(const char* id, const char* from, const char* to) {
    return call_chunk(id, "edit",
                      json{{"old_string", from}, {"new_string", to}}.dump());
}

}  // namespace

TEST_CASE("the edit budget says what is left of it") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "a\nb\nc\nd\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{
        Step::stream({edit_call("c1", "a", "A")}),
        Step::stream({call_chunk("c2", "compile", "{}")}),
        Step::stream({text_chunk("done")}),
    }};

    Agent agent(fast_options(), *store, render, observer, transport);
    REQUIRE(agent.run_turn("edit it").has_value());

    // Sent to the model with the edit's own result, so it can choose to
    // compile before the budget does it for it.
    const std::string reported = last_tool_message(transport, 1);
    // The defaults: 3 edits and 50 lines, one line of which this edit spent.
    CHECK(reported.find("2 more edit(s)") != std::string::npos);
    CHECK(reported.find("49 more changed line(s)") != std::string::npos);
    CHECK(render.compiles == 1);  // the model's own compile, not a forced one
}

TEST_CASE("running out of edits compiles the shader and hands back the result") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "a\nb\nc\nd\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    render.compile_log = "0:3(1): error: 'c' undeclared";
    render.compile_ok = false;  // the errors are the whole point of compiling early
    RecordingObserver observer;

    ScriptedTransport transport{{
        Step::stream({edit_call("c1", "a", "A")}),
        Step::stream({edit_call("c2", "b", "B")}),
        Step::stream({edit_call("c3", "c", "C")}),  // the third spends the budget
        Step::stream({text_chunk("fixed")}),
    }};

    auto options = fast_options();
    options.max_edits_between_compiles = 3;
    options.max_iterations = 4;  // the shader stays broken, so bound the run
    Agent agent(std::move(options), *store, render, observer, transport);
    (void)agent.run_turn("edit it");

    CHECK(render.compiles == 1);  // nobody asked for it; the budget did
    const std::string reported = last_tool_message(transport, 3);
    CHECK(reported.find("compiled for you") != std::string::npos);
    CHECK(reported.find("0:3(1)") != std::string::npos);  // the driver's own words
    // Visible as a call of its own, not hidden inside the edit.
    CHECK(observer.count(AgentEvent::Kind::ToolCall) == 4);
}

TEST_CASE("one big edit spends the line half of the budget on its own") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "a\nb\nc\nd\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    ScriptedTransport transport{{
        Step::stream({edit_call("c1", "b", "1\n2\n3\n4\n5\n6")}),
        Step::stream({text_chunk("done")}),
    }};

    auto options = fast_options();
    options.max_edits_between_compiles = 0;  // only the line limit is in play
    options.max_edit_lines_between_compiles = 5;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("rewrite the middle").has_value());

    CHECK(render.compiles == 1);
    CHECK(last_tool_message(transport, 1).find("compiled for you") != std::string::npos);
}

TEST_CASE("both limits at zero means the model is trusted to compile when it likes") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "a\nb\nc\nd\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    ScriptedTransport transport{{
        Step::stream({edit_call("c1", "a", "A")}),
        Step::stream({edit_call("c2", "b", "B")}),
        Step::stream({edit_call("c3", "c", "C")}),
        Step::stream({edit_call("c4", "d", "D")}),
        Step::stream({call_chunk("c5", "compile", "{}")}),
        Step::stream({text_chunk("done")}),
    }};

    auto options = fast_options();
    options.max_edits_between_compiles = 0;
    options.max_edit_lines_between_compiles = 0;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("edit a lot").has_value());

    CHECK(render.compiles == 1);
    CHECK(last_tool_message(transport, 1).find("more edit(s)") == std::string::npos);
}

TEST_CASE("moving code around does not spend the edit budget") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "a\nb\nc\nd\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    // Three moves are three times the edit limit, and rewrite nothing.
    ScriptedTransport transport{{
        Step::stream({call_chunk("m1", "move", R"({"first":1,"last":1,"before":3})")}),
        Step::stream({call_chunk("m2", "move", R"({"first":1,"last":1,"before":3})")}),
        Step::stream({call_chunk("m3", "move", R"({"first":1,"last":1,"before":3})")}),
        Step::stream({edit_call("c1", "d", "D")}),
        Step::stream({call_chunk("c2", "compile", "{}")}),
        Step::stream({text_chunk("done")}),
    }};

    auto options = fast_options();
    options.max_edits_between_compiles = 3;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("tidy it up").has_value());

    CHECK(render.compiles == 1);  // only the one the model asked for
    // The edit that followed three moves is still the first of its budget.
    CHECK(last_tool_message(transport, 4).find("2 more edit(s)") != std::string::npos);
}

TEST_CASE("a compile refills the budget, whether or not it succeeded") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "a\nb\nc\nd\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    render.compile_ok = false;  // the model is mid-repair
    RecordingObserver observer;

    ScriptedTransport transport{{
        Step::stream({edit_call("c1", "a", "A")}),
        Step::stream({edit_call("c2", "b", "B")}),
        Step::stream({call_chunk("c3", "compile", "{}")}),  // fails, but was still a look
        Step::stream({edit_call("c4", "c", "C")}),
        Step::stream({text_chunk("giving up")}),
    }};

    auto options = fast_options();
    options.max_edits_between_compiles = 3;
    options.max_iterations = 5;  // the shader never compiles here; bound the run
    Agent agent(std::move(options), *store, render, observer, transport);
    (void)agent.run_turn("edit it");

    // Without the reset the fourth edit would have been the third since a
    // compile and forced another one on the spot.
    CHECK(render.compiles == 1);
    CHECK(last_tool_message(transport, 4).find("2 more edit(s)") != std::string::npos);
}

TEST_CASE("a screenshot travels as an image on a following user message") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{
        Step::stream({call_chunk("c1", "screenshot", "{}")}),
        Step::stream({text_chunk("looks right")}),
    }};

    Agent agent(fast_options(), *store, render, observer, transport);
    REQUIRE(agent.run_turn("check it").has_value());

    const auto messages = sent(transport)[1]["messages"];
    const auto& last = messages[messages.size() - 1];
    CHECK(last["role"] == "user");
    REQUIRE(last["content"].is_array());
    CHECK(last["content"][1]["type"] == "image_url");
    const std::string url = last["content"][1]["image_url"]["url"];
    CHECK(url.starts_with("data:image/png;base64,iVBOR"));  // a real PNG header

    // Ephemeral: the image must be gone from history once the turn ends.
    for (const auto& message : agent.history()) CHECK(message.image_png_base64.empty());
}

TEST_CASE("write is not offered unless the run asked for it") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};

    auto names_for = [&](bool allow_write) {
        RecordingObserver observer;
        ScriptedTransport transport{{Step::stream({text_chunk("ok")})}};
        auto options = fast_options();
        options.allow_write = allow_write;
        Agent agent(std::move(options), *store, render, observer, transport);
        (void)agent.run_turn("hi");

        // Bound to a local: iterating a subobject of the temporary that sent()
        // returns would outlive it.
        const auto bodies = sent(transport);
        std::string joined;
        for (const auto& tool : bodies[0]["tools"])
            joined += tool["function"]["name"].get<std::string>() + " ";
        return joined;
    };

    CHECK(names_for(false) == "read edit move compile screenshot ");
    CHECK(names_for(true) == "read edit move write compile screenshot ");
}

TEST_CASE("a strict run offers no compile tool and answers an edit with a picture") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "colour = RED;\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{
        Step::stream({call_chunk("c1", "edit", R"({"old_string":"RED","new_string":"BLUE"})")}),
        Step::stream({text_chunk("done")}),
    }};

    auto options = fast_options();
    options.strict = true;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("make it blue").has_value());

    const auto bodies = sent(transport);
    std::string offered;
    for (const auto& tool : bodies[0]["tools"])
        offered += tool["function"]["name"].get<std::string>() + " ";
    CHECK(offered == "read edit move screenshot ");

    // The edit compiled itself, so the turn ended without a nudge or a forced
    // compile: two requests, one compile, and it was the edit's own.
    CHECK(bodies.size() == 2);
    CHECK(render.compiles == 1);
    CHECK(store->source() == "colour = BLUE;\n");

    // ...and the screenshot came back with it, on the user message that
    // follows the tool result.
    const auto messages = bodies[1]["messages"];
    const auto& last = messages[messages.size() - 1];
    CHECK(last["role"] == "user");
    REQUIRE(last["content"].is_array());
    CHECK(last["content"][1]["type"] == "image_url");

    // No budget note: there is no compile for it to be counting down to.
    for (const auto& result : observer.texts(AgentEvent::Kind::ToolResult))
        CHECK(result.find("Before this shader compiles by itself") == std::string::npos);
}

TEST_CASE("only the newest screenshot is kept when the run asks for that") {
    TempDir dir;

    // Two screenshots in one turn, then a plain answer.
    auto script = [] {
        return std::vector<Step>{
            Step::stream({call_chunk("c1", "screenshot", "{}")}),
            Step::stream({call_chunk("c2", "screenshot", "{}")}),
            Step::stream({text_chunk("seen")}),
        };
    };
    auto images_in_last_request = [&](bool drop_old) {
        auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
        REQUIRE(store.has_value());
        FakeRender render{&*store};
        RecordingObserver observer;
        ScriptedTransport transport{script()};

        auto options = fast_options();
        options.drop_old_screenshots = drop_old;
        Agent agent(std::move(options), *store, render, observer, transport);
        REQUIRE(agent.run_turn("look twice").has_value());

        // Bound to a local: iterating into the temporary sent() returns would
        // outlive it.
        const auto bodies = sent(transport);
        int images = 0;
        for (const auto& message : bodies.back()["messages"])
            if (message["content"].is_array())
                for (const auto& part : message["content"])
                    if (part["type"] == "image_url") ++images;
        return images;
    };

    // The default keeps both: rewriting the history to drop the first would
    // cost the prompt cache from that message onwards.
    CHECK(images_in_last_request(false) == 2);
    CHECK(images_in_last_request(true) == 1);
}

TEST_CASE("vision off withholds the screenshot tool from the request") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{Step::stream({text_chunk("ok")})}};

    auto options = fast_options();
    options.vision = false;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hi").has_value());

    const auto tools = sent(transport)[0]["tools"];
    CHECK(tools.size() == 4);
    for (const auto& tool : tools) CHECK(tool["function"]["name"] != "screenshot");
}

TEST_CASE("the request carries the configured timeouts") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{Step::stream({text_chunk("ok")})}};

    auto options = fast_options();
    options.stall_timeout_seconds = 600;
    options.connect_timeout_seconds = 3;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hi").has_value());

    CHECK(transport.stall_timeout_seen == 600);
    CHECK(transport.connect_timeout_seen == 3);
}

TEST_CASE("a server that says nothing is reported, not silently waited on") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    // Silent for 75 seconds -- an ordinary wait while a screenshot is digested
    // -- and only then does the first token arrive.
    ScriptedTransport transport{{Step::stream({text_chunk("finally")})
                                     .stalling({{1.0, 0}, {2.0, 0}, {31.0, 0}, {61.0, 0}, {75.0, 0}})}};

    Agent agent(fast_options(), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hi").has_value());

    // A status per whole second waited, and a notice per 30s milestone.
    CHECK(observer.count(AgentEvent::Kind::Waiting) == 5);
    const auto notices = observer.texts(AgentEvent::Kind::Notice);
    REQUIRE(notices.size() == 2);
    CHECK(notices[0].find("for 30s") != std::string::npos);
    CHECK(notices[0].find("300s") != std::string::npos);  // says when it gives up
    CHECK(notices[1].find("for 60s") != std::string::npos);
    CHECK(observer.count(AgentEvent::Kind::Error) == 0);  // silence is not a failure
}

TEST_CASE("once bytes arrive the wait is over, but a stall mid-stream still counts") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    ScriptedTransport transport{
        {Step::stream({text_chunk("slow")}).stalling({{1.0, 0}, {2.0, 120}, {40.0, 120}})}};

    auto options = fast_options();
    options.stall_timeout_seconds = 0;  // no deadline to mention
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hi").has_value());

    CHECK(observer.count(AgentEvent::Kind::Waiting) == 1);  // only before the first byte
    const auto notices = observer.texts(AgentEvent::Kind::Notice);
    REQUIRE(notices.size() == 1);
    CHECK(notices[0].find("for 30s") != std::string::npos);
    CHECK(notices[0].find("giving up") == std::string::npos);
    CHECK(transport.stall_timeout_seen == 0);
}

namespace {

std::string reasoning_chunk(const std::string& text) {
    return json{{"choices", json::array({{{"index", 0},
                                          {"delta", {{"reasoning_content", text}}},
                                          {"finish_reason", nullptr}}})}}
        .dump();
}

}  // namespace

TEST_CASE("a model still thinking past its budget is interrupted and told to act") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    ScriptedTransport transport{{
        // Thinking starts, and 70 seconds later still nothing but thinking.
        Step::stream({reasoning_chunk("let me consider every possibility")})
            .stalling({{5.0, 200}, {70.0, 9000}}),
        Step::stream({text_chunk("right, doing it")}),
    }};

    auto options = fast_options();
    options.max_thinking_seconds = 60;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("make it red").has_value());

    CHECK(transport.requests.size() == 2);  // asked again, not failed
    CHECK(observer.count(AgentEvent::Kind::Notice) == 1);
    CHECK(observer.count(AgentEvent::Kind::Error) == 0);  // this is not a failure

    const auto bodies = sent(transport);
    const auto& messages = bodies[1]["messages"];
    const auto& nudge = messages[messages.size() - 1];
    CHECK(nudge["role"] == "user");
    CHECK(std::string(nudge["content"]).find("interrupted") != std::string::npos);
}

TEST_CASE("a model that has started answering is left alone") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    // Thinking, then the answer starts. The budget stops applying there, even
    // though the response takes far longer than it overall.
    ScriptedTransport transport{{Step::stream({reasoning_chunk("hmm"), text_chunk("done")})
                                     .stalling({{5.0, 200}, {600.0, 9000}})}};

    auto options = fast_options();
    options.max_thinking_seconds = 60;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("make it red").has_value());

    CHECK(transport.requests.size() == 1);
    CHECK(observer.count(AgentEvent::Kind::Notice) == 0);
}

TEST_CASE("a model that only ever thinks gives up rather than looping forever") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    ScriptedTransport transport;
    for (int i = 0; i < 10; ++i)
        transport.steps.push_back(Step::stream({reasoning_chunk("thinking...")})
                                      .stalling({{1.0, 10}, {90.0, 900}}));

    auto options = fast_options();
    options.max_thinking_seconds = 30;
    Agent agent(std::move(options), *store, render, observer, transport);

    const auto status = agent.run_turn("make it red");
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().message.find("--max-thinking-seconds") != std::string::npos);
    CHECK(transport.requests.size() == 4);  // three nudges, then done trying
}

TEST_CASE("without a budget the model may think for as long as it likes") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{Step::stream({reasoning_chunk("hmm"), text_chunk("done")})
                                     .stalling({{1.0, 10}, {3600.0, 90000}})}};

    Agent agent(fast_options(), *store, render, observer, transport);  // 0 by default
    REQUIRE(agent.run_turn("hi").has_value());
    CHECK(transport.requests.size() == 1);
}

TEST_CASE("a 4xx fails immediately; retrying a bad request can never help") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{Step::http_error(400)}};

    Agent agent(fast_options(), *store, render, observer, transport);
    const auto status = agent.run_turn("hi");
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().message.find("400") != std::string::npos);
    CHECK(transport.requests.size() == 1);
    CHECK(observer.retry_asks == 0);
}

TEST_CASE("transport failures retry within budget and recover") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{
        Step::dropped(),   // transport failure
        Step::http_error(503),         // server error
        Step::stream({text_chunk("recovered")}),
    }};

    auto options = fast_options();
    options.max_retries = 5;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hi").has_value());

    CHECK(transport.requests.size() == 3);
    CHECK(observer.retry_asks == 0);  // never had to ask
    CHECK(observer.count(AgentEvent::Kind::Error) == 2);
}

TEST_CASE("exhausting the budget asks, and declining explains how to resume") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{Step::http_error(503), Step::http_error(503), Step::http_error(503)}};

    auto options = fast_options();
    options.max_retries = 1;
    Agent agent(std::move(options), *store, render, observer, transport);

    const auto status = agent.run_turn("hi");
    REQUIRE_FALSE(status.has_value());
    CHECK(observer.retry_asks == 1);
    CHECK(status.error().message.find("resume") != std::string::npos);
    CHECK(transport.requests.size() == 2);  // budget of 1 means two attempts
}

TEST_CASE("answering yes grants a fresh budget and resumes the same turn") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    observer.retry_answer = true;

    ScriptedTransport transport{{
        Step::stream({call_chunk("c1", "read", "{}")}),  // real work, then failures
        Step::http_error(503),
        Step::http_error(503),
        Step::stream({text_chunk("carried on")}),
    }};

    auto options = fast_options();
    options.max_retries = 1;
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hi").has_value());

    CHECK(observer.retry_asks == 1);
    // The resumed request still carries the earlier tool call and its result:
    // a resume, not a restart.
    const auto resumed = sent(transport).back()["messages"];
    bool has_tool_result = false;
    for (const auto& message : resumed)
        if (message["role"] == "tool") has_tool_result = true;
    CHECK(has_tool_result);
}

TEST_CASE("a looping model is stopped by max_iterations") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    ScriptedTransport transport;
    for (int i = 0; i < 20; ++i) transport.steps.push_back(Step::stream({call_chunk("c", "read", "{}")}));

    auto options = fast_options();
    options.max_iterations = 4;
    Agent agent(std::move(options), *store, render, observer, transport);

    const auto status = agent.run_turn("spin");
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().message.find("gave up after 4") != std::string::npos);
    CHECK(transport.requests.size() == 4);
}

TEST_CASE("max_iterations 0 means no limit, not zero iterations") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    // More rounds than the old fixed cap allowed, then a normal ending.
    ScriptedTransport transport;
    for (int i = 0; i < 40; ++i)
        transport.steps.push_back(Step::stream({call_chunk("c", "read", "{}")}));
    transport.steps.push_back(Step::stream({text_chunk("done")}));

    auto options = fast_options();
    options.max_iterations = 0;
    Agent agent(std::move(options), *store, render, observer, transport);

    CHECK(agent.run_turn("keep going").has_value());
    CHECK(transport.requests.size() == 41);
}

TEST_CASE("cancellation ends the turn without another request") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{{Step::stream({text_chunk("never sent")})}};

    CancelToken cancel;
    cancel.cancel();
    Agent agent(fast_options(), *store, render, observer, transport, &cancel);

    const auto status = agent.run_turn("hi");
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().message == Agent::kCancelled);
    CHECK(transport.requests.empty());
}

TEST_CASE("a server that ignores stream:true is still understood") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;

    const std::string whole_body = json{{"choices", json::array({{{"index", 0},
                                                {"finish_reason", "stop"},
                                                {"message", {{"role", "assistant"},
                                                             {"content", "no streaming here"}}}}})}}
                                  .dump();
    ScriptedTransport transport{{Step::whole_body(whole_body)}};

    Agent agent(fast_options(), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hi").has_value());
    CHECK(observer.text() == "no streaming here");
}

TEST_CASE("the endpoint URL is built without doubling the path") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());

    auto endpoint_for = [&](const std::string& base) {
        FakeRender render{&*store};
        RecordingObserver observer;
        ScriptedTransport transport{{Step::stream({text_chunk("ok")})}};
        auto options = fast_options();
        options.base_url = base;
        // The transport records the body, not the URL, so capture it here.
        struct UrlSpy : HttpTransport {
            std::string url;
            HttpResult post_sse(const HttpRequest& request, const SseCallback&) override {
                url = request.url;
                return std::unexpected(HttpError{400, "stop here", false});
            }
        } spy;
        Agent agent(std::move(options), *store, render, observer, spy);
        (void)agent.run_turn("hi");
        return spy.url;
    };

    CHECK(endpoint_for("http://h/v1") == "http://h/v1/chat/completions");
    CHECK(endpoint_for("http://h/v1/") == "http://h/v1/chat/completions");
    CHECK(endpoint_for("http://h/v1///") == "http://h/v1/chat/completions");
    CHECK(endpoint_for("http://h/v1/chat/completions") == "http://h/v1/chat/completions");
}

TEST_CASE("request parameters travel with every request, and are checked up front") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    ScriptedTransport transport{
        {Step::stream({call_chunk("c1", "read", "{}")}), Step::stream({text_chunk("ok")})}};

    auto options = fast_options();
    options.request_params = {R"({"temperature":0.25})"};
    Agent agent(std::move(options), *store, render, observer, transport);
    REQUIRE(agent.run_turn("hi").has_value());

    const auto bodies = sent(transport);
    REQUIRE(bodies.size() == 2);
    for (const auto& body : bodies) CHECK(body["temperature"] == 0.25);  // not just the first

    // A typo has to stop the program, not surface as an API error mid-session.
    Config config;
    config.api.url = "http://h/v1";
    config.api.model = "m";
    config.request_params = {"{not json"};
    const auto usable = check_api_config(config);
    REQUIRE_FALSE(usable.has_value());
    CHECK(usable.error().message.find("valid JSON") != std::string::npos);
}

TEST_CASE("a misconfigured endpoint answers every prompt instead of hanging") {
    // Regression: the interactive UI waits for a TurnEnd per prompt, so a
    // session that gives up immediately would leave it showing "working"
    // forever on a machine with no SLOPOMATIC_API_URL set.
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    RecordingObserver observer;
    CancelToken cancel;

    Config config;  // no api.url, no api.model
    CHECK_FALSE(check_api_config(config).has_value());

    int remaining = 2;
    const auto status = run_agent_session(
        config, *store, render, observer, cancel, [&]() -> std::optional<std::string> {
            if (remaining-- <= 0) return std::nullopt;
            return std::string("do something");
        });

    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().message.find("SLOPOMATIC_API_URL") != std::string::npos);
    // One complaint and one release per prompt, so the UI never stays busy.
    CHECK(observer.count(AgentEvent::Kind::Error) == 2);
    CHECK(observer.count(AgentEvent::Kind::TurnEnd) == 2);
}
