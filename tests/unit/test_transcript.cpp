#include <doctest/doctest.h>

#include "app/transcript.hpp"

using namespace slop;

namespace {

AgentEvent delta(std::string text) {
    return AgentEvent{AgentEvent::Kind::AssistantDelta, {}, std::move(text), true};
}
AgentEvent tool_call(std::string name) {
    return AgentEvent{AgentEvent::Kind::ToolCall, std::move(name), "{}", true};
}
AgentEvent tool_result(std::string name, bool ok) {
    return AgentEvent{AgentEvent::Kind::ToolResult, std::move(name), "summary", ok};
}
AgentEvent turn_end() {
    return AgentEvent{AgentEvent::Kind::TurnEnd, {}, {}, true};
}
AgentEvent call_delta(int index, std::string name, std::string fragment) {
    return AgentEvent{AgentEvent::Kind::ToolCallDelta, std::move(name), std::move(fragment), true,
                      index};
}

}  // namespace

TEST_CASE("streamed deltas coalesce into one assistant line") {
    Transcript transcript;
    transcript.render(delta("Hel"));
    transcript.render(delta("lo "));
    transcript.render(delta("there"));

    REQUIRE(transcript.entries().size() == 1);
    CHECK(transcript.entries()[0].kind == TranscriptEntry::Kind::Assistant);
    CHECK(transcript.entries()[0].text == "Hello there");
    CHECK(transcript.entries()[0].streaming);
}

TEST_CASE("empty deltas do not open a line") {
    Transcript transcript;
    transcript.render(delta(""));
    CHECK(transcript.entries().empty());
}

TEST_CASE("a tool call closes the streaming line and starts a pending badge") {
    Transcript transcript;
    transcript.render(delta("Let me look."));
    transcript.render(tool_call("read"));

    REQUIRE(transcript.entries().size() == 2);
    CHECK_FALSE(transcript.entries()[0].streaming);
    CHECK(transcript.entries()[1].kind == TranscriptEntry::Kind::Tool);
    CHECK(transcript.entries()[1].name == "read");
    CHECK(transcript.entries()[1].text == "...");
    CHECK(transcript.status() == "reading the shader");
}

TEST_CASE("a tool result resolves its own badge") {
    Transcript transcript;
    transcript.render(tool_call("compile"));
    transcript.render(tool_result("compile", false));

    REQUIRE(transcript.entries().size() == 1);
    CHECK(transcript.entries()[0].text == "failed");
    CHECK_FALSE(transcript.entries()[0].ok);
    CHECK(transcript.status().empty());
}

TEST_CASE("results resolve the matching pending call, not an older finished one") {
    Transcript transcript;
    transcript.render(tool_call("compile"));
    transcript.render(tool_result("compile", false));  // first attempt failed
    transcript.render(tool_call("compile"));
    transcript.render(tool_result("compile", true));   // second succeeded

    REQUIRE(transcript.entries().size() == 2);
    CHECK_FALSE(transcript.entries()[0].ok);  // history is not rewritten
    CHECK(transcript.entries()[1].ok);
}

TEST_CASE("text after a tool call starts a new line rather than reopening the old one") {
    Transcript transcript;
    transcript.render(delta("first"));
    transcript.render(tool_call("read"));
    transcript.render(tool_result("read", true));
    transcript.render(delta("second"));

    REQUIRE(transcript.entries().size() == 3);
    CHECK(transcript.entries()[0].text == "first");
    CHECK(transcript.entries()[2].kind == TranscriptEntry::Kind::Assistant);
    CHECK(transcript.entries()[2].text == "second");
}

TEST_CASE("busy tracks the turn, and TurnEnd releases it") {
    Transcript transcript;
    CHECK_FALSE(transcript.busy());

    transcript.add_user("make it red");
    transcript.mark_busy();
    CHECK(transcript.busy());
    CHECK(transcript.status() == "thinking");

    transcript.render(delta("working on it"));
    CHECK(transcript.busy());

    transcript.render(turn_end());
    CHECK_FALSE(transcript.busy());
    CHECK(transcript.status().empty());
    CHECK_FALSE(transcript.entries().back().streaming);
}

