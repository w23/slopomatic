#include "app/transcript.hpp"

#include <algorithm>
#include <iterator>
#include <string_view>
#include <utility>
#include <vector>

namespace slop {
namespace {

// What to show while a tool runs. Anything unrecognised falls back to its name.
std::string status_for(const std::string& tool) {
    if (tool == "read") return "reading the shader";
    if (tool == "edit" || tool == "write") return "editing the shader";
    if (tool == "move") return "rearranging the shader";
    if (tool == "compile") return "compiling";
    if (tool == "screenshot") return "looking at the result";
    return tool;
}

// Models separate their own paragraphs with newlines, and a reply that ends
// "...done.\n\n" would otherwise draw two empty lines before whatever follows
// -- usually the tool call it was announcing. The newlines inside a line are
// the model's own formatting and are left alone; only the ones at the two ends
// are separation from something else, and the layout already provides that.
constexpr std::string_view kBlank = " \t\r\n";

std::string_view without_leading_blanks(std::string_view text) {
    const auto at = text.find_first_not_of(kBlank);
    return at == std::string_view::npos ? std::string_view{} : text.substr(at);
}

void drop_trailing_blanks(std::string& text) {
    const auto at = text.find_last_not_of(kBlank);
    text.erase(at == std::string::npos ? 0 : at + 1);
}

}  // namespace

void Transcript::close_lines() {
    for (auto& entry : entries_) {
        if (!entry.streaming) continue;
        entry.streaming = false;
        drop_trailing_blanks(entry.text);
    }

    // A streamed line can turn out to have been nothing but the whitespace
    // separating it from the next one -- one delta of "\n\n", then a tool call.
    // An empty line is still a line to ImGui, so it goes.
    std::erase_if(entries_, [](const TranscriptEntry& entry) {
        return entry.text.empty() && (entry.kind == TranscriptEntry::Kind::Assistant ||
                                      entry.kind == TranscriptEntry::Kind::Reasoning);
    });
}

TranscriptEntry& Transcript::open_line(TranscriptEntry::Kind kind) {
    // Keep appending to the line already in flight, but only if it is the same
    // kind: thinking and speech are separate lines even when interleaved.
    if (!entries_.empty() && entries_.back().kind == kind && entries_.back().streaming)
        return entries_.back();

    close_lines();
    entries_.push_back(TranscriptEntry{kind, {}, {}, {}, {}, true, true});
    return entries_.back();
}

void Transcript::render(const AgentEvent& event) {
    switch (event.kind) {
        case AgentEvent::Kind::AssistantDelta: {
            if (event.text.empty()) return;
            auto& line = open_line(TranscriptEntry::Kind::Assistant);
            line.text += line.text.empty() ? without_leading_blanks(event.text)
                                           : std::string_view(event.text);
            status_.clear();  // it is talking, not working
            break;
        }

        case AgentEvent::Kind::ReasoningDelta: {
            if (event.text.empty()) return;
            auto& line = open_line(TranscriptEntry::Kind::Reasoning);
            line.text += line.text.empty() ? without_leading_blanks(event.text)
                                           : std::string_view(event.text);
            status_ = "thinking";
            break;
        }

        case AgentEvent::Kind::ToolCallDelta: {
            auto found = std::find_if(pending_.begin(), pending_.end(),
                                      [&](const PendingCall& call) {
                                          return call.index == event.index;
                                      });
            if (found == pending_.end()) {
                // It has stopped talking and started working, so whatever line
                // was in flight is finished, trailing newlines and all.
                close_lines();
                pending_.push_back(PendingCall{event.index, event.name, {}});
                found = std::prev(pending_.end());
            }
            if (!event.name.empty()) found->name = event.name;
            found->arguments += event.text;
            // Named the moment the call starts rather than when it ends, which
            // is the whole point: writing out a long edit is exactly the stretch
            // that used to look like nothing happening.
            status_ = status_for(found->name);
            break;
        }

        case AgentEvent::Kind::ToolCall:
            close_lines();
            // The response is complete, so nothing is being typed any more:
            // every call it holds is now in the log, this one first.
            pending_.clear();
            entries_.push_back(TranscriptEntry{TranscriptEntry::Kind::Tool, event.name, "...",
                                               event.text, {}, true, false});
            status_ = status_for(event.name);
            break;

        case AgentEvent::Kind::ToolResult:
            // Fill in the pending line for this tool, newest first.
            for (auto entry = entries_.rbegin(); entry != entries_.rend(); ++entry) {
                if (entry->kind != TranscriptEntry::Kind::Tool || entry->name != event.name ||
                    entry->text != "...")
                    continue;
                entry->ok = event.ok;
                entry->text = event.ok ? "ok" : "failed";
                if (!event.text.empty()) {
                    if (!entry->result.empty()) entry->result += "\n";
                    entry->result += event.text;
                }
                break;
            }
            status_.clear();
            break;

        case AgentEvent::Kind::StreamReset:
            // Whatever was being typed is not going to happen. It never reached
            // the entries, so dropping it is the whole of undoing it.
            pending_.clear();
            status_.clear();
            break;

        case AgentEvent::Kind::Waiting:
            // A status and nothing more: it replaces itself every second, so
            // keeping it out of the entries is what stops the log from being
            // one line of "waiting" per second. Deliberately does not touch()
            // either -- the view redraws every frame anyway, and bumping the
            // revision here would drag the scroll back to the bottom while the
            // user is reading something further up.
            status_ = event.text;
            return;

        case AgentEvent::Kind::Notice:
            close_lines();
            entries_.push_back(
                TranscriptEntry{TranscriptEntry::Kind::Notice, {}, event.text, {}, {}, true, false});
            break;

        case AgentEvent::Kind::Error:
            close_lines();
            entries_.push_back(
                TranscriptEntry{TranscriptEntry::Kind::Error, {}, event.text, {}, {}, false, false});
            break;

        case AgentEvent::Kind::TurnEnd:
            close_lines();
            // The backstop for every way a turn can end mid-response: cancelled,
            // failed, or given up on. Nothing is left typing on screen.
            pending_.clear();
            status_.clear();
            busy_ = false;
            break;
    }
    touch();
}

void Transcript::add_user(std::string text) {
    close_lines();
    entries_.push_back(
        TranscriptEntry{TranscriptEntry::Kind::User, {}, std::move(text), {}, {}, true, false});
    status_ = "thinking";
    touch();
}

void Transcript::add_error(std::string text) {
    entries_.push_back(
        TranscriptEntry{TranscriptEntry::Kind::Error, {}, std::move(text), {}, {}, false, false});
    touch();
}

}  // namespace slop
