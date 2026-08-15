#include <doctest/doctest.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "util/base64.hpp"
#include "util/cancel.hpp"
#include "util/image.hpp"
#include "util/utf8.hpp"

using namespace slop;

namespace {

std::string encode(std::string_view text) {
    return base64_encode(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

Image solid(int width, int height, uint8_t value, int channels = 3) {
    return Image{width, height, channels,
                 std::vector<uint8_t>(static_cast<size_t>(width) * height * channels, value)};
}

}  // namespace

TEST_CASE("base64 matches the RFC 4648 vectors, padding included") {
    CHECK(encode("") == "");
    CHECK(encode("f") == "Zg==");
    CHECK(encode("fo") == "Zm8=");
    CHECK(encode("foo") == "Zm9v");
    CHECK(encode("foob") == "Zm9vYg==");
    CHECK(encode("fooba") == "Zm9vYmE=");
    CHECK(encode("foobar") == "Zm9vYmFy");
}

TEST_CASE("base64 handles bytes above 0x7f without sign trouble") {
    const std::vector<uint8_t> bytes{0xff, 0xfe, 0xfd};
    CHECK(base64_encode(bytes) == "//79");
}

TEST_CASE("downscale leaves an image that already fits alone") {
    const Image source = solid(100, 50, 42);
    const Image result = downscale(source, 128);
    CHECK(result.width == 100);
    CHECK(result.height == 50);
    CHECK(result.pixels == source.pixels);
}

TEST_CASE("downscale preserves aspect ratio and clamps the long edge") {
    const Image wide = downscale(solid(1600, 900, 10), 768);
    CHECK(wide.width == 768);
    CHECK(wide.height == 432);

    const Image tall = downscale(solid(900, 1600, 10), 768);
    CHECK(tall.height == 768);
    CHECK(tall.width == 432);
}

TEST_CASE("downscale averages rather than smearing") {
    // A solid image must stay exactly that colour after any box filter.
    const Image result = downscale(solid(64, 64, 200), 8);
    CHECK(result.width == 8);
    CHECK(result.height == 8);
    for (uint8_t value : result.pixels) CHECK(static_cast<int>(value) == 200);
}

TEST_CASE("downscale never produces a zero dimension") {
    const Image result = downscale(solid(1000, 3, 5), 10);
    CHECK(result.width == 10);
    CHECK(result.height >= 1);
}

TEST_CASE("downscale of an empty image is a no-op") {
    CHECK(downscale(Image{}, 64).empty());
}

TEST_CASE("CancelToken starts clear and latches") {
    CancelToken token;
    CHECK_FALSE(token.cancelled());
    token.cancel();
    CHECK(token.cancelled());
    token.cancel();  // idempotent
    CHECK(token.cancelled());
}

TEST_CASE("sleep_or_cancel waits out its full duration when nothing happens") {
    CancelToken token;
    const auto start = std::chrono::steady_clock::now();
    const bool cancelled = token.sleep_or_cancel(std::chrono::milliseconds(200));
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK_FALSE(cancelled);
    CHECK(elapsed >= std::chrono::milliseconds(180));
}

TEST_CASE("sleep_or_cancel returns early once cancelled") {
    CancelToken token;
    std::thread canceller([&token] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        token.cancel();
    });

    const auto start = std::chrono::steady_clock::now();
    const bool cancelled = token.sleep_or_cancel(std::chrono::seconds(30));
    const auto elapsed = std::chrono::steady_clock::now() - start;
    canceller.join();

    CHECK(cancelled);
    CHECK(elapsed < std::chrono::seconds(5));  // must not sit out the 30s
}

TEST_CASE("a chunk cut inside a character does not reach the renderer as half of one") {
    const std::string cyrillic = "да";   // d0 b4 d0 b0
    const std::string emoji = "\xF0\x9F\x8E\xA8";  // one four-byte sequence

    CHECK(utf8_drop_partial_tail("plain ascii") == "plain ascii");
    CHECK(utf8_drop_partial_tail("") == "");
    CHECK(utf8_drop_partial_tail(cyrillic) == cyrillic);
    CHECK(utf8_drop_partial_tail(emoji) == emoji);

    // Every truncation of the emoji loses the whole of it, and nothing else.
    CHECK(utf8_drop_partial_tail("ok" + emoji.substr(0, 1)) == "ok");
    CHECK(utf8_drop_partial_tail("ok" + emoji.substr(0, 2)) == "ok");
    CHECK(utf8_drop_partial_tail("ok" + emoji.substr(0, 3)) == "ok");
    CHECK(utf8_drop_partial_tail(cyrillic.substr(0, 3)) == cyrillic.substr(0, 2));

    // Nothing whole in view at all, and text that was never UTF-8.
    CHECK(utf8_drop_partial_tail(emoji.substr(1, 2)) == "");
    CHECK(utf8_drop_partial_tail("\xFF\xFF") == "\xFF\xFF");
}

TEST_CASE("the tail of a growing argument list starts on a character boundary") {
    const std::string text = "abcdef";
    CHECK(utf8_tail(text, 10) == "abcdef");
    CHECK(utf8_tail(text, 6) == "abcdef");
    CHECK(utf8_tail(text, 2) == "ef");
    CHECK(utf8_tail(text, 0) == "");

    // Cutting three bytes off "аб" (four bytes) would start mid-character; the
    // leftover continuation byte is stepped over rather than drawn.
    const std::string cyrillic = "аб";
    CHECK(utf8_tail(cyrillic, 3) == "б");
    CHECK(utf8_tail(cyrillic, 2) == "б");
    CHECK(utf8_tail(cyrillic, 1) == "");
}
