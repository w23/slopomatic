#include "app/transcript.hpp"

#include <utility>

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

}  // namespace

void Transcript::close_lines() {
    for (auto& entry : entries_) entry.streaming = false;
}

TranscriptEntry& Transcript::open_line(TranscriptEntry::Kind kind) {
    // Keep appending to the line already in flight, but only if it is the same
    // kind: thinking and speech are separate lines even when interleaved.
    if (!entries_.empty() && entries_.back().kind == kind && entries_.back().streaming)
        return entries_.back();

    close_lines();
    entries_.push_back(TranscriptEntry{kind, {}, {}, {}, true, true});
    return entries_.back();
}

void Transcript::render(const AgentEvent& event) {
    switch (event.kind) {
        case AgentEvent::Kind::AssistantDelta:
            if (event.text.empty()) return;
            open_line(TranscriptEntry::Kind::Assistant).text += event.text;
            status_.clear();  // it is talking, not working
            break;

        case AgentEvent::Kind::ReasoningDelta:
            if (event.text.empty()) return;
            open_line(TranscriptEntry::Kind::Reasoning).text += event.text;
            status_ = "thinking";
            break;

        case AgentEvent::Kind::ToolCall:
            close_lines();
            entries_.push_back(TranscriptEntry{TranscriptEntry::Kind::Tool, event.name, "...",
                                               event.text, true, false});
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
                    if (!entry->detail.empty()) entry->detail += "\n";
                    entry->detail += event.text;
                }
                break;
            }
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
                TranscriptEntry{TranscriptEntry::Kind::Notice, {}, event.text, {}, true, false});
            break;

        case AgentEvent::Kind::Error:
            close_lines();
            entries_.push_back(
                TranscriptEntry{TranscriptEntry::Kind::Error, {}, event.text, {}, false, false});
            break;

        case AgentEvent::Kind::TurnEnd:
            close_lines();
            status_.clear();
            busy_ = false;
            break;
    }
    touch();
}

void Transcript::add_user(std::string text) {
    close_lines();
    entries_.push_back(
        TranscriptEntry{TranscriptEntry::Kind::User, {}, std::move(text), {}, true, false});
    status_ = "thinking";
    touch();
}

void Transcript::add_error(std::string text) {
    entries_.push_back(
        TranscriptEntry{TranscriptEntry::Kind::Error, {}, std::move(text), {}, false, false});
    touch();
}

}  // namespace slop
