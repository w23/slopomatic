#include "app/transcript.hpp"

#include <utility>

namespace slop {
namespace {

// What to show while a tool runs. Anything unrecognised falls back to its name.
std::string status_for(const std::string& tool) {
    if (tool == "read") return "reading the shader";
    if (tool == "edit" || tool == "write") return "editing the shader";
    if (tool == "compile") return "compiling";
    if (tool == "screenshot") return "looking at the result";
    return tool;
}

}  // namespace

TranscriptEntry& Transcript::open_assistant_line() {
    if (!entries_.empty() && entries_.back().kind == TranscriptEntry::Kind::Assistant &&
        entries_.back().streaming)
        return entries_.back();

    entries_.push_back(TranscriptEntry{TranscriptEntry::Kind::Assistant, {}, {}, true, true});
    return entries_.back();
}

void Transcript::render(const AgentEvent& event) {
    switch (event.kind) {
        case AgentEvent::Kind::AssistantDelta:
            if (event.text.empty()) return;
            open_assistant_line().text += event.text;
            status_.clear();  // it is talking, not working
            break;

        case AgentEvent::Kind::ToolCall:
            // Close any streaming line: text before a tool call is finished.
            for (auto& entry : entries_) entry.streaming = false;
            entries_.push_back(
                TranscriptEntry{TranscriptEntry::Kind::Tool, event.name, "...", true, false});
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
                break;
            }
            status_.clear();
            break;

        case AgentEvent::Kind::Error:
            for (auto& entry : entries_) entry.streaming = false;
            entries_.push_back(
                TranscriptEntry{TranscriptEntry::Kind::Error, {}, event.text, false, false});
            break;

        case AgentEvent::Kind::TurnEnd:
            for (auto& entry : entries_) entry.streaming = false;
            status_.clear();
            busy_ = false;
            break;
    }
    touch();
}

void Transcript::add_user(std::string text) {
    for (auto& entry : entries_) entry.streaming = false;
    entries_.push_back(
        TranscriptEntry{TranscriptEntry::Kind::User, {}, std::move(text), true, false});
    status_ = "thinking";
    touch();
}

void Transcript::add_error(std::string text) {
    entries_.push_back(
        TranscriptEntry{TranscriptEntry::Kind::Error, {}, std::move(text), false, false});
    touch();
}

}  // namespace slop
