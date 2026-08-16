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

    SUBCASE("too many lines written, from a one-line match") {
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"a","new_string":"1\n2\n3\n4\n5\n6"})", *store, render,
            limited);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("would write 6 lines") != std::string::npos);
        CHECK(outcome.text.find("the limit is 5") != std::string::npos);
        CHECK(outcome.lines_changed == 0);
        CHECK(store->source() == "a\nb\nc\nd\ne\nf\n");
        CHECK_FALSE(store->dirty());  // refused, not applied and then undone
    }

    SUBCASE("what is replaced does not count: cutting six lines down to one is small") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"a\nb\nc\nd\ne\nf\n","new_string":"x\n"})",
                          *store, render, limited);
        CHECK(outcome.ok);
        CHECK(store->source() == "x\n");
        CHECK(outcome.lines_changed == 1);
    }

    SUBCASE("deleting a block writes nothing and is never too big") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"a\nb\nc\nd\ne\nf\n","new_string":""})",
                          *store, render, limited);
        CHECK(outcome.ok);
        CHECK(store->source().empty());
        CHECK(outcome.lines_changed == 1);  // still an edit the budget has not seen compiled
    }

    SUBCASE("exactly at the limit is allowed") {
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"a","new_string":"1\n2\n3\n4\n5"})", *store, render, limited);
        CHECK(outcome.ok);
        CHECK(store->dirty());
    }

    SUBCASE("whole-line comments are free") {
        // Nine lines, four of them code: under a limit of five.
        const auto outcome = dispatch_tool(
            "edit",
            R"({"old_string":"a","new_string":"// what this does\n1\n  // why\n2\n3\n// and\n4\n"})",
            *store, render, limited);
        CHECK(outcome.ok);
        CHECK(outcome.lines_changed == 4);
    }

    SUBCASE("a comment after code is not free: it rides on a line that counts") {
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"a","new_string":"1 // one\n2\n3\n4\n5\n6"})", *store,
            render, limited);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("would write 6 lines of code") != std::string::npos);
    }

    SUBCASE("an edit that only adds comments still counts as one edit") {
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"a","new_string":"// just explaining myself"})", *store,
            render, limited);
        CHECK(outcome.ok);
        CHECK(outcome.lines_changed == 1);  // no code written, but the budget saw an edit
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
            dispatch_tool("edit", R"({"old_string":"a","new_string":"1\n2\n3\n4\n5\n6\n7"})",
                          *store, render, {.max_edit_size = 0});
        CHECK(outcome.ok);
        CHECK(store->source() == "1\n2\n3\n4\n5\n6\n7\nb\nc\nd\ne\nf\n");
    }

    SUBCASE("write is exempt: it exists to replace everything") {
        const auto outcome = dispatch_tool(
            "write", R"({"content":"1\n2\n3\n4\n5\n6\n7\n"})", *store, render, limited);
        CHECK(outcome.ok);
        CHECK(store->source() == "1\n2\n3\n4\n5\n6\n7\n");
    }
}

TEST_CASE("strict mode keeps a change only if it compiles") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "alpha\nbeta\ngamma\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    const ToolOptions strict{.strict = true};

    SUBCASE("accepted: compiled, saved, on screen, and photographed") {
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"beta","new_string":"delta"})", *store, render, strict);
        CHECK(outcome.ok);
        CHECK(store->source() == "alpha\ndelta\ngamma\n");
        CHECK(render.compiles == 1);
        CHECK(render.last_compiled_source == "alpha\ndelta\ngamma\n");
        CHECK_FALSE(store->dirty());  // the compile is part of the edit now
        CHECK(outcome.text.find("live on screen") != std::string::npos);
        CHECK(outcome.lines_changed == 1);
        CHECK(render.captures == 1);
        CHECK_FALSE(outcome.image.empty());
    }

    SUBCASE("refused: the shader goes back exactly as it was") {
        render.compile_ok = false;
        render.compile_log = "0:2(3): error: 'delta' undeclared";
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"beta","new_string":"delta"})", *store, render, strict);
        CHECK_FALSE(outcome.ok);
        CHECK(store->source() == "alpha\nbeta\ngamma\n");
        CHECK_FALSE(store->dirty());
        CHECK(outcome.lines_changed == 0);  // nothing happened, so nothing is owed
        CHECK(render.captures == 0);        // and nothing new to look at
        CHECK(outcome.text.find("REFUSED") != std::string::npos);
        CHECK(outcome.text.find("'delta' undeclared") != std::string::npos);
        // The rejected version is quoted around the line the driver named, or
        // the numbers in that log point at a shader the model cannot see.
        CHECK(outcome.text.find("    2\tdelta") != std::string::npos);
    }

    SUBCASE("a refused move puts the block back") {
        render.compile_ok = false;
        const auto outcome =
            dispatch_tool("move", R"({"first":1,"last":1,"before":4})", *store, render, strict);
        CHECK_FALSE(outcome.ok);
        CHECK(store->source() == "alpha\nbeta\ngamma\n");
        CHECK_FALSE(store->dirty());
    }

    SUBCASE("an accepted move is compiled like everything else") {
        const auto outcome =
            dispatch_tool("move", R"({"first":1,"last":1,"before":4})", *store, render, strict);
        CHECK(outcome.ok);
        CHECK(store->source() == "beta\ngamma\nalpha\n");
        CHECK(render.compiles == 1);
        CHECK(outcome.lines_changed == 0);  // rearranging still writes nothing
    }

    SUBCASE("vision off means no screenshot rides along") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"beta","new_string":"delta"})", *store, render,
                          {.screenshot = false, .strict = true});
        CHECK(outcome.ok);
        CHECK(render.captures == 0);
        CHECK(outcome.image.empty());
    }

    SUBCASE("driver warnings survive an accepted change") {
        render.compile_log = "warning: unused variable";
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"beta","new_string":"delta"})", *store, render, strict);
        CHECK(outcome.ok);
        CHECK(outcome.text.find("unused variable") != std::string::npos);
    }
}

