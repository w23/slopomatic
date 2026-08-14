#include "agent/observer.hpp"

#include <cstdio>

#include "util/log.hpp"

namespace slop {
namespace {

// Tool results can be a whole shader or a driver log; keep the one-line
// summary readable.
std::string_view first_line(std::string_view text, size_t limit = 120) {
    const auto newline = text.find('\n');
    auto line = text.substr(0, newline == std::string_view::npos ? text.size() : newline);
    return line.substr(0, limit);
}

}  // namespace

void StderrObserver::end_line() {
    if (!mid_line_) return;
    std::fputc('\n', stderr);
    std::fflush(stderr);
    mid_line_ = false;
}

void StderrObserver::on_assistant_delta(std::string_view text) {
    if (text.empty()) return;
    std::fwrite(text.data(), 1, text.size(), stderr);
    std::fflush(stderr);
    mid_line_ = text.back() != '\n';
}

void StderrObserver::on_tool_call(std::string_view name, std::string_view arguments_json) {
    end_line();
    log::info("-> {} {}", name, first_line(arguments_json));
}

void StderrObserver::on_tool_result(std::string_view name, bool ok, std::string_view summary) {
    end_line();
    if (ok)
        log::info("<- {} ok: {}", name, first_line(summary));
    else
        log::warn("<- {} failed: {}", name, first_line(summary));
}

void StderrObserver::on_error(std::string_view message) {
    end_line();
    log::error("{}", message);
}

void StderrObserver::on_turn_end() {
    end_line();
}

}  // namespace slop
