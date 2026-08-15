#include "app/edit_diff.hpp"

#include <nlohmann/json.hpp>

#include "util/ansi.hpp"

namespace slop {
namespace {

using nlohmann::json;

// One marked line per line of text. A trailing newline ends the last line
// rather than starting an empty one, which is how `diff` shows it too.
void append_side(std::string& out, std::string_view text, char marker, ansi::Style style) {
    while (!text.empty()) {
        const auto end = text.find('\n');
        const std::string_view line = text.substr(0, end);
        if (!out.empty()) out += '\n';
        out += ansi::paint(style, std::string(1, marker) + ' ' + std::string(line));
        if (end == std::string_view::npos) return;
        text.remove_prefix(end + 1);
    }
}

const std::string* string_field(const json& args, const char* name) {
    const auto found = args.find(name);
    if (found == args.end() || !found->is_string()) return nullptr;
    return found->get_ptr<const std::string*>();
}

}  // namespace

std::optional<std::string> format_edit_diff(std::string_view arguments_json) {
    const json args = json::parse(arguments_json, nullptr, false);
    if (args.is_discarded() || !args.is_object()) return std::nullopt;

    const std::string* old_string = string_field(args, "old_string");
    const std::string* new_string = string_field(args, "new_string");
    if (old_string == nullptr || new_string == nullptr) return std::nullopt;
    if (old_string->empty() && new_string->empty()) return std::nullopt;

    std::string out;
    // Worth a line of its own: the same diff means something quite different
    // when it is applied everywhere it matches.
    const auto all = args.find("replace_all");
    if (all != args.end() && all->is_boolean() && all->get<bool>())
        out += ansi::paint(ansi::Style::Dim, "(every occurrence)");

    append_side(out, *old_string, '-', ansi::Style::Red);
    append_side(out, *new_string, '+', ansi::Style::Green);
    return out;
}

}  // namespace slop