TEST_CASE("errors appear as their own line and never resolve as tools") {
    Transcript transcript;
    transcript.render(AgentEvent{AgentEvent::Kind::Error, {}, "endpoint exploded", false});

    REQUIRE(transcript.entries().size() == 1);
    CHECK(transcript.entries()[0].kind == TranscriptEntry::Kind::Error);
    CHECK(transcript.entries()[0].text == "endpoint exploded");
    CHECK_FALSE(transcript.entries()[0].ok);
}

TEST_CASE("revision advances on every change so the view knows to scroll") {
    Transcript transcript;
    const auto start = transcript.revision();
    transcript.add_user("hi");
    const auto after_user = transcript.revision();
    CHECK(after_user != start);

    transcript.render(delta("hello"));
    CHECK(transcript.revision() != after_user);
}

TEST_CASE("status names each tool in words a user can read") {
    Transcript transcript;
    struct Case {
        const char* tool;
        const char* expected;
    };
    for (const Case& example : {Case{"read", "reading the shader"},
                                Case{"edit", "editing the shader"},
                                Case{"write", "editing the shader"},
                                Case{"compile", "compiling"},
                                Case{"screenshot", "looking at the result"},
                                Case{"mystery", "mystery"}}) {
        transcript.render(tool_call(example.tool));
        CAPTURE(example.tool);
        CHECK(transcript.status() == example.expected);
        transcript.render(tool_result(example.tool, true));
    }
}

TEST_CASE("thinking is its own line, and does not merge with speech") {
    Transcript transcript;
    transcript.render(AgentEvent{AgentEvent::Kind::ReasoningDelta, {}, "let me ", true});
    transcript.render(AgentEvent{AgentEvent::Kind::ReasoningDelta, {}, "think", true});
    transcript.render(delta("here goes"));

    REQUIRE(transcript.entries().size() == 2);
    CHECK(transcript.entries()[0].kind == TranscriptEntry::Kind::Reasoning);
    CHECK(transcript.entries()[0].text == "let me think");
    CHECK(transcript.entries()[1].kind == TranscriptEntry::Kind::Assistant);
    CHECK(transcript.entries()[1].text == "here goes");
}

TEST_CASE("thinking sets a status of its own") {
    Transcript transcript;
    transcript.render(AgentEvent{AgentEvent::Kind::ReasoningDelta, {}, "hmm", true});
    CHECK(transcript.status() == "thinking");
    transcript.render(delta("ok"));
    CHECK(transcript.status().empty());
}

TEST_CASE("the newlines a model writes around its own text are not blank lines") {
    Transcript transcript;

    SUBCASE("trailing ones, which is what put a gap before every tool call") {
        transcript.render(delta("Let me look at it.\n\n"));
        transcript.render(tool_call("read"));

        REQUIRE(transcript.entries().size() == 2);
        CHECK(transcript.entries()[0].text == "Let me look at it.");
    }

    SUBCASE("leading ones, and the blank lines the model meant to keep") {
        transcript.render(delta("\n\nFirst.\n\nSecond."));
        REQUIRE(transcript.entries().size() == 1);
        CHECK(transcript.entries()[0].text == "First.\n\nSecond.");
    }

    SUBCASE("a line that was only separation is not a line at all") {
        transcript.render(delta("Done."));
        transcript.render(tool_call("compile"));
        transcript.render(tool_result("compile", true));
        transcript.render(delta("\n\n"));  // nothing but the gap before the next thing
        transcript.render(tool_call("screenshot"));

        REQUIRE(transcript.entries().size() == 3);
        CHECK(transcript.entries()[0].text == "Done.");
        CHECK(transcript.entries()[2].kind == TranscriptEntry::Kind::Tool);
    }

    SUBCASE("thinking is trimmed the same way") {
        transcript.render(AgentEvent{AgentEvent::Kind::ReasoningDelta, {}, "\nhmm\n\n", true});
        transcript.render(tool_call("read"));
        REQUIRE(transcript.entries().size() == 2);
        CHECK(transcript.entries()[0].text == "hmm");
    }
}

TEST_CASE("a wait is a status, not a line, and does not steal the scroll") {
    Transcript transcript;
    transcript.add_user("draw a torus");
    const auto after_user = transcript.revision();

    transcript.render(AgentEvent{AgentEvent::Kind::Waiting, {}, "waiting for the model, 1s", true});
    transcript.render(AgentEvent{AgentEvent::Kind::Waiting, {}, "waiting for the model, 2s", true});

    CHECK(transcript.entries().size() == 1);  // the user line, and nothing else
    CHECK(transcript.status() == "waiting for the model, 2s");
    // Sixty seconds of waiting must not scroll the view sixty times.
    CHECK(transcript.revision() == after_user);

    // The first token supersedes it: the model is talking now, not pending.
    transcript.render(delta("here goes"));
    CHECK(transcript.status().empty());
}

