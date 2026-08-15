#pragma once

#include <cstddef>
#include <string_view>

// Just enough UTF-8 to keep a byte stream that was cut at an arbitrary point
// from reaching a text renderer as half a character. Nothing here validates:
// the input is assumed to be UTF-8 that has been truncated, not corrupted.
//
// stderr never needs any of this -- a terminal reassembles a character split
// across two writes. ImGui does not: it draws the leftover byte as a
// replacement glyph, which flickers away on the next frame.
namespace slop {

// text without an incomplete multi-byte sequence at its end.
std::string_view utf8_drop_partial_tail(std::string_view text);

// The last max_bytes bytes or fewer, starting at a character boundary.
std::string_view utf8_tail(std::string_view text, size_t max_bytes);

}  // namespace slop
