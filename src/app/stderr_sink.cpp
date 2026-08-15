#include "app/stderr_sink.hpp"

#include <poll.h>
#include <unistd.h>

#include <cstdio>
#include <optional>
#include <string>

#include "util/log.hpp"

namespace slop {
namespace {

// Indents a block so a multi-line tool result reads as one unit in the log.
void write_block(std::string_view prefix, std::string_view text) {
    std::fwrite(prefix.data(), 1, prefix.size(), stderr);
    for (char character : text) {
        std::fputc(character, stderr);
        if (character == '\n') std::fputs("      ", stderr);
    }
    if (text.empty() || text.back() != '\n') std::fputc('\n', stderr);
    std::fflush(stderr);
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

// stderr always carries the whole transcript, untruncated. It is the log: a
// record you cannot reconstruct afterwards is not worth keeping, and it is
// trivially redirected when the noise is unwanted.
void StderrSink::render(const AgentEvent& event) {
    switch (event.kind) {
        case AgentEvent::Kind::AssistantDelta:
            if (event.text.empty()) return;
            if (reasoning_) {
                end_line();
                reasoning_ = false;
            }
            std::fwrite(event.text.data(), 1, event.text.size(), stderr);
            std::fflush(stderr);
            mid_line_ = event.text.back() != '\n';
            return;

        case AgentEvent::Kind::ReasoningDelta:
            if (event.text.empty()) return;
            if (!reasoning_) {
                end_line();
                log::info("(thinking)");
                reasoning_ = true;
            }
            std::fwrite(event.text.data(), 1, event.text.size(), stderr);
            std::fflush(stderr);
            mid_line_ = event.text.back() != '\n';
            return;

        case AgentEvent::Kind::ToolCall:
            end_line();
            reasoning_ = false;
            write_block("[inf] -> " + std::string(event.name) + " ", event.text);
            return;

        case AgentEvent::Kind::ToolResult:
            end_line();
            write_block(std::string("[inf] <- ") + std::string(event.name) +
                            (event.ok ? " ok\n      " : " FAILED\n      "),
                        event.text);
            return;

        case AgentEvent::Kind::Waiting:
            // Once a second, and superseded by the next one: a status belongs
            // on a screen that can overwrite it, not in a log that cannot. The
            // 30s notices are what a terminal gets instead.
            return;

        case AgentEvent::Kind::Notice:
            end_line();
            reasoning_ = false;
            log::warn("{}", event.text);
            return;

        case AgentEvent::Kind::Error:
            end_line();
            reasoning_ = false;
            log::error("{}", event.text);
            return;

        case AgentEvent::Kind::TurnEnd:
            end_line();
            reasoning_ = false;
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
