#include <doctest/doctest.h>

#include "shader/default_shader.hpp"
#include "shader/store.hpp"
#include "support.hpp"

using namespace slop;
using slop::test::TempDir;

TEST_CASE("ShaderStore::load keeps the file byte for byte") {
    TempDir dir;
    const std::string source = "line one\nline two\n";
    auto store = ShaderStore::load(dir.file("s.glsl", source));
    REQUIRE(store.has_value());
    CHECK(store->source() == source);
    CHECK_FALSE(store->dirty());  // loading is not an edit
}

TEST_CASE("ShaderStore::replace is exact and refuses ambiguity") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "aaa BBB aaa\n"));
    REQUIRE(store.has_value());

    SUBCASE("absent text is an error, not a silent no-op") {
        auto count = store->replace("zzz", "y", false);
        REQUIRE_FALSE(count.has_value());
        CHECK(count.error().message.find("not found") != std::string::npos);
        CHECK_FALSE(store->dirty());
    }

    SUBCASE("more than one match is an error unless replace_all") {
        auto count = store->replace("aaa", "c", false);
        REQUIRE_FALSE(count.has_value());
        CHECK(count.error().message.find("more than once") != std::string::npos);
        CHECK(store->source() == "aaa BBB aaa\n");  // untouched
    }

    SUBCASE("replace_all rewrites every occurrence") {
        auto count = store->replace("aaa", "c", true);
        REQUIRE(count.has_value());
        CHECK(*count == 2);
        CHECK(store->source() == "c BBB c\n");
        CHECK(store->dirty());
    }

    SUBCASE("a unique match replaces once") {
        auto count = store->replace("BBB", "x", false);
        REQUIRE(count.has_value());
        CHECK(*count == 1);
        CHECK(store->source() == "aaa x aaa\n");
    }

    SUBCASE("empty old_string is rejected") {
        CHECK_FALSE(store->replace("", "x", false).has_value());
    }
}

TEST_CASE("ShaderStore::replace_all terminates when the replacement contains the needle") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("s.glsl", "a a\n"));
    REQUIRE(store.has_value());
    auto count = store->replace("a", "aa", true);
    REQUIRE(count.has_value());
    CHECK(*count == 2);
    CHECK(store->source() == "aa aa\n");
}

TEST_CASE("ShaderStore::numbered is 1-based and emits no phantom trailing line") {
    TempDir dir;

    SUBCASE("file ending in a newline") {
        auto store = ShaderStore::load(dir.file("a.glsl", "one\ntwo\n"));
        REQUIRE(store.has_value());
        const auto text = store->numbered();
        CHECK(text.find("    1\tone\n") != std::string::npos);
        CHECK(text.find("    2\ttwo\n") != std::string::npos);
        CHECK(text.find("    3") == std::string::npos);
    }

    SUBCASE("file without a trailing newline") {
        auto store = ShaderStore::load(dir.file("b.glsl", "one\ntwo"));
        REQUIRE(store.has_value());
        const auto text = store->numbered();
        CHECK(text.find("    2\ttwo\n") != std::string::npos);
        CHECK(text.find("    3") == std::string::npos);
    }

    SUBCASE("empty file") {
        auto store = ShaderStore::load(dir.file("c.glsl", ""));
        REQUIRE(store.has_value());
        CHECK(store->numbered().find("    2") == std::string::npos);
    }
}