TEST_CASE("strict mode refuses over-long lines before it bothers the compiler") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "short\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    const ToolOptions strict{.strict = true, .max_line_length = 20};

    SUBCASE("a long line is named, with its length") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"short","new_string":"0123456789012345678901"})",
                          *store, render, strict);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("line 1 is 22 characters") != std::string::npos);
        CHECK(outcome.text.find("20-character limit") != std::string::npos);
        CHECK(store->source() == "short\n");
        CHECK_FALSE(store->dirty());
        CHECK(render.compiles == 0);  // refused before the GPU was troubled
    }

    SUBCASE("exactly at the limit is allowed") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"short","new_string":"01234567890123456789"})",
                          *store, render, strict);
        CHECK(outcome.ok);
        CHECK(render.compiles == 1);
    }

    SUBCASE("a long line the shader already had is not this edit's fault") {
        store->set_source("a line that was already far too long to pass\nshort\n");
        const auto outcome = dispatch_tool(
            "edit", R"({"old_string":"short","new_string":"tiny"})", *store, render, strict);
        CHECK(outcome.ok);
        CHECK(store->source().find("tiny") != std::string::npos);
    }

    SUBCASE("0 lifts the limit") {
        const auto outcome =
            dispatch_tool("edit", R"({"old_string":"short","new_string":"0123456789012345678901"})",
                          *store, render, {.strict = true, .max_line_length = 0});
        CHECK(outcome.ok);
    }
}

TEST_CASE("strict mode has no compile step and no whole-shader rewrite") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "alpha\n"));
    REQUIRE(store.has_value());
    FakeRender render{&*store};
    // write asked for, and still refused: this is the mode that exists to
    // stop exactly that.
    const ToolOptions strict{.write = true, .strict = true};

    SUBCASE("compile answers that there is nothing to do, without failing") {
        const auto outcome = dispatch_tool("compile", "{}", *store, render, strict);
        CHECK(outcome.ok);
        CHECK(outcome.text.find("no separate compile step") != std::string::npos);
        CHECK(render.compiles == 0);
    }

    SUBCASE("write is refused with the reason") {
        const auto outcome =
            dispatch_tool("write", R"({"content":"everything else\n"})", *store, render, strict);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.text.find("small enough to check") != std::string::npos);
        CHECK(store->source() == "alpha\n");
    }
}

TEST_CASE("the tool set in strict mode drops what it has made redundant") {
    auto names = [](const std::vector<ToolSpec>& specs) {
        std::string joined;
        for (const auto& spec : specs) joined += spec.name + " ";
        return joined;
    };

    CHECK(names(tool_specs({.strict = true})) == "read edit move screenshot ");
    CHECK(names(tool_specs({.write = true, .strict = true})) == "read edit move screenshot ");
    CHECK(names(tool_specs({.screenshot = false, .strict = true})) == "read edit move ");
}

TEST_CASE("the edit tool states every condition a strict run will hold it to") {
    auto edit_description = [](const ToolOptions& options) {
        for (const auto& spec : tool_specs(options))
            if (spec.name == "edit") return spec.description;
        return std::string{};
    };

    const std::string strict =
        edit_description({.max_edit_size = 12, .strict = true, .max_line_length = 100});
    CHECK(strict.find("at most 12 lines") != std::string::npos);
    CHECK(strict.find("longer than 100 characters") != std::string::npos);
    CHECK(strict.find("compiles with the change in place") != std::string::npos);
    CHECK(strict.find("nothing is changed at all") != std::string::npos);
    CHECK(strict.find("screenshot of the result") != std::string::npos);

    // A limit that is off is not described, or the model works around a rule
    // that was never there.
    const std::string loose =
        edit_description({.max_edit_size = 0, .strict = true, .max_line_length = 0});
    CHECK(loose.find("at most") == std::string::npos);
    CHECK(loose.find("characters") == std::string::npos);
    CHECK(loose.find("compiles with the change in place") != std::string::npos);

    CHECK(edit_description({.screenshot = false, .strict = true}).find("screenshot") ==
          std::string::npos);
}

TEST_CASE("the edit tool tells the model the current size limit") {
    auto edit_description = [](const ToolOptions& options) {
        for (const auto& spec : tool_specs(options))
            if (spec.name == "edit") return spec.description;
        return std::string{};
    };

    CHECK(edit_description({}).find("at most 20 lines") != std::string::npos);
    CHECK(edit_description({.max_edit_size = 7}).find("at most 7 lines") != std::string::npos);
    // The exemption is worth stating: a model that thinks its comments are
    // charged for writes fewer of them.
    CHECK(edit_description({}).find("// comment do not count") != std::string::npos);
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
