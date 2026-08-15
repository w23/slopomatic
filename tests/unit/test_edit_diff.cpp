#include <doctest/doctest.h>

#include <string>

#include "app/edit_diff.hpp"
#include "util/ansi.hpp"

using namespace slop;

namespace {

// ansi's switch is global, so every test that touches it puts it back. Colour
// is off by default, which is what keeps the rest of the suite plain text.
class WithColour {
public:
    explicit WithColour(bool on) : was_(ansi::enabled()) { ansi::set_enabled(on); }
    ~WithColour() { ansi::set_enabled(was_); }
    WithColour(const WithColour&) = delete;
    WithColour& operator=(const WithColour&) = delete;

private:
    bool was_;
};

}  // namespace

TEST_CASE("an edit becomes a - / + block, one marker per line") {
    const auto diff = format_edit_diff(
        R"({"old_string":"vec3 c = vec3(1.0);\nc *= 2.0;","new_string":"vec3 c = vec3(0.0);"})");
    REQUIRE(diff.has_value());
    CHECK(*diff ==
          "- vec3 c = vec3(1.0);\n"
          "- c *= 2.0;\n"
          "+ vec3 c = vec3(0.0);");
}

TEST_CASE("a trailing newline ends the last line instead of adding an empty one") {
    const auto diff = format_edit_diff(R"({"old_string":"a\nb\n","new_string":"c\n"})");
    REQUIRE(diff.has_value());
    CHECK(*diff == "- a\n- b\n+ c");
}

TEST_CASE("an insertion has no removed side, and a deletion no added one") {
    const auto inserted = format_edit_diff(R"({"old_string":"","new_string":"gl_Position;"})");
    REQUIRE(inserted.has_value());
    CHECK(*inserted == "+ gl_Position;");

    const auto deleted = format_edit_diff(R"({"old_string":"dead();","new_string":""})");
    REQUIRE(deleted.has_value());
    CHECK(*deleted == "- dead();");
}

TEST_CASE("replace_all is called out, because it changes what the diff means") {
    const auto diff =
        format_edit_diff(R"({"old_string":"x","new_string":"y","replace_all":true})");
    REQUIRE(diff.has_value());
    CHECK(*diff == "(every occurrence)\n- x\n+ y");

    const auto once = format_edit_diff(R"({"old_string":"x","new_string":"y","replace_all":false})");
    REQUIRE(once.has_value());
    CHECK(*once == "- x\n+ y");
}

TEST_CASE("arguments that are not a recognisable edit fall back to the raw JSON") {
    CHECK(!format_edit_diff("not json at all").has_value());
    CHECK(!format_edit_diff("[1, 2, 3]").has_value());
    CHECK(!format_edit_diff(R"({"old_string":"a"})").has_value());               // no new_string
    CHECK(!format_edit_diff(R"({"old_string":7,"new_string":"a"})").has_value());  // wrong type
    CHECK(!format_edit_diff(R"({"old_string":"","new_string":""})").has_value());  // says nothing
}

TEST_CASE("with colour on, removed lines are red and added lines green") {
    const WithColour colour(true);

    const auto diff = format_edit_diff(R"({"old_string":"a","new_string":"b"})");
    REQUIRE(diff.has_value());
    CHECK(*diff == "\x1b[31m- a\x1b[0m\n\x1b[32m+ b\x1b[0m");
}

TEST_CASE("paint is a no-op while colour is off, so a redirected log stays plain") {
    const WithColour colour(false);
    CHECK(ansi::paint(ansi::Style::Red, "boom") == "boom");
    CHECK(ansi::code(ansi::Style::Red).empty());
    CHECK(ansi::reset().empty());
}
