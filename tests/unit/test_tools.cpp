#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include "agent/tools.hpp"
#include "fakes.hpp"
#include "support.hpp"

using namespace slop;
using slop::test::FakeRender;
using slop::test::TempDir;

TEST_CASE("the advertised tool set is edit-first, with write opted into") {
    auto names = [](const std::vector<ToolSpec>& specs) {
        std::string joined;
        for (const auto& spec : specs) joined += spec.name + " ";
        return joined;
    };

    // The default: no whole-shader rewrite. It is the shape of the default
    // that matters here -- a model offered `write` will use it for everything.
    CHECK(names(tool_specs({})) == "read edit move compile screenshot ");
    CHECK(names(tool_specs({.screenshot = false, .write = false})) == "read edit move compile ");
    CHECK(names(tool_specs({.screenshot = true, .write = true})) ==
          "read edit move write compile screenshot ");

    // Every schema must be a valid JSON object, or the request is rejected.
    for (const auto& spec : tool_specs({.screenshot = true, .write = true})) {
        const auto schema = nlohmann::json::parse(spec.parameters_json, nullptr, false);
        CAPTURE(spec.name);
        REQUIRE_FALSE(schema.is_discarded());
        CHECK(schema["type"] == "object");
        CHECK_FALSE(spec.description.empty());
    }
}

TEST_CASE("dispatch_tool rejects nonsense before touching the shader") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};

    SUBCASE("unknown tool") {
        const auto outcome = dispatch_tool("frobnicate", "{}", *store, render);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("unknown tool") != std::string::npos);
    }
    SUBCASE("arguments that are not JSON") {
        const auto outcome = dispatch_tool("edit", "{not json", *store, render);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("not valid JSON") != std::string::npos);
    }
    SUBCASE("arguments that are not an object") {
        CHECK_FALSE(dispatch_tool("edit", "[1,2]", *store, render).ok);
    }
    SUBCASE("missing required argument") {
        const auto outcome = dispatch_tool("edit", R"({"old_string":"x"})", *store, render);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("new_string") != std::string::npos);
    }
    CHECK_FALSE(store->dirty());
}

TEST_CASE("read returns numbered source and changes nothing") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "alpha\nbeta\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};

    const auto outcome = dispatch_tool("read", "{}", *store, render);
    CHECK(outcome.ok);
    CHECK(outcome.text.find("    1\talpha") != std::string::npos);
    CHECK(outcome.image.empty());
    CHECK_FALSE(store->dirty());
}

TEST_CASE("edit and write leave the change invisible until compile") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "colour = RED;\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};

    SUBCASE("edit") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"RED","new_string":"BLUE"})", *store, render);
        CHECK(outcome.ok);
        CHECK(store->source() == "colour = BLUE;\n");
        CHECK(outcome.text.find("compile") != std::string::npos);
    }
    SUBCASE("write, when it was asked for") {
        const auto outcome = dispatch_tool("write", R"({"content":"brand new\n"})", *store, render,
                                           {.screenshot = true, .write = true});
        CHECK(outcome.ok);
        CHECK(store->source() == "brand new\n");
    }
    SUBCASE("ambiguous edit is reported to the model") {
        store->set_source("x x\n");
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"x","new_string":"y"})", *store, render);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("more than once") != std::string::npos);
    }

    CHECK(store->dirty());
    CHECK(render.compiles == 0);  // nothing reached the GPU
}

TEST_CASE("an edit over the size limit is refused without changing anything") {
    TempDir dir;
    // Six lines, so a whole-file replacement is over a limit of five.
    auto store = ShaderStore::load(dir.file("s.glsl", "a\nb\nc\nd\ne\nf\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    const ToolOptions limited{.screenshot = true, .write = true, .max_edit_size = 5};

    SUBCASE("too many lines replaced") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"a\nb\nc\nd\ne\nf\n","new_string":"x\n"})",
                          *store, render, limited);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("would change 6 lines") != std::string::npos);
        CHECK(outcome.text.find("the limit is 5") != std::string::npos);
        CHECK(outcome.lines_changed == 0);
        CHECK(store->source() == "a\nb\nc\nd\ne\nf\n");
        CHECK_FALSE(store->dirty());  // refused, not applied and then undone
    }

    SUBCASE("too many lines written, from a one-line match") {
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"a","new_string":"1\n2\n3\n4\n5\n6"})", *store, render,
            limited);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("would change 6 lines") != std::string::npos);
        CHECK_FALSE(store->dirty());
    }

    SUBCASE("exactly at the limit is allowed") {
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"a","new_string":"1\n2\n3\n4\n5"})", *store, render, limited);
        CHECK(outcome.ok);
        CHECK(store->dirty());
    }

    SUBCASE("occurrences do not count towards the limit") {
        // replace_all over every line: five lines changed, one line per edit.
        store->set_source("q\nq\nq\nq\nq\n");
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"q","new_string":"r","replace_all":true})", *store, render,
            limited);
        CHECK(outcome.ok);
        CHECK(store->source() == "r\nr\nr\nr\nr\n");
        // ...but the compile budget still sees all five, as it always did.
        CHECK(outcome.lines_changed == 5);
    }

    SUBCASE("0 means no limit") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"a\nb\nc\nd\ne\nf\n","new_string":"x\n"})",
                          *store, render, {.max_edit_size = 0});
        CHECK(outcome.ok);
        CHECK(store->source() == "x\n");
    }

    SUBCASE("write is exempt: it exists to replace everything") {
        const auto outcome = dispatch_tool(
            "write", R"({"content":"1\n2\n3\n4\n5\n6\n7\n"})", *store, render, limited);
        CHECK(outcome.ok);
        CHECK(store->source() == "1\n2\n3\n4\n5\n6\n7\n");
    }
}

