#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace slop {

// The shader as lines, without their terminators and numbered from 1 by their
// position. A trailing newline ends the file rather than starting an empty last
// line, which is the same convention `read` shows the model.
std::vector<std::string_view> split_lines(std::string_view source);

// Line numbers named by a GLSL compiler log. Drivers disagree on the shape --
// `0:12(5): error: ...` (Mesa, glslang) and `0(12) : error C1008: ...` (NVIDIA)
// -- and both open with a source-string index that is always 0 here, because
// there is only ever one string. An unrecognised log yields nothing, which is
// not a failure: the log itself is shown either way, and this only decides
// whether anything can be quoted alongside it. Sorted, without duplicates.
std::vector<int> error_lines(std::string_view log);

// The shader around `lines`, numbered the way `read` numbers it, with `...`
// standing in for what was skipped. Ranges that touch or overlap are merged.
// `max_lines` caps the whole excerpt, so a log naming forty errors cannot echo
// the entire shader back at the model. Empty when there is nothing to show.
std::string excerpt_around(std::string_view source, const std::vector<int>& lines,
                           int context = 3, int max_lines = 40);

}  // namespace slop
