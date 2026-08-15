#include <doctest/doctest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "support.hpp"
#include "util/font.hpp"

using namespace slop;
namespace fs = std::filesystem;

namespace {

// The first four bytes are all is_font_file() looks at; the rest is padding so
// the file is not suspiciously short.
std::string fake_font(std::string_view magic = std::string_view("\0\1\0\0", 4)) {
    return std::string(magic) + std::string(256, '\0');
}

}  // namespace

TEST_CASE("is_font_file accepts sfnt signatures and nothing else") {
    slop::test::TempDir dir;

    CHECK(is_font_file(dir.file("truetype.ttf", fake_font())));
    CHECK(is_font_file(dir.file("opentype.otf", fake_font("OTTO"))));
    CHECK(is_font_file(dir.file("collection.ttc", fake_font("ttcf"))));
    CHECK(is_font_file(dir.file("apple.ttf", fake_font("true"))));

    CHECK_FALSE(is_font_file(dir.file("image.ttf", "\x89PNG\r\n\x1a\n")));
    CHECK_FALSE(is_font_file(dir.file("empty.ttf", "")));
    CHECK_FALSE(is_font_file(dir.file("stub.ttf", "OT")));  // shorter than the signature
    CHECK_FALSE(is_font_file(dir.path() / "absent.ttf"));
    CHECK_FALSE(is_font_file(dir.path()));  // a directory is not a font
}

TEST_CASE("find_font prefers by name, then by directory") {
    slop::test::TempDir first;
    slop::test::TempDir second;
    const std::array<std::string_view, 2> names{"best.ttf", "worse.ttf"};
    const std::array<fs::path, 2> dirs{first.path(), second.path()};

    SUBCASE("name order beats directory order") {
        first.file("worse.ttf", fake_font());
        second.file("best.ttf", fake_font());
        const auto found = find_font(dirs, names);
        REQUIRE(found.has_value());
        CHECK(found->filename() == "best.ttf");
    }

    SUBCASE("the same name in two directories goes to the first") {
        first.file("best.ttf", fake_font());
        second.file("best.ttf", fake_font());
        const auto found = find_font(dirs, names);
        REQUIRE(found.has_value());
        CHECK(*found == first.path() / "best.ttf");
    }

    SUBCASE("nested directories are searched") {
        fs::create_directories(second.path() / "truetype" / "vendor");
        const auto nested = second.path() / "truetype" / "vendor" / "worse.ttf";
        std::ofstream(nested, std::ios::binary) << fake_font();
        const auto found = find_font(dirs, names);
        REQUIRE(found.has_value());
        CHECK(*found == nested);
    }

    SUBCASE("the name match is case-insensitive") {
        first.file("BeSt.TTF", fake_font());
        const auto found = find_font(dirs, names);
        REQUIRE(found.has_value());
        CHECK(found->filename() == "BeSt.TTF");
    }

    SUBCASE("a file with the right name but the wrong contents is skipped") {
        first.file("best.ttf", "not a font at all");
        second.file("worse.ttf", fake_font());
        const auto found = find_font(dirs, names);
        REQUIRE(found.has_value());
        CHECK(found->filename() == "worse.ttf");
    }

    SUBCASE("nothing matching, or nothing to match, finds nothing") {
        first.file("other.ttf", fake_font());
        CHECK_FALSE(find_font(dirs, names).has_value());
        CHECK_FALSE(find_font(dirs, {}).has_value());
        CHECK_FALSE(find_font({}, names).has_value());
    }

    SUBCASE("a missing directory is skipped, not an error") {
        const std::array<fs::path, 2> with_missing{first.path() / "nope", second.path()};
        second.file("best.ttf", fake_font());
        const auto found = find_font(with_missing, names);
        REQUIRE(found.has_value());
        CHECK(*found == second.path() / "best.ttf");
    }
}

TEST_CASE("the system search is configured, whatever this machine has installed") {
    CHECK_FALSE(system_font_dirs().empty());
    CHECK_FALSE(preferred_font_names().empty());

    // Whatever it returns must be usable: the overlay loads it unconditionally.
    if (const auto found = find_system_font()) CHECK(is_font_file(*found));
}
