#include "app/stderr_sink.hpp"

#include <poll.h>
#include <unistd.h>

#include <cstdio>
#include <optional>
#include <string>

#include "util/log.hpp"

namespace slop {
namespace {

// Tool results can be a whole shader or a driver log; keep the summary readable.
std::string_view first_line(std::string_view text, size_t limit = 120) {
    const auto newline = text.find('\n');
    auto line = text.substr(0, newline == std::string_view::npos ? text.size() : newline);
    return line.substr(0, limit);
}

// Reads one line without ever blocking indefinitely, so a cancel arriving while
// the question is on screen is still noticed. nullopt on cancel, EOF or error.
std::optional<std::string> read_line_or_cancel(const CancelToken& cancel) {
    std::string line;
    for (;;) {
        if (cancel.cancelled()) return std::nullopt;

        pollfd waiting{STDIN_FILENO, POLLIN, 0};
        const int ready = ::poll(&waiting, 1, 100);
        if (ready < 0) return std::nullopt;
        if (ready == 0) continue;

        char buffer[256];
        const ssize_t got = ::read(STDIN_FILENO, buffer, sizeof(buffer));
        if (got <= 0) return std::nullopt;

        for (ssize_t at = 0; at < got; ++at) {
            if (buffer[at] == '\n') return line;
            line += buffer[at];
        }
    }
}

}  // namespace

void StderrSink::end_line() {
    if (!mid_line_) return;
    std::fputc('\n', stderr);
    std::fflush(stderr);
    mid_line_ = false;
}

void StderrSink::render(const AgentEvent& event) {
    switch (event.kind) {
        case AgentEvent::Kind::AssistantDelta:
            if (event.text.empty()) return;
            std::fwrite(event.text.data(), 1, event.text.size(), stderr);
            std::fflush(stderr);
            mid_line_ = event.text.back() != '\n';
            return;

        case AgentEvent::Kind::ToolCall:
            end_line();
            log::info("-> {} {}", event.name, first_line(event.text));
            return;

        case AgentEvent::Kind::ToolResult:
            end_line();
            if (event.ok)
                log::info("<- {} ok: {}", event.name, first_line(event.text));
            else
                log::warn("<- {} failed: {}", event.name, first_line(event.text));
            return;

        case AgentEvent::Kind::Error:
            end_line();
            log::error("{}", event.text);
            return;

        case AgentEvent::Kind::TurnEnd:
            end_line();
            return;
    }
}

bool ask_retry_on_terminal(const CancelToken& cancel, std::string_view reason, int attempts) {
    if (isatty(STDIN_FILENO) == 0) return false;

    log::warn("{} consecutive failures: {}", attempts, reason);
    std::fputs("[ask] keep retrying? the turn resumes where it left off [Y/n] ", stderr);
    std::fflush(stderr);

    const auto answer = read_line_or_cancel(cancel);
    if (!answer) {
        std::fputc('\n', stderr);
        return false;
    }
    return answer->empty() || (*answer)[0] == 'y' || (*answer)[0] == 'Y';
}

}  // namespace slop
