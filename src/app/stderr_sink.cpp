#include "app/stderr_sink.hpp"

#include <poll.h>
#include <unistd.h>

#include <cstdio>
#include <optional>
#include <string>

#include "app/edit_diff.hpp"
#include "util/ansi.hpp"
#include "util/log.hpp"

namespace slop {
namespace {

// The continuation indent is six columns because that is the width of the
// "[inf] " gutter on screen -- escape sequences take no columns, so it stays
// right whether or not colour is on.
constexpr const char* kIndent = "      ";

// Indents a block so a multi-line tool result reads as one unit in the log.
void write_block(std::string_view prefix, std::string_view text) {
    std::fwrite(prefix.data(), 1, prefix.size(), stderr);
    for (char character : text) {
        std::fputc(character, stderr);
        if (character == '\n') std::fputs(kIndent, stderr);
    }
    if (text.empty() || text.back() != '\n') std::fputc('\n', stderr);
    std::fflush(stderr);
}

// write_block ends the block with a newline of its own, so the one the text
// already carries would only leave a last line holding the indent -- and, with
// colour on, the indent plus a stray reset. Exactly one is dropped: a blank
// line before it was written on purpose.
std::string_view drop_final_newline(std::string_view text) {
    if (!text.empty() && text.back() == '\n') text.remove_suffix(1);
    return text;
}

// Same gutter the logger draws, so tool lines line up with everything else.
std::string gutter() { return ansi::paint(ansi::Style::Grey, "[inf]") + " "; }

// Echoes a fragment of a tool call as it arrives, indenting any newline inside
// it so the block stays under its header. No UTF-8 care is needed: a terminal
// reassembles a character split across two writes.
void write_fragment(std::string_view text) {
    if (text.empty()) return;
    std::string out(ansi::code(ansi::Style::Dim));
    for (char character : text) {
        out += character;
        if (character == '\n') out += kIndent;
    }
    out += ansi::reset();
    std::fwrite(out.data(), 1, out.size(), stderr);
    std::fflush(stderr);
}

void write_styled(ansi::Style style, std::string_view text) {
    const std::string painted = ansi::paint(style, text);
    std::fwrite(painted.data(), 1, painted.size(), stderr);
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
    // An echoed tool call is a line like any other: whoever ends the line has
    // ended the echo, and a further fragment has to reintroduce itself.
    echoing_ = -1;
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
            if (reasoning_ || echoing_ >= 0) {
                end_line();
                reasoning_ = false;
            }
            // The answer is the one thing here that is not commentary, so it
            // keeps the terminal's own colour.
            std::fwrite(event.text.data(), 1, event.text.size(), stderr);
            std::fflush(stderr);
            mid_line_ = event.text.back() != '\n';
            return;

        case AgentEvent::Kind::ReasoningDelta:
            if (event.text.empty()) return;
            if (!reasoning_ || echoing_ >= 0) {
                end_line();
                log::info("{}", ansi::paint(ansi::Style::Dim, "(thinking)"));
                reasoning_ = true;
            }
            // Dimmed per chunk rather than once around the whole run: anything
            // logged from the agent thread in between would otherwise inherit
            // the colour and never get its reset.
            write_styled(ansi::Style::Dim, event.text);
            mid_line_ = event.text.back() != '\n';
            return;

        case AgentEvent::Kind::ToolCallDelta: {
            if (event.index != echoing_) {
                end_line();
                reasoning_ = false;
                const std::string head =
                    gutter() + ansi::paint(ansi::Style::Cyan, "-> " + event.name) + " ";
                std::fwrite(head.data(), 1, head.size(), stderr);
                echoing_ = event.index;
                echoed_.push_back(event.index);
            }
            // Raw, escapes and all: this is the call as the model is typing it,
            // and anything more readable would have to wait for the end of it --
            // which is the wait this exists to fill. The readable form of an
            // edit follows once the call is complete.
            write_fragment(event.text);
            mid_line_ = true;
            return;
        }

        case AgentEvent::Kind::ToolCall: {
            const bool was_echoed = std::erase(echoed_, event.index) > 0;
            end_line();
            reasoning_ = false;
            if (was_echoed) {
                // Every character of it has already scrolled past. The only
                // thing left worth printing is the diff, which is precisely the
                // part that the escaped JSON above is unreadable as.
                if (event.name == "edit")
                    if (auto diff = format_edit_diff(event.text))
                        write_block(gutter() + ansi::paint(ansi::Style::Cyan, "-> " + event.name) +
                                        "\n" + kIndent,
                                    *diff);
                return;
            }
            const std::string head = gutter() + ansi::paint(ansi::Style::Cyan, "-> " + event.name);
            // An edit is two blocks of shader source wrapped in JSON escapes,
            // which is unreadable exactly where reading matters most. Shown as
            // a diff instead; anything else is small enough to stay raw.
            if (event.name == "edit") {
                if (auto diff = format_edit_diff(event.text)) {
                    write_block(head + "\n" + kIndent, *diff);
                    return;
                }
            }
            write_block(head + " ", ansi::paint(ansi::Style::Dim, drop_final_newline(event.text)));
            return;
        }

        case AgentEvent::Kind::ToolResult: {
            end_line();
            const std::string head =
                gutter() + ansi::paint(ansi::Style::Cyan, "<- " + event.name) + " " +
                (event.ok ? ansi::paint(ansi::Style::Green, "ok")
                          : ansi::paint(ansi::Style::Red, "FAILED")) +
                "\n" + kIndent;
            // A failure is usually the compiler talking, and that is the text
            // you came to read; a success is a receipt.
            write_block(head, ansi::paint(event.ok ? ansi::Style::Dim : ansi::Style::Red,
                                          drop_final_newline(event.text)));
            return;
        }

        case AgentEvent::Kind::StreamReset: {
            // A half-echoed call that is not going to be made. Worth a line of
            // its own: the log cannot go back and erase what it printed, so
            // without this the arguments above would read as a call that
            // happened and then inexplicably had no result.
            const bool interrupted = echoing_ >= 0 || !echoed_.empty();
            end_line();
            echoed_.clear();
            if (interrupted) log::warn("...the response was abandoned; that call was never made");
            return;
        }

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
            // A turn can end in the middle of a response, and an index left
            // here would swallow the first call of the next one.
            echoed_.clear();
            return;
    }
}

bool ask_retry_on_terminal(const CancelToken& cancel, std::string_view reason, int attempts) {
    if (isatty(STDIN_FILENO) == 0) return false;

    log::warn("{} consecutive failures: {}", attempts, reason);
    const std::string question =
        ansi::paint(ansi::Style::Yellow, "[ask]") +
        " keep retrying? the turn resumes where it left off [Y/n] ";
    std::fwrite(question.data(), 1, question.size(), stderr);
    std::fflush(stderr);

    const auto answer = read_line_or_cancel(cancel);
    if (!answer) {
        std::fputc('\n', stderr);
        return false;
    }
    return answer->empty() || (*answer)[0] == 'y' || (*answer)[0] == 'Y';
}

}  // namespace slop