TEST_CASE("ShaderStore::move_lines rearranges without retyping") {
    TempDir dir;

    SUBCASE("a block moves up, and the lines it passes keep their order") {
        auto store = ShaderStore::load(dir.file("a.glsl", "a\nb\nc\nd\ne\n"));
        REQUIRE(store.has_value());
        auto moved = store->move_lines(4, 5, 2);
        REQUIRE(moved.has_value());
        CHECK(*moved == 2);
        CHECK(store->source() == "a\nd\ne\nb\nc\n");
        CHECK(store->dirty());
    }

    SUBCASE("a block moves down, with `before` numbered as the model read it") {
        auto store = ShaderStore::load(dir.file("b.glsl", "a\nb\nc\nd\ne\n"));
        REQUIRE(store.has_value());
        REQUIRE(store->move_lines(1, 2, 5).has_value());
        CHECK(store->source() == "c\nd\na\nb\ne\n");
    }

    SUBCASE("one past the last line means the end") {
        auto store = ShaderStore::load(dir.file("c.glsl", "a\nb\nc\n"));
        REQUIRE(store.has_value());
        REQUIRE(store->move_lines(1, 1, 4).has_value());
        CHECK(store->source() == "b\nc\na\n");
    }

    SUBCASE("a file with no trailing newline keeps having none") {
        auto store = ShaderStore::load(dir.file("d.glsl", "a\nb\nc"));
        REQUIRE(store.has_value());
        REQUIRE(store->move_lines(3, 3, 1).has_value());
        CHECK(store->source() == "c\na\nb");
    }

    SUBCASE("out of range is refused, and changes nothing") {
        auto store = ShaderStore::load(dir.file("e.glsl", "a\nb\nc\n"));
        REQUIRE(store.has_value());
        CHECK_FALSE(store->move_lines(0, 2, 1).has_value());
        CHECK_FALSE(store->move_lines(2, 1, 1).has_value());   // last before first
        CHECK_FALSE(store->move_lines(1, 4, 1).has_value());   // past the end
        CHECK_FALSE(store->move_lines(1, 2, 5).has_value());   // nowhere to land
        CHECK_FALSE(store->move_lines(1, 2, 0).has_value());
        CHECK(store->source() == "a\nb\nc\n");
        CHECK_FALSE(store->dirty());
    }

    SUBCASE("a move that would change nothing says so instead of pretending") {
        auto store = ShaderStore::load(dir.file("f.glsl", "a\nb\nc\n"));
        REQUIRE(store.has_value());
        CHECK_FALSE(store->move_lines(2, 2, 2).has_value());  // before itself
        CHECK_FALSE(store->move_lines(2, 2, 3).has_value());  // just after itself
        CHECK_FALSE(store->move_lines(1, 3, 2).has_value());  // inside the block
        CHECK_FALSE(store->dirty());
    }

    SUBCASE("an empty shader has nothing to move") {
        auto store = ShaderStore::load(dir.file("g.glsl", ""));
        REQUIRE(store.has_value());
        CHECK_FALSE(store->move_lines(1, 1, 2).has_value());
    }
}

TEST_CASE("ShaderStore edits stay in memory until save, and mark_clean clears dirty") {
    TempDir dir;
    const auto path = dir.file("s.glsl", "original\n");
    auto store = ShaderStore::load(path);
    REQUIRE(store.has_value());

    store->set_source("edited\n");
    CHECK(store->dirty());
    CHECK(slop::test::read_file(path) == "original\n");  // nothing written yet

    REQUIRE(store->save().has_value());
    CHECK(slop::test::read_file(path) == "edited\n");

    store->mark_clean();
    CHECK_FALSE(store->dirty());
}

TEST_CASE("a missing file starts from the built-in shader instead of failing") {
    TempDir dir;
    const auto path = dir.path() / "not-there.glsl";

    auto store = ShaderStore::load(path);
    REQUIRE(store.has_value());
    CHECK(store->from_default());
    CHECK(store->source() == kDefaultShader);
    CHECK(store->path() == path);          // remembered for the first save
    CHECK_FALSE(store->dirty());           // nothing to write yet
    CHECK_FALSE(std::filesystem::exists(path));  // and nothing was written

    // It only reaches disk once something asks for it.
    store->set_source("edited\n");
    CHECK(store->dirty());
    REQUIRE(store->save().has_value());
    CHECK(slop::test::read_file(path) == "edited\n");
}

TEST_CASE("the built-in shader satisfies the documented contract") {
    // If these ever drift, every fresh start renders the fallback instead.
    const std::string_view source = kDefaultShader;
    CHECK(source.starts_with("#version 330 core"));
    CHECK(source.find("uniform float fTime;") != std::string_view::npos);
    CHECK(source.find("uniform vec2 v2Resolution;") != std::string_view::npos);
    CHECK(source.find("layout(location = 0) out vec4 v4FragColor;") != std::string_view::npos);
}

TEST_CASE("a file that exists but cannot be read is still an error") {
    TempDir dir;
    // A directory exists, so the fallback must not trigger, but it cannot be
    // read as a shader either.
    const auto path = dir.path() / "subdir";
    std::filesystem::create_directory(path);

    auto store = ShaderStore::load(path);
    CHECK_FALSE(store.has_value());
}

TEST_CASE("an existing file is loaded, not replaced by the default") {
    TempDir dir;
    auto store = ShaderStore::load(dir.file("real.glsl", "mine\n"));
    REQUIRE(store.has_value());
    CHECK_FALSE(store->from_default());
    CHECK(store->source() == "mine\n");
}
