#include "app/edit_diff.hpp"

#include <nlohmann/json.hpp>

#include "util/ansi.hpp"

namespace slop {
namespace {

using nlohmann::json;

// One line per line of text. A trailing newline ends the last line rather than
// starting an empty one, which is how `diff` shows it too.
void append_side(std::vector<EditDiffLine>& out, std::string_view text, EditDiffLine::Kind kind) {
    while (!text.empty()) {
        const auto end = text.find('\n');
        out.push_back(EditDiffLine{kind, std::string(text.substr(0, end))});
        if (end == std::string_view::npos) return;
        text.remove_prefix(end + 1);
    }
}

char marker_for(EditDiffLine::Kind kind) {
    switch (kind) {
        case EditDiffLine::Kind::Removed: return '-';
        case EditDiffLine::Kind::Added:   return '+';
        case EditDiffLine::Kind::Note:    return '\0';
    }
    return '\0';
}

ansi::Style style_for(EditDiffLine::Kind kind) {
    switch (kind) {
        case EditDiffLine::Kind::Removed: return ansi::Style::Red;
        case EditDiffLine::Kind::Added:   return ansi::Style::Green;
        case EditDiffLine::Kind::Note:    return ansi::Style::Dim;
    }
    return ansi::Style::Dim;
}

const std::string* string_field(const json& args, const char* name) {
    const auto found = args.find(name);
    if (found == args.end() || !found->is_string()) return nullptr;
    return found->get_ptr<const std::string*>();
}

}  // namespace

std::optional<std::vector<EditDiffLine>> parse_edit_diff(std::string_view arguments_json) {
    const json args = json::parse(arguments_json, nullptr, false);
    if (args.is_discarded() || !args.is_object()) return std::nullopt;

    const std::string* old_string = string_field(args, "old_string");
    const std::string* new_string = string_field(args, "new_string");
    if (old_string == nullptr || new_string == nullptr) return std::nullopt;
    if (old_string->empty() && new_string->empty()) return std::nullopt;

    std::vector<EditDiffLine> lines;
    // Worth a line of its own: the same diff means something quite different
    // when it is applied everywhere it matches.
    const auto all = args.find("replace_all");
    if (all != args.end() && all->is_boolean() && all->get<bool>())
        lines.push_back(EditDiffLine{EditDiffLine::Kind::Note, "(every occurrence)"});

    append_side(lines, *old_string, EditDiffLine::Kind::Removed);
    append_side(lines, *new_string, EditDiffLine::Kind::Added);
    return lines;
}

std::optional<std::string> format_edit_diff(std::string_view arguments_json) {
    const auto lines = parse_edit_diff(arguments_json);
    if (!lines) return std::nullopt;

    std::string out;
    for (const auto& line : *lines) {
        if (!out.empty()) out += '\n';
        const char marker = marker_for(line.kind);
        const std::string text =
            marker == '\0' ? line.text : std::string(1, marker) + ' ' + line.text;
        out += ansi::paint(style_for(line.kind), text);
    }
    return out;
}

}  // namespace slop
