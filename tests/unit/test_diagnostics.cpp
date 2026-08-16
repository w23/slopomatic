#include <doctest/doctest.h>

#include <algorithm>

#include "shader/diagnostics.hpp"

using namespace slop;

TEST_CASE("compiler logs are read for the lines they name") {
    // Mesa and glslang: source string, line, column.
    CHECK(error_lines("0:12(5): error: syntax error, unexpected '}'") == std::vector<int>{12});
    CHECK(error_lines("ERROR: 0:7: 'v4Colour' : undeclared identifier") == std::vector<int>{7});
    // NVIDIA, whose error codes are full of digits that are not line numbers.
    CHECK(error_lines("0(12) : error C1008: undefined variable \"q\"") == std::vector<int>{12});

    SUBCASE("several errors come back sorted and deduplicated") {
        CHECK(error_lines("0:9(1): error: one\n0:4(2): error: two\n0:9(8): error: three") ==
              std::vector<int>{4, 9});
    }
    SUBCASE("a log in no format we know yields nothing, which is not a failure") {
        CHECK(error_lines("could not link the program").empty());
        CHECK(error_lines("").empty());
    }
}

TEST_CASE("the excerpt quotes the shader around the lines that failed") {
    const std::string source = "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\n";

    SUBCASE("with context either side, numbered as read numbers it") {
        // No marker before the first line: the numbers already say where this
        // starts, and a leading `...` is noise in every excerpt that has one.
        const std::string out = excerpt_around(source, {4}, 1);
        CHECK(out == "    3\tthree\n    4\tfour\n    5\tfive\n  ...\n");
    }

    SUBCASE("separate errors are separate, and touching ones merge") {
        CHECK(excerpt_around(source, {2, 9}, 1).find("...") != std::string::npos);
        const std::string merged = excerpt_around(source, {4, 5}, 1);
        CHECK(merged.find("    3\tthree") != std::string::npos);
        CHECK(merged.find("    6\tsix") != std::string::npos);
        // One run of lines, so only the gaps at either end.
        CHECK(merged.find("four\n  ...") == std::string::npos);
    }

    SUBCASE("a cap stops a log full of errors echoing the whole shader back") {
        const std::string out = excerpt_around(source, {1, 3, 5, 7, 9}, 1, 4);
        CHECK(std::count(out.begin(), out.end(), '\n') <= 8);  // 4 lines plus gap markers
    }

    SUBCASE("nothing to quote is nothing at all") {
        CHECK(excerpt_around(source, {}).empty());
        CHECK(excerpt_around(source, {99}).empty());  // a line this shader does not have
        CHECK(excerpt_around("", {1}, 1, 0).empty());
    }
}
