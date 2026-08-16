#include "shader/diagnostics.hpp"

#include <algorithm>
#include <format>

namespace slop {
namespace {

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

// Reads the number starting at `at` into `value` and returns the position just
// past it. Absurd values are clamped rather than overflowed: this runs on
// whatever the driver felt like printing.
size_t read_number(std::string_view text, size_t at, int& value) {
    long long accumulated = 0;
    size_t end = at;
    while (end < text.size() && is_digit(text[end])) {
        accumulated = std::min(accumulated * 10 + (text[end] - '0'), 100'000'000LL);
        ++end;
    }
    value = static_cast<int>(accumulated);
    return end;
}

}  // namespace

std::vector<std::string_view> split_lines(std::string_view source) {
    std::vector<std::string_view> lines;
    for (size_t at = 0; at <= source.size();) {
        const auto end = source.find('\n', at);
        if (end == std::string_view::npos) {
            lines.push_back(source.substr(at));
            break;
        }
        lines.push_back(source.substr(at, end - at));
        at = end + 1;
        if (at == source.size()) break;  // the trailing newline ends the file
    }
    return lines;
}

std::vector<int> error_lines(std::string_view log) {
    std::vector<int> found;

    for (size_t at = 0; at < log.size();) {
        // Only at the start of a run of digits: the middle of `1008` is not a
        // source-string index, and stepping into it would find one anyway.
        if (!is_digit(log[at]) || (at > 0 && is_digit(log[at - 1]))) {
            ++at;
            continue;
        }

        int source_string = 0;  // always 0 in practice; read only to get past it
        const size_t after = read_number(log, at, source_string);
        if (after >= log.size()) break;

        const char separator = log[after];  // `0:12` or `0(12)`, and nothing else
        if (separator != ':' && separator != '(') {
            at = after;
            continue;
        }
        if (after + 1 >= log.size() || !is_digit(log[after + 1])) {
            at = after + 1;
            continue;
        }

        int line = 0;
        if (separator == ':') {  // 0:12(5): error  /  ERROR: 0:12: message
            at = read_number(log, after + 1, line);
        } else {  // 0(12) : error C1008
            const size_t end = read_number(log, after + 1, line);
            if (end >= log.size() || log[end] != ')') {
                at = after + 1;
                continue;
            }
            at = end + 1;
        }

        if (line > 0) found.push_back(line);
    }

    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

std::string excerpt_around(std::string_view source, const std::vector<int>& lines, int context,
                           int max_lines) {
    if (lines.empty() || max_lines <= 0) return {};

    const auto text = split_lines(source);
    const int count = static_cast<int>(text.size());

    // Which lines to show, as a flat set of flags: the ranges are small and
    // merging them by hand is more code than deciding line by line.
    std::vector<bool> show(static_cast<size_t>(count), false);
    int shown = 0;
    for (const int line : lines) {
        if (line < 1 || line > count) continue;  // a log naming a line we do not have
        for (int near = std::max(1, line - context); near <= std::min(count, line + context);
             ++near) {
            if (show[static_cast<size_t>(near - 1)]) continue;
            if (shown >= max_lines) break;
            show[static_cast<size_t>(near - 1)] = true;
            ++shown;
        }
    }
    if (shown == 0) return {};

    std::string out;
    bool gap = false;  // something was skipped since the last line printed
    for (int line = 1; line <= count; ++line) {
        if (!show[static_cast<size_t>(line - 1)]) {
            gap = !out.empty();
            continue;
        }
        if (gap) out += "  ...\n";
        gap = false;
        out += std::format("{:5}\t{}\n", line, text[static_cast<size_t>(line - 1)]);
    }
    if (gap) out += "  ...\n";  // the excerpt stops short of the end of the shader
    return out;
}

}  // namespace slop
