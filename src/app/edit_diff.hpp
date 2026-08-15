#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slop {

// One line of the diff, without its marker. `Note` is the standalone remark
// about replace_all, which belongs to neither side of the change.
struct EditDiffLine {
    enum class Kind { Removed, Added, Note };

    Kind kind = Kind::Removed;
    std::string text;
};

// The diff as lines, for a display with its own idea of colour -- the overlay
// draws ImGui colours, not escape sequences. Same nullopt rule as below.
std::optional<std::vector<EditDiffLine>> parse_edit_diff(std::string_view arguments_json);

// Renders an `edit` tool call's arguments as a diff: every line of old_string
// as a red `-`, every line of new_string as a green `+`. No matching and no
// hunks -- the two sides are what the model asked for verbatim, and a real
// line-up of two short snippets reads worse than both blocks in full.
//
// nullopt when the arguments are not an edit this understands (invalid JSON,
// missing or non-string fields, both sides empty), and the caller should print
// the raw arguments instead rather than hide something it failed to parse.
//
// The result has no trailing newline and no indentation of its own; the caller
// indents the block. Colour follows ansi::enabled().
std::optional<std::string> format_edit_diff(std::string_view arguments_json);

}  // namespace slop
