#include <doctest/doctest.h>

#include "shader/store.hpp"
#include "support.hpp"

using namespace slop;
using slop::test::TempDir;

TEST_CASE("ShaderStore::load reports a missing file rather than inventing one") {
    TempDir dir;
    auto store = ShaderStore::load(dir.path() / "nope.glsl");
    REQUIRE_FALSE(store.has_value());
    CHECK(store.error().message.find("cannot open") != std::string::npos);
}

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