TEST_CASE("a notice is kept, and is not an error") {
    Transcript transcript;
    transcript.render(delta("thinking about it"));
    transcript.render(
        AgentEvent{AgentEvent::Kind::Notice, {}, "nothing from the server for 30s", true});

    REQUIRE(transcript.entries().size() == 2);
    CHECK_FALSE(transcript.entries()[0].streaming);  // the notice closed the line
    CHECK(transcript.entries()[1].kind == TranscriptEntry::Kind::Notice);
    CHECK(transcript.entries()[1].ok);
}

TEST_CASE("a call being typed is shown apart from the log, and never enters it") {
    Transcript transcript;
    transcript.render(delta("Let me fix that."));
    transcript.render(call_delta(0, "edit", ""));

    REQUIRE(transcript.pending().size() == 1);
    CHECK(transcript.pending()[0].name == "edit");
    CHECK(transcript.pending()[0].arguments.empty());
    // Named before a single argument has arrived: that is the point of it.
    CHECK(transcript.status() == "editing the shader");
    // One entry, and it is the model's own line, closed by the call starting.
    REQUIRE(transcript.entries().size() == 1);
    CHECK_FALSE(transcript.entries()[0].streaming);

    transcript.render(call_delta(0, "edit", R"({"old_st)"));
    transcript.render(call_delta(0, "edit", R"(ring":"a"})"));
    CHECK(transcript.pending()[0].arguments == R"({"old_string":"a"})");
    CHECK(transcript.entries().size() == 1);

    SUBCASE("the finished call takes over, and the strip empties") {
        transcript.render(AgentEvent{AgentEvent::Kind::ToolCall, "edit",
                                     R"({"old_string":"a"})", true, 0});
        CHECK(transcript.pending().empty());
        REQUIRE(transcript.entries().size() == 2);
        CHECK(transcript.entries()[1].kind == TranscriptEntry::Kind::Tool);
        CHECK(transcript.entries()[1].text == "...");
    }

    SUBCASE("an abandoned response leaves nothing behind") {
        transcript.render(AgentEvent{AgentEvent::Kind::StreamReset, {}, {}, true});
        CHECK(transcript.pending().empty());
        CHECK(transcript.status().empty());
        CHECK(transcript.entries().size() == 1);  // the log never heard about it
    }

    SUBCASE("a turn that ends mid-call clears it too") {
        transcript.render(turn_end());
        CHECK(transcript.pending().empty());
    }
}

TEST_CASE("calls being typed in parallel are kept apart by index") {
    Transcript transcript;
    transcript.render(call_delta(0, "read", "{"));
    transcript.render(call_delta(1, "compile", "{"));
    transcript.render(call_delta(0, "read", "}"));

    REQUIRE(transcript.pending().size() == 2);
    CHECK(transcript.pending()[0].name == "read");
    CHECK(transcript.pending()[0].arguments == "{}");
    CHECK(transcript.pending()[1].name == "compile");
    CHECK(transcript.pending()[1].arguments == "{");
}

TEST_CASE("tool entries keep the full arguments and result for the verbose view") {
    Transcript transcript;
    transcript.render(AgentEvent{AgentEvent::Kind::ToolCall, "edit",
                                 R"({"old_string":"RED","new_string":"BLUE"})", true});
    REQUIRE(transcript.entries().size() == 1);
    CHECK(transcript.entries()[0].arguments.find("old_string") != std::string::npos);
    CHECK(transcript.entries()[0].result.empty());

    transcript.render(
        AgentEvent{AgentEvent::Kind::ToolResult, "edit", "replaced 1 occurrence(s)", true});
    CHECK(transcript.entries()[0].text == "ok");  // summary stays short
    // The two stay apart: the arguments are drawn as a diff, the result is not.
    CHECK(transcript.entries()[0].arguments.find("old_string") != std::string::npos);
    CHECK(transcript.entries()[0].result == "replaced 1 occurrence(s)");
}
