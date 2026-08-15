#include "util/utf8.hpp"

namespace slop {
namespace {

bool is_continuation(unsigned char byte) { return (byte & 0xC0) == 0x80; }

// How many bytes the sequence starting with this byte occupies, or 0 when it
// is not a leading byte at all.
size_t sequence_length(unsigned char byte) {
    if (byte < 0x80) return 1;
    if ((byte & 0xE0) == 0xC0) return 2;
    if ((byte & 0xF0) == 0xE0) return 3;
    if ((byte & 0xF8) == 0xF0) return 4;
    return 0;
}

}  // namespace

std::string_view utf8_drop_partial_tail(std::string_view text) {
    if (text.empty()) return text;

    // A sequence is four bytes at most, so a truncated one has at most three
    // continuation bytes hanging off the end.
    size_t continuations = 0;
    while (continuations < 3 && continuations < text.size() &&
           is_continuation(static_cast<unsigned char>(text[text.size() - 1 - continuations])))
        ++continuations;

    // Continuations all the way down: the leading byte was cut off before this
    // view started, and there is no whole character in here at all.
    if (continuations == text.size()) return {};

    const auto leader = static_cast<unsigned char>(text[text.size() - 1 - continuations]);
    const size_t needed = sequence_length(leader);
    // needed == 0 is a byte that is neither ASCII nor a leader, which means the
    // text was not UTF-8 to begin with -- not something to fix by truncating.
    if (needed == 0 || needed <= continuations + 1) return text;
    return text.substr(0, text.size() - continuations - 1);
}

std::string_view utf8_tail(std::string_view text, size_t max_bytes) {
    if (text.size() <= max_bytes) return text;

    std::string_view tail = text.substr(text.size() - max_bytes);
    // The cut may have landed inside a character; step forward off it.
    size_t skip = 0;
    while (skip < tail.size() && is_continuation(static_cast<unsigned char>(tail[skip]))) ++skip;
    return tail.substr(skip);
}

}  // namespace slop