TEST_CASE("the edit tool tells the model the current size limit") {
    auto edit_description = [](const ToolOptions& options) {
        for (const auto& spec : tool_specs(options))
            if (spec.name == "edit") return spec.description;
        return std::string{};
    };

    CHECK(edit_description({}).find("at most 20 lines") != std::string::npos);
    CHECK(edit_description({.max_edit_size = 7}).find("at most 7 lines") != std::string::npos);
    // Nothing to promise when there is no limit, and a sentence about one would
    // be a lie the model would work around.
    CHECK(edit_description({.max_edit_size = 0}).find("at most") == std::string::npos);
}

TEST_CASE("move rearranges lines and costs nothing from the edit budget") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "a\nb\nc\nd\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};

    SUBCASE("a plain move") {
        const auto outcome =
            dispatch_tool("move", R"({"first":3,"last":4,"before":1})", *store, render);
        CHECK(outcome.ok);
        CHECK(store->source() == "c\nd\na\nb\n");
        CHECK(outcome.lines_changed == 0);  // nothing was rewritten
        CHECK(outcome.text.find("moved 2 line(s)") != std::string::npos);
        CHECK(store->dirty());  // still needs a compile to reach the screen
    }

    SUBCASE("quoted numbers are taken as numbers") {
        const auto outcome =
            dispatch_tool("move", R"({"first":"3","last":"4","before":"1"})", *store, render);
        CHECK(outcome.ok);
        CHECK(store->source() == "c\nd\na\nb\n");
    }

    SUBCASE("a bad range comes back as a message, not a mangled shader") {
        const auto outcome =
            dispatch_tool("move", R"({"first":1,"last":9,"before":1})", *store, render);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("has 4 lines") != std::string::npos);
        CHECK(store->source() == "a\nb\nc\nd\n");
    }

    SUBCASE("a missing argument is named") {
        const auto outcome = dispatch_tool("move", R"({"first":1,"last":2})", *store, render);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("before") != std::string::npos);
    }
}

TEST_CASE("a tool that was not offered is refused, with the reason") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "colour = RED;\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};

    SUBCASE("write, which is off unless --enable-write") {
        const auto outcome =
            dispatch_tool("write", R"({"content":"whatever\n"})", *store, render);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("Use edit") != std::string::npos);
        CHECK(store->source() == "colour = RED;\n");  // the shader is untouched
        CHECK_FALSE(store->dirty());
    }

    SUBCASE("screenshot, which is off under --no-vision") {
        const auto outcome = dispatch_tool("screenshot", "{}", *store, render,
                                           {.screenshot = false, .write = false});
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("vision off") != std::string::npos);
        CHECK(render.captures == 0);
    }
}

TEST_CASE("compile reports success and failure in terms the model can act on") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    store->set_source("edited\n");

    SUBCASE("success clears dirty and says it is live") {
        const auto outcome = dispatch_tool("compile", "{}", *store, render);
        CHECK(outcome.ok);
        CHECK(render.compiles == 1);
        CHECK(render.last_compiled_source == "edited\n");
        CHECK(outcome.text.find("live on screen") != std::string::npos);
        CHECK_FALSE(store->dirty());
    }

    SUBCASE("failure hands back the driver log and keeps the old shader") {
        render.compile_ok = false;
        render.compile_log = "0:5(21): error: undeclared";
        const auto outcome = dispatch_tool("compile", "{}", *store, render);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("0:5(21)") != std::string::npos);
        CHECK(outcome.text.find("previous shader is still running") != std::string::npos);
        CHECK(store->dirty());  // still unsaved work
    }

    SUBCASE("warnings survive a successful compile") {
        render.compile_log = "warning: unused variable";
        const auto outcome = dispatch_tool("compile", "{}", *store, render);
        CHECK(outcome.ok);
        CHECK(outcome.text.find("unused variable") != std::string::npos);
    }
}

TEST_CASE("screenshot returns a downscaled image") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    render.next_capture = Image{1920, 1080, 3, std::vector<uint8_t>(1920UL * 1080 * 3, 90)};

    const auto outcome = dispatch_tool("screenshot", "{}", *store, render);
    CHECK(outcome.ok);
    CHECK(render.captures == 1);
    CHECK(outcome.image.width == 768);
    CHECK(outcome.image.height == 432);
    CHECK(outcome.text.find("1920x1080") != std::string::npos);
}

TEST_CASE("screenshot failure is reported rather than sending an empty image") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", slop::test::kMinimalShader));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    render.next_capture = Image{};

    const auto outcome = dispatch_tool("screenshot", "{}", *store, render);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.image.empty());
}
